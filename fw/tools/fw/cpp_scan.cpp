#include "cpp_scan.hpp"

#include <cctype>
#include <cstring>
#include <utility>

#include "cli.hpp"

namespace fw_cli {
namespace {
std::vector<std::string> split_cpp_params(const std::string& raw, const std::string& blanked, std::size_t open,
                                          std::size_t close) {
    std::vector<std::string> out;
    int paren = 0, angle = 0, brace = 0, bracket = 0;
    std::size_t start = open + 1;
    for (std::size_t i = open + 1; i < close; ++i) {
        const char c = blanked[i];
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i) - 1;
            continue;
        }
        if (c == '(') ++paren;
        else if (c == ')' && paren > 0) --paren;
        else if (c == '<') ++angle;
        else if (c == '>' && angle > 0) --angle;
        else if (c == '{') ++brace;
        else if (c == '}' && brace > 0) --brace;
        else if (c == '[') ++bracket;
        else if (c == ']' && bracket > 0) --bracket;
        else if (c == ',' && paren == 0 && angle == 0 && brace == 0 && bracket == 0) {
            out.push_back(trim(raw.substr(start, i - start)));
            start = i + 1;
        }
    }
    const std::string last = trim(raw.substr(start, close - start));
    if (!last.empty() || !out.empty()) out.push_back(last);
    if (out.size() == 1 && out[0] == "void") out.clear();
    return out;
}

std::size_t find_matching(const std::string& s, std::size_t open, char oc, char cc) {
    int depth = 0;
    for (std::size_t i = open; i < s.size(); ++i) {
        const char c = s[i];
        if (literal_at(s, i)) {
            i = after_literal(s, i) - 1;
            continue;
        }
        if (c == oc) ++depth;
        else if (c == cc && --depth == 0) return i;
    }
    return std::string::npos;
}
}  // namespace

std::vector<MethodDecl> scan_methods_in_range(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                                              std::size_t range_start, std::size_t range_end,
                                              bool skip_top_namespaces) {
    std::vector<MethodDecl> out;
    int brace_depth = 0;
    for (std::size_t i = range_start; i < range_end;) {
        const char c = blanked[i];
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i);
            continue;
        }
        if (c == '{') {
            // If scanning free functions, enter anonymous/named namespace bodies without incrementing depth
            if (skip_top_namespaces && brace_depth == 0) {
                ++i;
                continue;
            }
            ++brace_depth;
            ++i;
            continue;
        }
        if (c == '}') {
            if (brace_depth > 0) --brace_depth;
            ++i;
            continue;
        }
        if (brace_depth > 0) {
            ++i;
            continue;
        }
        if (std::isalpha(uc(c)) || c == '_') {
            std::size_t j = i;
            while (j < range_end && is_word_char(blanked[j])) ++j;
            std::string word = blanked.substr(i, j - i);
            // Skip keywords that take parentheses
            if (word == "if" || word == "for" || word == "while" || word == "switch" || word == "catch" ||
                word == "return" || word == "sizeof" || word == "alignof" || word == "decltype" ||
                word == "static_assert" || word == "namespace" || word == "class" || word == "struct" ||
                word == "enum" || word == "using" || word == "template") {
                i = j;
                continue;
            }
            std::size_t k = j;
            while (k < range_end && std::isspace(uc(blanked[k]))) ++k;
            // Handle operator()
            if (word == "operator" && k + 1 < range_end && blanked[k] == '(' && blanked[k + 1] == ')') {
                word = "operator()";
                k += 2;
                while (k < range_end && std::isspace(uc(blanked[k]))) ++k;
            }
            if (k < range_end && blanked[k] == '(') {
                const std::size_t close = find_matching(blanked, k, '(', ')');
                if (close != std::string::npos && close < range_end) {
                    // Check what follows ')' (skipping const / noexcept / override / final / trailing attrs)
                    std::size_t after = close + 1;
                    while (after < range_end) {
                        while (after < range_end && std::isspace(uc(blanked[after]))) ++after;
                        if (after < range_end && (std::isalpha(uc(blanked[after])) || blanked[after] == '_')) {
                            std::size_t wend = after;
                            while (wend < range_end && is_word_char(blanked[wend])) ++wend;
                            const std::string q = blanked.substr(after, wend - after);
                            if (q == "const" || q == "noexcept" || q == "override" || q == "final") {
                                after = wend;
                                continue;
                            }
                        }
                        break;
                    }
                    // A function/method has '{' or ';' (or ':' for ctor initializer) after its signature
                    if (after < range_end && (blanked[after] == '{' || blanked[after] == ';')) {
                        MethodDecl md;
                        md.name = word;
                        md.param_open = k;
                        md.param_close = close;
                        md.line = idx.pos(i).line;
                        md.raw_params = split_cpp_params(raw, blanked, k, close);
                        out.push_back(std::move(md));
                        if (blanked[after] == '{') {
                            const std::size_t body_end = find_matching(blanked, after, '{', '}');
                            i = (body_end != std::string::npos) ? body_end + 1 : after + 1;
                        } else {
                            i = after + 1;
                        }
                        continue;
                    }
                }
            }
            i = j;
            continue;
        }
        ++i;
    }
    return out;
}

ClassScope find_class_scope(const std::string& raw, const std::string& blanked, const PosIndex& idx,
                            const std::string& name, std::size_t limit) {
    ClassScope cs;
    for (std::size_t i = 0; i < limit;) {
        const char c = blanked[i];
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i);
            continue;
        }
        if (std::isalpha(uc(c)) || c == '_') {
            std::size_t j = i;
            while (j < limit && is_word_char(blanked[j])) ++j;
            const std::string kw = blanked.substr(i, j - i);
            if (kw == "class" || kw == "struct") {
                std::size_t k = j;
                while (k < limit && std::isspace(uc(blanked[k]))) ++k;
                std::size_t nend = k;
                while (nend < limit && is_word_char(blanked[nend])) ++nend;
                if (blanked.substr(k, nend - k) == name) {
                    std::size_t p = nend;
                    while (p < limit && blanked[p] != '{' && blanked[p] != ';') ++p;
                    if (p < limit && blanked[p] == '{') {
                        const std::size_t close = find_matching(blanked, p, '{', '}');
                        if (close != std::string::npos) {
                            cs.found = true;
                            cs.open_brace = p;
                            cs.close_brace = close;
                            cs.methods = scan_methods_in_range(raw, blanked, idx, p + 1, close, false);
                            // Choose insertion point for new public handler stubs: right before the first
                            // private:/protected: section after public:, or before close_brace
                            bool is_public = (kw == "struct");
                            cs.public_insert_at = close;
                            cs.needs_public_label = !is_public;
                            int depth = 0;
                            for (std::size_t q = p + 1; q < close;) {
                                const char ch = blanked[q];
                                if (literal_at(blanked, q)) {
                                    q = after_literal(blanked, q);
                                    continue;
                                }
                                if (ch == '{') {
                                    ++depth;
                                    ++q;
                                    continue;
                                }
                                if (ch == '}') {
                                    if (depth > 0) --depth;
                                    ++q;
                                    continue;
                                }
                                if (depth == 0 && (std::isalpha(uc(ch)) || ch == '_')) {
                                    std::size_t wend = q;
                                    while (wend < close && is_word_char(blanked[wend])) ++wend;
                                    const std::string label = blanked.substr(q, wend - q);
                                    std::size_t col = wend;
                                    while (col < close && std::isspace(uc(blanked[col]))) ++col;
                                    if (col < close && blanked[col] == ':' &&
                                        (col + 1 >= close || blanked[col + 1] != ':')) {
                                        if (label == "public") {
                                            is_public = true;
                                            cs.needs_public_label = false;
                                            cs.public_insert_at = close;
                                        } else if (label == "private" || label == "protected") {
                                            if (is_public && cs.public_insert_at == close) {
                                                // Insert at the start of the line holding private:/protected:
                                                std::size_t line_start = q;
                                                while (line_start > p + 1 && raw[line_start - 1] != '\n') --line_start;
                                                cs.public_insert_at = line_start;
                                            }
                                            is_public = false;
                                        }
                                    }
                                    q = wend;
                                    continue;
                                }
                                ++q;
                            }
                            return cs;
                        }
                    }
                }
            }
            i = j;
            continue;
        }
        ++i;
    }
    return cs;
}

bool find_struct_body_in(const std::string& blanked, std::size_t from, std::size_t to, const std::string& name,
                         std::size_t& open_brace, std::size_t& close_brace) {
    const std::string pat = "struct " + name;
    for (std::size_t i = blanked.find(pat, from); i != std::string::npos && i < to; i = blanked.find(pat, i + 1)) {
        if (i > 0 && (std::isalnum(uc(blanked[i - 1])) || blanked[i - 1] == '_')) continue;
        std::size_t j = i + pat.size();
        if (j < to && (std::isalnum(uc(blanked[j])) || blanked[j] == '_')) continue;
        while (j < to && std::isspace(uc(blanked[j]))) ++j;
        if (j >= to || blanked[j] != '{') continue;
        int depth = 0;
        for (std::size_t k = j; k < to;) {
            if (literal_at(blanked, k)) {
                k = after_literal(blanked, k);
                continue;
            }
            if (blanked[k] == '{') ++depth;
            else if (blanked[k] == '}') {
                --depth;
                if (depth == 0) {
                    open_brace = j;
                    close_brace = k;
                    return true;
                }
            }
            ++k;
        }
        return false;
    }
    return false;
}

std::size_t find_enclosing_ns_close(const std::string& blanked, std::size_t pos) {
    std::vector<std::pair<std::size_t, bool>> stack;  // (open_brace, is_namespace)
    for (std::size_t i = 0; i < pos;) {
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i);
            continue;
        }
        if (blanked[i] == '{') {
            // Look backwards to check if preceded by `namespace ...`
            std::size_t b = i;
            while (b > 0 && blanked[b - 1] != ';' && blanked[b - 1] != '{' && blanked[b - 1] != '}') --b;
            const std::string hdr = trim(blanked.substr(b, i - b));
            const bool is_ns = hdr.rfind("namespace", 0) == 0 &&
                               (hdr.size() == 9 || std::isspace(uc(hdr[9])) || hdr[9] == '{');
            stack.push_back({i, is_ns});
        } else if (blanked[i] == '}' && !stack.empty()) {
            stack.pop_back();
        }
        ++i;
    }
    std::size_t ns_open = std::string::npos;
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        if (it->second) {
            ns_open = it->first;
            break;
        }
    }
    if (ns_open == std::string::npos) return std::string::npos;
    int depth = 0;
    for (std::size_t k = ns_open; k < blanked.size();) {
        if (literal_at(blanked, k)) {
            k = after_literal(blanked, k);
            continue;
        }
        if (blanked[k] == '{') ++depth;
        else if (blanked[k] == '}') {
            --depth;
            if (depth == 0) return k;
        }
        ++k;
    }
    return std::string::npos;
}

std::vector<SourceSpan> macro_arg_spans(const std::string& blanked, std::size_t macro_start, std::size_t macro_end) {
    std::vector<SourceSpan> out;
    const std::size_t open = blanked.find('(', macro_start);
    if (open == std::string::npos || open >= macro_end) return out;
    int depth = 0;
    std::size_t arg_s = open + 1;
    for (std::size_t i = open + 1; i < macro_end;) {
        if (literal_at(blanked, i)) {
            i = after_literal(blanked, i);
            continue;
        }
        const char c = blanked[i];
        if (c == '(') ++depth;
        else if (c == ')') {
            if (depth == 0) {
                std::size_t s = arg_s, e = i;
                while (s < e && std::isspace(uc(blanked[s]))) ++s;
                while (e > s && std::isspace(uc(blanked[e - 1]))) --e;
                if (s < e) out.push_back({s, e});
                break;
            }
            --depth;
        } else if (c == ',' && depth == 0) {
            std::size_t s = arg_s, e = i;
            while (s < e && std::isspace(uc(blanked[s]))) ++s;
            while (e > s && std::isspace(uc(blanked[e - 1]))) --e;
            out.push_back({s, e});
            arg_s = i + 1;
        }
        ++i;
    }
    return out;
}

}  // namespace fw_cli
