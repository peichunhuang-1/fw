// fw spec show and fw spec list: what a project's source registers, as fw_spec 1.1. Read-only.
//
//   fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]
//       Each registration in the file as a spec, with where each part of it is (a JSON pointer: line and column). One
//       fw does not read says why: a macro of the project's own, an #if around it, or a clause or an option
//       it does not know. --stdin-files: {"files": {<path>: <text>}} on stdin, the
//       unsaved text of files by their path in the project.
//   fw spec list [--json] [--stdin-files] [--root <project>]
//       Every registration and struct of the project (drivers/, algorithms/, devices/, types/, params/,
//       filesystem/plugins/, and msg/): its kind, name, file and line, whether a block is built, and whether show
//       reads it.
//
// The source is cut as the preprocessor cuts a macro's arguments: at the commas outside parentheses only (braces and
// angle brackets do not group), with strings, characters and comments skipped. What fw scaffold writes, show reads
// back.
#include <tuple>

#include "spec.hpp"

namespace fw_cli {
using fw::read_package_index;
using fw::internal::json_string;
namespace {
unsigned char uc(char c) { return static_cast<unsigned char>(c); }
std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}
bool starts_with(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }
bool ends_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// ---- The source as the preprocessor cuts it ----
// A quote that is C++14's digit separator (1'000), not a character literal
bool separator(const std::string& s, std::size_t i) { return s[i] == '\'' && i > 0 && std::isdigit(uc(s[i - 1])); }
// The index after a string or character literal that starts at i, raw strings too
std::size_t after_literal(const std::string& s, std::size_t i) {
    if (s[i] == '"' && i > 0 && s[i - 1] == 'R') {  // R"delim( ... )delim"
        const auto open = s.find('(', i);
        if (open == std::string::npos) return s.size();
        const std::string end = ")" + s.substr(i + 1, open - i - 1) + "\"";
        const auto close = s.find(end, open);
        return close == std::string::npos ? s.size() : close + end.size();
    }
    for (std::size_t j = i + 1; j < s.size(); ++j) {
        if (s[j] == '\\') ++j;
        else if (s[j] == s[i] || s[j] == '\n') return j + 1;
    }
    return s.size();
}
// The text with its comments blanked (offsets, lines and columns stay), and where each line starts
struct Code {
    std::string text;
    std::vector<std::size_t> lines;
    std::pair<int, int> at(std::size_t off) const {
        const auto line = static_cast<std::size_t>(std::upper_bound(lines.begin(), lines.end(), off) - lines.begin());
        return {static_cast<int>(line), static_cast<int>(off - lines[line - 1] + 1)};
    }
};
Code code_of(const std::string& raw) {
    Code c{raw, {0}};
    std::string& s = c.text;
    for (std::size_t i = 0; i < s.size();) {
        if ((s[i] == '"' || s[i] == '\'') && !separator(s, i)) {
            i = after_literal(s, i);
        } else if (s.compare(i, 2, "//") == 0) {
            while (i < s.size() && s[i] != '\n') s[i++] = ' ';
        } else if (s.compare(i, 2, "/*") == 0) {
            const auto end = s.find("*/", i + 2);
            for (const std::size_t stop = end == std::string::npos ? s.size() : end + 2; i < stop; ++i)
                if (s[i] != '\n') s[i] = ' ';
        } else {
            ++i;
        }
    }
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\n') c.lines.push_back(i + 1);
    return c;
}

// One argument of a macro, trimmed, and where it starts and ends in the file
struct Arg {
    std::string text;
    std::size_t at = 0, end = 0;
};
// The arguments of the call whose '(' is at open, cut at the commas outside parentheses; false when it does not close
bool args_at(const std::string& s, std::size_t open, std::vector<Arg>& out, std::size_t* close = nullptr) {
    out.clear();
    auto push = [&](std::size_t from, std::size_t to) {
        const std::string raw = s.substr(from, to - from);
        const auto first = raw.find_first_not_of(" \t\r\n");
        const auto last = raw.find_last_not_of(" \t\r\n");
        const std::size_t at = from + (first == std::string::npos ? 0 : first);
        const std::size_t end = first == std::string::npos ? at : from + last + 1;
        out.push_back({trim(raw), at, end});
    };
    int depth = 0;
    std::size_t start = open + 1;
    for (std::size_t i = open; i < s.size();) {
        const char c = s[i];
        if ((c == '"' || c == '\'') && !separator(s, i)) {
            i = after_literal(s, i);
            continue;
        }
        if (c == '(') {
            ++depth;
        } else if (c == ')' && --depth == 0) {
            push(start, i);
            if (out.size() == 1 && out[0].text.empty()) out.clear();  // a call with no arguments
            if (close) *close = i;
            return true;
        } else if (c == ',' && depth == 1) {
            push(start, i);
            start = i + 1;
        }
        ++i;
    }
    return false;
}
// NAME(...): the word and its arguments; a word alone: the word; ( ... ): an empty word and what it holds
struct Head {
    std::string word;
    std::vector<Arg> args;
    bool call = false;
};
Head head(const Arg& a) {
    Head h;
    const std::string& t = a.text;
    std::size_t i = 0;
    while (i < t.size() && (std::isalnum(uc(t[i])) || t[i] == '_' || t[i] == ':' || t[i] == '&')) ++i;
    h.word = t.substr(0, i);
    std::size_t j = i;
    while (j < t.size() && std::isspace(uc(t[j]))) ++j;
    std::size_t close = 0;
    if (j < t.size() && t[j] == '(' && args_at(t, j, h.args, &close) && trim(t.substr(close + 1)).empty()) {
        h.call = true;
        for (auto& x : h.args) {
            x.at += a.at;
            x.end += a.at;
        }
    } else {
        h.args.clear();
    }
    return h;
}
bool unquote(const std::string& s, std::string& out) {
    if (s.size() < 2 || s.front() != '"' || s.back() != '"') return false;
    out.clear();
    for (std::size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[i] == '\\' && i + 2 < s.size()) ++i;
        out += s[i];
    }
    return true;
}

// Which lines are the preprocessor's (a #define's continued lines too), and which are inside #if, #ifdef or #ifndef
// (an include guard aside)
struct Lines {
    std::vector<bool> directive, in_if;
};
Lines lines_of(const Code& c) {
    const std::size_t n = c.lines.size();
    Lines l{std::vector<bool>(n), std::vector<bool>(n)};
    // The directives: their lines, and each one's word and first argument
    std::vector<std::array<std::string, 2>> said(n);
    bool continued = false;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t b = c.lines[i], e = i + 1 < n ? c.lines[i + 1] : c.text.size();
        const std::string line = trim(c.text.substr(b, e - b));
        const bool directive = continued || (!line.empty() && line[0] == '#');
        continued = directive && !line.empty() && line.back() == '\\';
        if (!directive) continue;
        l.directive[i] = true;
        if (line[0] != '#') continue;
        std::istringstream in(line.substr(1));
        in >> said[i][0] >> said[i][1];
    }
    // The first #ifndef X whose next directive is #define X is an include guard, not an #if
    std::size_t guard = n;
    for (std::size_t i = 0; i < n && guard == n; ++i) {
        if (said[i][0].empty()) continue;
        if (said[i][0] != "ifndef") break;
        for (std::size_t j = i + 1; j < n; ++j)
            if (!said[j][0].empty()) {
                if (said[j][0] == "define" && said[j][1] == said[i][1]) guard = i;
                break;
            }
        break;
    }
    std::vector<bool> counts;
    int depth = 0;
    for (std::size_t i = 0; i < n; ++i) {
        l.in_if[i] = depth > 0;
        const std::string& word = said[i][0];
        if (word == "if" || word == "ifdef" || word == "ifndef") {
            counts.push_back(i != guard);
            depth += i != guard ? 1 : 0;
        } else if (word == "endif" && !counts.empty()) {
            depth -= counts.back() ? 1 : 0;
            counts.pop_back();
        }
    }
    return l;
}

// ---- What a file registers ----
const std::vector<std::string> kBlockMacros = {
    "FW_REGISTER_ALGORITHM",       "FW_REGISTER_ALGORITHM_CLASS", "FW_REGISTER_DRIVER",
    "FW_REGISTER_DEVICE",          "FW_REGISTER_MCAP_DRIVER",     "FW_REGISTER_FS_PLUGIN",
    "FW_REGISTER_ROS_INPUT",       "FW_REGISTER_ROS_OUTPUT",      "FW_REGISTER_TF_OUTPUT",
    "FW_REGISTER_ROS_SERVICE_IN",  "FW_REGISTER_ROS_SERVICE_OUT", "FW_REGISTER_BT_ACTION",
    "FW_REGISTER_BT_ACTION_CLASS", "FW_REGISTER_BT_CONDITION",    "FW_REGISTER_BT_CONDITION_CLASS"};
const std::vector<std::string> kStructMacros = {"FW_PARAMS", "FW_HARDWARE", "FW_REGISTER_TYPE", "FW_ENUM",
                                                "FW_REGISTER_FILE_VALIDATOR"};
const std::vector<std::string> kTraitMacros = {"FW_COW_TYPE", "FW_TILE_TYPE",
                                               "FW_TILE_UNCHECKED"};  // of a type, not on their own
bool one_of(const std::vector<std::string>& list, const std::string& w) {
    return std::find(list.begin(), list.end(), w) != list.end();
}

struct Found {
    std::string macro;
    std::size_t at = 0, open = 0, end = 0;
    std::vector<Arg> args;
    bool closed = false, in_if = false;
};
std::vector<Found> registrations(const Code& c, const Lines& l) {
    std::vector<Found> out;
    const std::string& s = c.text;
    for (std::size_t i = 0; i < s.size();) {
        if ((s[i] == '"' || s[i] == '\'') && !separator(s, i)) {
            i = after_literal(s, i);
            continue;
        }
        if (!(std::isalpha(uc(s[i])) || s[i] == '_') || (i > 0 && (std::isalnum(uc(s[i - 1])) || s[i - 1] == '_'))) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')) ++j;
        const std::string word = s.substr(i, j - i);
        std::size_t k = j;
        while (k < s.size() && std::isspace(uc(s[k]))) ++k;
        const std::size_t line = static_cast<std::size_t>(c.at(i).first) - 1;
        if (k < s.size() && s[k] == '(' && !l.directive[line] &&
            (one_of(kBlockMacros, word) || one_of(kStructMacros, word) || one_of(kTraitMacros, word))) {
            Found f;
            f.macro = word;
            f.at = i;
            f.open = k;
            f.in_if = l.in_if[line];
            std::size_t close = k;
            f.closed = args_at(s, k, f.args, &close);
            f.end = f.closed ? close + 1 : j;
            out.push_back(std::move(f));
            i = f.closed ? close + 1 : j;
            continue;
        }
        i = j;
    }
    return out;
}

// The names a file brings in: using a::B; using B = a::B; using namespace a; namespace a {
struct Scope {
    std::map<std::string, std::string> usings;
    std::vector<std::string> spaces;
};
Scope scope_of(const Code& c) {
    Scope sc;
    const std::string& s = c.text;
    auto word_at = [&](std::size_t i, const char* w) {
        const std::size_t n = std::strlen(w);
        return s.compare(i, n, w) == 0 && (i == 0 || !(std::isalnum(uc(s[i - 1])) || s[i - 1] == '_')) &&
               (i + n >= s.size() || !(std::isalnum(uc(s[i + n])) || s[i + n] == '_'));
    };
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (word_at(i, "using")) {
            const auto end = s.find(';', i);
            if (end == std::string::npos) break;
            const std::string st = trim(s.substr(i + 5, end - i - 5));
            if (starts_with(st, "namespace ")) {
                sc.spaces.push_back(trim(st.substr(10)));
            } else if (const auto eq = st.find('='); eq != std::string::npos) {
                const std::string name = trim(st.substr(0, eq)), target = trim(st.substr(eq + 1));
                if (is_identifier(name)) sc.usings[name] = target;
            } else if (const auto last = st.rfind("::");
                       last != std::string::npos && st.find('(') == std::string::npos) {
                sc.usings[st.substr(last + 2)] = st;
            }
        } else if (word_at(i, "namespace")) {
            std::size_t j = i + 9;
            while (j < s.size() && std::isspace(uc(s[j]))) ++j;
            std::size_t k = j;
            while (k < s.size() && (std::isalnum(uc(s[k])) || s[k] == '_' || s[k] == ':')) ++k;
            std::size_t m = k;
            while (m < s.size() && std::isspace(uc(s[m]))) ++m;
            if (k > j && m < s.size() && s[m] == '{') sc.spaces.push_back(s.substr(j, k - j));
        }
    }
    return sc;
}

// A type's ID from its spelling in a file, and the C++ fw writes for an ID
struct Types {
    std::map<std::string, std::string> by_cpp;                       // a C++ name (no leading ::) -> its ID
    std::map<std::string, std::pair<std::string, std::string>> own;  // as ScaffoldTypes::own

    explicit Types(const std::string& root, const std::map<std::string, std::string>& unsaved = {}) {
        static const std::pair<const char*, const char*> builtin[] = {
            {"bool", "fw/bool"},     {"int", "fw/int32"},          {"std::int32_t", "fw/int32"},
            {"int32_t", "fw/int32"}, {"std::int64_t", "fw/int64"}, {"int64_t", "fw/int64"},
            {"float", "fw/float32"}, {"double", "fw/float64"},     {"std::string", "fw/string"},
            {"fw::File", "fw/File"}};
        for (const auto& [cpp, id] : builtin) by_cpp[cpp] = id;
        if (root.empty()) return;
        std::vector<std::string> unread;
        for (const auto& t : collect_types(root, unread, unsaved)) {
            if (t.cpp.empty()) continue;
            by_cpp.emplace(starts_with(t.cpp, "::") ? t.cpp.substr(2) : t.cpp, t.id);
            if (t.source == "package" && !t.header.empty()) own[t.id] = {t.cpp, t.header};
        }
    }
    // The types the file registers itself: FW_REGISTER_TYPE's and FW_ENUM's ID; FW_PARAMS's and FW_HARDWARE's C++
    // name, which is their ID. fw types reads a project's from params/ and types/ only.
    void learn(const std::vector<Found>& found) {
        for (const auto& f : found) {
            if (!f.closed || f.args.empty()) continue;
            std::string cpp = trim(f.args[0].text), id;
            if (starts_with(cpp, "::")) cpp = cpp.substr(2);
            if ((f.macro == "FW_REGISTER_TYPE" || f.macro == "FW_ENUM") && f.args.size() >= 2 &&
                unquote(trim(f.args[1].text), id))
                by_cpp.emplace(cpp, id);
            else if (f.macro == "FW_PARAMS" || f.macro == "FW_HARDWARE") by_cpp.emplace(cpp, cpp);
        }
    }
    std::string cpp_of(const std::string& id) const {
        ScaffoldTypes s;
        s.own = own;
        return s.cpp(id);
    }
    std::string id_of(std::string s, const Scope& scope) const {
        for (int hop = 0; hop < 4; ++hop) {
            s = trim(s);
            if (starts_with(s, "::")) s = s.substr(2);
            if (const auto it = by_cpp.find(s); it != by_cpp.end()) return it->second;
            // A .msg or .srv type: <pkg>::msg::<Name>
            const auto a = s.find("::"), b = a == std::string::npos ? a : s.find("::", a + 2);
            if (b != std::string::npos && s.find("::", b + 2) == std::string::npos) {
                const std::string pkg = s.substr(0, a), mid = s.substr(a + 2, b - a - 2), name = s.substr(b + 2);
                if ((mid == "msg" || mid == "srv") && is_identifier(pkg) && is_identifier(name))
                    return pkg + "/" + mid + "/" + name;
            }
            // fw's message types (fw/ros/msgs): fw::<Name>
            if (starts_with(s, "fw::"))
                for (const auto& group : fw_messages())
                    if (std::find(group.names.begin(), group.names.end(), s.substr(4)) != group.names.end())
                        return "fw/" + s.substr(4);
            const auto u = scope.usings.find(s);
            if (u == scope.usings.end()) break;
            s = u->second;
        }
        // A name without its namespace: the one fw types has in a namespace of the file
        if (s.find("::") == std::string::npos) {
            std::vector<std::string> hits;
            for (const auto& [cpp, id] : by_cpp)
                if (ends_with(cpp, "::" + s) &&
                    std::any_of(scope.spaces.begin(), scope.spaces.end(),
                                [&](const std::string& sp) { return cpp == sp + "::" + s; }))
                    hits.push_back(id);
            if (hits.size() == 1) return hits[0];
        }
        return {};
    }
    // A service's type (CALLS, SERVES): a .srv's ID, and the file's spelling when fw writes it otherwise
    ViewType srv_view(const std::string& spelling, const Scope& scope) const {
        ViewType t{id_of(spelling, scope), ""};
        ScaffoldTypes s;
        if (t.id.empty() || s.srv(t.id) != trim(spelling)) t.cpp = trim(spelling);
        return t;
    }
    // A port's type: its ID, and the file's spelling when fw writes it otherwise
    ViewType view(const std::string& spelling, const Scope& scope) const {
        ViewType t{id_of(spelling, scope), ""};
        if (t.id.empty() || cpp_of(t.id) != trim(spelling)) t.cpp = trim(spelling);
        return t;
    }
};

// Whether the file declares fw_save or fw_load of a type <name> (store)
bool stores(const std::string& s, const std::string& name) {
    auto word = [](char c) { return std::isalnum(uc(c)) || c == '_'; };
    for (const char* fn : {"fw_save(", "fw_load("})
        for (std::size_t i = s.find(fn); i != std::string::npos; i = s.find(fn, i + 1)) {
            const std::string args = s.substr(i, s.find(')', i) - i);
            for (std::size_t j = args.find(name); j != std::string::npos; j = args.find(name, j + 1))
                if ((j == 0 || !word(args[j - 1])) && (j + name.size() >= args.size() || !word(args[j + name.size()])))
                    return true;
        }
    return false;
}

// Whether the file defines struct <name> { (a struct a registered one is inside)
bool declares_struct(const std::string& s, const std::string& name) {
    for (std::size_t i = s.find("struct " + name); i != std::string::npos; i = s.find("struct " + name, i + 1)) {
        std::size_t j = i + 7 + name.size();
        if (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')) continue;
        while (j < s.size() && std::isspace(uc(s[j]))) ++j;
        if (j < s.size() && s[j] == '{') return true;
    }
    return false;
}

// One member declaration's members: T a [= init], b[N] [= {...}], c{...}: each its type (a C array's with its sizes,
// double[9]), its name and its first value as written; false when it is something else (a method, a nested type)
bool member_declarators(const std::string& d, std::vector<std::array<std::string, 3>>& out) {
    for (const char* w : {"static ", "using ", "typedef ", "friend ", "struct ", "class ", "enum ", "union ",
                          "template", "operator", "virtual "})
        if (d.find(w) != std::string::npos) return false;
    // The type and the first name: up to the first =, ',', [ or { outside <...>
    std::size_t i = 0;
    int angle = 0;
    for (; i < d.size(); ++i) {
        const char c = d[i];
        if (c == '(' || c == ')' || c == '*' || c == '&') return false;
        if (c == '<') ++angle;
        else if (c == '>') --angle;
        else if (angle == 0 && (c == '=' || c == ',' || c == '[' || c == '{')) break;
    }
    const std::string head = trim(d.substr(0, i));
    std::size_t n = head.size();
    while (n > 0 && (std::isalnum(uc(head[n - 1])) || head[n - 1] == '_')) --n;
    const std::string type = trim(head.substr(0, n));
    std::string name = head.substr(n);
    if (type.empty() || name.empty() || std::isdigit(uc(name[0]))) return false;
    for (;;) {
        std::string dims, init;
        while (i < d.size() && d[i] == '[') {
            const auto close = d.find(']', i);
            if (close == std::string::npos) return false;
            dims += d.substr(i, close - i + 1);
            i = close + 1;
            while (i < d.size() && std::isspace(uc(d[i]))) ++i;
        }
        // Its first value: = up to the next ',' outside (), {} and [], or a {...} of its own
        const bool brace = i < d.size() && d[i] == '{';
        if (i < d.size() && (d[i] == '=' || brace)) {
            std::size_t k = brace ? i : i + 1;
            int depth = 0;
            for (; k < d.size(); ++k) {
                if ((d[k] == '"' || d[k] == '\'') && !separator(d, k)) {
                    k = after_literal(d, k) - 1;
                    continue;
                }
                if (d[k] == '(' || d[k] == '{' || d[k] == '[') ++depth;
                else if (d[k] == ')' || d[k] == '}' || d[k] == ']') --depth;
                if (depth == 0 && (d[k] == ',' || (brace && d[k] == '}'))) break;
            }
            if (brace && k < d.size()) ++k;  // past its }
            init = trim(d.substr(brace ? i : i + 1, k - (brace ? i : i + 1)));
            i = k;
        }
        out.push_back({type + dims, name, init});
        while (i < d.size() && std::isspace(uc(d[i]))) ++i;
        if (i >= d.size()) return true;
        if (d[i] != ',') return false;
        std::size_t j = ++i;
        while (j < d.size() && std::isspace(uc(d[j]))) ++j;
        i = j;
        while (i < d.size() && (std::isalnum(uc(d[i])) || d[i] == '_')) ++i;
        name = d.substr(j, i - j);
        if (name.empty() || std::isdigit(uc(name[0]))) return false;
        while (i < d.size() && std::isspace(uc(d[i]))) ++i;
    }
}

// Members directly inside braces starting at `open` ('{'); records closing brace offset and each member's byte offset.
bool struct_body_members(const std::string& s, std::size_t open, const std::string& name,
                         std::vector<std::array<std::string, 3>>& out, std::string& why,
                         std::size_t* close_out = nullptr, std::vector<std::size_t>* offsets = nullptr) {
    int depth = 0;
    std::size_t from = open + 1;
    for (std::size_t k = open; k < s.size();) {
        if ((s[k] == '"' || s[k] == '\'') && !separator(s, k)) {
            k = after_literal(s, k);
            continue;
        }
        const char c = s[k];
        if (c == '{' || c == '(' || c == '[') ++depth;
        if (c == '}' || c == ')' || c == ']') --depth;
        if ((c == ';' && depth == 1) || (c == '}' && depth == 0)) {
            const std::string raw = s.substr(from, k - from);
            const std::size_t first_ns = raw.find_first_not_of(" \t\r\n");
            const std::size_t decl_at = from + (first_ns == std::string::npos ? 0 : first_ns);
            std::string d = trim(raw);
            from = k + 1;
            for (const char* label : {"public:", "private:", "protected:"})
                if (starts_with(d, label)) d = trim(d.substr(std::strlen(label)));
            if (!d.empty()) {
                const std::size_t before = out.size();
                if (!member_declarators(d, out)) {
                    why = "struct " + name + " has more than members (\"" + d.substr(0, 40) +
                          "\"): fw reads a struct whose body is its members only";
                    return false;
                }
                if (offsets)
                    for (std::size_t n = before; n < out.size(); ++n) offsets->push_back(decl_at);
            }
            if (c == '}') {
                if (close_out) *close_out = k;
                return true;
            }
        }
        ++k;
    }
    why = "struct " + name + " does not close";
    return false;
}

// The members of `struct <name> { ... }`: each declaration's (member_declarators) directly inside its braces; false
// and why when it has something else (a method, a nested type, a base), which fw does not read
bool struct_members(const std::string& s, const std::string& name, std::vector<std::array<std::string, 3>>& out,
                    std::string& why) {
    for (std::size_t i = s.find("struct " + name); i != std::string::npos; i = s.find("struct " + name, i + 1)) {
        if (i > 0 && (std::isalnum(uc(s[i - 1])) || s[i - 1] == '_')) continue;
        std::size_t j = i + 7 + name.size();
        if (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')) continue;
        while (j < s.size() && std::isspace(uc(s[j]))) ++j;
        if (j < s.size() && s[j] == ':') {
            why = "struct " + name + " has a base: fw reads a struct whose body is its members only";
            return false;
        }
        if (j >= s.size() || s[j] != '{') continue;  // a declaration, not the definition
        return struct_body_members(s, j, name, out, why);
    }
    why = "struct " + name + " is not in this file";
    return false;
}

// A service struct's nested Request and Response structs:
// `struct <name> { struct Request { ... }; struct Response { ... }; };` — nothing else inside its braces.
bool service_members(const std::string& s, const std::string& name, std::vector<std::array<std::string, 3>>& req_out,
                     std::vector<std::array<std::string, 3>>& res_out, std::vector<std::size_t>& req_at,
                     std::vector<std::size_t>& res_at, std::size_t& req_struct_at, std::size_t& res_struct_at,
                     std::string& why) {
    for (std::size_t i = s.find("struct " + name); i != std::string::npos; i = s.find("struct " + name, i + 1)) {
        if (i > 0 && (std::isalnum(uc(s[i - 1])) || s[i - 1] == '_')) continue;
        std::size_t j = i + 7 + name.size();
        if (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')) continue;
        while (j < s.size() && std::isspace(uc(s[j]))) ++j;
        if (j < s.size() && s[j] == ':') {
            why = "struct " + name + " has a base: fw reads a service struct whose body has Request and Response only";
            return false;
        }
        if (j >= s.size() || s[j] != '{') continue;
        bool has_req = false, has_res = false;
        std::size_t k = j + 1;
        auto skip_ws = [&] {
            while (k < s.size() && std::isspace(uc(s[k]))) ++k;
        };
        for (;;) {
            skip_ws();
            while (k < s.size() && s[k] == ';') {
                ++k;
                skip_ws();
            }
            for (const char* label : {"public:", "private:", "protected:"}) {
                const std::size_t n = std::strlen(label);
                if (s.compare(k, n, label) == 0) {
                    k += n;
                    skip_ws();
                }
            }
            if (k >= s.size()) {
                why = "struct " + name + " does not close";
                return false;
            }
            if (s[k] == '}') {
                if (!has_req || !has_res) {
                    why = "struct " + name + " must define both struct Request and struct Response";
                    return false;
                }
                return true;
            }
            const std::size_t item_at = k;
            if (s.compare(k, 6, "struct") != 0 || k + 6 >= s.size() || !std::isspace(uc(s[k + 6]))) {
                why = "struct " + name + " has more than Request and Response (\"" + trim(s.substr(k, 40)) +
                      "\"): fw reads Request and Response only";
                return false;
            }
            k += 6;
            skip_ws();
            const std::size_t w0 = k;
            while (k < s.size() && (std::isalnum(uc(s[k])) || s[k] == '_')) ++k;
            const std::string inner = s.substr(w0, k - w0);
            skip_ws();
            if (k < s.size() && s[k] == ':') {
                why = "struct " + name + "::" + inner + " has a base: fw reads a struct whose body is its members only";
                return false;
            }
            if ((inner != "Request" && inner != "Response") || k >= s.size() || s[k] != '{') {
                why = "struct " + name + " has more than Request and Response (\"" + trim(s.substr(item_at, 40)) +
                      "\"): fw reads Request and Response only";
                return false;
            }
            const bool is_req = inner == "Request";
            if ((is_req && has_req) || (!is_req && has_res)) {
                why = "struct " + name + " defines " + inner + " twice";
                return false;
            }
            if (is_req) {
                has_req = true;
                req_struct_at = item_at;
            } else {
                has_res = true;
                res_struct_at = item_at;
            }
            std::size_t inner_close = 0;
            if (!struct_body_members(s, k, name + "::" + inner, is_req ? req_out : res_out, why, &inner_close,
                                     is_req ? &req_at : &res_at))
                return false;
            k = inner_close + 1;
            skip_ws();
            if (k >= s.size() || s[k] != ';') {
                why = "struct " + name + "::" + inner + " has no ';' after its '}'";
                return false;
            }
            ++k;
        }
    }
    why = "struct " + name + " is not in this file";
    return false;
}

// ---- A handler's declaration: which latest inputs it takes as fw::Optional ----
// Where the body of `class <name>` or `struct <name>` opens (its definition, not a declaration); npos when the file has
// none
std::size_t class_body(const std::string& s, const std::string& name) {
    for (const char* key : {"class ", "struct "}) {
        const std::string pat = key + name;
        for (std::size_t i = s.find(pat); i != std::string::npos; i = s.find(pat, i + 1)) {
            const std::size_t j = i + pat.size();
            if ((i > 0 && (std::isalnum(uc(s[i - 1])) || s[i - 1] == '_')) ||
                (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')))
                continue;
            const std::size_t k = s.find_first_of("{;()=", j);
            if (k != std::string::npos && s[k] == '{') return k;
        }
    }
    return std::string::npos;
}
// A declaration's parameters, cut at the commas outside brackets (angle brackets too: they are templates here)
std::vector<std::string> parameters_of(const std::string& s, std::size_t open, std::size_t close) {
    std::vector<std::string> out;
    int depth = 0;
    std::size_t start = open + 1;
    for (std::size_t i = open + 1; i < close;) {
        if ((s[i] == '"' || s[i] == '\'') && !separator(s, i)) {
            i = after_literal(s, i);
            continue;
        }
        const char c = s[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') ++depth;
        if (c == ')' || c == ']' || c == '}' || c == '>') --depth;
        if (c == ',' && depth == 0) {
            out.push_back(trim(s.substr(start, i - start)));
            start = i + 1;
        }
        ++i;
    }
    const std::string last = trim(s.substr(start, close - start));
    if (!out.empty() || (!last.empty() && last != "void")) out.push_back(last);
    return out;
}
bool optional_param(std::string p) {
    p = trim(p);
    while (starts_with(p, "[[") && p.find("]]") != std::string::npos) p = trim(p.substr(p.find("]]") + 2));
    if (starts_with(p, "const ")) p = trim(p.substr(6));
    if (starts_with(p, "::")) p = p.substr(2);
    if (starts_with(p, "fw::")) p = p.substr(4);
    return starts_with(p, "Optional<") || starts_with(p, "Optional <");
}
// fw::Context& first, bound to no port
bool context_param(const std::string& p) {
    std::string t;
    for (const char c : p)
        if (!std::isspace(uc(c))) t += c;
    if (starts_with(t, "::")) t = t.substr(2);
    return starts_with(t, "fw::Context&") || starts_with(t, "Context&");
}
// The parameters of each declaration of fn: directly in the body of class or struct cls ("operator()" its call
// operator), or, cls empty, a function of the file (what a type comes before, and a body or ';' after)
std::vector<std::vector<std::string>> declarations(const std::string& s, const std::string& cls, const std::string& fn,
                                                   bool& no_class) {
    std::vector<std::vector<std::string>> out;
    std::size_t from = 0, to = s.size();
    no_class = false;
    if (!cls.empty()) {
        const std::size_t open = class_body(s, cls);
        std::vector<Arg> ignored;
        std::size_t close = 0;
        std::string braced = s;  // its braces as parentheses, for args_at
        for (char& c : braced) c = c == '{' ? '(' : c == '}' ? ')' : c == '(' ? '{' : c == ')' ? '}' : c;
        if (open == std::string::npos || !args_at(braced, open, ignored, &close)) {
            no_class = true;
            return out;
        }
        from = open + 1;
        to = close;
    }
    static const std::vector<std::string> keywords = {"return", "else",      "case",     "throw",  "new",
                                                      "delete", "co_return", "co_await", "sizeof", "do"};
    const bool call_op = fn == "operator()";
    const std::string word = call_op ? "operator" : fn;
    int depth = 0;
    for (std::size_t i = from; i < to;) {
        if ((s[i] == '"' || s[i] == '\'') && !separator(s, i)) {
            i = after_literal(s, i);
            continue;
        }
        const char c = s[i];
        if (!cls.empty() && (c == '{' || c == '(' || c == '[')) ++depth;
        if (!cls.empty() && (c == '}' || c == ')' || c == ']')) --depth;
        const bool at_word = depth == 0 && s.compare(i, word.size(), word) == 0 &&
                             (i == 0 || !(std::isalnum(uc(s[i - 1])) || s[i - 1] == '_')) &&
                             (i + word.size() >= s.size() ||
                              !(std::isalnum(uc(s[i + word.size()])) || s[i + word.size()] == '_'));
        if (!at_word) {
            ++i;
            continue;
        }
        std::size_t k = i + word.size();
        auto skip = [&] {
            while (k < s.size() && std::isspace(uc(s[k]))) ++k;
        };
        skip();
        if (call_op) {  // operator ( ) (
            if (s.compare(k, 1, "(") != 0) {
                ++i;
                continue;
            }
            ++k;
            skip();
            if (s.compare(k, 1, ")") != 0) {
                ++i;
                continue;
            }
            ++k;
            skip();
        }
        // A type before it: a name, a template's '>', a reference or a pointer, not a keyword
        std::size_t b = i;
        while (b > 0 && std::isspace(uc(s[b - 1]))) --b;
        std::size_t w = b;
        while (w > 0 && (std::isalnum(uc(s[w - 1])) || s[w - 1] == '_')) --w;
        const bool typed = b > 0 &&
                           (std::isalnum(uc(s[b - 1])) || s[b - 1] == '_' || s[b - 1] == '>' || s[b - 1] == '&' ||
                            s[b - 1] == '*') &&
                           !one_of(keywords, s.substr(w, b - w));
        std::vector<Arg> ignored;
        std::size_t close = 0;
        if (k < s.size() && s[k] == '(' && typed && args_at(s, k, ignored, &close)) {
            const std::size_t after = s.find_first_not_of(" \t\r\n", close + 1);
            if (after != std::string::npos &&
                (s[after] == '{' || s[after] == ';' || s[after] == '=' || std::isalpha(uc(s[after]))))
                out.push_back(parameters_of(s, k, close));
            i = close + 1;
            continue;
        }
        ++i;
    }
    return out;
}

// A field's C++ type as fw_spec writes it: what 1.3 reads (fw scaffold's bool, int, double, std::string)
// ---- One registration as a spec ----
struct Reading {
    const Code& code;
    const Types& types;
    const Scope& scope;
    const std::vector<Found>& all;  // the file's registrations: a type's FW_COW_TYPE is one of them
    Shown& out;
    SpecView v;

    bool no(const std::string& why) {
        if (out.why.empty()) out.why = why;
        return false;
    }
    void where(const std::string& path, std::size_t at) { out.where.push_back({path, code.at(at)}); }
    bool unknown(const std::string& word) {
        return no(
            "'" + word.substr(0, 40) +
            "' is not a word of fw's registrations: a macro of the project's own? (fw reads only what it can see)");
    }
    // A port tuple ("name", T, words...): its name, its type, and the role words this fw reads
    bool tuple(const Arg& a, const char* list, ViewPort& p, bool type_only = false) {
        const Head h = head(a);
        if (!h.word.empty() || !h.call || h.args.size() < 2) return unknown(a.text);
        if (!unquote(h.args[0].text, p.name) || !is_identifier(p.name))
            return no("a port's name is a string of a C++ name: " + h.args[0].text);
        p.type = types.view(h.args[1].text, scope);
        for (std::size_t i = 2; i < h.args.size(); ++i) {
            const Head w = head(h.args[i]);
            const std::string& word = w.word;
            if (starts_with(word, "TODO_")) continue;  // what fw scaffold could not know: not given
            if (!w.call && !type_only && std::string(list) == "inputs" &&
                (word == "trigger" || word == "latest" || word == "sync" || word == "inout")) {
                p.role = word;
            } else if (!w.call && !type_only && std::string(list) == "resources" &&
                       (word == "read" || word == "write")) {
                p.role = word;
            } else if (word == "QUEUE" && w.call && w.args.size() == 2) {
                if (!digits(w.args[0].text))
                    return no("QUEUE(" + w.args[0].text +
                              ", ...): a depth that is not a number is not read by this fw");
                p.queue_depth = w.args[0].text;
                p.queue_policy = w.args[1].text;
            } else if (word == "MAX_WAIT" && w.call && w.args.size() == 1) {
                p.max_wait = w.args[0].text;
            } else if (word == "INIT" && w.call) {  // variadic: INIT(Foo{1, 2}) is one value
                const std::string& x = h.args[i].text;
                p.init = trim(x.substr(x.find('(') + 1, x.rfind(')') - x.find('(') - 1));
            } else if (word == "STREAM" && w.call && w.args.size() == 1) {
                if (!digits(w.args[0].text))
                    return no("STREAM(" + w.args[0].text + "): a depth that is not a number is not read by this fw");
                p.stream = w.args[0].text;
            } else if (word == "NONBLOCKING" && !w.call && std::string(list) == "resources") {
                p.nonblocking = true;
            } else if (word == "read_write" && !w.call && std::string(list) == "resources") {
                p.role = word;
            } else if (word == "COALESCE" && !w.call && std::string(list) == "inputs") {  // a filesystem plugin's
                p.coalesce = true;
            } else if (word == "GUARANTEED" && !w.call && std::string(list) == "outputs") {
                p.guaranteed = true;
            } else {
                return unknown(h.args[i].text);
            }
        }
        return true;
    }
    static bool digits(const std::string& s) {
        return !s.empty() && s.size() <= 9 &&
               std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
    }
    // USES("a", ...), EMITS("x", ...) of a handler
    bool options(const std::vector<Arg>& args, std::size_t from, ViewHandler& h, bool safe_stop = false) {
        for (std::size_t i = from; i < args.size(); ++i) {
            const Head o = head(args[i]);
            if ((o.word == "USES" || o.word == "EMITS") && o.call) {
                for (const auto& n : o.args) {
                    std::string name;
                    if (!unquote(n.text, name)) return unknown(n.text);
                    if (o.word == "EMITS") {
                        h.emits.push_back(name);
                    } else {
                        ViewUse u;
                        u.port = name;
                        h.uses.push_back(std::move(u));
                    }
                }
            } else if (o.word == "MAX_WAIT" && o.call && o.args.size() == 1 &&
                       (h.kind == "data" || h.kind == "sync" || h.kind == "reply" || h.kind == "serve")) {
                h.max_wait = o.args[0].text;
            } else if (o.word == "catchup" && !o.call && h.kind == "period") {
                h.catchup = true;
            } else {
                return unknown(args[i].text);
            }
        }
        if (safe_stop) {  // what SAFE_STOP sends is what its outputs write to devices
            for (const auto& e : h.emits) {
                const auto o = std::find_if(v.outputs.begin(), v.outputs.end(),
                                            [&](const ViewPort& p) { return p.name == e; });
                if (o == v.outputs.end()) return no("SAFE_STOP sends '" + e + "', which is not an output");
                o->device = true;
            }
            h.emits.clear();
        }
        return true;
    }
    bool method(const Arg& a, ViewHandler& h) {
        const auto last = a.text.rfind("::");
        if (a.text.empty() || a.text[0] != '&' || last == std::string::npos || !is_identifier(a.text.substr(last + 2)))
            return unknown(a.text);
        h.method = a.text.substr(last + 2);
        return true;
    }
    bool block(const Found& f) {
        const std::string& m = f.macro;
        v.kind = m == "FW_REGISTER_DRIVER"                    ? "driver"
                 : m == "FW_REGISTER_DEVICE"                  ? "device"
                 : starts_with(m, "FW_REGISTER_BT_ACTION")    ? "bt_action"
                 : starts_with(m, "FW_REGISTER_BT_CONDITION") ? "bt_condition"
                 : starts_with(m, "FW_REGISTER_ALGORITHM")    ? "algorithm"
                 : m == "FW_REGISTER_MCAP_DRIVER"             ? "mcap_driver"
                 : m == "FW_REGISTER_ROS_INPUT"               ? "ros_input"
                 : m == "FW_REGISTER_ROS_OUTPUT"              ? "ros_output"
                 : m == "FW_REGISTER_TF_OUTPUT"               ? "tf_output"
                 : m == "FW_REGISTER_ROS_SERVICE_IN"          ? "ros_service_in"
                 : m == "FW_REGISTER_ROS_SERVICE_OUT"         ? "ros_service_out"
                                                              : "fs_plugin";
        // A ROS service: its .srv, and ROS_SERVICE_IN's function for a call that does not end ok
        if (v.kind == "ros_service_in" || v.kind == "ros_service_out") {
            if (f.args.size() < 2 || f.args.size() > (v.kind == "ros_service_in" ? 3u : 2u))
                return unknown(f.args.back().text);
            v.srv = types.srv_view(f.args[1].text, scope);
            // fw writes a ROS service's C++ itself, so check takes its ID only: a file's own spelling (using Trigger =
            // std_srvs::srv::Trigger) is not kept once the ID is known (the difference test)
            if (!v.srv.id.empty()) v.srv.cpp.clear();
            where("/srv", f.args[1].at);
            if (f.args.size() == 3) {
                std::string fn = trim(f.args[2].text);
                if (starts_with(fn, "&")) fn = trim(fn.substr(1));
                const auto last = fn.rfind("::");
                v.on_error = last == std::string::npos ? fn : fn.substr(last + 2);
                if (!is_identifier(v.on_error)) return unknown(f.args[2].text);
                where("/on_error", f.args[2].at);
            }
            return true;
        }
        const bool cls = ends_with(m, "_CLASS");
        if (v.kind == "algorithm" || v.kind == "bt_action" || v.kind == "bt_condition")
            v.form = cls ? "class" : "function";
        std::vector<std::pair<std::string, std::string>> watchdogs;  // port, duration
        for (std::size_t i = 1; i < f.args.size(); ++i) {
            const Arg& a = f.args[i];
            const Head c = head(a);
            const std::string& w = c.word;
            if (w == "ONE_INSTANCE" && !c.call && v.kind == "fs_plugin") {  // the one clause without parentheses
                v.one_instance = true;
                where("/one_instance", a.at);
                continue;
            }
            if (!c.call) return unknown(a.text);
            if (w == "INPUTS" || w == "OUTPUTS" || w == "RESOURCES") {
                const char* list = w == "INPUTS" ? "inputs" : w == "OUTPUTS" ? "outputs" : "resources";
                auto& ports = w == "INPUTS" ? v.inputs : w == "OUTPUTS" ? v.outputs : v.resources;
                for (const auto& t : c.args) {
                    ViewPort p;
                    if (!tuple(t, list, p)) return false;
                    where("/" + std::string(list) + "/" + std::to_string(ports.size()), t.at);
                    ports.push_back(std::move(p));
                }
            } else if (w == "PERIOD" && !c.args.empty()) {
                if (c.args.size() > 2 || (c.args.size() == 2 && c.args[1].text != "catchup")) return unknown(a.text);
                v.period_catchup = c.args.size() == 2;
                if (!starts_with(c.args[0].text, "TODO_")) {
                    v.period = c.args[0].text;
                    where("/period", c.args[0].at);
                }
            } else if (w == "PARAMS" && c.args.size() == 1) {
                v.params = types.view(c.args[0].text, scope);
                where("/params", c.args[0].at);
            } else if ((w == "ON" || w == "ON_EMERGENCY") && c.args.size() >= 2) {
                ViewPort p;
                if (!tuple(c.args[0], "inputs", p)) return false;
                if (!p.role.empty() && p.role != "trigger") return no("ON's port is a trigger, not " + p.role);
                p.role = "trigger";
                ViewHandler h;
                h.kind = w == "ON" ? "data" : "emergency";
                h.triggers = {p.name};
                if (!method(c.args[1], h) || !options(c.args, 2, h)) return false;
                where("/inputs/" + std::to_string(v.inputs.size()), c.args[0].at);
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.inputs.push_back(std::move(p));
                v.handlers.push_back(std::move(h));
            } else if (w == "ON_SYNC" && c.args.size() >= 2) {
                const Head group = head(c.args[0]);
                if (!group.word.empty() || !group.call) return unknown(c.args[0].text);
                ViewHandler h;
                h.kind = "sync";
                for (const auto& t : group.args) {
                    ViewPort p;
                    if (!tuple(t, "inputs", p)) return false;
                    p.role = "sync";
                    h.triggers.push_back(p.name);
                    where("/inputs/" + std::to_string(v.inputs.size()), t.at);
                    v.inputs.push_back(std::move(p));
                }
                if (!method(c.args[1], h) || !options(c.args, 2, h)) return false;
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.handlers.push_back(std::move(h));
            } else if (w == "SYNC_TIMEOUT" && c.args.size() >= 2) {
                ViewHandler h;
                h.kind = "sync_timeout";
                h.timeout = c.args[0].text;
                if (!method(c.args[1], h) || !options(c.args, 2, h)) return false;
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.handlers.push_back(std::move(h));
            } else if (w == "ON_PERIOD" && c.args.size() >= 2) {
                ViewHandler h;
                h.kind = "period";
                h.period = c.args[0].text;
                if (!method(c.args[1], h) || !options(c.args, 2, h)) return false;
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.handlers.push_back(std::move(h));
            } else if ((w == "ON_EOS" || w == "ON_CONFIGURE" || w == "ON_ACTIVATE" || w == "ON_DEACTIVATE" ||
                        w == "ON_CLEANUP" || w == "ON_READ" || w == "ON_TICK" || w == "ON_START" || w == "ON_RUNNING" ||
                        w == "ON_HALTED" || w == "SAFE_STOP") &&
                       !c.args.empty()) {
                ViewHandler h;
                h.kind = w == "SAFE_STOP"       ? "safe_stop"
                         : w == "ON_EOS"        ? "eos"
                         : w == "ON_CONFIGURE"  ? "configure"
                         : w == "ON_ACTIVATE"   ? "activate"
                         : w == "ON_DEACTIVATE" ? "deactivate"
                         : w == "ON_CLEANUP"    ? "cleanup"
                         : w == "ON_READ"       ? "read"
                         : w == "ON_TICK"       ? "tick"
                         : w == "ON_START"      ? "start"
                         : w == "ON_RUNNING"    ? "running"
                                                : "halted";
                if (!method(c.args[0], h) || !options(c.args, 1, h, w == "SAFE_STOP")) return false;
                if (v.kind == "bt_action" && (w == "ON_START" || w == "ON_RUNNING" || w == "ON_HALTED")) {
                    v.kind = "bt_stateful";
                    v.form.clear();
                }
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.handlers.push_back(std::move(h));
            } else if (w == "WATCHDOG" && c.args.size() == 2) {
                std::string port;
                if (!unquote(c.args[0].text, port)) return unknown(c.args[0].text);
                watchdogs.push_back({port, c.args[1].text});
            } else if ((w == "CALLS" || w == "SERVES") && c.args.size() >= 2) {
                // (port, Srv[, MAX_INFLIGHT(n)][, TIMEOUT(t)]), &C::fn, options
                const Head t = head(c.args[0]);
                ViewCall call;
                if (!t.word.empty() || !t.call || t.args.size() < 2) return unknown(c.args[0].text);
                if (!unquote(t.args[0].text, call.name) || !is_identifier(call.name))
                    return no("a port's name is a string of a C++ name: " + t.args[0].text);
                call.srv = types.srv_view(t.args[1].text, scope);
                for (std::size_t k = 2; k < t.args.size(); ++k) {
                    const Head o = head(t.args[k]);
                    if (w == "CALLS" && o.word == "MAX_INFLIGHT" && o.call && o.args.size() == 1 &&
                        digits(o.args[0].text))
                        call.max_inflight = o.args[0].text;
                    else if (w == "CALLS" && o.word == "TIMEOUT" && o.call && o.args.size() == 1)
                        call.timeout = o.args[0].text;
                    else return unknown(t.args[k].text);
                }
                ViewHandler h;
                h.kind = w == "CALLS" ? "reply" : "serve";
                (w == "CALLS" ? h.call : h.serve) = call.name;
                if (!method(c.args[1], h) || !options(c.args, 2, h)) return false;
                auto& list = w == "CALLS" ? v.calls : v.serves;
                where(std::string(w == "CALLS" ? "/calls/" : "/serves/") + std::to_string(list.size()), c.args[0].at);
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                list.push_back(std::move(call));
                v.handlers.push_back(std::move(h));
            } else if (w == "OPTIONS") {
                for (const auto& x : c.args) {
                    const Head o = head(x);
                    SpecOptions& op = v.options;
                    if (o.word == "THREADS" && o.call && o.args.size() == 1 && digits(o.args[0].text))
                        op.threads = o.args[0].text;
                    else if (o.word == "FW_REENTRANT" && !o.call) op.reentrant = true;
                    else if (o.word == "RESTART_PROCESS" && !o.call) op.restart_process = true;
                    else if (o.word == "SYNC_EXACT" && !o.call) op.sync_exact = true;
                    else if (o.word == "SYNC_SLOP" && o.call && o.args.size() == 1) op.sync_slop = o.args[0].text;
                    else if (o.word == "MAX_WAIT" && o.call && o.args.size() == 1) op.max_wait = o.args[0].text;
                    else return unknown(x.text);
                }
                where("/options", a.at);
            } else if (w == "PREFIX" && c.args.size() == 1 && v.kind == "fs_plugin") {
                if (!unquote(c.args[0].text, v.prefix)) return unknown(c.args[0].text);
                where("/prefix", c.args[0].at);
            } else if (w == "ON_FILE_CHANGED" && c.args.size() == 1 && v.kind == "fs_plugin") {
                ViewHandler h;
                h.kind = "file_changed";
                if (!method(c.args[0], h)) return false;
                where("/handlers/" + std::to_string(v.handlers.size()), a.at);
                v.handlers.push_back(std::move(h));
            } else {
                return unknown(a.text);
            }
        }
        for (const auto& [port, d] : watchdogs) {
            const auto in = std::find_if(v.inputs.begin(), v.inputs.end(),
                                         [&](const ViewPort& p) { return p.name == port; });
            if (in == v.inputs.end()) return no("WATCHDOG of '" + port + "', which is not an input");
            in->watchdog = d;
        }
        // SYNC_TIMEOUT's ports are ON_SYNC's group
        for (auto& h : v.handlers)
            if (h.kind == "sync_timeout") {
                const auto g = std::find_if(v.handlers.begin(), v.handlers.end(),
                                            [](const ViewHandler& x) { return x.kind == "sync"; });
                if (g == v.handlers.end()) return no("SYNC_TIMEOUT without ON_SYNC, the group it waits for");
                h.triggers = g->triggers;
            }
        // A driver's parameters are its PARAMS, not an input
        return optionals();
    }
    // Which latest inputs each handler takes as fw::Optional, from its declaration in the file: a handler's
    // uses; a function's or operator()'s inputs
    bool optionals() {
        auto latest = [&](const std::string& port) {
            return std::any_of(v.inputs.begin(), v.inputs.end(),
                               [&](const ViewPort& p) { return p.name == port && p.role == "latest"; });
        };
        // The parameters of fn, after an fw::Context& first; false when it is not declared, or declared in two ways
        auto params = [&](const std::string& cls, const std::string& fn, const std::string& port,
                          std::vector<std::string>& out) {
            bool no_class = false;
            const auto found = declarations(code.text, cls, fn, no_class);
            const std::string who = cls.empty() ? fn : cls + "::" + fn;
            if (no_class)
                return no("class " + cls + " is not in this file, and whether it takes '" + port +
                          "' as fw::Optional is read from its declarations");
            if (found.empty())
                return no(who + " is not declared in this file, and whether it takes '" + port +
                          "' as fw::Optional is read from its declaration");
            std::vector<std::vector<bool>> ways;
            for (const auto& ps : found) {
                std::vector<bool> w;
                for (std::size_t k = !ps.empty() && context_param(ps[0]) ? 1 : 0; k < ps.size(); ++k)
                    w.push_back(optional_param(ps[k]));
                ways.push_back(w);
            }
            if (std::any_of(ways.begin(), ways.end(), [&](const std::vector<bool>& w) { return w != ways[0]; }))
                return no(
                    who +
                    " is declared with other parameters too (an overload?): which one fw calls is the build's to say");
            out = found[0];
            if (!out.empty() && context_param(out[0])) out.erase(out.begin());
            return true;
        };
        const bool function = v.form == "function";
        const bool call_operator = v.kind == "algorithm" && v.form == "class" &&
                                   std::none_of(v.handlers.begin(), v.handlers.end(), [](const ViewHandler& h) {
                                       return h.kind == "data" || h.kind == "sync" || h.kind == "sync_timeout" ||
                                              h.kind == "period" || h.kind == "emergency";
                                   });
        if (function || call_operator) {  // its inputs, resources and outputs in their order
            const auto first = std::find_if(v.inputs.begin(), v.inputs.end(),
                                            [](const ViewPort& p) { return p.role == "latest"; });
            if (first != v.inputs.end()) {
                std::vector<std::string> ps;
                if (!params(function ? "" : v.name, function ? v.name : "operator()", first->name, ps)) return false;
                if (ps.size() != v.inputs.size() + v.resources.size() + v.outputs.size())
                    return no((function ? v.name : "operator()") + " has " + std::to_string(ps.size()) +
                              " parameters for " +
                              std::to_string(v.inputs.size() + v.resources.size() + v.outputs.size()) + " ports");
                for (std::size_t i = 0; i < v.inputs.size(); ++i)
                    if (v.inputs[i].role == "latest") v.inputs[i].optional = optional_param(ps[i]);
            }
        }
        for (auto& h : v.handlers) {
            const auto first = std::find_if(h.uses.begin(), h.uses.end(),
                                            [&](const ViewUse& u) { return latest(u.port); });
            if (first == h.uses.end()) continue;
            std::vector<std::string> ps;
            if (!params(v.name, h.method, first->port, ps)) return false;
            // Before its USES: its trigger's: a data or emergency handler's port, a sync group's, SAFE_STOP's
            // fw::StopReason, a device's fw::ReadContext&
            const std::size_t lead = h.kind == "data" || h.kind == "emergency" || h.kind == "safe_stop" ||
                                             h.kind == "read" || h.kind == "reply"
                                         ? 1
                                     : h.kind == "serve"                            ? 2
                                     : h.kind == "sync" || h.kind == "sync_timeout" ? h.triggers.size()
                                                                                    : 0;
            // A call port in USES is a permission to call, not a parameter
            auto calls = [&](const std::string& port) {
                return std::any_of(v.calls.begin(), v.calls.end(), [&](const ViewCall& c) { return c.name == port; });
            };
            const std::size_t bound = static_cast<std::size_t>(
                std::count_if(h.uses.begin(), h.uses.end(), [&](const ViewUse& u) { return !calls(u.port); }));
            const std::size_t sent = h.kind == "safe_stop" ? static_cast<std::size_t>(std::count_if(
                                                                 v.outputs.begin(), v.outputs.end(),
                                                                 [](const ViewPort& o) { return o.device; }))
                                                           : h.emits.size();
            if (ps.size() != lead + bound + sent)
                return no(h.method + " has " + std::to_string(ps.size()) + " parameters for " +
                          std::to_string(lead + bound + sent) + " (its trigger, then USES, then EMITS)");
            for (std::size_t k = 0, at = lead; k < h.uses.size(); ++k) {
                if (calls(h.uses[k].port)) continue;
                if (latest(h.uses[k].port)) h.uses[k].optional = optional_param(ps[at]);
                ++at;
            }
        }
        return true;
    }
    // FW_ENUM(T, "id", names...) and its enum class: its names only; values given in
    // C++ (A = 3) or an underlying type have no place in a spec
    bool enumeration(const Found& f, const std::string& cpp) {
        const auto last = cpp.rfind("::");
        v.kind = "enum";
        v.name = out.name;
        v.ns = last == std::string::npos
                   ? ""
                   : cpp.substr(starts_with(cpp, "::") ? 2 : 0, last - (starts_with(cpp, "::") ? 2 : 0));
        if (f.args.size() < 3 || !unquote(trim(f.args[1].text), v.id)) return unknown(f.args.back().text);
        for (std::size_t k = 2; k < f.args.size(); ++k) v.values.push_back(trim(f.args[k].text));
        where("/values", f.args[2].at);
        const std::string& s = code.text;
        for (std::size_t i = s.find("enum class " + v.name); i != std::string::npos;
             i = s.find("enum class " + v.name, i + 1)) {
            std::size_t j = i + 11 + v.name.size();
            if (j < s.size() && (std::isalnum(uc(s[j])) || s[j] == '_')) continue;
            const auto open = s.find_first_of("{;", j);
            if (open == std::string::npos || s[open] == ';') continue;  // a declaration, not the definition
            if (trim(s.substr(j, open - j)).rfind(':', 0) == 0)
                return no("enum class " + v.name + " names its underlying type, which a spec has no place for");
            const auto close = s.find('}', open);
            if (close == std::string::npos) return no("enum class " + v.name + " does not close");
            std::vector<std::string> names;
            std::size_t from = open + 1;
            for (std::size_t k = open + 1; k <= close; ++k)
                if (s[k] == ',' || k == close) {
                    const std::string e = trim(s.substr(from, k - from));
                    from = k + 1;
                    if (e.empty()) continue;
                    if (!is_identifier(e))
                        return no("enum class " + v.name + "'s " + e.substr(0, 30) +
                                  " has a value of its own, which a spec has no place for");
                    names.push_back(e);
                }
            if (names != v.values)
                return no("FW_ENUM lists " + joined(v.values, ", ") + ", and enum class " + v.name + " has " +
                          joined(names, ", ") + ": a spec's values are both");
            return true;
        }
        return no("enum class " + v.name + " is not in this file");
    }
    // A service struct: paired FW_REGISTER_TYPE(<Outer>::Request, "<pkg>/<Name>_Request")
    // and FW_REGISTER_TYPE(<Outer>::Response, "<pkg>/<Name>_Response"); Request and Response are inside struct <Name>.
    bool service(const Found& req_f, const Found& res_f, const std::string& outer_cpp) {
        const std::string clean = starts_with(outer_cpp, "::") ? outer_cpp.substr(2) : outer_cpp;
        const auto last = clean.rfind("::");
        v.kind = "service";
        v.name = last == std::string::npos ? clean : clean.substr(last + 2);
        v.ns = last == std::string::npos ? "" : clean.substr(0, last);
        out.kind = "service";
        out.name = v.name;
        if (req_f.args.size() != 2 || res_f.args.size() != 2)
            return no(
                "a service's Request or Response has a third argument (wire or VIEW), which fw_spec's service has no place for");
        std::string req_id, res_id;
        if (!unquote(req_f.args[1].text, req_id)) return unknown(req_f.args[1].text);
        if (!unquote(res_f.args[1].text, res_id)) return unknown(res_f.args[1].text);
        const std::string req_suffix = "/" + v.name + "_Request", res_suffix = "/" + v.name + "_Response";
        if (!ends_with(req_id, req_suffix) || !ends_with(res_id, res_suffix) ||
            req_id.substr(0, req_id.size() - 8) != res_id.substr(0, res_id.size() - 9))
            return no("its Request and Response IDs (" + req_id + ", " + res_id + ") are not <pkg>/" + v.name +
                      "_Request and _Response");
        const std::string req_cpp = clean + "::Request", res_cpp = clean + "::Response";
        for (const auto& t : all) {
            if (!one_of(kTraitMacros, t.macro) || t.args.empty()) continue;
            std::string arg = trim(t.args[0].text);
            if (starts_with(arg, "::")) arg = arg.substr(2);
            if (arg == req_cpp || arg == res_cpp || arg == clean || arg == v.name)
                return no(t.macro + " on a service's Request or Response has no place in fw_spec's service");
        }
        std::vector<std::array<std::string, 3>> req_members, res_members;
        std::vector<std::size_t> req_at, res_at;
        std::size_t req_struct_at = 0, res_struct_at = 0;
        std::string why;
        if (!service_members(code.text, v.name, req_members, res_members, req_at, res_at, req_struct_at, res_struct_at,
                             why))
            return no(why);
        auto fill = [&](const char* key, const std::vector<std::array<std::string, 3>>& mems,
                        const std::vector<std::size_t>& offs, std::size_t struct_at, std::vector<ViewField>& dst) {
            where(std::string("/") + key, struct_at);
            for (std::size_t i = 0; i < mems.size(); ++i) {
                const auto& mem = mems[i];
                ViewField x{mem[1], {}, mem[2], "", "", "", "", "", ""};
                const std::string& spelling = mem[0];
                x.type = {field_type_of(spelling, [&](const std::string& c) { return types.id_of(c, scope); }), ""};
                FieldShape shape;
                std::string bad;
                ScaffoldTypes fw_names;
                fw_names.own = types.own;
                if (x.type.id.empty() || !field_shape(x.type.id, shape, bad)) x.type = {"", spelling};
                else if (field_cpp(shape, fw_names) != spelling) x.type.cpp = spelling;
                if (i < offs.size()) where(std::string("/") + key + "/" + std::to_string(i), offs[i]);
                dst.push_back(std::move(x));
            }
        };
        fill("request", req_members, req_at, req_struct_at, v.request);
        fill("response", res_members, res_at, res_struct_at, v.response);
        return true;
    }
    bool structure(const Found& f) {
        const std::string& m = f.macro;
        if (m == "FW_ENUM" || m == "FW_REGISTER_FILE_VALIDATOR") {
            const std::string first = trim(f.args[0].text);
            const auto at = first.rfind("::");
            if (m == "FW_ENUM") out.name = at == std::string::npos ? first : first.substr(at + 2);
            else if (!unquote(first, out.name)) out.name = first;
            if (m == "FW_ENUM") return enumeration(f, first);
            v.kind = "file_validator";
            v.name = out.name;
            if (f.args.size() != 2 || !unquote(first, v.name)) return unknown(f.args.back().text);
            std::string fn = trim(f.args[1].text);
            if (starts_with(fn, "&")) fn = trim(fn.substr(1));
            if (starts_with(fn, "::")) fn = fn.substr(2);
            if (!is_identifier(fn))
                return no("its function '" + fn + "' is not a C++ name fw reads (a qualified name is not)");
            v.function = fn;
            where("/function", f.args[1].at);
            return true;
        }
        v.kind = m == "FW_PARAMS" ? "params" : m == "FW_HARDWARE" ? "hardware" : "type";
        const std::string cpp = trim(f.args[0].text);
        const auto last = cpp.rfind("::");
        v.name = last == std::string::npos ? cpp : cpp.substr(last + 2);
        v.ns = last == std::string::npos
                   ? ""
                   : cpp.substr(starts_with(cpp, "::") ? 2 : 0, last - (starts_with(cpp, "::") ? 2 : 0));
        out.name = v.name;
        // FW_COW_TYPE (at global scope, as cpp) and FW_TILE_* (in its namespace, by its name) of this type
        std::vector<const Found*> traits;
        for (const auto& t : all)
            if (one_of(kTraitMacros, t.macro) && !t.args.empty() &&
                (trim(t.args[0].text) == cpp || trim(t.args[0].text) == v.name || "::" + trim(t.args[0].text) == cpp ||
                 trim(t.args[0].text) == "::" + cpp))
                traits.push_back(&t);
        if (!traits.empty() && v.kind != "type") return no(traits[0]->macro + " is a type's, not a " + v.kind + "'s");
        // A struct inside another: a service's Request or Response; fw writes a struct in a namespace
        if (const auto outer = v.ns.rfind("::");
            !v.ns.empty() && declares_struct(code.text, outer == std::string::npos ? v.ns : v.ns.substr(outer + 2)))
            return no(cpp + " is a struct inside " + v.ns +
                      ", as a service's Request and Response are: fw writes the "
                      "service's own struct");
        std::vector<std::array<std::string, 3>> members;
        std::string why;
        if (!struct_members(code.text, v.name, members, why)) return no(why);
        // A member's type: its FieldType, with the file's spelling where fw writes that otherwise; only its C++ when it
        // has none. A parameter's is read from YAML by its FieldType.
        auto typed = [&](const std::array<std::string, 3>& mem, ViewField& x) {
            const std::string& spelling = mem[0];
            x.type = {field_type_of(spelling, [&](const std::string& c) { return types.id_of(c, scope); }), ""};
            FieldShape shape;
            std::string bad;
            ScaffoldTypes fw_names;
            fw_names.own = types.own;
            if (x.type.id.empty() || !field_shape(x.type.id, shape, bad)) x.type = {"", spelling};
            else if (field_cpp(shape, fw_names) != spelling) x.type.cpp = spelling;
            if (v.kind == "type") return true;
            if (x.type.id.empty())
                return no("the " + v.kind + " field " + mem[1] + " is of C++ type " + spelling +
                          ", which fw_spec has no FieldType for");
            return shape.scalar() || (v.kind == "params" && shape.base.find('/') == std::string::npos) ||
                   no("the " + v.kind + " field " + mem[1] + " is of type " + shape.base + ", which is no parameter's");
        };
        if (v.kind == "type") {
            if (f.args.size() < 2 || !unquote(f.args[1].text, v.id))
                return unknown(f.args.size() < 2 ? cpp : f.args[1].text);
            v.store = stores(code.text, v.name);  // fw_save and fw_load declared with it
            if (f.args.size() > 2) {
                const Head third = head(f.args[2]);
                if (third.word == "VIEW") {  // VIEW(msg, &fn)
                    if (third.args.size() != 2) return unknown(f.args[2].text);
                    v.view_msg = types.view(third.args[0].text, scope);
                    std::string fn = trim(third.args[1].text);
                    if (starts_with(fn, "&")) fn = trim(fn.substr(1));
                    if (starts_with(fn, "::")) fn = fn.substr(2);
                    v.view_fn = fn;
                    where("/view", f.args[2].at);
                } else {
                    v.wire = types.view(f.args[2].text, scope);
                    where("/wire", f.args[2].at);
                }
            }
            // Every member, in order, as FW_COW_TYPE and FW_TILE_TYPE list them
            std::vector<std::string> names;
            for (const auto& mem : members) names.push_back(mem[1]);
            for (const Found* t : traits) {
                if (t->macro == "FW_TILE_UNCHECKED") {
                    v.tile = "unchecked";
                    continue;
                }
                std::vector<std::string> listed;
                for (std::size_t k = 1; k < t->args.size(); ++k) listed.push_back(trim(t->args[k].text));
                if (listed != names)
                    return no(t->macro + " lists " + joined(listed, ", ") + ", and struct " + v.name +
                              "'s members are " + joined(names, ", ") + ": it lists every member, in order");
                if (t->macro == "FW_COW_TYPE") v.cow = true;
                else v.tile = "checked";
            }
            for (const auto& mem : members) {
                ViewField x{mem[1], {}, mem[2], "", "", "", "", "", ""};
                if (!typed(mem, x)) return false;
                v.fields.push_back(std::move(x));
            }
            return true;
        }
        // FIELD(m, DEFAULT(v), RANGE(lo, hi), UNIT("u"), DESC("text"), KEY("k")), on its own or in a GROUP("g",
        // PERSIST(ask|never), APPLY(immediate), FIELD...)
        std::vector<std::string> listed;
        auto read_field = [&](const Arg& arg, const std::string& group) {
            const Head field = head(arg);
            if (field.word != "FIELD" || !field.call || field.args.empty()) return unknown(arg.text);
            const std::string name = trim(field.args[0].text);
            const auto mem = std::find_if(members.begin(), members.end(), [&](const auto& x) { return x[1] == name; });
            if (mem == members.end()) return no("FIELD(" + name + ") is not a member of struct " + v.name);
            ViewField x{name, {}, "", "", "", "", "", "", group};
            if (!typed(*mem, x)) return false;
            for (std::size_t k = 1; k < field.args.size(); ++k) {
                const Head o = head(field.args[k]);
                if (o.word == "DEFAULT" && !o.args.empty() && v.kind == "params") {
                    // DEFAULT(...) takes all its arguments: a list's {1.0, 2.0} has a comma nothing groups
                    std::vector<std::string> parts;
                    for (const auto& a : o.args) parts.push_back(trim(a.text));
                    x.value = joined(parts, ", ");
                } else if (o.word == "RANGE" && o.args.size() == 2 && v.kind == "params") {
                    x.min = trim(o.args[0].text);
                    x.max = trim(o.args[1].text);
                    if (!json_number(x.min) || !json_number(x.max))
                        return no("RANGE(" + x.min + ", " + x.max + ") of " + name +
                                  " is not two numbers as written: fw_spec's min and max are numbers");
                } else if ((o.word == "UNIT" || o.word == "DESC" || o.word == "KEY") && o.args.size() == 1) {
                    std::string& to = o.word == "UNIT" ? x.unit : o.word == "DESC" ? x.desc : x.key;
                    if (!unquote(trim(o.args[0].text), to))
                        return no(o.word + "(" + o.args[0].text.substr(0, 40) + ") of " + name +
                                  " is not a string literal");
                } else {
                    return unknown(field.args[k].text);
                }
            }
            where("/fields/" + std::to_string(v.fields.size()), arg.at);
            listed.push_back(name);
            v.fields.push_back(std::move(x));
            return true;
        };
        for (std::size_t i = 1; i < f.args.size(); ++i) {
            const Head item = head(f.args[i]);
            if (item.word != "GROUP" || v.kind != "params") {
                if (!read_field(f.args[i], "")) return false;
                continue;
            }
            ViewGroup g;
            if (!item.call || item.args.empty() || !unquote(trim(item.args[0].text), g.name))
                return unknown(f.args[i].text);
            for (std::size_t k = 1; k < item.args.size(); ++k) {
                const Head o = head(item.args[k]);
                if (o.word == "PERSIST" && o.args.size() == 1 &&
                    (trim(o.args[0].text) == "ask" || trim(o.args[0].text) == "never"))
                    g.persist = trim(o.args[0].text);
                else if (o.word == "APPLY" && o.args.size() == 1 && trim(o.args[0].text) == "immediate")
                    g.apply_immediate = true;
                else if (!read_field(item.args[k], g.name)) return false;
            }
            if (std::any_of(v.groups.begin(), v.groups.end(), [&](const ViewGroup& x) { return x.name == g.name; }))
                return no("GROUP(\"" + g.name + "\") is given twice: a spec's group has its fields together");
            where("/groups/" + std::to_string(v.groups.size()), f.args[i].at);
            v.groups.push_back(std::move(g));
        }
        for (const auto& mem : members)
            if (std::find(listed.begin(), listed.end(), mem[1]) == listed.end())
                return no("struct " + v.name + " has a member its " +
                          (v.kind == "params" ? "FW_PARAMS" : "FW_HARDWARE") + " does not list (" + mem[1] +
                          "): a spec's fields are all its members");
        return true;
    }
};
}  // namespace

// A message of the project's own: its constants and its fields, as fw writes them; a field's
// default value (float64 x 1.0), or a string constant not in quotes, has no place in a spec
Shown show_msg(const std::string& root, const std::string& rel, const std::string& text) {
    Shown s;
    s.kind = "msg";
    s.name = fs::path(rel).stem().string();
    s.file = rel;
    s.line = s.col = 1;
    const std::string own = package_name(root);
    SpecView v;
    v.kind = "msg";
    v.name = s.name;
    v.file = rel;
    auto no = [&](int line, const std::string& why) {
        s.why = "line " + std::to_string(line) + ": " + why;
        return s;
    };
    std::istringstream in(text);
    int n = 0;
    for (std::string line; std::getline(in, line);) {
        ++n;
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const auto space = t.find_first_of(" \t");
        if (space == std::string::npos) return no(n, "'" + t + "' is a type with no name");
        const std::string type = t.substr(0, space);
        std::string rest = trim(t.substr(space));
        const auto eq = rest.find('='), hash = rest.find('#');
        if (eq != std::string::npos && (hash == std::string::npos || eq < hash)) {  // a constant: type NAME=value
            MsgConstant c;
            c.type = type;
            c.name = trim(rest.substr(0, eq));
            std::string value = trim(rest.substr(eq + 1));
            const bool quoted = !value.empty() && value[0] == '"';
            if (quoted) {
                const auto close = value.find('"', 1);
                if (close == std::string::npos) return no(n, "constant " + c.name + "'s string does not close");
                value = value.substr(1, close - 1);
            } else if (const auto h = value.find('#'); h != std::string::npos) {
                value = trim(value.substr(0, h));
            }
            if (!msg_constant_name(c.name)) return no(n, "'" + c.name + "' is not a constant's name rosidl takes");
            std::string why;
            c.value = msg_constant_value(type, value, quoted, why);
            if (c.value.empty())
                return no(n, "constant " + c.name + ": " + (starts_with(why, "type: ") ? why.substr(6) : why));
            s.where.push_back({"/constants/" + std::to_string(v.constants.size()), {n, 1}});
            v.constants.push_back(std::move(c));
            continue;
        }
        if (hash != std::string::npos) rest = trim(rest.substr(0, hash));
        const auto sp = rest.find_first_of(" \t");
        const std::string name = rest.substr(0, sp);
        if (sp != std::string::npos)
            return no(n, "field " + name + " has a default value (" + trim(rest.substr(sp)) +
                             "), which a spec has no place for");
        if (!msg_field_name(name)) return no(n, "'" + name + "' is not a field's name rosidl takes");
        std::string package, why;
        if (!msg_field_type(type, own, package, why)) return no(n, why);
        s.where.push_back({"/fields/" + std::to_string(v.fields.size()), {n, 1}});
        v.fields.push_back({name,
                            {starts_with(type, own + "/") ? type.substr(own.size() + 1) : type, ""},
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            ""});
    }
    s.readable = true;
    s.reg_span = {0, text.size()};
    s.spans[""] = s.reg_span;
    s.view = v;
    s.spec = spec_json(v);
    return s;
}

std::vector<Shown> show_file(const std::string& root, const std::string& rel, const std::string& text,
                             const std::map<std::string, std::string>& unsaved) {
    if (ends_with(rel, ".msg")) return {show_msg(root, rel, text)};
    std::vector<Shown> out;
    const Code code = code_of(text);
    const Lines lines = lines_of(code);
    const auto found = registrations(code, lines);
    if (found.empty()) return out;
    Types types(root, unsaved);
    types.learn(found);
    const Scope scope = scope_of(code);
    std::vector<bool> consumed(found.size(), false);
    for (std::size_t idx = 0; idx < found.size(); ++idx) {
        if (consumed[idx]) continue;
        const auto& f = found[idx];
        if (one_of(kTraitMacros, f.macro)) continue;  // read with its type
        // Pair FW_REGISTER_TYPE(<Outer>::Request, ...) and FW_REGISTER_TYPE(<Outer>::Response, ...) into one service
        if (f.macro == "FW_REGISTER_TYPE" && f.closed && !f.in_if && !f.args.empty()) {
            std::string first = trim(f.args[0].text);
            if (starts_with(first, "::")) first = first.substr(2);
            const bool is_req = ends_with(first, "::Request"), is_res = ends_with(first, "::Response");
            if (is_req || is_res) {
                const std::string outer = first.substr(0, first.size() - (is_req ? 9 : 10));
                const std::string want = outer + (is_req ? "::Response" : "::Request");
                if (!outer.empty()) {
                    std::size_t mate = found.size();
                    for (std::size_t j = idx + 1; j < found.size(); ++j) {
                        if (consumed[j] || found[j].macro != "FW_REGISTER_TYPE" || !found[j].closed || found[j].in_if ||
                            found[j].args.empty())
                            continue;
                        std::string other = trim(found[j].args[0].text);
                        if (starts_with(other, "::")) other = other.substr(2);
                        if (other == want) {
                            mate = j;
                            break;
                        }
                    }
                    if (mate < found.size()) {
                        consumed[mate] = true;
                        Shown s;
                        s.file = rel;
                        std::tie(s.line, s.col) = code.at(f.at);
                        s.kind = "service";
                        const auto& req_f = is_req ? f : found[mate];
                        const auto& res_f = is_req ? found[mate] : f;
                        s.reg_span = {req_f.at, req_f.end};
                        s.second_reg_span = {res_f.at, res_f.end};
                        s.spans[""] = s.reg_span;
                        Reading rd{code, types, scope, found, s, {}};
                        s.where.push_back({"", code.at(f.at)});
                        const bool ok = rd.service(req_f, res_f, outer);
                        s.readable = ok && s.why.empty();
                        if (s.readable) {
                            rd.v.file = rel;
                            s.view = rd.v;
                            s.spec = spec_json(rd.v);
                        }
                        out.push_back(std::move(s));
                        continue;
                    }
                }
            }
        }
        Shown s;
        s.file = rel;
        std::tie(s.line, s.col) = code.at(f.at);
        s.reg_span = {f.at, f.end};
        s.spans[""] = s.reg_span;
        if (f.closed) {
            for (std::size_t ci = 1; ci < f.args.size(); ++ci) {
                const Head ch = head(f.args[ci]);
                ClauseSpan cs{ch.word, {f.args[ci].at, f.args[ci].end}, {}};
                for (const auto& ca : ch.args) cs.args.push_back({ca.at, ca.end});
                s.clauses.push_back(std::move(cs));
            }
        }
        s.kind = one_of(kBlockMacros, f.macro)             ? ""
                 : f.macro == "FW_PARAMS"                  ? "params"
                 : f.macro == "FW_HARDWARE"                ? "hardware"
                 : f.macro == "FW_ENUM"                    ? "enum"
                 : f.macro == "FW_REGISTER_FILE_VALIDATOR" ? "file_validator"
                                                           : "type";
        // Its name, read or not: a block's first argument, a struct's C++ name without its namespace, a validator's
        // text
        if (!f.args.empty()) {
            const std::string first = trim(f.args[0].text);
            const auto at = first.rfind("::");
            s.name = one_of(kBlockMacros, f.macro) ? first : at == std::string::npos ? first : first.substr(at + 2);
            if (f.macro == "FW_REGISTER_FILE_VALIDATOR" && !unquote(first, s.name)) s.name = first;
            s.spans["/name"] = {f.args[0].at, f.args[0].end};
        }
        Reading rd{code, types, scope, found, s, {}};
        s.where.push_back({"", code.at(f.at)});
        bool ok = false;
        if (!f.closed) {
            rd.no(f.macro + "( does not close");
        } else if (f.in_if) {
            rd.no("it is inside #if: which of its branches builds is not known here");
        } else if (f.args.empty()) {
            rd.no(f.macro + " has no arguments");
        } else if (one_of(kBlockMacros, f.macro)) {
            const std::string name = trim(f.args[0].text);
            if (!is_identifier(name)) {
                rd.no("its name '" + name + "' is not a C++ name: a macro of the project's own?");
            } else {
                rd.v.name = name;
                rd.where("/name", f.args[0].at);
                ok = rd.block(f);
                if (!rd.v.kind.empty()) s.kind = rd.v.kind;
            }
        } else {
            ok = rd.structure(f);
        }
        if (s.kind.empty()) s.kind = "?";
        s.readable = ok && s.why.empty();
        if (s.readable) {
            rd.v.file = rel;
            s.view = rd.v;
            s.spec = spec_json(rd.v);
        }
        out.push_back(std::move(s));
    }
    return out;
}

std::string shown_json(const Shown& s, bool with_spec) {
    std::string j = "{\"kind\":" + json_string(s.kind) + ",\"name\":" + json_string(s.name) +
                    ",\"file\":" + json_string(s.file) + ",\"line\":" + std::to_string(s.line) +
                    ",\"col\":" + std::to_string(s.col) + ",\"readable\":" + (s.readable ? "true" : "false") +
                    ",\"why\":" + (s.why.empty() ? "null" : json_string(s.why));
    if (s.built >= 0) j += ",\"built\":" + std::string(s.built ? "true" : "false");
    if (with_spec) {
        j += ",\"spec\":" + (s.readable ? s.spec : "null") + ",\"where\":{";
        for (std::size_t i = 0; i < s.where.size(); ++i)
            j += (i ? "," : "") + json_string(s.where[i].first) +
                 ":{\"line\":" + std::to_string(s.where[i].second.first) +
                 ",\"col\":" + std::to_string(s.where[i].second.second) + "}";
        j += "}";
    }
    return j + "}";
}

std::vector<Shown> list_project(const std::string& root, const std::map<std::string, std::string>& files) {
    std::vector<Shown> out;
    std::error_code ec;
    for (const char* dir : {"drivers", "algorithms", "devices", "types", "params", "filesystem/plugins"}) {
        const fs::path base = fs::path(root) / dir;
        if (!fs::is_directory(base, ec)) continue;
        std::vector<fs::path> paths;
        for (fs::recursive_directory_iterator it(base, ec), end; it != end && !ec; it.increment(ec)) {
            const auto ext = it->path().extension().string();
            if (it->is_regular_file(ec) && (ext == ".cpp" || ext == ".cc" || ext == ".hpp" || ext == ".h"))
                paths.push_back(it->path());
        }
        std::sort(paths.begin(), paths.end());
        for (const auto& p : paths) {
            const std::string rel = fs::relative(p, root, ec).generic_string();
            std::string text;
            if (const auto it = files.find(rel); it != files.end()) text = it->second;
            else if (!read_text(p, text)) continue;
            for (auto& s : show_file(root, rel, text, files)) out.push_back(std::move(s));
        }
    }
    // A project's own .msg (fw_spec's msg)
    std::vector<fs::path> msgs;
    for (fs::directory_iterator it(fs::path(root) / "msg", ec), end; it != end && !ec; it.increment(ec))
        if (it->path().extension() == ".msg") msgs.push_back(it->path());
    std::sort(msgs.begin(), msgs.end());
    for (const auto& p : msgs) {
        const std::string rel = fs::relative(p, root, ec).generic_string();
        std::string text;
        if (const auto it = files.find(rel); it != files.end()) text = it->second;
        else if (!read_text(p, text)) continue;
        out.push_back(show_msg(root, rel, text));
    }
    // Which blocks the project's built manifest has (its package, on AMENT_PREFIX_PATH)
    const std::string pkg = package_name(root);
    std::set<std::string> built;
    for (const auto& m : read_package_index().packages)
        if (m.package == pkg)
            for (const auto& [name, lib] : m.blocks) built.insert(name);
    for (auto& s : out)
        if (s.kind != "params" && s.kind != "hardware" && s.kind != "type" && s.kind != "enum" && s.kind != "msg" &&
            s.kind != "service" && s.kind != "file_validator")
            s.built = built.count(s.name) ? 1 : 0;
    return out;
}

namespace {
// The unsaved text of files ({"files": {<path from the project's root>: <text>}} on stdin); false and why when it
// cannot be read
bool stdin_files_of(const std::string& root, std::map<std::string, std::string>& files, std::string& why) {
    const std::string text(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
    try {
        const YAML::Node doc = YAML::Load(text);
        if (!doc.IsMap() || !doc["files"] || !doc["files"].IsMap()) {
            why = "--stdin-files reads {\"files\": {<path>: <text>}}";
            return false;
        }
        return read_files_map(doc["files"], root, files, why);
    } catch (const YAML::Exception& e) {
        why = std::string("--stdin-files: not JSON: ") + e.what();
        return false;
    }
}
std::string root_of(const std::string& root) {
    return root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
}
}  // namespace

int spec_show(const std::string& target, bool json, bool stdin_files, const std::string& root_arg) {
    const std::string root = root_of(root_arg);
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw spec show: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const auto hash = target.find('#');
    const std::string path = target.substr(0, hash), name = hash == std::string::npos ? "" : target.substr(hash + 1);
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    const std::string rel = fs::relative(abs, root, ec).generic_string();
    if (ec || rel.empty() || starts_with(rel, "..")) {
        std::fprintf(stderr, "fw spec show: %s is not in the project %s\n", path.c_str(), root.c_str());
        return 1;
    }
    std::map<std::string, std::string> files;
    std::string why, text;
    if (stdin_files && !stdin_files_of(root, files, why)) {
        std::fprintf(stderr, "fw spec show: %s\n", why.c_str());
        return 1;
    }
    if (const auto it = files.find(rel); it != files.end()) {
        text = it->second;
    } else if (!read_text(abs, text)) {
        std::fprintf(stderr, "fw spec show: cannot read %s\n", path.c_str());
        return 1;
    }
    auto shown = show_file(root, rel, text, files);
    if (!name.empty())
        shown.erase(std::remove_if(shown.begin(), shown.end(), [&](const Shown& s) { return s.name != name; }),
                    shown.end());
    if (shown.empty()) {
        std::fprintf(stderr, "fw spec show: %s registers %s\n", rel.c_str(),
                     name.empty() ? "nothing" : ("no " + name).c_str());
        return 1;
    }
    if (json) {
        std::vector<std::string> items;
        for (const auto& s : shown) items.push_back(shown_json(s, true));
        std::printf("{\"fw_spec_show\":1,\"file\":%s,\"items\":[%s]}\n", json_string(rel).c_str(),
                    joined(items, ",").c_str());
        return 0;
    }
    for (const auto& s : shown) {
        std::printf("%s:%d: %s %s\n", s.file.c_str(), s.line, s.kind.c_str(), s.name.c_str());
        if (s.readable) std::printf("  %s\n", s.spec.c_str());
        else std::printf("  not read: %s\n", s.why.c_str());
    }
    return 0;
}

int spec_list(bool json, bool stdin_files, const std::string& root_arg) {
    const std::string root = root_of(root_arg);
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw spec list: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    std::map<std::string, std::string> files;
    std::string why;
    if (stdin_files && !stdin_files_of(root, files, why)) {
        std::fprintf(stderr, "fw spec list: %s\n", why.c_str());
        return 1;
    }
    const auto all = list_project(root, files);
    if (json) {
        std::vector<std::string> items;
        for (const auto& s : all) items.push_back(shown_json(s, false));
        std::printf("{\"fw_spec_list\":1,\"items\":[%s]}\n", joined(items, ",").c_str());
        return 0;
    }
    for (const auto& s : all)
        std::printf("%s:%d: %s %s%s%s\n", s.file.c_str(), s.line, s.kind.c_str(), s.name.c_str(),
                    s.built == 1 ? " (built)" : "", s.readable ? "" : ("  not read: " + s.why).c_str());
    return 0;
}
}  // namespace fw_cli
