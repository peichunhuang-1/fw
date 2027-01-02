#include "yaml_text.hpp"

#include <yaml.h>

#include <algorithm>
#include <regex>

#include "../../src/json.hpp"
#include "../../src/text.hpp"

namespace fw_cli::yaml_text {
namespace {

bool blank(char c) { return c == ' ' || c == '\t'; }
bool space(char c) { return blank(c) || c == '\n' || c == '\r'; }
bool all_space(std::string_view s) { return std::all_of(s.begin(), s.end(), space); }

// ---- Reading ----

struct Parser {
    yaml_parser_t p;
    yaml_event_t e{};
    bool has_event = false;
    const std::string& text;
    std::vector<std::size_t> bytes;  // libyaml counts characters

    explicit Parser(const std::string& t) : text(t) {
        yaml_parser_initialize(&p);
        yaml_parser_set_encoding(&p, YAML_UTF8_ENCODING);
        yaml_parser_set_input_string(&p, reinterpret_cast<const unsigned char*>(t.data()), t.size());
        bytes.reserve(t.size() + 1);
        for (std::size_t i = 0; i < t.size(); ++i)
            if ((static_cast<unsigned char>(t[i]) & 0xC0) != 0x80) bytes.push_back(i);
        bytes.push_back(t.size());
    }
    ~Parser() {
        if (has_event) yaml_event_delete(&e);
        yaml_parser_delete(&p);
    }
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    std::size_t at(const yaml_mark_t& m) const { return bytes[std::min(m.index, bytes.size() - 1)]; }
    [[noreturn]] static void fail(std::size_t line, const std::string& why) {
        throw EditError("this text is not valid YAML yet: line " + std::to_string(line + 1) + ": " + why);
    }
    void next() {
        if (has_event) yaml_event_delete(&e);
        has_event = false;
        if (!yaml_parser_parse(&p, &e)) {
            // An error of reading the bytes (not UTF-8) has no mark
            const auto line = p.problem_mark.line ? p.problem_mark.line : p.mark.line;
            fail(line, p.problem ? p.problem : "it cannot be read");
        }
        has_event = true;
    }

    // An anchor and a tag are before the node's own text
    std::size_t after_properties(std::size_t i, bool any) const {
        if (!any) return i;
        while (i < text.size() && (text[i] == '&' || text[i] == '!')) {
            while (i < text.size() && !space(text[i])) ++i;
            while (i < text.size() && space(text[i])) ++i;
        }
        return i;
    }

    // The parser ends a | or > scalar where the next thing's line starts. Its text ends on its last line: blank lines
    // under it are part of it only where it says so (|+)
    std::size_t block_end(const Node& n) const {
        const auto header = std::min(text.find('\n', n.start), n.end);
        auto end = n.end;
        if (std::string_view(text).substr(n.start, std::min<std::size_t>(3, header - n.start)).find('+') !=
            std::string_view::npos)
            return end > header && text[end - 1] == '\n' ? end - 1 : end;
        while (end > n.start && space(text[end - 1])) --end;
        while (end < n.end && text[end] != '\r' && text[end] != '\n') ++end;
        return end;
    }

    Node node(int depth = 0) {  // of the event now; the event after it is the next node's, or the collection's end
        if (depth > 200) fail(e.start_mark.line, "nested too deep");
        Node n;
        switch (e.type) {
            case YAML_SCALAR_EVENT: {
                const auto& s = e.data.scalar;
                n.value.assign(reinterpret_cast<const char*>(s.value), s.length);
                n.plain = s.style == YAML_PLAIN_SCALAR_STYLE;
                n.block = s.style == YAML_LITERAL_SCALAR_STYLE || s.style == YAML_FOLDED_SCALAR_STYLE;
                n.end = at(e.end_mark);
                n.start = std::min(after_properties(at(e.start_mark), s.anchor || s.tag), n.end);
                if (n.block) n.end = block_end(n);
                if (n.plain && n.start == n.end)  // nothing written: after the spaces that follow the colon
                    while (n.end < text.size() && blank(text[n.end])) n.start = ++n.end;
                return n;
            }
            case YAML_ALIAS_EVENT:
                n.kind = Node::Kind::alias;
                n.start = at(e.start_mark);
                n.end = at(e.end_mark);
                return n;
            case YAML_MAPPING_START_EVENT: {
                n.kind = Node::Kind::map;
                n.flow = e.data.mapping_start.style == YAML_FLOW_MAPPING_STYLE;
                n.start = after_properties(at(e.start_mark), e.data.mapping_start.anchor || e.data.mapping_start.tag);
                for (next(); e.type != YAML_MAPPING_END_EVENT; next()) {
                    Pair pair;
                    const auto line = e.start_mark.line;
                    pair.key = node(depth + 1);
                    if (pair.key.scalar())
                        for (const auto& other : n.pairs)
                            if (other.key.scalar() && other.key.value == pair.key.value)
                                fail(line, "the key '" + pair.key.value + "' is there twice");
                    next();
                    pair.value = node(depth + 1);
                    n.pairs.push_back(std::move(pair));
                }
                break;
            }
            case YAML_SEQUENCE_START_EVENT:
                n.kind = Node::Kind::seq;
                n.flow = e.data.sequence_start.style == YAML_FLOW_SEQUENCE_STYLE;
                n.start = after_properties(at(e.start_mark), e.data.sequence_start.anchor || e.data.sequence_start.tag);
                for (next(); e.type != YAML_SEQUENCE_END_EVENT; next()) n.items.push_back(node(depth + 1));
                break;
            default: fail(e.start_mark.line, "a value is missing");
        }
        n.end = at(e.end_mark);
        return n;
    }
};

std::size_t source_start_in(const std::string& text, const Node& n) {
    return n.block ? std::min(text.find('\n', n.start), n.end) : n.start;
}

// The scalars' places, in the order of the text: a # inside one is not a comment. After a block scalar's | or > there
// can be one
void scalar_places(const Node& n, const std::string& text, std::vector<std::pair<std::size_t, std::size_t>>& out) {
    if (n.scalar()) out.emplace_back(source_start_in(text, n), n.end);
    for (const auto& p : n.pairs) {
        scalar_places(p.key, text, out);
        scalar_places(p.value, text, out);
    }
    for (const auto& i : n.items) scalar_places(i, text, out);
}

std::vector<std::size_t> comment_places(const std::string& text, const Node* root) {
    std::vector<std::pair<std::size_t, std::size_t>> scalars;
    if (root) scalar_places(*root, text, scalars);
    std::vector<std::size_t> out;
    std::size_t k = 0;
    for (std::size_t i = 0; i < text.size();) {
        while (k < scalars.size() && scalars[k].second <= i) ++k;
        if (k < scalars.size() && i >= scalars[k].first) {
            i = scalars[k].second;
        } else if (text[i] == '#') {
            out.push_back(i);
            while (i < text.size() && text[i] != '\n') ++i;
        } else {
            ++i;
        }
    }
    return out;
}

std::vector<std::string> comment_lines(std::string_view s) {
    std::vector<std::string> out;
    for (const auto& l : fw::internal::split(s, '\n'))
        if (auto t = fw::internal::trim(l); !t.empty()) out.push_back(std::move(t));
    return out;
}

// What a plain scalar reads as, by YAML 1.2's core schema
bool reads_null(const std::string& s) { return s.empty() || s == "~" || s == "null" || s == "Null" || s == "NULL"; }
bool reads_bool(const std::string& s) {
    return s == "true" || s == "True" || s == "TRUE" || s == "false" || s == "False" || s == "FALSE";
}
bool reads_number(const std::string& s) {
    static const std::regex number(
        R"([-+]?[0-9]+|0o[0-7]+|0x[0-9a-fA-F]+|[-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?|[-+]?\.(inf|Inf|INF)|\.(nan|NaN|NAN))");
    return std::regex_match(s, number);
}

// Its line ends, with the spaces around them, each as one space
std::string one_line(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        std::size_t j = i;
        while (j < s.size() && space(s[j])) ++j;
        const auto run = s.substr(i, j - i);
        if (run.find('\n') != std::string_view::npos) out += ' ';
        else out += run;
        if (j < s.size()) out += s[j++];
        i = j;
    }
    return out;
}

std::string nested_flow(const std::vector<std::string>& path, std::size_t from, const std::string& line) {
    std::string out = fw::internal::starts_with(line, "- ") ? "[" + line.substr(2) + "]" : "{ " + line + " }";
    for (std::size_t i = path.size(); i-- > from;) out = "{ " + path[i] + ": " + out + " }";
    return out;
}

}  // namespace

// ---- Nodes ----

bool Node::null() const { return scalar() && plain && reads_null(value); }
bool Node::is_true() const { return scalar() && plain && (value == "true" || value == "True" || value == "TRUE"); }
bool Node::string() const {
    return scalar() && !(plain && (reads_null(value) || reads_bool(value) || reads_number(value)));
}

const Pair* pair_of(const Node* m, std::string_view key) {
    if (!m || !m->map()) return nullptr;
    for (const auto& p : m->pairs)
        if (p.key.scalar() && p.key.value == key) return &p;
    return nullptr;
}
const Node* value_of(const Node* m, std::string_view key) { return value_of(pair_of(m, key)); }
bool is_empty(const Node* v) { return !v || v->null() || ((v->map() || v->seq()) && v->size() == 0); }
std::optional<std::string> scalar_string(const Node* v) {
    if (!v || !v->scalar() || v->null()) return std::nullopt;
    return v->value;
}

std::string spliced(const std::string& text, Splices splices) {
    // Later ones first, so that the earlier offsets still hold; at one offset, in the order given
    std::stable_sort(splices.begin(), splices.end(),
                     [](const Splice& a, const Splice& b) { return a.start > b.start; });
    std::string out = text;
    auto later = text.size();  // where the change after this one starts
    for (const auto& s : splices) {
        const auto end = std::min(std::max(s.end, s.start), text.size());
        if (end > later) throw std::logic_error("two changes of the same text");
        out = out.substr(0, s.start) + s.text + out.substr(end);
        later = s.start;
    }
    return out;
}

std::string quoted(const std::string& s) { return fw::internal::json_string(s); }

std::string scalar_text(const std::string& s, bool in_flow) {
    static const std::regex special(R"(^[\s"'&*!|>%@`{[#?-]|: |\s#|\s$)");
    const bool plain = !std::regex_search(s, special) && !(in_flow && s.find_first_of(",[]{}") != std::string::npos);
    return plain ? s : quoted(s);
}

std::string plain_or_quoted(const std::string& s, bool in_flow) {
    static const std::regex special(
        R"(^[\n\t ,\[\]{}#&*!|>'"%@`]|^[?-]$|^[?-][ \t]|[\n:][ \t]|[ \t]\n|[\n\t ]#|[\n\t :-]$)");
    const bool other = reads_null(s) || reads_bool(s) || reads_number(s);  // without quotes it is no text
    if (!other && s.find('\n') == std::string::npos && !std::regex_search(s, special) &&
        !(in_flow && s.find_first_of(",[]{}") != std::string::npos))
        return s;
    if (s.find('"') != std::string::npos && s.find_first_of("'\n\\") == std::string::npos) return "'" + s + "'";
    return quoted(s);
}

std::string value_text(const std::string& typed) {
    const auto t = fw::internal::trim(typed);
    if (t == "null" || reads_bool(t) || (!t.empty() && reads_number(t))) return t;
    return !t.empty() && plain_or_quoted(t, true) == t ? t : quoted(t);
}

std::string reindented(const std::string& s, std::size_t column) {
    auto lines = fw::internal::split(s, '\n');
    std::size_t least = std::string::npos;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].empty() && lines[i].back() == '\r') lines[i].pop_back();
        if (i > 0 && !all_space(lines[i])) least = std::min(least, lines[i].find_first_not_of(" \t"));
    }
    for (std::size_t i = 1; i < lines.size(); ++i)
        if (!all_space(lines[i])) lines[i] = std::string(column, ' ') + lines[i].substr(least);
    return fw::internal::joined(lines, "\n");
}

// ---- The document ----

Doc::Doc(std::string t, File file)
    : text(std::move(t)), file_(file), eol_(text.find("\r\n") != std::string::npos ? "\r\n" : "\n") {
    Parser p(text);
    p.next();  // the stream
    p.next();
    if (p.e.type == YAML_DOCUMENT_START_EVENT) {
        p.next();
        root_ = p.node();
        p.next();  // the document's end
        p.next();
        if (p.e.type == YAML_DOCUMENT_START_EVENT) Parser::fail(p.e.start_mark.line, "a second document starts here");
    }
    comments_ = comment_places(text, root());
    if (root_ && root_->null()) root_.reset();
    if (root_ && !root_->map())
        throw EditError(std::string("the top of a ") + (file == File::tree ? "tree" : "graph") + " file is a map");
}

bool Doc::has_comment(std::size_t start, std::size_t end) const {
    const auto it = std::lower_bound(comments_.begin(), comments_.end(), start);
    return it != comments_.end() && *it < end;
}
std::size_t Doc::line_start(std::size_t at) const {
    if (at == 0) return 0;
    const auto nl = text.rfind('\n', at - 1);
    return nl == std::string::npos ? 0 : nl + 1;
}
std::size_t Doc::next_line(std::size_t at) const {
    const auto nl = text.find('\n', at);
    return nl == std::string::npos ? text.size() : nl + 1;
}
std::size_t Doc::colon_after(const Node& key) const { return text.find(':', key.end); }

std::size_t Doc::content_end(const Node& n) const {
    if (n.map() && !n.flow && !n.pairs.empty()) return content_end(n.pairs.back().value);
    if (n.seq() && !n.flow && !n.items.empty()) return content_end(n.items.back());
    return n.end;
}

// Rule 1's comment lines above `at`, when it starts its line: where the first of them starts (else `at` itself).
// listed: `at` is an item of a list, whose line starts with its dash
std::size_t Doc::comment_above(std::size_t at, bool listed) const {
    const auto first = line_start(at);
    auto begins = first;
    while (begins < at && blank(text[begins])) ++begins;
    if (begins < at &&
        !(listed && text[begins] == '-' && all_space(std::string_view(text).substr(begins + 1, at - begins - 1))))
        return at;
    auto start = first;
    while (start > 0) {
        const auto prev = line_start(start - 1);
        const auto hash = text.find_first_not_of(" \t\r\n", prev);
        if (hash >= start || hash - prev < begins - first ||
            !std::binary_search(comments_.begin(), comments_.end(), hash))
            break;
        start = prev;
    }
    return start == first ? at : start;
}

std::size_t Doc::source_start(const Node& scalar) const { return source_start_in(text, scalar); }
std::string Doc::header_comment(const Node& n) const {
    const auto all = n.block ? comments_in(n.start, n.end) : std::vector<std::string>{};
    return all.empty() ? "" : all[0];
}
Splice Doc::over(const Node& n, const std::string& value) const {
    const auto comment = header_comment(n);
    return {n.start, n.end, value + (comment.empty() ? "" : " " + comment)};
}

Doc::Span Doc::span(const Node& coll, std::size_t item) const {
    Span s;
    s.start = coll.map() ? coll.pairs[item].key.start : coll.items[item].start;
    s.end = coll.map() ? content_end(coll.pairs[item]) : content_end(coll.items[item]);
    const auto from = comment_above(s.start, coll.seq() && file_ == File::tree);
    if (from < s.start) s.above = comment_lines(std::string_view(text).substr(from, line_start(s.start) - from));
    auto to = s.end;
    if (coll.flow) {
        while (to < text.size() && blank(text[to])) ++to;
        if (to < text.size() && text[to] == ',') ++to;
        while (to < text.size() && blank(text[to])) ++to;
        if (to < text.size() && text[to] == '#') {
            const auto hash = to;
            while (to < text.size() && text[to] != '\r' && text[to] != '\n') ++to;
            s.trailing = text.substr(hash, to - hash);
        }
    } else {
        to = next_line(s.end);
        const Node& own = coll.map() ? coll.pairs[item].value : coll.items[item];
        s.trailing = own.block ? header_comment(own)
                               : fw::internal::trim(std::string_view(text).substr(s.end, to - s.end));
    }
    // Among lines it takes its lines whole; in { } too, when it is alone on them
    const auto rest = [&] {  // nothing but spaces till the line's end
        auto i = to;
        while (i < text.size() && blank(text[i])) ++i;
        if (i < text.size() && text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
        return i >= text.size() || text[i] == '\n';
    };
    const auto line = line_start(from);
    const bool alone = all_space(std::string_view(text).substr(line, from - line)) && rest();
    const auto own_line = line_start(s.start);
    if (!coll.flow && coll.map() && !all_space(std::string_view(text).substr(own_line, s.start - own_line))) {
        // The first key of a list's item, after the dash: the dash stays, for what is under the key
        while (to < text.size() && space(text[to])) ++to;
        if (coll.size() == 1) to = content_end(coll.pairs[item]);
        s.cut_start = s.start, s.cut_end = to;
    } else if (!coll.flow) s.cut_start = line, s.cut_end = to;
    else if (alone) s.cut_start = line, s.cut_end = next_line(to);
    else s.cut_start = from, s.cut_end = to;
    s.commented = !s.above.empty() || !s.trailing.empty() || has_comment(s.start, s.end);
    return s;
}

// ---- Taking out (rule 2) ----

Splices Doc::cut(const Node& coll, const Node* key, const std::function<bool(std::size_t)>& drop) const {
    const auto count = coll.size();
    std::vector<bool> goes(count);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count; ++i) kept += (goes[i] = drop(i)) ? 0 : 1;
    if (kept == count) return {};
    const char* const none = coll.map() ? "{}" : "[]";
    Splices out;
    if (coll.flow && !has_comment(coll.start, coll.end)) {  // rule 5: written again from what stays
        if (kept == 0) return {{coll.start, coll.end, none}};
        // Only what is between the ones that stay: a change inside one of them may come with this
        auto from = coll.start;
        std::string between = coll.map() ? "{ " : "[";
        for (std::size_t i = 0; i < count; ++i) {
            if (goes[i]) continue;
            const auto s = span(coll, i);
            out.push_back({from, s.start, between});
            from = s.end;
            between = ", ";
        }
        out.push_back({from, coll.end, coll.map() ? " }" : "]"});
        return out;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!goes[i]) continue;
        const auto s = span(coll, i);
        out.push_back({s.cut_start, s.cut_end, ""});
        // In { }, the last one left had a comma before the next: none follows it now
        if (coll.flow && i > 0 && !goes[i - 1] &&
            std::all_of(goes.begin() + static_cast<long>(i), goes.end(), [](bool g) { return g; })) {
            const auto end = span(coll, i - 1).end;
            auto comma = end;
            while (comma < text.size() && blank(text[comma])) ++comma;
            if (comma < text.size() && text[comma] == ',') out.push_back({comma, comma + 1, ""});
        }
    }
    if (kept > 0) return out;
    if (coll.flow) {
        // Nothing left in the { }, not even a comment no item owned: {} or []
        for (const auto c : comments_)
            if (c >= coll.start && c < coll.end &&
                std::none_of(out.begin(), out.end(), [&](const Splice& s) { return c >= s.start && c < s.end; }))
                return out;
        return {{coll.start, coll.end, none}};
    }
    if (key) {
        const auto colon = colon_after(*key);
        out.push_back({colon + 1, colon + 1, std::string(" ") + none});
    }
    return out;
}
Splices Doc::cut(const Node& map, const Node* key, const Pair& item) const {
    return cut(map, key, [&](std::size_t i) { return &map.pairs[i] == &item; });
}

// ---- Adding ----

std::string Doc::nested_lines(const std::vector<std::string>& path, const std::string& line, std::size_t column) const {
    std::vector<std::string> out;
    for (std::size_t i = 0; i <= path.size(); ++i)
        // The entry itself may run over several lines, which keep their indentation relative to the first
        for (const auto& l : fw::internal::split(i < path.size() ? path[i] + ":" : line, '\n'))
            out.push_back(l.empty() ? l : std::string(column + i * 2, ' ') + l);
    return fw::internal::joined(out, eol_);
}

Splice Doc::insert_line(std::size_t after, const std::string& line) const {
    const auto at = next_line(after);
    const bool ends_line = at > 0 && text[at - 1] == '\n';
    return {at, at, (ends_line || at == 0 ? "" : eol_) + line + eol_};
}

// An item added after the last of a { } or a [ ] (rule 3): a comma and the item, on the last one's line; when a comment
// ends that line, the comma before the comment and the item on a line of its own. An item that ends with a comment of
// its own (moved_entry) brings the line the } or ] goes on
Splices Doc::append_to(const Node& coll, const std::string& item) const {
    const auto close = coll.end - 1;
    const bool none = coll.size() == 0;
    const auto last_end = none ? close : span(coll, coll.size() - 1).end;
    if (none || !has_comment(last_end, close)) {
        auto end = close;
        while (end > 0 && space(text[end - 1])) --end;
        std::string sep = text[end - 1] == ',' ? " " : ", ";
        if (fw::internal::starts_with(item, "\n")) sep = sep == " " ? "" : ",";
        const auto tail = item.find_last_not_of(' ');
        const bool brings_line = tail != std::string::npos && item[tail] == '\n';
        return {{end, brings_line ? close : end, sep + item}};
    }
    const auto line = line_start(coll.start);
    const auto indent = text.find_first_not_of(" \t\r\n", line) - line + 2;
    Splices out;
    auto comma = last_end;
    while (comma < text.size() && blank(text[comma])) ++comma;
    if (comma >= text.size() || text[comma] != ',') out.push_back({last_end, last_end, ","});
    std::string own = item;
    if (fw::internal::starts_with(own, "\n")) own.erase(0, 1);
    const auto tail = own.find_last_not_of(' ');
    if (tail != std::string::npos && own[tail] == '\n') own.erase(tail);
    own.erase(0, std::min(own.find_first_not_of(" \t\r\n"), own.size()));
    const auto at = line_start(close);
    out.push_back({at, at, std::string(indent, ' ') + own + "\n"});
    return out;
}

Splices Doc::insert_into(const Node& coll, const std::vector<std::string>& path, const std::string& line) const {
    if (coll.flow) {
        if (path.empty()) return append_to(coll, fw::internal::starts_with(line, "- ") ? line.substr(2) : line);
        return append_to(coll, path[0] + ": " + nested_flow(path, 1, line));
    }
    return {insert_line(content_end(coll), nested_lines(path, line, column(coll)))};
}

Splice Doc::fill(const Node& parent, const Pair& pair, const std::vector<std::string>& path,
                 const std::string& line) const {
    const auto colon = colon_after(pair.key);
    const Node& v = pair.value;
    if (parent.flow) return {colon + 1, std::max(v.end, colon + 1), " " + nested_flow(path, 0, line)};
    const auto lines = nested_lines(path, line, column(pair.key) + 2);
    // An empty {} or [], ~ or null gives way to the block; a key with no value keeps the comment on its line
    if (v.written()) return {colon + 1, v.end, eol_ + lines};
    return insert_line(colon, lines);
}

Splices Doc::place(const std::vector<std::string>& path, const std::string& line) const {
    if (!root_ || root_->pairs.empty()) {
        const auto end = text.size();
        return {{end, end, (end == 0 || text.back() == '\n' ? "" : eol_) + nested_lines(path, line, 0) + eol_}};
    }
    const Node* map = &*root_;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const Pair* pair = pair_of(map, path[i]);
        const auto from = [&](std::size_t k) {
            return std::vector<std::string>(path.begin() + static_cast<long>(k), path.end());
        };
        if (!pair) return insert_into(*map, from(i), line);
        if (is_empty(&pair->value)) return {fill(*map, *pair, from(i + 1), line)};
        const bool last = i + 1 == path.size();
        if (last && (pair->value.seq() || pair->value.map())) return insert_into(pair->value, {}, line);
        if (!pair->value.map())
            throw EditError("'" + fw::internal::joined({path.begin(), path.begin() + static_cast<long>(i) + 1}, ".") +
                            "' is not the kind of value that can be added to");
        map = &pair->value;
    }
    return insert_into(*map, {}, line);
}

const Node* Doc::flow_on_the_way(const std::vector<std::string>& path) const {
    const Node* map = root();
    for (const auto& part : path) {
        if (!map || !map->map()) return nullptr;
        if (map->flow) return map;
        map = value_of(map, part);
    }
    return map && (map->map() || map->seq()) && map->flow && map->size() > 0 ? map : nullptr;
}

// ---- Writing somewhere else (rules 3 and 4) ----

// A scalar inside { }; requote: its quotes only where they are needed
std::string Doc::flow_scalar(const Node& n, bool requote) const {
    if (n.kind == Node::Kind::alias) return text.substr(n.start, n.end - n.start);
    if (n.plain && !n.string()) return n.value.empty() ? "null" : n.value;
    if (!n.plain && !n.block && !requote) return text.substr(n.start, n.end - n.start);
    return plain_or_quoted(n.value, true);
}

// The comments in [start, end), each as written
std::vector<std::string> Doc::comments_in(std::size_t start, std::size_t end) const {
    std::vector<std::string> out;
    for (auto it = std::lower_bound(comments_.begin(), comments_.end(), start); it != comments_.end() && *it < end;
         ++it)
        out.push_back(fw::internal::trim(std::string_view(text).substr(*it, next_line(*it) - *it)));
    return out;
}

// A node written again in { } or [ ]: on one line, or, where a comment is in it, each item on a line of its own under
// its comments. from: where the comments that are its first item's may start (after the key it is the value of)
std::string Doc::flow_text(const Node& n, std::size_t from, std::size_t indent) const {
    const bool commented = has_comment(from, next_line(content_end(n)));
    if (n.scalar() || n.kind == Node::Kind::alias) return flow_scalar(n, !commented);
    const char open = n.map() ? '{' : '[', close = n.map() ? '}' : ']';
    if (n.size() == 0) return std::string{open, close};
    if (n.flow && commented) return text.substr(n.start, n.end - n.start);
    std::vector<std::string> items;
    bool lines = false;
    for (std::size_t i = 0; i < n.size(); ++i) {
        const Node& value = n.map() ? n.pairs[i].value : n.items[i];
        const auto own = span(n, i);
        const bool inner = (value.map() || value.seq()) && !value.flow && value.size() > 0;
        // Of a value in lines, the comment after its key is its first item's, and the one on its last line its last's
        const auto above = comments_in(from, inner ? own.start : std::max(own.start, value.start));
        const auto trailing = inner ? "" : own.trailing;
        const auto key = n.map() ? flow_scalar(n.pairs[i].key, true) + ": " : "";
        const auto item = key + flow_text(value, n.map() ? n.pairs[i].key.end : value.start, indent + 2);
        const std::string pad = "\n" + std::string(indent + 2, ' ');
        lines = lines || !above.empty() || !trailing.empty() || item.find('\n') != std::string::npos;
        items.push_back((above.empty() ? "" : fw::internal::joined(above, pad) + pad) + item +
                        (i + 1 < n.size() ? "," : "") + (trailing.empty() ? "" : " " + trailing));
        from = next_line(own.end);
    }
    if (!lines) return std::string{open, ' '} + fw::internal::joined(items, " ") + " " + close;
    const std::string nl = "\n" + std::string(indent + 2, ' ');
    return open + nl + fw::internal::joined(items, nl) + "\n" + std::string(indent, ' ') + close;
}

std::string Doc::on_one_line(const Node& n, std::size_t start, std::size_t end) const {
    std::string out;
    const std::function<void(const Node&)> visit = [&](const Node& x) {
        for (const auto& p : x.pairs) visit(p.value);
        for (const auto& i : x.items) visit(i);
        if (!x.scalar() || text.find('\n', x.start) >= x.end) return;
        out += one_line(std::string_view(text).substr(start, x.start - start)) + quoted(x.value);
        start = x.end;
    };
    visit(n);
    return out + one_line(std::string_view(text).substr(start, end - start));
}

std::string Doc::flow_entry(const Node& map, std::size_t item) const {
    const Pair& pair = map.pairs[item];
    const auto own = span(map, item);
    const Node& value = pair.value;
    const bool inner = (value.map() || value.seq()) && !value.flow && value.size() > 0;
    auto lines = own.above;
    // As it is written when a comment is in it, its lines under its name
    lines.push_back(value.flow && own.commented
                        ? reindented(pair.name() + ": " + text.substr(value.start, own.end - value.start), 2)
                        : pair.name() + ": " + flow_text(value, pair.key.end, 0));
    if (!inner && !own.trailing.empty()) lines.back() += " " + own.trailing;
    return fw::internal::joined(lines, "\n");
}

std::string Doc::moved_entry(const Node& map, std::size_t item, const Node* into) const {
    const Pair& pair = map.pairs[item];
    const Node& value = pair.value;
    const auto own = span(map, item);
    const bool value_flow = (value.map() || value.seq()) && value.flow;
    if (into) {
        if (!own.commented)
            return pair.name() + ": " +
                   (value_flow ? on_one_line(value, value.start, own.end) : flow_text(value, pair.key.end, 0));
        // Lines of their own, under the line the { } starts on: the comments above, the entry, the comment after it
        // (a block's last comment is its last line's, which flow_text writes)
        const auto line = line_start(into->start);
        const auto indent = text.find_first_not_of(" \t\r\n", line) - line + 2;
        const std::string trailing = map.flow || value_flow || value.scalar() ? own.trailing : "";
        std::string out = own.above.empty() ? "" : "\n" + fw::internal::joined(own.above, "\n") + "\n";
        out += pair.name() + ": " +
               (value_flow ? text.substr(value.start, own.end - value.start) : flow_text(value, pair.key.end, 0)) +
               (trailing.empty() ? "" : " " + trailing) + "\n";
        // The } too goes further in than the key whose value the { } is: at the column of its lines
        return reindented(out, indent) + std::string(indent, ' ');
    }
    if (map.flow) {
        // Out of { }, among lines: the comments above at no indentation, as its first line; its other lines under it
        if (!own.commented) return on_one_line(value, own.start, own.end);
        const auto s = text.substr(own.start, own.end - own.start);
        auto lines = own.above;
        lines.push_back(reindented(s, 2) + (own.trailing.empty() ? "" : " " + own.trailing));
        return fw::internal::joined(lines, "\n");
    }
    // Among lines, from among lines: its lines as they are, with the first at no indentation
    const auto col = own.start - line_start(own.start);
    const auto from = own.above.empty() ? own.start : own.cut_start;
    auto lines = fw::internal::split(std::string_view(text).substr(from, own.cut_end - from), '\n');
    if (lines.size() > 1 && lines.back().empty()) lines.pop_back();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].empty() && lines[i].back() == '\r') lines[i].pop_back();
        if (i == 0 && own.above.empty()) continue;
        const auto in = std::min(lines[i].find_first_not_of(" \t"), lines[i].size());
        lines[i].erase(0, std::min(col, in));
    }
    return fw::internal::joined(lines, "\n");
}

Form::Form(std::string& text) {
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        mark_ = true;
        text.erase(0, 3);
    }
    windows_ = text.find('\n') != std::string::npos;
    for (std::size_t at = text.find('\n'); at != std::string::npos && windows_; at = text.find('\n', at + 1))
        windows_ = at > 0 && text[at - 1] == '\r';
    if (!windows_) return;
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i)
        if (text[i] != '\r' || i + 1 == text.size() || text[i + 1] != '\n') out += text[i];
    text = out;
}

std::string Form::back(const std::string& text) const {
    std::string out = mark_ ? "\xEF\xBB\xBF" : "";
    for (const char c : text) {
        if (c == '\n' && windows_) out += '\r';
        out += c;
    }
    return out;
}

}  // namespace fw_cli::yaml_text
