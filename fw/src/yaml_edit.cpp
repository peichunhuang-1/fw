#include "fw/yaml_edit.hpp"

#include <algorithm>
#include <stdexcept>

#include <yaml-cpp/yaml.h>

#include "fw/param_file.hpp"
#include "text.hpp"

namespace fw {
namespace {

std::vector<std::string> tokens_of(const std::string& pointer) {
    std::vector<std::string> out;
    if (pointer.empty()) return out;
    if (pointer[0] != '/') throw std::runtime_error("'" + pointer + "' is not a JSON Pointer (it starts with /)");
    std::size_t i = 0;
    while (i < pointer.size()) {
        const auto next = pointer.find('/', i + 1);
        std::string t = pointer.substr(i + 1, next == std::string::npos ? std::string::npos : next - i - 1);
        for (std::size_t p; (p = t.find("~1")) != std::string::npos;) t.replace(p, 2, "/");
        for (std::size_t p; (p = t.find("~0")) != std::string::npos;) t.replace(p, 2, "~");
        out.push_back(t);
        if (next == std::string::npos) break;
        i = next;
    }
    return out;
}

bool is_index(const std::string& t) { return !t.empty() && t.find_first_not_of("0123456789") == std::string::npos; }

std::size_t line_start(const std::string& s, std::size_t pos) {
    const auto nl = s.rfind('\n', pos == 0 ? 0 : pos - 1);
    return pos == 0 || nl == std::string::npos ? 0 : nl + 1;
}
std::size_t line_end(const std::string& s, std::size_t pos) {  // the '\n' (or the end)
    const auto nl = s.find('\n', pos);
    return nl == std::string::npos ? s.size() : nl;
}
std::size_t indent_at(const std::string& s, std::size_t ls) {
    std::size_t i = ls;
    while (i < s.size() && s[i] == ' ') ++i;
    return i - ls;
}
bool blank_or_comment(const std::string& s, std::size_t ls) {
    const std::size_t i = ls + indent_at(s, ls);
    return i >= s.size() || s[i] == '\n' || s[i] == '#' || s[i] == '\r';
}

// The end of a scalar's text starting at `start` (one past its last character)
std::size_t scalar_end(const std::string& s, std::size_t start, bool in_flow) {
    if (start >= s.size()) return start;
    const char c = s[start];
    if (c == '"') {
        for (std::size_t i = start + 1; i < s.size(); ++i) {
            if (s[i] == '\\') ++i;
            else if (s[i] == '"') return i + 1;
        }
        throw std::runtime_error("an unterminated \"string\"");
    }
    if (c == '\'') {
        for (std::size_t i = start + 1; i < s.size(); ++i) {
            if (s[i] == '\'' && i + 1 < s.size() && s[i + 1] == '\'') ++i;
            else if (s[i] == '\'') return i + 1;
        }
        throw std::runtime_error("an unterminated 'string'");
    }
    if (c == '|' || c == '>') throw std::runtime_error("a block scalar (| or >) cannot be edited in place");
    std::size_t i = start;
    while (i < s.size() && s[i] != '\n') {
        if (in_flow && (s[i] == ',' || s[i] == ']' || s[i] == '}')) break;
        if (s[i] == '#' && i > start && (s[i - 1] == ' ' || s[i - 1] == '\t')) break;
        ++i;
    }
    while (i > start && (s[i - 1] == ' ' || s[i - 1] == '\t' || s[i - 1] == '\r')) --i;
    return i;
}

// The end of a flow collection starting at `start` ('[' or '{'): one past its closing bracket
std::size_t flow_end(const std::string& s, std::size_t start) {
    int depth = 0;
    for (std::size_t i = start; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            i = scalar_end(s, i, true) - 1;
        } else if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            if (--depth == 0) return i + 1;
        }
    }
    throw std::runtime_error("an unterminated flow collection");
}

// After a block map key at `key_pos` (block context): the position right after its ':'
std::size_t after_colon(const std::string& s, std::size_t key_pos) {
    std::size_t i = scalar_end(s, key_pos, false);
    // a plain key's scalar_end stops at end of line: find the ':' from the key's start instead
    if (s[key_pos] != '"' && s[key_pos] != '\'') i = key_pos;
    for (; i < s.size() && s[i] != '\n'; ++i)
        if (s[i] == ':' && (i + 1 >= s.size() || s[i + 1] == ' ' || s[i + 1] == '\n' || s[i + 1] == '\r')) return i + 1;
    throw std::runtime_error("no ':' after a key");
}

// The lines that belong to a block collection under a key whose line starts at key_ls (indent key_indent): from
// the next line while lines are blank, comments, deeper, or "- " items at the key's indent. One past the last
// content line's end ('\n' excluded).
std::size_t block_region_end(const std::string& s, std::size_t key_ls, std::size_t key_indent, std::string* comments) {
    std::size_t end = line_end(s, key_ls);
    for (std::size_t ls = end + 1; ls < s.size(); ls = line_end(s, ls) + 1) {
        if (blank_or_comment(s, ls)) {
            const std::size_t i = ls + indent_at(s, ls);
            if (comments && i < s.size() && s[i] == '#') *comments += s.substr(i, line_end(s, ls) - i) + " ";
            continue;
        }
        const std::size_t ind = indent_at(s, ls);
        const bool item_at_key = ind == key_indent && s.compare(ls + ind, 2, "- ") == 0;
        if (ind <= key_indent && !item_at_key) break;
        end = line_end(s, ls);
        if (comments) {  // a comment at the end of an item line
            for (std::size_t i = ls; i < end; ++i)
                if (s[i] == '#' && i > ls && (s[i - 1] == ' ' || s[i - 1] == '\t')) {
                    *comments += s.substr(i, end - i) + " ";
                    break;
                }
        }
    }
    return end;
}

struct Found {
    YAML::Node node;    // the node at the pointer (when found)
    YAML::Node parent;  // its parent, or the deepest existing map (when not found)
    bool found = false;
    bool parent_flow = false;
    bool parent_is_map = false;
    YAML::Mark key;           // the key's mark (parent is a map)
    std::size_t missing = 0;  // tokens not found (from the end)
};

Found locate(const YAML::Node& root, const std::vector<std::string>& toks) {
    Found f;
    YAML::Node cur = root;
    for (std::size_t k = 0; k < toks.size(); ++k) {
        const auto& t = toks[k];
        YAML::Node next;
        bool ok = false;
        YAML::Mark key_mark;
        if (cur.IsMap()) {
            for (auto it = cur.begin(); it != cur.end(); ++it)
                if (it->first.IsScalar() && it->first.Scalar() == t) {
                    next = it->second;
                    key_mark = it->first.Mark();
                    ok = true;
                    break;
                }
        } else if (cur.IsSequence() && is_index(t)) {
            const std::size_t i = std::stoul(t);
            if (i < cur.size()) {
                next = cur[i];
                ok = true;
            }
        }
        if (!ok) {
            f.parent = cur;
            f.missing = toks.size() - k;
            return f;
        }
        f.parent = cur;
        f.parent_flow = cur.Style() == YAML::EmitterStyle::Flow;
        f.parent_is_map = cur.IsMap();
        f.key = key_mark;
        cur = next;
    }
    f.node = cur;
    f.found = true;
    return f;
}

// key: value as block text at `indent`, with any missing maps on the way
std::string block_entry(const std::vector<std::string>& keys, const std::string& value, std::size_t indent) {
    std::string out;
    for (std::size_t k = 0; k < keys.size(); ++k) {
        out += std::string(indent + 2 * k, ' ') + keys[k] + ":";
        out += k + 1 == keys.size() ? " " + value + "\n" : "\n";
    }
    return out;
}
std::string flow_entry(const std::vector<std::string>& keys, const std::string& value) {
    std::string v = value;
    for (std::size_t k = keys.size(); k-- > 1;) v = "{" + keys[k] + ": " + v + "}";
    return keys[0] + ": " + v;
}

std::string apply_one(const std::string& s, const YamlEdit& e, std::vector<std::string>* notes) {
    const auto toks = tokens_of(e.pointer);
    if (toks.empty()) throw std::runtime_error("the whole document cannot be set; set its keys");
    YAML::Node root = YAML::Load(s);
    const Found f = locate(root, toks);
    if (f.found) {
        const YAML::Node& n = f.node;
        const std::size_t start = static_cast<std::size_t>(n.Mark().pos);
        const bool implicit_null = n.IsNull() &&
                                   (start >= s.size() || (s[start] != '~' && s[start] != 'n' && s[start] != 'N'));
        if (n.IsMap() && n.Style() != YAML::EmitterStyle::Flow)
            throw std::runtime_error(e.pointer + " is a map: set its keys one by one");
        if ((n.IsSequence() && n.Style() != YAML::EmitterStyle::Flow) || implicit_null) {
            // A block list (or an empty value) under a key: the value goes on the key's line
            if (!f.parent_is_map || f.parent_flow)
                throw std::runtime_error(e.pointer +
                                         ": a nested block list cannot be rewritten; edit the file by hand");
            const std::size_t kpos = static_cast<std::size_t>(f.key.pos);
            const std::size_t kls = line_start(s, kpos);
            const std::size_t colon = after_colon(s, kpos);
            std::string comments;
            const std::size_t end = implicit_null ? scalar_end(s, colon, false)
                                                  : block_region_end(s, kls, f.key.column, &comments);
            if (!comments.empty() && notes)
                notes->push_back(e.pointer +
                                 ": the list is now written on one line; its comments are gone: " + comments);
            // keep a comment that followed the key on its own line
            std::string key_comment;
            const std::size_t kle = line_end(s, kpos);
            if (!implicit_null) {
                std::size_t hash = s.find(" #", colon);
                if (hash != std::string::npos && hash < kle) {
                    while (hash > colon && (s[hash - 1] == ' ' || s[hash - 1] == '\t')) --hash;  // its spacing too
                    key_comment = s.substr(hash, kle - hash);
                }
            }
            return s.substr(0, colon) + " " + e.value + key_comment + s.substr(end);
        }
        const std::size_t end = (n.IsSequence() || n.IsMap()) ? flow_end(s, start)
                                                              : scalar_end(s, start, f.parent_flow);
        return s.substr(0, start) + e.value + s.substr(end);
    }
    // Not there: add it to the deepest existing map
    const std::vector<std::string> keys(toks.end() - static_cast<long>(f.missing), toks.end());
    for (const auto& k : keys)
        if (k.empty() || k.find_first_of(":#{}[],&*!|>'\"%@`") != std::string::npos || k.front() == ' ' ||
            k.back() == ' ')
            throw std::runtime_error("the key '" + k + "' would need quoting; add it by hand");
    const YAML::Node& p = f.parent;
    if (p.IsNull() && f.missing == toks.size()) {  // an empty document
        std::string out = s;
        if (!out.empty() && out.back() != '\n') out += '\n';
        return out + block_entry(keys, e.value, 0);
    }
    if (!p.IsMap()) throw std::runtime_error(e.pointer + ": its parent is not a map");
    if (p.Style() == YAML::EmitterStyle::Flow) {
        const std::size_t start = static_cast<std::size_t>(p.Mark().pos);
        const std::size_t close = flow_end(s, start) - 1;  // the '}'
        std::size_t back = close;
        while (back > start + 1 && (s[back - 1] == ' ' || s[back - 1] == '\n')) --back;
        const bool empty = back == start + 1;
        return s.substr(0, back) + (empty ? "" : ", ") + flow_entry(keys, e.value) + s.substr(back);
    }
    // A block map: after its last line, indented as its keys
    std::size_t first_key = std::string::npos, indent = 0;
    for (auto it = p.begin(); it != p.end(); ++it) {
        first_key = static_cast<std::size_t>(it->first.Mark().pos);
        indent = static_cast<std::size_t>(it->first.Mark().column);
        break;
    }
    if (first_key == std::string::npos)
        throw std::runtime_error(e.pointer + ": an empty map cannot be extended in place");
    std::size_t end;
    if (indent == 0) {  // the document's top level: after its last content line
        end = 0;
        for (std::size_t ls = 0; ls < s.size(); ls = line_end(s, ls) + 1)
            if (!blank_or_comment(s, ls)) end = line_end(s, ls);
    } else {
        end = block_region_end(s, line_start(s, first_key), indent - 1, nullptr);
        // block_region_end counts from the line after first_key's line; the map runs while lines are deeper than
        // its parent key, i.e. at least `indent`
    }
    std::string out = s.substr(0, end);
    out += "\n" + block_entry(keys, e.value, indent);
    std::string rest = s.substr(end);
    if (!rest.empty() && rest[0] == '\n') rest.erase(0, 1);
    return out + rest;
}

// The expected document: `root` with `value` set at the pointer (maps created on the way)
void set_at(ParamNode& root, const std::vector<std::string>& toks, std::size_t k, const ParamNode& value) {
    if (k == toks.size()) {
        root = value;
        return;
    }
    if (root.kind == ParamNode::Kind::sequence && is_index(toks[k])) {
        set_at(root.items.at(std::stoul(toks[k])), toks, k + 1, value);
        return;
    }
    if (root.kind != ParamNode::Kind::map) {
        root = ParamNode{};
        root.kind = ParamNode::Kind::map;
    }
    for (std::size_t i = 0; i < root.keys.size(); ++i)
        if (root.keys[i].name == toks[k]) {
            set_at(root.items[i], toks, k + 1, value);
            return;
        }
    root.keys.push_back({toks[k], 0, 0});
    root.items.emplace_back();
    set_at(root.items.back(), toks, k + 1, value);
}

}  // namespace

void param_set(ParamNode& root, const std::string& pointer, ParamNode value) {
    set_at(root, tokens_of(pointer), 0, value);
}

std::string edit_yaml(const std::string& text, const std::vector<YamlEdit>& edits, const std::string& file,
                      std::vector<std::string>* notes) {
    ParamNode expected = parse_param_yaml(text, file);
    // Edited without a byte order mark and with \n; the file keeps its own
    const bool mark = internal::starts_with(text, internal::kByteOrderMark);
    const bool windows = internal::windows_line_ends(text);
    std::string out = text.substr(mark ? internal::kByteOrderMark.size() : 0);
    if (windows) out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
    for (const auto& e : edits) {
        ParamNode v;
        try {
            v = parse_param_yaml(e.value, "the new value of " + e.pointer);
        } catch (const std::exception& x) {
            throw std::runtime_error(file + ": " + e.pointer + ": not a YAML value: " + x.what());
        }
        try {
            out = apply_one(out, e, notes);
        } catch (const YAML::Exception& x) {
            throw std::runtime_error(file + ": " + e.pointer + ": " + x.msg);
        } catch (const std::exception& x) { throw std::runtime_error(file + ": " + e.pointer + ": " + x.what()); }
        set_at(expected, tokens_of(e.pointer), 0, v);
    }
    // The safety net: the written text must read back as exactly the old document with these values set
    ParamNode got;
    try {
        got = parse_param_yaml(out, file);
    } catch (const std::exception& x) {
        throw std::runtime_error(file + ": the edited file would not parse (" + x.what() + "); nothing was written");
    }
    if (param_canonical(got) != param_canonical(expected))
        throw std::runtime_error(file +
                                 ": the edited file would not read back as intended; nothing was written (edit "
                                 "it by hand)");
    if (windows) out = internal::with_windows_line_ends(out);
    return (mark ? std::string(internal::kByteOrderMark) : std::string()) + out;
}

}  // namespace fw
