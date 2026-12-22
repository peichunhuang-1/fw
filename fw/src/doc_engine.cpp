#include "doc_engine.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <tinyxml2.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <utility>

extern char** environ;

namespace fw::doc {
namespace {

namespace fs = std::filesystem;
using tinyxml2::XMLDocument;
using tinyxml2::XMLElement;
using tinyxml2::XMLNode;
using tinyxml2::XMLText;

// ---- Small string / file helpers ----

std::string trim(std::string_view sv) {
    const auto b = sv.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    const auto e = sv.find_last_not_of(" \t\r\n");
    return std::string(sv.substr(b, e - b + 1));
}

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

std::string collapse_spaces(std::string_view s) {
    std::string out;
    bool in_ws = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!out.empty() && !in_ws) out += ' ';
            in_ws = true;
        } else {
            out += c;
            in_ws = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string clean_cpp_type(std::string s) {
    s = collapse_spaces(s);
    // Normalize Doxygen's `< T >` spacing to `<T>` and `::` spacing
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == ' ' && !out.empty() && (out.back() == '<' || out.back() == '(')) continue;
        if (c == ' ' && i + 1 < s.size() &&
            (s[i + 1] == '>' || s[i + 1] == ',' || s[i + 1] == '&' || s[i + 1] == '*')) {
            if (s[i + 1] == '>' && !out.empty() && out.back() == '>') {
                // C++17 allows >>
                continue;
            }
            if (s[i + 1] == ',' || s[i + 1] == '>') continue;
        }
        out += c;
    }
    return out;
}

std::string strip_leading_colons(std::string s) {
    s = trim(s);
    if (starts_with(s, "::")) s.erase(0, 2);
    return s;
}

std::string short_name_of(const std::string& qualified) {
    const auto sep = qualified.rfind("::");
    if (sep != std::string::npos) return qualified.substr(sep + 2);
    const auto sl = qualified.rfind('/');
    if (sl != std::string::npos) return qualified.substr(sl + 1);
    return qualified;
}

std::string ros_cpp_to_id(std::string cpp) {
    cpp = strip_leading_colons(std::move(cpp));
    const auto m = cpp.find("::msg::");
    if (m != std::string::npos) return cpp.substr(0, m) + "/msg/" + cpp.substr(m + 7);
    const auto s = cpp.find("::srv::");
    if (s != std::string::npos) return cpp.substr(0, s) + "/srv/" + cpp.substr(s + 7);
    return cpp;
}

std::string ros_pkg_of_wire(const std::string& wire) {
    const auto sl = wire.find('/');
    return sl == std::string::npos ? std::string() : wire.substr(0, sl);
}

bool read_file_text(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(std::move(l));
    }
    return lines;
}

std::string json_escape(std::string_view s) {
    std::string out = "\"";
    out.reserve(s.size() + 2);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
    return out;
}

std::string html_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
        }
    }
    return out;
}

std::string md_cell(std::string s) {
    s = collapse_spaces(s);
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|') out += "\\|";
        else out += c;
    }
    return out;
}

std::string unquote_cpp_string(std::string_view sv) {
    std::string s = trim(sv);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        std::string out;
        for (std::size_t i = 1; i + 1 < s.size(); ++i) {
            if (s[i] == '\\' && i + 2 < s.size()) {
                ++i;
                switch (s[i]) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    default: out += s[i]; break;
                }
            } else {
                out += s[i];
            }
        }
        return out;
    }
    return s;
}

// ---- Process runner (posix_spawnp, no shell) ----

struct SpawnResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

SpawnResult run_process(const std::vector<std::string>& args) {
    SpawnResult res;
    if (args.empty()) return res;

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0) return res;
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return res;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, err_pipe[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, out_pipe[1]);
    posix_spawn_file_actions_addclose(&actions, err_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, err_pipe[1]);

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, args[0].c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(out_pipe[1]);
    close(err_pipe[1]);

    if (rc != 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        res.exit_code = -1;
        res.err = std::strerror(rc);
        return res;
    }

    auto read_all = [](int fd) {
        std::string buf;
        char chunk[4096];
        for (;;) {
            const ssize_t n = read(fd, chunk, sizeof(chunk));
            if (n > 0) buf.append(chunk, static_cast<std::size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else break;
        }
        close(fd);
        return buf;
    };
    res.out = read_all(out_pipe[0]);
    res.err = read_all(err_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else res.exit_code = -1;
    return res;
}

std::string default_doxygen(const std::string& override_bin) {
    if (!override_bin.empty()) return override_bin;
#ifdef FW_DOXYGEN_EXECUTABLE
    if (std::strlen(FW_DOXYGEN_EXECUTABLE) > 0) return FW_DOXYGEN_EXECUTABLE;
#endif
    return "doxygen";
}

struct TempDir {
    fs::path path;
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

TempDir make_temp_dir(const char* prefix) {
    static std::atomic<unsigned long> seq{0};
    TempDir td;
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec);
    const fs::path root = ec ? fs::path("/tmp") : base;
    for (int tries = 0; tries < 100; ++tries) {
        const auto id = seq.fetch_add(1);
        fs::path cand = root / (std::string(prefix) + std::to_string(getpid()) + "_" + std::to_string(id));
        if (fs::create_directories(cand, ec) && !ec) {
            td.path = cand;
            return td;
        }
    }
    return td;
}

// ---- Minimal self-contained JSON parser (for docs_index.json and optional fw_manifest.json) ----

struct JsonVal {
    enum class Kind { null_v, bool_v, num_v, str_v, arr_v, obj_v } kind = Kind::null_v;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal* get(const std::string& k) const {
        if (kind != Kind::obj_v) return nullptr;
        const auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
    std::string str(const std::string& k, const std::string& def = {}) const {
        const auto* v = get(k);
        return (v && v->kind == Kind::str_v) ? v->s : def;
    }
    bool boolean(const std::string& k, bool def = false) const {
        const auto* v = get(k);
        return (v && v->kind == Kind::bool_v) ? v->b : def;
    }
    int integer(const std::string& k, int def = 0) const {
        const auto* v = get(k);
        return (v && v->kind == Kind::num_v) ? static_cast<int>(v->n) : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonVal& out, std::string& err) {
        skip_ws();
        if (!parse_val(out, err)) return false;
        skip_ws();
        if (pos_ != src_.size()) {
            err = "trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    std::string_view src_;
    std::size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) ++pos_;
    }

    bool parse_val(JsonVal& out, std::string& err) {
        skip_ws();
        if (pos_ >= src_.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        char c = src_[pos_];
        if (c == '{') return parse_obj(out, err);
        if (c == '[') return parse_arr(out, err);
        if (c == '"') {
            out.kind = JsonVal::Kind::str_v;
            return parse_str(out.s, err);
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.kind = JsonVal::Kind::bool_v;
            out.b = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.kind = JsonVal::Kind::bool_v;
            out.b = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.kind = JsonVal::Kind::null_v;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_num(out, err);
        err = std::string("unexpected JSON char '") + c + "'";
        return false;
    }

    bool parse_str(std::string& out, std::string& err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    err = "unterminated escape";
                    return false;
                }
                char e = src_[pos_++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) {
                            err = "short \\u escape";
                            return false;
                        }
                        unsigned cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
                            else {
                                err = "invalid hex in \\u";
                                return false;
                            }
                        }
                        if (cp < 0x80) out += static_cast<char>(cp);
                        else if (cp < 0x800) {
                            out += static_cast<char>(0xC0 | (cp >> 6));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        } else {
                            out += static_cast<char>(0xE0 | (cp >> 12));
                            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default: out += e; break;
                }
            } else {
                out += c;
            }
        }
        err = "unterminated string";
        return false;
    }

    bool parse_num(JsonVal& out, std::string& err) {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        const std::string num_s(src_.substr(start, pos_ - start));
        char* endp = nullptr;
        out.n = std::strtod(num_s.c_str(), &endp);
        if (!endp || endp != num_s.c_str() + num_s.size()) {
            err = "invalid number: " + num_s;
            return false;
        }
        out.kind = JsonVal::Kind::num_v;
        return true;
    }

    bool parse_arr(JsonVal& out, std::string& err) {
        ++pos_;  // '['
        out.kind = JsonVal::Kind::arr_v;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonVal elem;
            if (!parse_val(elem, err)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) {
                err = "unterminated array";
                return false;
            }
            if (src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') {
                err = "expected ',' or ']'";
                return false;
            }
            ++pos_;
        }
    }

    bool parse_obj(JsonVal& out, std::string& err) {
        ++pos_;  // '{'
        out.kind = JsonVal::Kind::obj_v;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_ws();
            std::string key;
            if (!parse_str(key, err)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                err = "expected ':'";
                return false;
            }
            ++pos_;
            JsonVal val;
            if (!parse_val(val, err)) return false;
            out.obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= src_.size()) {
                err = "unterminated object";
                return false;
            }
            if (src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') {
                err = "expected ',' or '}'";
                return false;
            }
            ++pos_;
        }
    }
};

// ---- Plain `//` comment fallback helper (for existing fw headers) ----

struct SourceCache {
    std::map<std::string, std::vector<std::string>> by_path;
    std::map<std::string, std::string> file_header_doc;

    const std::vector<std::string>& lines(const fs::path& p) {
        const std::string key = p.lexically_normal().string();
        auto it = by_path.find(key);
        if (it != by_path.end()) return it->second;
        std::string txt;
        read_file_text(p, txt);
        auto ls = split_lines(txt);
        // Extract leading comment block near top of file (after #pragma once)
        std::string hdr;
        bool started = false;
        for (std::size_t i = 0; i < ls.size() && i < 20; ++i) {
            std::string t = trim(ls[i]);
            if (t.empty() || t == "#pragma once") {
                if (started) break;
                continue;
            }
            if (starts_with(t, "//")) {
                started = true;
                std::string body = t.substr(2);
                if (!body.empty() && body[0] == '/') body.erase(0, 1);
                body = trim(body);
                if (!body.empty()) {
                    if (!hdr.empty()) hdr += ' ';
                    hdr += body;
                }
            } else {
                break;
            }
        }
        file_header_doc[key] = hdr;
        return by_path.emplace(key, std::move(ls)).first->second;
    }

    std::string trailing_or_above_comment(const fs::path& p, int line_1based) {
        if (line_1based <= 0) return {};
        const auto& ls = lines(p);
        const std::size_t idx = static_cast<std::size_t>(line_1based - 1);
        if (idx >= ls.size()) return {};

        // 1. Check trailing `//` comment on the same line (ignoring string literals)
        const std::string& ln = ls[idx];
        bool in_str = false;
        for (std::size_t i = 0; i + 1 < ln.size(); ++i) {
            if (ln[i] == '"' && (i == 0 || ln[i - 1] != '\\')) in_str = !in_str;
            if (!in_str && ln[i] == '/' && ln[i + 1] == '/') {
                std::string c = ln.substr(i + 2);
                if (starts_with(c, "/<")) c.erase(0, 2);
                else if (starts_with(c, "/")) c.erase(0, 1);
                c = trim(c);
                if (!c.empty()) return c;
                break;
            }
        }

        // 2. Check contiguous preceding `//` lines immediately above this line
        std::vector<std::string> above;
        for (std::size_t i = idx; i > 0; --i) {
            std::string t = trim(ls[i - 1]);
            if (starts_with(t, "//")) {
                std::string c = t.substr(2);
                if (!c.empty() && c[0] == '/') c.erase(0, 1);
                c = trim(c);
                if (!c.empty()) above.push_back(std::move(c));
            } else {
                break;
            }
        }
        if (!above.empty()) {
            std::reverse(above.begin(), above.end());
            std::string joined;
            for (const auto& s : above) {
                if (!joined.empty()) joined += ' ';
                joined += s;
            }
            return joined;
        }
        return {};
    }
};

// ---- Registration macro scanner ----

struct ParamFieldSpec {
    std::string name;
    std::string unit;
    std::string range_min;
    std::string range_max;
    std::string default_val;
    std::string desc;
    std::string key;
    std::string group;
    std::string persist = "ask";
    bool apply_immediate = false;
    bool has_default = false;
    bool has_range = false;
};

struct RegEntry {
    std::string macro;  // FW_ROS_MESSAGE, FW_ROS_STAMPED_MESSAGE, FW_REGISTER_TYPE, FW_DETAIL_BT_MSG, FW_PARAMS,
                        // FW_HARDWARE, FW_ENUM
    std::string id;
    std::string cpp;
    std::string wire;
    std::string view;
    std::string rel_header;
    std::string group;
    fs::path abs_path;
    bool stamped = false;
    std::vector<std::string> enum_names;
    std::vector<ParamFieldSpec> param_fields;
    std::vector<DocParamGroup> param_groups;
};

// Strip comments while preserving string literals and newlines
std::string strip_comments(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    std::size_t i = 0;
    while (i < src.size()) {
        if (src[i] == '"') {
            out += src[i++];
            while (i < src.size()) {
                out += src[i];
                if (src[i] == '\\' && i + 1 < src.size()) {
                    ++i;
                    out += src[i++];
                    continue;
                }
                if (src[i++] == '"') break;
            }
        } else if (src[i] == '\'' && i + 1 < src.size()) {
            out += src[i++];
            while (i < src.size()) {
                out += src[i];
                if (src[i] == '\\' && i + 1 < src.size()) {
                    ++i;
                    out += src[i++];
                    continue;
                }
                if (src[i++] == '\'') break;
            }
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            i += 2;
            while (i < src.size() && src[i] != '\n') ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) {
                if (src[i] == '\n') out += '\n';
                ++i;
            }
            if (i + 1 < src.size()) i += 2;
        } else {
            out += src[i++];
        }
    }
    return out;
}

// Split a macro argument list at top-level commas (respecting (), {}, <>, and string literals)
std::vector<std::string> split_macro_args(std::string_view body) {
    std::vector<std::string> args;
    int depth_p = 0, depth_b = 0;
    bool in_str = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        char c = body[i];
        if (in_str) {
            if (c == '\\' && i + 1 < body.size()) ++i;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '(') ++depth_p;
        else if (c == ')') --depth_p;
        else if (c == '{') ++depth_b;
        else if (c == '}') --depth_b;
        else if (c == ',' && depth_p == 0 && depth_b == 0) {
            args.push_back(trim(body.substr(start, i - start)));
            start = i + 1;
        }
    }
    std::string tail = trim(body.substr(start));
    if (!tail.empty() || !args.empty()) args.push_back(std::move(tail));
    return args;
}

bool match_call(std::string_view expr, std::string_view name, std::string& inner) {
    std::string e = trim(expr);
    if (!starts_with(e, name)) return false;
    std::size_t p = name.size();
    while (p < e.size() && std::isspace(static_cast<unsigned char>(e[p]))) ++p;
    if (p >= e.size() || e[p] != '(' || e.back() != ')') return false;
    inner = e.substr(p + 1, e.size() - p - 2);
    return true;
}

void parse_param_field(const std::string& field_inner, const std::string& group, const std::string& persist,
                       bool apply_imm, std::vector<ParamFieldSpec>& out) {
    const auto fargs = split_macro_args(field_inner);
    if (fargs.empty()) return;
    ParamFieldSpec pf;
    pf.name = trim(fargs[0]);
    pf.group = group;
    pf.persist = persist;
    pf.apply_immediate = apply_imm;
    for (std::size_t i = 1; i < fargs.size(); ++i) {
        std::string inner;
        if (match_call(fargs[i], "DEFAULT", inner)) {
            pf.has_default = true;
            pf.default_val = trim(inner);
        } else if (match_call(fargs[i], "RANGE", inner)) {
            const auto r = split_macro_args(inner);
            if (r.size() >= 2) {
                pf.has_range = true;
                pf.range_min = trim(r[0]);
                pf.range_max = trim(r[1]);
            }
        } else if (match_call(fargs[i], "UNIT", inner)) {
            pf.unit = unquote_cpp_string(inner);
        } else if (match_call(fargs[i], "DESC", inner)) {
            pf.desc = unquote_cpp_string(inner);
        } else if (match_call(fargs[i], "KEY", inner)) {
            pf.key = unquote_cpp_string(inner);
        }
    }
    out.push_back(std::move(pf));
}

void scan_header_registrations(const HeaderInput& hi, std::vector<RegEntry>& regs, std::set<std::string>& cow_types,
                               std::set<std::string>& tile_types) {
    std::string raw;
    if (!read_file_text(hi.abs_path, raw)) return;
    const std::string clean = strip_comments(raw);

    // Walk line by line (ignoring #define lines) and find macro invocations starting at token boundaries
    static const std::vector<std::string> kMacros = {"FW_ROS_STAMPED_MESSAGE",
                                                     "FW_ROS_MESSAGE",
                                                     "FW_REGISTER_TYPE",
                                                     "FW_DETAIL_BT_MSG",
                                                     "FW_PARAMS",
                                                     "FW_HARDWARE",
                                                     "FW_ENUM",
                                                     "FW_COW_TYPE",
                                                     "FW_TILE_TYPE"};

    std::size_t pos = 0;
    while (pos < clean.size()) {
        // Find start of current line to check for `#define`
        const std::size_t line_start = pos;
        std::size_t line_end = clean.find('\n', pos);
        if (line_end == std::string::npos) line_end = clean.size();
        const std::string line_trim = trim(std::string_view(clean).substr(line_start, line_end - line_start));

        if (starts_with(line_trim, "#")) {
            // Skip preprocessor directive (including backslash-continued lines)
            pos = line_end;
            while (pos > 0 && clean[pos - 1] == '\\' && pos < clean.size()) {
                ++pos;
                line_end = clean.find('\n', pos);
                pos = (line_end == std::string::npos) ? clean.size() : line_end;
            }
            if (pos < clean.size()) ++pos;
            continue;
        }

        // Check if this line begins with one of our registration macros
        std::string matched;
        for (const auto& m : kMacros) {
            if (starts_with(line_trim, m)) {
                const std::size_t after = m.size();
                if (after < line_trim.size() &&
                    (line_trim[after] == '(' || std::isspace(static_cast<unsigned char>(line_trim[after])))) {
                    matched = m;
                    break;
                }
            }
        }
        if (matched.empty()) {
            pos = (line_end < clean.size()) ? line_end + 1 : clean.size();
            continue;
        }

        const std::size_t open = clean.find('(', line_start);
        if (open == std::string::npos) {
            pos = (line_end < clean.size()) ? line_end + 1 : clean.size();
            continue;
        }
        int depth = 0;
        bool in_str = false;
        std::size_t close = open;
        for (; close < clean.size(); ++close) {
            char c = clean[close];
            if (in_str) {
                if (c == '\\' && close + 1 < clean.size()) ++close;
                else if (c == '"') in_str = false;
                continue;
            }
            if (c == '"') in_str = true;
            else if (c == '(') ++depth;
            else if (c == ')') {
                --depth;
                if (depth == 0) break;
            }
        }
        if (depth != 0 || close >= clean.size()) {
            pos = (line_end < clean.size()) ? line_end + 1 : clean.size();
            continue;
        }

        const std::string body = clean.substr(open + 1, close - open - 1);
        const auto args = split_macro_args(body);
        pos = close + 1;

        if (matched == "FW_COW_TYPE") {
            if (!args.empty()) cow_types.insert(strip_leading_colons(args[0]));
            continue;
        }
        if (matched == "FW_TILE_TYPE") {
            if (!args.empty()) tile_types.insert(strip_leading_colons(args[0]));
            continue;
        }

        RegEntry r;
        r.macro = matched;
        r.rel_header = hi.rel_header;
        r.group = hi.group;
        r.abs_path = hi.abs_path;

        if (matched == "FW_ROS_MESSAGE" || matched == "FW_ROS_STAMPED_MESSAGE") {
            if (args.size() < 2) continue;
            r.cpp = "fw::" + trim(args[0]);
            r.id = "fw/" + trim(args[0]);
            r.wire = ros_cpp_to_id(args[1]);
            r.stamped = (matched == "FW_ROS_STAMPED_MESSAGE");
            regs.push_back(std::move(r));
        } else if (matched == "FW_DETAIL_BT_MSG") {
            if (args.size() < 3) continue;
            r.cpp = strip_leading_colons(args[0]);
            r.id = unquote_cpp_string(args[1]);
            r.wire = unquote_cpp_string(args[2]);
            regs.push_back(std::move(r));
        } else if (matched == "FW_REGISTER_TYPE") {
            if (args.size() < 2) continue;
            r.cpp = strip_leading_colons(args[0]);
            r.id = unquote_cpp_string(args[1]);
            if (starts_with(r.id, "fw/internal/")) continue;  // internal implementation types
            if (args.size() >= 3 && !args[2].empty()) {
                std::string view_inner;
                if (match_call(args[2], "VIEW", view_inner)) {
                    const auto vargs = split_macro_args(view_inner);
                    if (!vargs.empty()) r.view = ros_cpp_to_id(vargs[0]);
                } else {
                    r.wire = ros_cpp_to_id(args[2]);
                }
            }
            regs.push_back(std::move(r));
        } else if (matched == "FW_ENUM") {
            if (args.size() < 2) continue;
            r.cpp = strip_leading_colons(args[0]);
            r.id = unquote_cpp_string(args[1]);
            for (std::size_t i = 2; i < args.size(); ++i)
                if (!args[i].empty()) r.enum_names.push_back(trim(args[i]));
            regs.push_back(std::move(r));
        } else if (matched == "FW_PARAMS") {
            if (args.empty()) continue;
            r.cpp = strip_leading_colons(args[0]);
            r.id = r.cpp;
            for (std::size_t i = 1; i < args.size(); ++i) {
                std::string inner;
                if (match_call(args[i], "GROUP", inner)) {
                    const auto gargs = split_macro_args(inner);
                    if (gargs.empty()) continue;
                    DocParamGroup grp;
                    grp.name = unquote_cpp_string(gargs[0]);
                    for (std::size_t j = 1; j < gargs.size(); ++j) {
                        std::string p_in;
                        if (match_call(gargs[j], "PERSIST", p_in)) grp.persist = trim(p_in);
                        else if (match_call(gargs[j], "APPLY", p_in)) grp.apply_immediate = (trim(p_in) == "immediate");
                    }
                    r.param_groups.push_back(grp);
                    for (std::size_t j = 1; j < gargs.size(); ++j) {
                        std::string f_in;
                        if (match_call(gargs[j], "FIELD", f_in))
                            parse_param_field(f_in, grp.name, grp.persist, grp.apply_immediate, r.param_fields);
                    }
                } else if (match_call(args[i], "FIELD", inner)) {
                    parse_param_field(inner, "", "ask", false, r.param_fields);
                }
            }
            regs.push_back(std::move(r));
        } else if (matched == "FW_HARDWARE") {
            if (args.empty()) continue;
            r.cpp = strip_leading_colons(args[0]);
            r.id = r.cpp;
            for (std::size_t i = 1; i < args.size(); ++i) {
                std::string inner;
                if (match_call(args[i], "FIELD", inner)) parse_param_field(inner, "", "", false, r.param_fields);
            }
            regs.push_back(std::move(r));
        }
    }
}

// ---- Doxygen XML parser ----

struct ParsedStruct {
    std::string refid;
    std::string cpp;
    std::string kind;  // struct | class
    fs::path file;
    int line = 0;
    std::string description;
    std::vector<DocField> fields;
    std::vector<DocEnum> enums;
    std::vector<DocMethod> methods;
    std::vector<std::string> inner_refs;  // refids of nested structs/classes
};

struct ParsedDoxygen {
    std::map<std::string, ParsedStruct> structs_by_cpp;
    std::map<std::string, ParsedStruct> structs_by_refid;
    std::map<std::string, DocEnum> enums_by_cpp;
    std::map<std::string, DocAlias> aliases_by_cpp;
    std::map<std::string, std::string> refid_to_cpp;  // compound or member refid -> C++ qualified name
};

void collect_xml_text(const XMLNode* node, std::string& out) {
    if (!node) return;
    if (const auto* txt = node->ToText()) {
        out += txt->Value();
        return;
    }
    if (const auto* el = node->ToElement()) {
        const std::string tag = el->Name();
        if (tag == "para" && !out.empty() && out.back() != '\n') out += "\n";
        for (const XMLNode* c = el->FirstChild(); c; c = c->NextSibling()) collect_xml_text(c, out);
        if (tag == "para") out += "\n";
    }
}

std::string extract_doc_text(const XMLElement* member_or_compound) {
    std::string brief, detail;
    if (const auto* b = member_or_compound->FirstChildElement("briefdescription")) collect_xml_text(b, brief);
    if (const auto* d = member_or_compound->FirstChildElement("detaileddescription")) collect_xml_text(d, detail);
    brief = collapse_spaces(brief);
    detail = collapse_spaces(detail);
    if (brief.empty()) return detail;
    if (detail.empty() || detail == brief) return brief;
    if (starts_with(detail, brief)) return detail;
    return brief + " " + detail;
}

void extract_type_and_ref(const XMLElement* type_el, std::string& cpp_type, std::string& first_refid) {
    cpp_type.clear();
    first_refid.clear();
    if (!type_el) return;
    for (const XMLNode* c = type_el->FirstChild(); c; c = c->NextSibling()) {
        if (const auto* txt = c->ToText()) {
            cpp_type += txt->Value();
        } else if (const auto* el = c->ToElement()) {
            if (std::strcmp(el->Name(), "ref") == 0) {
                if (first_refid.empty()) {
                    if (const char* rid = el->Attribute("refid")) first_refid = rid;
                }
            }
            std::string sub;
            collect_xml_text(el, sub);
            cpp_type += sub;
        }
    }
    cpp_type = clean_cpp_type(cpp_type);
}

fs::path resolve_loc_file(const XMLElement* loc, const std::map<std::string, fs::path>& input_files_by_suffix) {
    if (!loc) return {};
    const char* f = loc->Attribute("file");
    if (!f || !*f) return {};
    fs::path p(f);
    std::error_code ec;
    if (p.is_absolute() && fs::exists(p, ec)) return p;
    // Doxygen strips leading '/' when writing relative paths in XML (e.g. "src/include/...")
    fs::path with_root = fs::path("/") / p;
    if (fs::exists(with_root, ec)) return with_root;
    const std::string s = p.lexically_normal().string();
    for (const auto& [k, abs_p] : input_files_by_suffix) {
        if (s.size() >= k.size() && s.substr(s.size() - k.size()) == k) return abs_p;
    }
    return p;
}

DocEnum parse_enum_member(const XMLElement* mdef, const std::string& scope_cpp, SourceCache& cache,
                          const std::map<std::string, fs::path>& file_map) {
    DocEnum en;
    if (const auto* n = mdef->FirstChildElement("name"); n && n->GetText()) en.name = n->GetText();
    en.cpp = scope_cpp.empty() ? en.name : (scope_cpp + "::" + en.name);
    if (const auto* t = mdef->FirstChildElement("type"); t && t->GetText())
        en.underlying_type = clean_cpp_type(t->GetText());
    if (const char* strong = mdef->Attribute("strong")) en.strong = (std::strcmp(strong, "yes") == 0);
    en.description = extract_doc_text(mdef);
    const auto* loc = mdef->FirstChildElement("location");
    const fs::path fpath = resolve_loc_file(loc, file_map);
    const int line = loc ? loc->IntAttribute("line", 0) : 0;
    if (en.description.empty() && !fpath.empty() && line > 0)
        en.description = cache.trailing_or_above_comment(fpath, line);

    for (const auto* ev = mdef->FirstChildElement("enumvalue"); ev; ev = ev->NextSiblingElement("enumvalue")) {
        DocEnumValue v;
        if (const auto* n = ev->FirstChildElement("name"); n && n->GetText()) v.name = n->GetText();
        if (const auto* init = ev->FirstChildElement("initializer"); init) {
            std::string itxt;
            collect_xml_text(init, itxt);
            itxt = trim(itxt);
            if (starts_with(itxt, "=")) itxt = trim(itxt.substr(1));
            v.value = itxt;
        }
        v.description = extract_doc_text(ev);
        en.values.push_back(std::move(v));
    }
    return en;
}

bool run_doxygen_and_parse(const std::vector<fs::path>& all_inputs, const std::vector<std::string>& predefined,
                           const std::string& doxygen_bin, ParsedDoxygen& out, SourceCache& cache, std::string& error) {
    if (all_inputs.empty()) return true;

    const TempDir tmp = make_temp_dir("fw_docgen_");
    if (tmp.path.empty()) {
        error = "fw_doc_engine: failed to create temporary directory";
        return false;
    }

    const fs::path doxyfile = tmp.path / "Doxyfile";
    const fs::path xml_dir = tmp.path / "xml";
    {
        std::ofstream df(doxyfile);
        if (!df) {
            error = "fw_doc_engine: cannot write " + doxyfile.string();
            return false;
        }
        df << "PROJECT_NAME = fw_docgen\n"
           << "OUTPUT_DIRECTORY = " << tmp.path.string() << "\n"
           << "GENERATE_HTML = NO\n"
           << "GENERATE_LATEX = NO\n"
           << "GENERATE_XML = YES\n"
           << "XML_OUTPUT = xml\n"
           << "XML_PROGRAMLISTING = NO\n"
           << "CLASS_DIAGRAMS = NO\n"
           << "HAVE_DOT = NO\n"
           << "EXTRACT_ALL = YES\n"
           << "EXTRACT_PRIVATE = NO\n"
           << "EXTRACT_STATIC = YES\n"
           << "ENABLE_PREPROCESSING = YES\n"
           << "MACRO_EXPANSION = NO\n"
           << "QUIET = YES\n"
           << "WARNINGS = NO\n"
           << "WARN_IF_UNDOCUMENTED = NO\n";
        if (!predefined.empty()) {
            df << "PREDEFINED =";
            for (const auto& p : predefined) df << " \"" << p << "\"";
            df << "\n";
        }
        df << "INPUT =";
        for (const auto& p : all_inputs) df << " \"" << p.string() << "\"";
        df << "\n";
    }

    const std::string bin = default_doxygen(doxygen_bin);
    const auto res = run_process({bin, doxyfile.string()});
    if (res.exit_code != 0) {
        error = "fw_doc_engine: doxygen failed (" + bin + "): " + (res.err.empty() ? res.out : res.err);
        return false;
    }

    std::map<std::string, fs::path> file_map;
    for (const auto& p : all_inputs) {
        const fs::path norm = p.lexically_normal();
        file_map[norm.string()] = norm;
        file_map[norm.filename().string()] = norm;
    }

    XMLDocument idx_doc;
    const fs::path index_xml = xml_dir / "index.xml";
    if (idx_doc.LoadFile(index_xml.c_str()) != tinyxml2::XML_SUCCESS) {
        error = "fw_doc_engine: failed to parse " + index_xml.string();
        return false;
    }
    const auto* root = idx_doc.FirstChildElement("doxygenindex");
    if (!root) {
        error = "fw_doc_engine: malformed index.xml";
        return false;
    }

    std::vector<std::pair<std::string, std::string>> compounds;  // refid, kind
    for (const auto* c = root->FirstChildElement("compound"); c; c = c->NextSiblingElement("compound")) {
        const char* rid = c->Attribute("refid");
        const char* kind = c->Attribute("kind");
        if (!rid || !kind) continue;
        if (std::strcmp(kind, "struct") == 0 || std::strcmp(kind, "class") == 0 ||
            std::strcmp(kind, "namespace") == 0) {
            compounds.emplace_back(rid, kind);
            if (const auto* n = c->FirstChildElement("name"); n && n->GetText()) out.refid_to_cpp[rid] = n->GetText();
        }
    }

    // Pass 1: parse namespaces (typedefs & top-level enums) and structs/classes
    for (const auto& [rid, kind] : compounds) {
        XMLDocument cdoc;
        const fs::path cpath = xml_dir / (rid + ".xml");
        if (cdoc.LoadFile(cpath.c_str()) != tinyxml2::XML_SUCCESS) continue;
        const auto* dox = cdoc.FirstChildElement("doxygen");
        const auto* cdef = dox ? dox->FirstChildElement("compounddef") : nullptr;
        if (!cdef) continue;
        const auto* cname_el = cdef->FirstChildElement("compoundname");
        if (!cname_el || !cname_el->GetText()) continue;
        const std::string cname = cname_el->GetText();
        out.refid_to_cpp[rid] = cname;

        if (kind == "namespace") {
            for (const auto* sec = cdef->FirstChildElement("sectiondef"); sec;
                 sec = sec->NextSiblingElement("sectiondef")) {
                const char* sk = sec->Attribute("kind");
                if (!sk) continue;
                for (const auto* m = sec->FirstChildElement("memberdef"); m; m = m->NextSiblingElement("memberdef")) {
                    const char* mk = m->Attribute("kind");
                    const char* mrid = m->Attribute("id");
                    if (!mk) continue;
                    if (std::strcmp(mk, "typedef") == 0) {
                        DocAlias al;
                        if (const auto* n = m->FirstChildElement("name"); n && n->GetText()) al.name = n->GetText();
                        al.cpp = cname + "::" + al.name;
                        std::string dummy_ref;
                        extract_type_and_ref(m->FirstChildElement("type"), al.target, dummy_ref);
                        al.description = extract_doc_text(m);
                        const auto* loc = m->FirstChildElement("location");
                        const fs::path fpath = resolve_loc_file(loc, file_map);
                        const int line = loc ? loc->IntAttribute("line", 0) : 0;
                        if (al.description.empty() && !fpath.empty() && line > 0)
                            al.description = cache.trailing_or_above_comment(fpath, line);
                        if (mrid) out.refid_to_cpp[mrid] = al.cpp;
                        out.aliases_by_cpp[al.cpp] = std::move(al);
                    } else if (std::strcmp(mk, "enum") == 0) {
                        DocEnum en = parse_enum_member(m, cname, cache, file_map);
                        if (mrid) out.refid_to_cpp[mrid] = en.cpp;
                        out.enums_by_cpp[en.cpp] = std::move(en);
                    }
                }
            }
            continue;
        }

        // struct or class
        ParsedStruct ps;
        ps.refid = rid;
        ps.cpp = cname;
        ps.kind = kind;
        const auto* loc = cdef->FirstChildElement("location");
        ps.file = resolve_loc_file(loc, file_map);
        ps.line = loc ? loc->IntAttribute("line", 0) : 0;
        ps.description = extract_doc_text(cdef);
        if (ps.description.empty() && !ps.file.empty() && ps.line > 0)
            ps.description = cache.trailing_or_above_comment(ps.file, ps.line);

        for (const auto* ic = cdef->FirstChildElement("innerclass"); ic; ic = ic->NextSiblingElement("innerclass")) {
            const char* prot = ic->Attribute("prot");
            if (prot && std::strcmp(prot, "public") != 0) continue;
            if (const char* irid = ic->Attribute("refid")) ps.inner_refs.emplace_back(irid);
        }

        for (const auto* sec = cdef->FirstChildElement("sectiondef"); sec;
             sec = sec->NextSiblingElement("sectiondef")) {
            const char* sk = sec->Attribute("kind");
            if (!sk) continue;
            if (std::strcmp(sk, "public-attrib") == 0) {
                for (const auto* m = sec->FirstChildElement("memberdef"); m; m = m->NextSiblingElement("memberdef")) {
                    if (const char* mk = m->Attribute("kind"); !mk || std::strcmp(mk, "variable") != 0) continue;
                    DocField f;
                    if (const auto* n = m->FirstChildElement("name"); n && n->GetText()) f.name = n->GetText();
                    std::string ref_id;
                    extract_type_and_ref(m->FirstChildElement("type"), f.cpp_type, ref_id);
                    f.ref_cpp = ref_id;  // resolved to C++ name in Pass 2
                    if (const auto* init = m->FirstChildElement("initializer"); init) {
                        std::string itxt;
                        collect_xml_text(init, itxt);
                        itxt = trim(itxt);
                        if (starts_with(itxt, "=")) itxt = trim(itxt.substr(1));
                        f.default_value = itxt;
                        f.has_default = !itxt.empty();
                    }
                    f.description = extract_doc_text(m);
                    const auto* mloc = m->FirstChildElement("location");
                    const fs::path mf = resolve_loc_file(mloc, file_map);
                    const int ml = mloc ? mloc->IntAttribute("line", 0) : 0;
                    if (f.description.empty() && !mf.empty() && ml > 0)
                        f.description = cache.trailing_or_above_comment(mf, ml);
                    ps.fields.push_back(std::move(f));
                }
            } else if (std::strcmp(sk, "public-type") == 0) {
                for (const auto* m = sec->FirstChildElement("memberdef"); m; m = m->NextSiblingElement("memberdef")) {
                    const char* mk = m->Attribute("kind");
                    const char* mrid = m->Attribute("id");
                    if (!mk) continue;
                    if (std::strcmp(mk, "enum") == 0) {
                        DocEnum en = parse_enum_member(m, cname, cache, file_map);
                        if (mrid) out.refid_to_cpp[mrid] = en.cpp;
                        ps.enums.push_back(std::move(en));
                    }
                }
            } else if (std::strcmp(sk, "public-func") == 0) {
                for (const auto* m = sec->FirstChildElement("memberdef"); m; m = m->NextSiblingElement("memberdef")) {
                    if (const char* mk = m->Attribute("kind"); !mk || std::strcmp(mk, "function") != 0) continue;
                    DocMethod dm;
                    if (const auto* n = m->FirstChildElement("name"); n && n->GetText()) dm.name = n->GetText();
                    if (starts_with(dm.name, "~") || dm.name == short_name_of(cname)) continue;
                    std::string dummy;
                    extract_type_and_ref(m->FirstChildElement("type"), dm.return_type, dummy);
                    std::string args;
                    if (const auto* a = m->FirstChildElement("argsstring"); a && a->GetText()) args = a->GetText();
                    dm.signature = dm.name + args;
                    dm.description = extract_doc_text(m);
                    const auto* mloc = m->FirstChildElement("location");
                    const fs::path mf = resolve_loc_file(mloc, file_map);
                    const int ml = mloc ? mloc->IntAttribute("line", 0) : 0;
                    if (dm.description.empty() && !mf.empty() && ml > 0)
                        dm.description = cache.trailing_or_above_comment(mf, ml);
                    ps.methods.push_back(std::move(dm));
                }
            }
        }
        out.structs_by_refid[rid] = ps;
        out.structs_by_cpp[cname] = std::move(ps);
    }

    // Pass 2: resolve refids in field.ref_cpp to qualified C++ names
    auto resolve_refs = [&](ParsedStruct& ps) {
        for (auto& f : ps.fields) {
            if (!f.ref_cpp.empty()) {
                const auto it = out.refid_to_cpp.find(f.ref_cpp);
                f.ref_cpp = (it != out.refid_to_cpp.end()) ? it->second : std::string();
            }
        }
    };
    for (auto& [_, ps] : out.structs_by_cpp) resolve_refs(ps);
    for (auto& [_, ps] : out.structs_by_refid) resolve_refs(ps);
    return true;
}

DocType build_nested_struct_type(const ParsedStruct& ps, const ParsedDoxygen& dox, const std::string& package,
                                 const std::string& header, int depth = 0) {
    DocType nt;
    nt.cpp = ps.cpp;
    nt.id = ps.cpp;
    nt.name = short_name_of(ps.cpp);
    nt.package = package;
    nt.kind = "type";
    nt.header = header;
    nt.description = ps.description;
    nt.fields = ps.fields;
    nt.nested_enums = ps.enums;
    nt.methods = ps.methods;
    if (depth < 4) {
        for (const auto& irid : ps.inner_refs) {
            const auto it = dox.structs_by_refid.find(irid);
            if (it != dox.structs_by_refid.end())
                nt.nested_types.push_back(build_nested_struct_type(it->second, dox, package, header, depth + 1));
        }
    }
    return nt;
}

std::vector<std::string> strings_of(const JsonVal& object, const char* key) {
    std::vector<std::string> out;
    if (const auto* arr = object.get(key); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& s : arr->arr)
            if (s.kind == JsonVal::Kind::str_v) out.push_back(s.s);
    return out;
}

// What the package's fw_manifest.json adds, when there is one: the types' wire types and views, the blocks, and the
// sub-graphs and trees it installs
void fuse_manifest_json(const fs::path& manifest_path, DocIndex& idx) {
    std::string text;
    if (!read_file_text(manifest_path, text)) return;
    JsonVal root;
    std::string err;
    JsonParser parser(text);
    if (!parser.parse(root, err) || root.kind != JsonVal::Kind::obj_v) return;

    std::map<std::string, std::size_t> by_id;
    for (std::size_t i = 0; i < idx.types.size(); ++i) by_id[idx.types[i].id] = i;

    if (const auto* mtypes = root.get("types"); mtypes && mtypes->kind == JsonVal::Kind::arr_v) {
        for (const auto& mt : mtypes->arr) {
            const std::string id = mt.str("name");
            const auto it = by_id.find(id);
            if (it == by_id.end()) continue;
            DocType& dt = idx.types[it->second];
            if (const std::string w = mt.str("wire"); !w.empty()) {
                dt.wire = w;
                dt.cross_box = true;
                if (dt.ros_package.empty()) dt.ros_package = ros_pkg_of_wire(w);
            }
            if (mt.get("stamped")) dt.stamped = mt.boolean("stamped", dt.stamped);
            if (const std::string v = mt.str("view"); !v.empty()) dt.view = v;
        }
    }

    for (const auto& s : strings_of(root, "subgraphs")) idx.subgraphs.push_back("pkg://" + idx.package + "/" + s);
    for (const auto& t : strings_of(root, "trees")) idx.trees.push_back("pkg://" + idx.package + "/" + t);

    // Extract blocks and build Used By reverse index
    std::map<std::string, std::set<std::string>> used_by;
    if (const auto* blocks = root.get("blocks"); blocks && blocks->kind == JsonVal::Kind::arr_v) {
        for (const auto& b : blocks->arr) {
            DocBlock db;
            db.name = b.str("name");
            db.package = idx.package;
            db.kind = b.str("kind");
            auto read_ports = [&](const char* key, std::vector<DocBlockPort>& dst) {
                if (const auto* arr = b.get(key); arr && arr->kind == JsonVal::Kind::arr_v) {
                    for (const auto& p : arr->arr) {
                        DocBlockPort bp;
                        bp.name = p.str("name");
                        bp.type = p.str("type");
                        bp.role = p.str("role");
                        if (!bp.type.empty()) used_by[bp.type].insert(db.name + "." + bp.name);
                        dst.push_back(std::move(bp));
                    }
                }
            };
            read_ports("inputs", db.inputs);
            read_ports("outputs", db.outputs);
            read_ports("resources", db.resources);
            read_ports("calls", db.calls);
            read_ports("serves", db.serves);
            idx.blocks.push_back(std::move(db));
        }
    }

    for (auto& dt : idx.types) {
        if (const auto it = used_by.find(dt.id); it != used_by.end())
            dt.used_by.assign(it->second.begin(), it->second.end());
    }
}

// ---- Recursive expansion helper (cycle-safe) ----

struct LookupTables {
    std::map<std::string, const DocType*> by_cpp;
    std::map<std::string, const DocType*> by_id;
    std::map<std::string, const DocAlias*> alias_by_cpp;
    std::map<std::string, const DocAlias*> alias_by_short;
    std::map<std::string, const DocEnum*> enum_by_cpp;

    void index_type(const DocType& t) {
        if (!t.cpp.empty()) by_cpp[t.cpp] = &t;
        if (!t.id.empty()) by_id[t.id] = &t;
        for (const auto& nt : t.nested_types) index_type(nt);
        for (const auto& en : t.nested_enums) enum_by_cpp[en.cpp] = &en;
    }

    explicit LookupTables(const DocIndex& idx) {
        for (const auto& t : idx.types) index_type(t);
        for (const auto& a : idx.aliases) {
            alias_by_cpp[a.cpp] = &a;
            alias_by_short[a.name] = &a;
        }
    }

    const DocType* resolve_field_type(const DocField& f, const std::string& owner_cpp) const {
        if (!f.ref_cpp.empty()) {
            if (const auto it = by_cpp.find(f.ref_cpp); it != by_cpp.end()) return it->second;
        }
        // Try extracting inner element type from std::vector<T> or std::array<T, N>
        std::string inner = f.cpp_type;
        if (starts_with(inner, "std::vector<") && inner.back() == '>') {
            inner = trim(inner.substr(12, inner.size() - 13));
        } else if (starts_with(inner, "std::array<") && inner.back() == '>') {
            const auto comma = inner.find(',');
            if (comma != std::string::npos) inner = trim(inner.substr(11, comma - 11));
        }
        if (const auto it = by_cpp.find(inner); it != by_cpp.end()) return it->second;
        // Try within same namespace or enclosing struct
        if (!owner_cpp.empty()) {
            if (const auto it = by_cpp.find(owner_cpp + "::" + inner); it != by_cpp.end()) return it->second;
            const auto ns = owner_cpp.find("::");
            if (ns != std::string::npos) {
                const std::string qual = owner_cpp.substr(0, ns) + "::" + inner;
                if (const auto it = by_cpp.find(qual); it != by_cpp.end()) return it->second;
            }
        }
        return nullptr;
    }

    std::string resolve_alias(const std::string& cpp_type, const std::string& ref_cpp) const {
        if (!ref_cpp.empty()) {
            if (const auto it = alias_by_cpp.find(ref_cpp); it != alias_by_cpp.end()) return it->second->target;
        }
        if (const auto it = alias_by_cpp.find(cpp_type); it != alias_by_cpp.end()) return it->second->target;
        if (const auto it = alias_by_short.find(cpp_type); it != alias_by_short.end()) return it->second->target;
        return {};
    }
};

void expand_fields_recursive(const LookupTables& lut, const DocType& t, int indent, std::set<std::string>& visiting,
                             std::ostringstream& out) {
    const std::string pad(static_cast<std::size_t>(indent) * 2, ' ');
    for (const auto& f : t.fields) {
        out << pad << f.cpp_type << " " << f.name;
        if (f.has_default && !f.default_value.empty()) out << " = " << f.default_value;
        const std::string alias_target = lut.resolve_alias(f.cpp_type, f.ref_cpp);
        std::string note;
        if (!alias_target.empty()) note = "alias of " + alias_target;
        if (!f.unit.empty()) note += (note.empty() ? "" : "; ") + ("unit: " + f.unit);
        if (f.has_range) note += (note.empty() ? "" : "; ") + ("range: [" + f.range_min + ", " + f.range_max + "]");
        if (!f.description.empty()) note += (note.empty() ? "" : "; ") + f.description;
        if (!note.empty()) out << "  # " << note;
        out << "\n";

        if (const DocType* nested = lut.resolve_field_type(f, t.cpp)) {
            if (!nested->fields.empty() && visiting.find(nested->cpp) == visiting.end() && indent < 6) {
                visiting.insert(nested->cpp);
                expand_fields_recursive(lut, *nested, indent + 1, visiting, out);
                visiting.erase(nested->cpp);
            }
        }
    }
}

void write_field_json(const DocField& f, std::ostringstream& out) {
    out << "{\"name\":" << json_escape(f.name) << ",\"cpp_type\":" << json_escape(f.cpp_type)
        << ",\"default\":" << (f.has_default ? json_escape(f.default_value) : "null")
        << ",\"ref_cpp\":" << (f.ref_cpp.empty() ? "null" : json_escape(f.ref_cpp))
        << ",\"description\":" << json_escape(f.description)
        << ",\"unit\":" << (f.unit.empty() ? "null" : json_escape(f.unit)) << ",\"range\":"
        << (f.has_range ? ("[" + json_escape(f.range_min) + "," + json_escape(f.range_max) + "]") : "null")
        << ",\"key\":" << (f.key.empty() ? "null" : json_escape(f.key))
        << ",\"group\":" << (f.group.empty() ? "null" : json_escape(f.group))
        << ",\"persist\":" << (f.persist.empty() ? "null" : json_escape(f.persist))
        << ",\"apply_immediate\":" << (f.apply_immediate ? "true" : "false") << "}";
}

void write_enum_json(const DocEnum& en, std::ostringstream& out) {
    out << "{\"name\":" << json_escape(en.name) << ",\"cpp\":" << json_escape(en.cpp)
        << ",\"underlying_type\":" << json_escape(en.underlying_type)
        << ",\"strong\":" << (en.strong ? "true" : "false") << ",\"description\":" << json_escape(en.description)
        << ",\"values\":[";
    for (std::size_t i = 0; i < en.values.size(); ++i) {
        if (i) out << ",";
        out << "{\"name\":" << json_escape(en.values[i].name) << ",\"value\":" << json_escape(en.values[i].value)
            << ",\"description\":" << json_escape(en.values[i].description) << "}";
    }
    out << "]}";
}

void write_type_json(const DocType& t, std::ostringstream& out) {
    out << "{\"id\":" << json_escape(t.id) << ",\"name\":" << json_escape(t.name)
        << ",\"package\":" << json_escape(t.package) << ",\"group\":" << json_escape(t.group)
        << ",\"kind\":" << json_escape(t.kind) << ",\"cpp\":" << json_escape(t.cpp)
        << ",\"header\":" << (t.header.empty() ? "null" : json_escape(t.header))
        << ",\"cmake_target\":" << (t.cmake_target.empty() ? "null" : json_escape(t.cmake_target))
        << ",\"ros_package\":" << (t.ros_package.empty() ? "null" : json_escape(t.ros_package))
        << ",\"wire\":" << (t.wire.empty() ? "null" : json_escape(t.wire))
        << ",\"view\":" << (t.view.empty() ? "null" : json_escape(t.view))
        << ",\"stamped\":" << (t.stamped ? "true" : "false") << ",\"cross_box\":" << (t.cross_box ? "true" : "false")
        << ",\"cow\":" << (t.cow ? "true" : "false") << ",\"tile\":" << (t.tile ? "true" : "false")
        << ",\"description\":" << json_escape(t.description) << ",\"fields\":[";
    for (std::size_t i = 0; i < t.fields.size(); ++i) {
        if (i) out << ",";
        write_field_json(t.fields[i], out);
    }
    out << "],\"nested_enums\":[";
    for (std::size_t i = 0; i < t.nested_enums.size(); ++i) {
        if (i) out << ",";
        write_enum_json(t.nested_enums[i], out);
    }
    out << "],\"nested_types\":[";
    for (std::size_t i = 0; i < t.nested_types.size(); ++i) {
        if (i) out << ",";
        write_type_json(t.nested_types[i], out);
    }
    out << "],\"methods\":[";
    for (std::size_t i = 0; i < t.methods.size(); ++i) {
        if (i) out << ",";
        out << "{\"name\":" << json_escape(t.methods[i].name)
            << ",\"signature\":" << json_escape(t.methods[i].signature)
            << ",\"return_type\":" << json_escape(t.methods[i].return_type)
            << ",\"description\":" << json_escape(t.methods[i].description) << "}";
    }
    out << "],\"param_groups\":[";
    for (std::size_t i = 0; i < t.param_groups.size(); ++i) {
        if (i) out << ",";
        out << "{\"name\":" << json_escape(t.param_groups[i].name)
            << ",\"persist\":" << json_escape(t.param_groups[i].persist)
            << ",\"apply_immediate\":" << (t.param_groups[i].apply_immediate ? "true" : "false") << "}";
    }
    out << "],\"enum_values\":[";
    for (std::size_t i = 0; i < t.enum_values.size(); ++i) {
        if (i) out << ",";
        out << "{\"name\":" << json_escape(t.enum_values[i].name)
            << ",\"value\":" << json_escape(t.enum_values[i].value)
            << ",\"description\":" << json_escape(t.enum_values[i].description) << "}";
    }
    out << "],\"used_by\":[";
    for (std::size_t i = 0; i < t.used_by.size(); ++i) {
        if (i) out << ",";
        out << json_escape(t.used_by[i]);
    }
    out << "]}";
}

DocField field_from_json(const JsonVal& j) {
    DocField f;
    f.name = j.str("name");
    f.cpp_type = j.str("cpp_type");
    if (const auto* d = j.get("default"); d && d->kind == JsonVal::Kind::str_v) {
        f.has_default = true;
        f.default_value = d->s;
    }
    f.ref_cpp = j.str("ref_cpp");
    f.description = j.str("description");
    f.unit = j.str("unit");
    if (const auto* r = j.get("range"); r && r->kind == JsonVal::Kind::arr_v && r->arr.size() >= 2) {
        f.has_range = true;
        if (r->arr[0].kind == JsonVal::Kind::str_v) f.range_min = r->arr[0].s;
        if (r->arr[1].kind == JsonVal::Kind::str_v) f.range_max = r->arr[1].s;
    }
    f.key = j.str("key");
    f.group = j.str("group");
    f.persist = j.str("persist");
    f.apply_immediate = j.boolean("apply_immediate");
    return f;
}

DocEnum enum_from_json(const JsonVal& j) {
    DocEnum en;
    en.name = j.str("name");
    en.cpp = j.str("cpp");
    en.underlying_type = j.str("underlying_type");
    en.strong = j.boolean("strong", true);
    en.description = j.str("description");
    if (const auto* arr = j.get("values"); arr && arr->kind == JsonVal::Kind::arr_v) {
        for (const auto& v : arr->arr) en.values.push_back({v.str("name"), v.str("value"), v.str("description")});
    }
    return en;
}

DocType type_from_json(const JsonVal& j) {
    DocType t;
    t.id = j.str("id");
    t.name = j.str("name");
    t.package = j.str("package");
    t.group = j.str("group");
    t.kind = j.str("kind");
    t.cpp = j.str("cpp");
    t.header = j.str("header");
    t.cmake_target = j.str("cmake_target");
    t.ros_package = j.str("ros_package");
    t.wire = j.str("wire");
    t.view = j.str("view");
    t.stamped = j.boolean("stamped");
    t.cross_box = j.boolean("cross_box");
    t.cow = j.boolean("cow");
    t.tile = j.boolean("tile");
    t.description = j.str("description");
    if (const auto* arr = j.get("fields"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& f : arr->arr) t.fields.push_back(field_from_json(f));
    if (const auto* arr = j.get("nested_enums"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& e : arr->arr) t.nested_enums.push_back(enum_from_json(e));
    if (const auto* arr = j.get("nested_types"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& nt : arr->arr) t.nested_types.push_back(type_from_json(nt));
    if (const auto* arr = j.get("methods"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& m : arr->arr)
            t.methods.push_back({m.str("name"), m.str("signature"), m.str("return_type"), m.str("description")});
    if (const auto* arr = j.get("param_groups"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& g : arr->arr)
            t.param_groups.push_back({g.str("name"), g.str("persist", "ask"), g.boolean("apply_immediate")});
    if (const auto* arr = j.get("enum_values"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& v : arr->arr) t.enum_values.push_back({v.str("name"), v.str("value"), v.str("description")});
    if (const auto* arr = j.get("used_by"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& u : arr->arr)
            if (u.kind == JsonVal::Kind::str_v) t.used_by.push_back(u.s);
    return t;
}

bool is_header_ext(const fs::path& p) {
    const std::string ext = p.extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

}  // namespace

// ---- Public API ----

std::optional<std::string> probe_doxygen(const std::string& doxygen_bin) {
    const auto res = run_process({default_doxygen(doxygen_bin), "--version"});
    if (res.exit_code != 0) return std::nullopt;
    return trim(res.out);
}

std::string type_slug(const std::string& id) {
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') out += c;
        else if (c == '/' || c == ':') {
            if (out.empty() || out.back() != '_') out += '_';
        }
    }
    return out.empty() ? std::string("type") : out;
}

bool write_if_changed(const fs::path& path, const std::string& content, std::string& error) {
    std::string existing;
    if (read_file_text(path, existing) && existing == content) return true;
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "fw_doc_engine: cannot write " + path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) {
        error = "fw_doc_engine: write failed for " + path.string();
        return false;
    }
    return true;
}

bool build_doc_index(const BuildOptions& opts, DocIndex& out, std::string& error) {
    out = DocIndex{};
    out.schema_version = 1;
    out.package = opts.package;
    out.version = opts.version;
    out.fw_version = opts.fw_version;

    // 1. Add built-in primitive types when requested
    if (opts.add_fw_primitives) {
        static const std::vector<std::tuple<const char*, const char*, const char*, const char*>> prims = {
            {"fw/bool", "bool", "bool", "Built-in boolean primitive (in-process port type)."},
            {"fw/int32", "int32", "std::int32_t", "Built-in 32-bit signed integer primitive (in-process port type)."},
            {"fw/int64", "int64", "std::int64_t", "Built-in 64-bit signed integer primitive (in-process port type)."},
            {"fw/float32", "float32", "float",
             "Built-in 32-bit IEEE 754 floating-point primitive (in-process port type)."},
            {"fw/float64", "float64", "double",
             "Built-in 64-bit IEEE 754 floating-point primitive (in-process port type)."},
            {"fw/string", "string", "std::string", "Built-in UTF-8 string primitive (in-process port type)."},
        };
        for (const auto& [id, name, cpp, desc] : prims) {
            DocType t;
            t.id = id;
            t.name = name;
            t.package = "fw";
            t.group = "primitive";
            t.kind = "primitive";
            t.cpp = cpp;
            t.header = "fw/fw.hpp";
            t.cmake_target = "fw::core";
            t.description = desc;
            out.types.push_back(std::move(t));
        }
    }

    // 2. Scan registration macros in all input headers
    std::vector<RegEntry> regs;
    std::set<std::string> cow_types, tile_types;
    std::vector<fs::path> doxygen_inputs;
    std::set<std::string> seen_inputs;
    for (const auto& h : opts.headers) {
        scan_header_registrations(h, regs, cow_types, tile_types);
        const std::string key = h.abs_path.lexically_normal().string();
        if (seen_inputs.insert(key).second) doxygen_inputs.push_back(h.abs_path);
    }
    for (const auto& s : opts.support_headers) {
        const std::string key = s.lexically_normal().string();
        if (seen_inputs.insert(key).second) doxygen_inputs.push_back(s);
    }

    // 3. Run Doxygen XML and parse all structs, classes, enums, typedefs
    ParsedDoxygen dox;
    SourceCache cache;
    if (!doxygen_inputs.empty()) {
        if (!run_doxygen_and_parse(doxygen_inputs, opts.predefined_macros, opts.doxygen_bin, dox, cache, error))
            return false;
    }

    // Collect namespace aliases from input headers
    std::map<std::string, std::string> abs_to_rel;
    for (const auto& h : opts.headers) abs_to_rel[h.abs_path.lexically_normal().string()] = h.rel_header;
    for (auto& [_, al] : dox.aliases_by_cpp) {
        if (starts_with(al.cpp, "fw::detail::")) continue;
        out.aliases.push_back(al);
    }

    // 4. Fuse registration macros + Doxygen XML structs/enums
    std::set<std::string> emitted_cpp;
    for (const auto& reg : regs) {
        DocType dt;
        dt.id = reg.id;
        dt.cpp = reg.cpp;
        dt.name = short_name_of(reg.id);
        dt.package = opts.package;
        dt.group = reg.group;
        dt.header = reg.rel_header;
        dt.wire = reg.wire;
        dt.view = reg.view;
        dt.stamped = reg.stamped;
        dt.cross_box = !dt.wire.empty();
        dt.ros_package = ros_pkg_of_wire(dt.wire);
        dt.cow = (cow_types.count(dt.cpp) > 0 || cow_types.count(dt.name) > 0);
        dt.tile = (tile_types.count(dt.cpp) > 0 || tile_types.count(dt.name) > 0);

        if (reg.macro == "FW_ROS_MESSAGE" || reg.macro == "FW_ROS_STAMPED_MESSAGE" || reg.macro == "FW_DETAIL_BT_MSG") {
            dt.kind = "message";
        } else if (reg.macro == "FW_PARAMS") {
            dt.kind = "params";
        } else if (reg.macro == "FW_HARDWARE") {
            dt.kind = "hardware";
        } else if (reg.macro == "FW_ENUM") {
            dt.kind = "enum";
        } else {
            if (dt.id == "fw/Image") {
                dt.kind = "message";
                dt.stamped = true;  // sensor_msgs/msg/Image carries header.stamp in envelope
            } else if (dt.id == "fw/File" || dt.id == "fw/TfBuffer") {
                dt.kind = "resource";
            } else {
                dt.kind = "type";
            }
        }

        // Determine CMake target guidance
        if (opts.package == "fw") {
            if (dt.id == "fw/Image") dt.cmake_target = "fw::ros fw::image";
            else if (starts_with(dt.header, "fw/ros/")) dt.cmake_target = "fw::ros";
            else dt.cmake_target = "fw::core";
        } else if (!opts.package.empty()) {
            dt.cmake_target = opts.package + "::types";
        }

        // Attach Doxygen parsed structure
        if (dt.kind == "enum") {
            if (const auto it = dox.enums_by_cpp.find(dt.cpp); it != dox.enums_by_cpp.end()) {
                dt.description = it->second.description;
                dt.enum_values = it->second.values;
            } else {
                for (const auto& n : reg.enum_names) dt.enum_values.push_back({n, "", ""});
            }
        } else if (const auto it = dox.structs_by_cpp.find(dt.cpp); it != dox.structs_by_cpp.end()) {
            const ParsedStruct& ps = it->second;
            dt.description = ps.description;
            dt.fields = ps.fields;
            dt.nested_enums = ps.enums;
            dt.methods = ps.methods;
            for (const auto& irid : ps.inner_refs) {
                const auto nit = dox.structs_by_refid.find(irid);
                if (nit != dox.structs_by_refid.end())
                    dt.nested_types.push_back(build_nested_struct_type(nit->second, dox, dt.package, dt.header));
            }
        }

        // Apply FW_PARAMS / FW_HARDWARE field metadata
        if (!reg.param_groups.empty()) dt.param_groups = reg.param_groups;
        if (!reg.param_fields.empty()) {
            std::map<std::string, std::size_t> fidx;
            for (std::size_t i = 0; i < dt.fields.size(); ++i) fidx[dt.fields[i].name] = i;
            for (const auto& pf : reg.param_fields) {
                if (const auto it = fidx.find(pf.name); it != fidx.end()) {
                    DocField& df = dt.fields[it->second];
                    if (!pf.unit.empty()) df.unit = pf.unit;
                    if (pf.has_range) {
                        df.has_range = true;
                        df.range_min = pf.range_min;
                        df.range_max = pf.range_max;
                    }
                    if (pf.has_default) {
                        df.has_default = true;
                        df.default_value = pf.default_val;
                    }
                    if (!pf.desc.empty()) df.description = pf.desc;
                    if (!pf.key.empty()) df.key = pf.key;
                    if (!pf.group.empty()) df.group = pf.group;
                    if (!pf.persist.empty()) df.persist = pf.persist;
                    df.apply_immediate = pf.apply_immediate;
                } else {
                    DocField df;
                    df.name = pf.name;
                    df.unit = pf.unit;
                    df.has_range = pf.has_range;
                    df.range_min = pf.range_min;
                    df.range_max = pf.range_max;
                    df.has_default = pf.has_default;
                    df.default_value = pf.default_val;
                    df.description = pf.desc;
                    df.key = pf.key;
                    df.group = pf.group;
                    df.persist = pf.persist;
                    df.apply_immediate = pf.apply_immediate;
                    dt.fields.push_back(std::move(df));
                }
            }
        }

        if (dt.description.empty()) {
            // Fall back to file-level header comment for context (only when struct had no comment)
            cache.lines(reg.abs_path);
            const auto fit = cache.file_header_doc.find(reg.abs_path.lexically_normal().string());
            if (fit != cache.file_header_doc.end() && !fit->second.empty()) dt.description = fit->second;
        }

        emitted_cpp.insert(dt.cpp);
        out.types.push_back(std::move(dt));
    }

    // 5. Detect unregistered service structs (paired Request/Response) & optionally unregistered structs
    std::set<std::string> nested_refids;
    for (const auto& [_, ps] : dox.structs_by_cpp)
        for (const auto& irid : ps.inner_refs) nested_refids.insert(irid);

    for (const auto& h : opts.headers) {
        const std::string hnorm = h.abs_path.lexically_normal().string();
        for (const auto& [cpp, ps] : dox.structs_by_cpp) {
            if (emitted_cpp.count(cpp) || nested_refids.count(ps.refid)) continue;
            if (ps.file.lexically_normal().string() != hnorm) continue;
            bool has_req = false, has_resp = false;
            for (const auto& irid : ps.inner_refs) {
                const auto nit = dox.structs_by_refid.find(irid);
                if (nit == dox.structs_by_refid.end()) continue;
                const std::string sn = short_name_of(nit->second.cpp);
                if (sn == "Request") has_req = true;
                if (sn == "Response") has_resp = true;
            }
            if (!(has_req && has_resp) && !h.include_unregistered) continue;

            DocType dt;
            dt.id = cpp;
            dt.cpp = cpp;
            dt.name = short_name_of(cpp);
            dt.package = opts.package;
            dt.group = h.group;
            dt.kind = (has_req && has_resp) ? "service" : "type";
            dt.header = h.rel_header;
            if (!opts.package.empty() && opts.package != "fw") dt.cmake_target = opts.package + "::types";
            dt.description = ps.description;
            dt.fields = ps.fields;
            dt.nested_enums = ps.enums;
            dt.methods = ps.methods;
            dt.cow = (cow_types.count(dt.cpp) > 0 || cow_types.count(dt.name) > 0);
            dt.tile = (tile_types.count(dt.cpp) > 0 || tile_types.count(dt.name) > 0);
            for (const auto& irid : ps.inner_refs) {
                const auto nit = dox.structs_by_refid.find(irid);
                if (nit != dox.structs_by_refid.end())
                    dt.nested_types.push_back(build_nested_struct_type(nit->second, dox, dt.package, dt.header));
            }
            emitted_cpp.insert(cpp);
            out.types.push_back(std::move(dt));
        }
    }

    // 6. Optional manifest fusion (semantic truth + Used By)
    if (opts.manifest_json && fs::exists(*opts.manifest_json)) fuse_manifest_json(*opts.manifest_json, out);

    return true;
}

bool build_builtin_doc_index(const fs::path& include_dir, const std::string& fw_version, DocIndex& out,
                             std::string& error, const std::string& doxygen_bin) {
    BuildOptions opts;
    opts.package = "fw";
    opts.version = fw_version;
    opts.fw_version = fw_version;
    opts.add_fw_primitives = true;
    opts.doxygen_bin = doxygen_bin;

    // Discover all fw/ros/msgs/*.hpp automatically (SSOT: adding a new msgs/<pkg>.hpp needs zero code changes!)
    // Preserve canonical ordering: std, geometry, sensor, nav, image, then any additional headers alphabetically.
    const fs::path msgs_dir = include_dir / "fw" / "ros" / "msgs";
    std::vector<fs::path> msg_files;
    std::error_code ec;
    if (fs::is_directory(msgs_dir, ec)) {
        for (const auto& e : fs::directory_iterator(msgs_dir, ec)) {
            if (!e.is_regular_file(ec) || !is_header_ext(e.path())) continue;
            const std::string stem = e.path().stem().string();
            if (stem == "all" || stem == "detail") continue;
            msg_files.push_back(e.path());
        }
    }
    auto rank = [](const fs::path& p) {
        const std::string s = p.stem().string();
        if (s == "std") return 0;
        if (s == "geometry") return 1;
        if (s == "sensor") return 2;
        if (s == "nav") return 3;
        if (s == "image") return 4;
        return 5;
    };
    std::sort(msg_files.begin(), msg_files.end(), [&](const fs::path& a, const fs::path& b) {
        const int ra = rank(a), rb = rank(b);
        return ra != rb ? ra < rb : a.filename().string() < b.filename().string();
    });

    for (const auto& p : msg_files) {
        opts.headers.push_back({p, "fw/ros/msgs/" + p.filename().string(), p.stem().string(), false});
    }

    // Core built-in fw types
    const std::vector<std::pair<std::string, std::string>> core_headers = {
        {"fw/bt_msgs.hpp", "bt"},
        {"fw/file.hpp", "resource"},
        {"fw/write_file.hpp", "core"},
        {"fw/ros/tf.hpp", "ros"},
    };
    for (const auto& [rel, grp] : core_headers) {
        const fs::path p = include_dir / rel;
        if (fs::is_regular_file(p, ec)) opts.headers.push_back({p, rel, grp, false});
    }

    // Support headers so nested references like fw::Time and fw::bt::Status resolve cleanly in Doxygen XML
    for (const char* sup : {"fw/time.hpp", "fw/bt.hpp"}) {
        const fs::path p = include_dir / sup;
        if (fs::is_regular_file(p, ec)) opts.support_headers.push_back(p);
    }

    return build_doc_index(opts, out, error);
}

bool build_project_doc_index(const fs::path& project_root, const std::string& package_name, const std::string& version,
                             const std::string& fw_version, const std::optional<fs::path>& manifest_json, DocIndex& out,
                             std::string& error, const std::string& doxygen_bin) {
    BuildOptions opts;
    opts.package = package_name;
    opts.version = version;
    opts.fw_version = fw_version;
    opts.manifest_json = manifest_json;
    opts.doxygen_bin = doxygen_bin;

    std::error_code ec;
    for (const char* dir : {"types", "params"}) {
        const fs::path d = project_root / dir;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> found;
        for (const auto& e : fs::recursive_directory_iterator(d, ec)) {
            if (e.is_regular_file(ec) && is_header_ext(e.path())) found.push_back(e.path());
        }
        std::sort(found.begin(), found.end());
        for (const auto& p : found) {
            const std::string rel = fs::relative(p, project_root, ec).generic_string();
            opts.headers.push_back({p, rel, dir, false});
        }
    }
    return build_doc_index(opts, out, error);
}

// ---- JSON serialization & loading ----

std::string to_json(const DocIndex& idx) {
    std::ostringstream out;
    out << "{\"fw_docs\":" << idx.schema_version << ",\"package\":" << json_escape(idx.package)
        << ",\"version\":" << json_escape(idx.version) << ",\"fw_version\":" << json_escape(idx.fw_version)
        << ",\"types\":[";
    for (std::size_t i = 0; i < idx.types.size(); ++i) {
        out << (i ? ",\n" : "\n");
        write_type_json(idx.types[i], out);
    }
    out << "\n],\"aliases\":[";
    for (std::size_t i = 0; i < idx.aliases.size(); ++i) {
        out << (i ? ",\n" : "\n") << "{\"name\":" << json_escape(idx.aliases[i].name)
            << ",\"cpp\":" << json_escape(idx.aliases[i].cpp) << ",\"target\":" << json_escape(idx.aliases[i].target)
            << ",\"description\":" << json_escape(idx.aliases[i].description) << "}";
    }
    out << "\n],\"blocks\":[";
    for (std::size_t i = 0; i < idx.blocks.size(); ++i) {
        const auto& b = idx.blocks[i];
        out << (i ? ",\n" : "\n") << "{\"name\":" << json_escape(b.name) << ",\"package\":" << json_escape(b.package)
            << ",\"kind\":" << json_escape(b.kind) << ",\"description\":" << json_escape(b.description);
        auto write_ps = [&](const char* k, const std::vector<DocBlockPort>& ps) {
            out << ",\"" << k << "\":[";
            for (std::size_t j = 0; j < ps.size(); ++j) {
                if (j) out << ",";
                out << "{\"name\":" << json_escape(ps[j].name) << ",\"type\":" << json_escape(ps[j].type)
                    << ",\"role\":" << json_escape(ps[j].role) << "}";
            }
            out << "]";
        };
        write_ps("inputs", b.inputs);
        write_ps("outputs", b.outputs);
        write_ps("resources", b.resources);
        write_ps("calls", b.calls);
        write_ps("serves", b.serves);
        out << "}";
    }
    out << "\n]";
    auto write_names = [&](const char* key, const std::vector<std::string>& names) {
        out << ",\"" << key << "\":[";
        for (std::size_t i = 0; i < names.size(); ++i) out << (i ? "," : "") << json_escape(names[i]);
        out << "]";
    };
    write_names("subgraphs", idx.subgraphs);
    write_names("trees", idx.trees);
    out << "}\n";
    return out.str();
}

bool parse_index_json(const std::string& json_text, DocIndex& out, std::string& error) {
    JsonVal root;
    JsonParser parser(json_text);
    if (!parser.parse(root, error)) return false;
    if (root.kind != JsonVal::Kind::obj_v) {
        error = "docs_index.json root must be a JSON object";
        return false;
    }
    out = DocIndex{};
    out.schema_version = root.integer("fw_docs", 1);
    out.package = root.str("package");
    out.version = root.str("version");
    out.fw_version = root.str("fw_version");
    if (const auto* arr = root.get("types"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& t : arr->arr) out.types.push_back(type_from_json(t));
    if (const auto* arr = root.get("aliases"); arr && arr->kind == JsonVal::Kind::arr_v)
        for (const auto& a : arr->arr)
            out.aliases.push_back({a.str("name"), a.str("cpp"), a.str("target"), "", a.str("description")});
    if (const auto* arr = root.get("blocks"); arr && arr->kind == JsonVal::Kind::arr_v) {
        for (const auto& b : arr->arr) {
            DocBlock db;
            db.name = b.str("name");
            db.package = b.str("package");
            db.kind = b.str("kind");
            db.description = b.str("description");
            auto rp = [&](const char* k, std::vector<DocBlockPort>& dst) {
                if (const auto* pa = b.get(k); pa && pa->kind == JsonVal::Kind::arr_v)
                    for (const auto& p : pa->arr) dst.push_back({p.str("name"), p.str("type"), p.str("role")});
            };
            rp("inputs", db.inputs);
            rp("outputs", db.outputs);
            rp("resources", db.resources);
            rp("calls", db.calls);
            rp("serves", db.serves);
            out.blocks.push_back(std::move(db));
        }
    }
    out.subgraphs = strings_of(root, "subgraphs");
    out.trees = strings_of(root, "trees");
    return true;
}

bool load_index_file(const fs::path& path, DocIndex& out, std::string& error) {
    std::string txt;
    if (!read_file_text(path, txt)) {
        error = "cannot read " + path.string();
        return false;
    }
    return parse_index_json(txt, out, error);
}

// ---- SSOT builtin_types.inc generator ----

bool write_builtin_types_inc(const DocIndex& idx, const fs::path& out_path, std::string& error) {
    // Group all fw/ros/msgs/<header>.hpp messages in declaration order
    struct MsgGroup {
        std::string header_stem;
        std::string ros_package;
        std::vector<std::string> names;
    };
    std::vector<MsgGroup> groups;
    std::map<std::string, std::size_t> by_stem;

    for (const auto& t : idx.types) {
        if (!starts_with(t.header, "fw/ros/msgs/") || t.ros_package.empty()) continue;
        const std::string stem = fs::path(t.header).stem().string();
        auto it = by_stem.find(stem);
        if (it == by_stem.end()) {
            by_stem[stem] = groups.size();
            groups.push_back({stem, t.ros_package, {t.name}});
        } else {
            groups[it->second].names.push_back(t.name);
        }
    }

    std::ostringstream out;
    out << "// Auto-generated by fw_docgen from include/fw/ros/msgs/*.hpp. Do not edit by hand.\n";
    for (const auto& g : groups) {
        out << "{" << json_escape(g.header_stem) << ", " << json_escape(g.ros_package) << ", {";
        for (std::size_t i = 0; i < g.names.size(); ++i) {
            if (i) out << ", ";
            out << json_escape(g.names[i]);
        }
        out << "}},\n";
    }
    return write_if_changed(out_path, out.str(), error);
}

// ---- Lookup & ROS Message Wiki Formatters ----

const DocType* find_type(const DocIndex& idx, const std::string& query) {
    for (const auto& t : idx.types)
        if (t.id == query) return &t;
    for (const auto& t : idx.types)
        if (t.cpp == query) return &t;
    // Match by short name (case-sensitive first, then case-insensitive)
    for (const auto& t : idx.types)
        if (t.name == query) return &t;
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string ql = lower(query);
    for (const auto& t : idx.types)
        if (lower(t.id) == ql || lower(t.name) == ql || lower(t.cpp) == ql) return &t;
    return nullptr;
}

std::string format_compact_definition(const DocIndex& idx, const DocType& t, bool markdown_links) {
    LookupTables lut(idx);
    std::ostringstream out;
    if (t.kind == "enum") {
        out << "enum class " << t.cpp << " {\n";
        for (const auto& v : t.enum_values) {
            out << "  " << v.name;
            if (!v.value.empty()) out << " = " << v.value;
            if (!v.description.empty()) out << "  # " << v.description;
            out << "\n";
        }
        out << "}\n";
        return out.str();
    }
    if (t.kind == "service") {
        for (const auto& nt : t.nested_types) {
            out << "# " << nt.name << "\n";
            for (const auto& f : nt.fields) {
                out << f.cpp_type << " " << f.name;
                if (f.has_default && !f.default_value.empty()) out << " = " << f.default_value;
                out << "\n";
            }
            out << "---\n";
        }
        return out.str();
    }
    if (t.fields.empty() && !t.methods.empty()) {
        out << "# Handle class (" << t.cpp << ")\n";
        for (const auto& m : t.methods) out << m.return_type << " " << m.signature << "\n";
        return out.str();
    }
    if (t.fields.empty()) {
        out << "# (empty payload)\n";
        return out.str();
    }
    for (const auto& f : t.fields) {
        std::string tdisplay = f.cpp_type;
        if (markdown_links) {
            if (const DocType* ref = lut.resolve_field_type(f, t.cpp)) {
                if (find_type(idx, ref->id)) tdisplay = "[" + f.cpp_type + "](" + type_slug(ref->id) + ".md)";
            }
        }
        out << tdisplay << " " << f.name;
        if (f.has_default && !f.default_value.empty()) out << " = " << f.default_value;
        std::string note;
        if (!f.unit.empty()) note = "unit: " + f.unit;
        if (f.has_range) note += (note.empty() ? "" : "; ") + ("range: [" + f.range_min + ", " + f.range_max + "]");
        if (!f.description.empty()) note += (note.empty() ? "" : "; ") + f.description;
        if (!note.empty()) out << "  # " << note;
        out << "\n";
    }
    return out.str();
}

std::string format_expanded_definition(const DocIndex& idx, const DocType& t) {
    if (t.kind == "enum" || t.kind == "service" || t.fields.empty()) return format_compact_definition(idx, t, false);
    LookupTables lut(idx);
    std::ostringstream out;
    std::set<std::string> visiting;
    if (!t.cpp.empty()) visiting.insert(t.cpp);
    expand_fields_recursive(lut, t, 0, visiting, out);
    return out.str();
}

std::string format_type_text(const DocIndex& idx, const DocType& t, bool expand) {
    std::ostringstream out;
    out << t.id << " (" << t.kind << ", package: " << t.package << ")\n";
    if (!t.description.empty()) out << "  " << t.description << "\n";
    out << "  C++:       " << t.cpp << "\n";
    if (!t.header.empty()) out << "  Header:    #include \"" << t.header << "\"\n";
    if (!t.cmake_target.empty()) out << "  CMake:     " << t.cmake_target;
    if (!t.ros_package.empty() && t.ros_package != "fw_msgs") out << " ${" << t.ros_package << "_TARGETS}";
    if (!t.cmake_target.empty()) out << "\n";
    if (!t.wire.empty()) {
        out << "  ROS Wire:  " << t.wire << (t.stamped ? " (stamped: timestamp lives in envelope)" : "") << "\n";
    } else if (!t.view.empty()) {
        out << "  Cross-Box: in-process only (tap VIEW: " << t.view << ")\n";
    } else {
        out << "  Cross-Box: in-process only\n";
    }
    if (t.cow) out << "  COW:       yes (FW_COW_TYPE)\n";
    if (t.tile) out << "  Tile:      yes (FW_TILE_TYPE)\n";

    out << "\n" << (expand ? "Expanded Definition:\n" : "Compact Definition:\n");
    const std::string def = expand ? format_expanded_definition(idx, t) : format_compact_definition(idx, t, false);
    std::istringstream ls(def);
    for (std::string l; std::getline(ls, l);) out << "  " << l << "\n";

    if (!t.nested_enums.empty()) {
        out << "\nNested Enums:\n";
        for (const auto& en : t.nested_enums) {
            out << "  " << en.name << (en.underlying_type.empty() ? "" : (" : " + en.underlying_type)) << "\n";
            for (const auto& v : en.values) {
                out << "    " << v.name << (v.value.empty() ? "" : (" = " + v.value));
                if (!v.description.empty()) out << "  # " << v.description;
                out << "\n";
            }
        }
    }
    if (!t.used_by.empty()) {
        out << "\nUsed By:\n";
        for (const auto& u : t.used_by) out << "  - " << u << "\n";
    }
    return out.str();
}

std::string format_type_json(const DocIndex& idx, const DocType& t, bool expand) {
    std::ostringstream out;
    out << "{\"fw_docs\":1,\"type\":";
    write_type_json(t, out);
    out << ",\"compact\":" << json_escape(format_compact_definition(idx, t, false));
    if (expand) out << ",\"expanded\":" << json_escape(format_expanded_definition(idx, t));
    out << "}\n";
    return out.str();
}

// ---- Markdown Wiki Generator ----

bool write_markdown_wiki(const DocIndex& idx, const fs::path& out_dir, std::string& error) {
    const fs::path types_dir = out_dir / "types";
    std::error_code ec;
    fs::create_directories(types_dir, ec);

    // 1. index.md
    std::ostringstream index_md;
    index_md << "# " << (idx.package.empty() ? "fw" : idx.package) << " API Reference\n\n";
    if (!idx.version.empty()) index_md << "> Package version: `" << idx.version << "`";
    if (!idx.fw_version.empty()) index_md << (idx.version.empty() ? "> " : " · ") << "fw: `" << idx.fw_version << "`";
    if (!idx.version.empty() || !idx.fw_version.empty()) index_md << "\n\n";

    // Group types preserving appearance order of groups
    std::vector<std::string> group_order;
    std::map<std::string, std::vector<const DocType*>> grouped;
    for (const auto& t : idx.types) {
        const std::string g = t.group.empty() ? t.kind : t.group;
        if (grouped.find(g) == grouped.end()) group_order.push_back(g);
        grouped[g].push_back(&t);
    }

    for (const auto& g : group_order) {
        index_md << "## " << g << "\n\n";
        index_md << "| Type ID | Kind | C++ | ROS Wire | Cross-Box | Header |\n";
        index_md << "|---|---|---|---|---|---|\n";
        for (const DocType* t : grouped[g]) {
            const std::string slug = type_slug(t->id);
            index_md << "| [`" << md_cell(t->id) << "`](types/" << slug << ".md) | " << md_cell(t->kind) << " | `"
                     << md_cell(t->cpp) << "` | " << (t->wire.empty() ? "—" : ("`" + md_cell(t->wire) + "`")) << " | "
                     << (t->cross_box ? "yes" : "in-process") << " | "
                     << (t->header.empty() ? "—" : ("`" + md_cell(t->header) + "`")) << " |\n";
        }
        index_md << "\n";
    }

    if (!idx.aliases.empty()) {
        index_md << "## Type Aliases\n\n| Alias | Target | Description |\n|---|---|---|\n";
        for (const auto& a : idx.aliases)
            index_md << "| `" << md_cell(a.cpp) << "` | `" << md_cell(a.target) << "` | " << md_cell(a.description)
                     << " |\n";
        index_md << "\n";
    }

    if (!write_if_changed(out_dir / "index.md", index_md.str(), error)) return false;

    // 2. types/<slug>.md for each type
    for (const auto& t : idx.types) {
        std::ostringstream md;
        md << "# `" << t.id << "`\n\n";
        if (!t.description.empty()) md << t.description << "\n\n";

        md << "## Metadata\n\n| Property | Value |\n|---|---|\n";
        md << "| **Type ID** | `" << md_cell(t.id) << "` |\n";
        md << "| **Package** | `" << md_cell(t.package) << "` |\n";
        md << "| **Kind** | `" << md_cell(t.kind) << "` |\n";
        md << "| **C++ Name** | `" << md_cell(t.cpp) << "` |\n";
        if (!t.header.empty()) md << "| **Header** | `#include \"" << md_cell(t.header) << "\"` |\n";
        if (!t.cmake_target.empty()) {
            md << "| **CMake Target** | `" << md_cell(t.cmake_target);
            if (!t.ros_package.empty() && t.ros_package != "fw_msgs")
                md << " ${" << md_cell(t.ros_package) << "_TARGETS}";
            md << "` |\n";
        }
        md << "| **ROS Wire `.msg`** | " << (t.wire.empty() ? "*(in-process only)*" : ("`" + md_cell(t.wire) + "`"))
           << " |\n";
        if (!t.view.empty()) md << "| **Tap View** | `" << md_cell(t.view) << "` |\n";
        if (!t.wire.empty())
            md << "| **Stamped Rule** | "
               << (t.stamped
                       ? "Yes — `header.stamp` lives in the `fw::Msg<T>` envelope; only `frame_id` is stored on the struct."
                       : "No top-level ROS header")
               << " |\n";
        md << "| **Cross-Box** | " << (t.cross_box ? "Yes (`shm` / `ros`)" : "No (same box only)") << " |\n";
        if (t.cow) md << "| **COW Type** | Yes (`FW_COW_TYPE`) |\n";
        if (t.tile) md << "| **Tile Type** | Yes (`FW_TILE_TYPE`) |\n";
        md << "\n";

        md << "## Compact Definition\n\n```text\n" << format_compact_definition(idx, t, false) << "```\n\n";

        const std::string expanded = format_expanded_definition(idx, t);
        if (!t.fields.empty()) {
            md << "## Expanded Definition\n\n```text\n" << expanded << "```\n\n";
            md << "## Fields\n\n";
            const bool has_param_meta = (t.kind == "params" || t.kind == "hardware");
            if (has_param_meta) {
                md << "| Field | C++ Type | Default | Unit | Range | Group / Persist | Description |\n";
                md << "|---|---|---|---|---|---|---|\n";
            } else {
                md << "| Field | C++ Type | Default | Description |\n";
                md << "|---|---|---|---|\n";
            }
            for (const auto& f : t.fields) {
                md << "| `" << md_cell(f.name) << "` | `" << md_cell(f.cpp_type) << "` | "
                   << (f.has_default ? ("`" + md_cell(f.default_value) + "`") : "—") << " | ";
                if (has_param_meta) {
                    md << (f.unit.empty() ? "—" : ("`" + md_cell(f.unit) + "`")) << " | "
                       << (f.has_range ? ("`[" + md_cell(f.range_min) + ", " + md_cell(f.range_max) + "]`") : "—")
                       << " | ";
                    std::string gp = f.group.empty() ? "(default)" : f.group;
                    if (!f.persist.empty()) gp += " / " + f.persist;
                    if (f.apply_immediate) gp += " (immediate)";
                    md << md_cell(gp) << " | ";
                }
                md << (f.description.empty() ? "—" : md_cell(f.description)) << " |\n";
            }
            md << "\n";
        }

        if (t.kind == "enum" && !t.enum_values.empty()) {
            md << "## Enum Values\n\n| Name | Value | Description |\n|---|---|---|\n";
            for (const auto& v : t.enum_values)
                md << "| `" << md_cell(v.name) << "` | " << (v.value.empty() ? "—" : ("`" + md_cell(v.value) + "`"))
                   << " | " << (v.description.empty() ? "—" : md_cell(v.description)) << " |\n";
            md << "\n";
        }

        if (!t.nested_enums.empty()) {
            md << "## Nested Enums\n\n";
            for (const auto& en : t.nested_enums) {
                md << "### `" << en.name << "`"
                   << (en.underlying_type.empty() ? "" : (" (`" + en.underlying_type + "`)")) << "\n\n";
                if (!en.description.empty()) md << en.description << "\n\n";
                md << "| Name | Value | Description |\n|---|---|---|\n";
                for (const auto& v : en.values)
                    md << "| `" << md_cell(v.name) << "` | " << (v.value.empty() ? "—" : ("`" + md_cell(v.value) + "`"))
                       << " | " << (v.description.empty() ? "—" : md_cell(v.description)) << " |\n";
                md << "\n";
            }
        }

        if (!t.nested_types.empty()) {
            md << "## Nested Types\n\n";
            for (const auto& nt : t.nested_types) {
                md << "### `" << nt.cpp << "`\n\n";
                if (!nt.description.empty()) md << nt.description << "\n\n";
                md << "```text\n" << format_compact_definition(idx, nt, false) << "```\n\n";
            }
        }

        if (!t.methods.empty() && t.fields.empty()) {
            md << "## Public Methods\n\n| Return | Signature | Description |\n|---|---|---|\n";
            for (const auto& m : t.methods)
                md << "| `" << md_cell(m.return_type) << "` | `" << md_cell(m.signature) << "` | "
                   << (m.description.empty() ? "—" : md_cell(m.description)) << " |\n";
            md << "\n";
        }

        // Minimal C++ usage snippet
        md << "## Minimal C++ Usage\n\n```cpp\n";
        if (!t.header.empty()) md << "#include \"" << t.header << "\"\n";
        if (t.kind == "params") {
            md << "INPUTS((\"params\", " << t.cpp << ", latest))\n";
        } else if (t.kind == "hardware") {
            md << "INPUTS((\"hw\", " << t.cpp << ", latest))  // connect from robot://<robot>/hardware\n";
        } else if (t.kind == "resource") {
            md << "RESOURCES((\"res\", " << t.cpp << ", read))\n";
        } else if (t.kind == "service") {
            md << "CALLS((\"srv\", " << t.cpp << "))\n";
        } else {
            md << "INPUTS((\"in\", " << t.cpp << ", trigger))\n";
        }
        md << "```\n";

        if (!t.used_by.empty()) {
            md << "\n## Used By\n\n";
            for (const auto& u : t.used_by) md << "- `" << u << "`\n";
        }

        md << "\n---\n[Back to Index](../index.md)\n";
        if (!write_if_changed(types_dir / (type_slug(t.id) + ".md"), md.str(), error)) return false;
    }
    return true;
}

// ---- Offline Searchable HTML Wiki Generator ----

bool write_html_wiki(const DocIndex& idx, const fs::path& out_dir, std::string& error) {
    const fs::path html_dir = out_dir / "html";
    const fs::path html_types = html_dir / "types";
    std::error_code ec;
    fs::create_directories(html_types, ec);

    static const char* kCss =
        "body{font-family:system-ui,-apple-system,sans-serif;max-width:980px;margin:2rem auto;padding:0 1.2rem;line-height:1.55;color:#1f2937;background:#fff}"
        "@media(prefers-color-scheme:dark){body{color:#e5e7eb;background:#111827}table,th,td{border-color:#374151}pre,code{background:#1f2937}a{color:#60a5fa}input{background:#1f2937;color:#f3f4f6;border-color:#4b5563}}"
        "a{color:#2563eb;text-decoration:none}a:hover{text-decoration:underline}"
        "code,pre{font-family:ui-monospace,SFMono-Regular,Menlo,monospace;background:#f3f4f6;border-radius:4px}"
        "code{padding:.1rem .3rem;font-size:.92em}pre{padding:.9rem;overflow-x:auto}"
        "table{border-collapse:collapse;width:100%;margin:1rem 0}th,td{border:1px solid #d1d5db;padding:.45rem .65rem;text-align:left}"
        "th{font-weight:600}.badge{display:inline-block;padding:.1rem .45rem;border-radius:999px;font-size:.78em;background:#e5e7eb;color:#111827}"
        "#q{width:100%;max-width:420px;padding:.5rem .7rem;font-size:1rem;border:1px solid #d1d5db;border-radius:6px;margin:.6rem 0 1.2rem}";

    // 1. html/index.html (offline instant search)
    std::ostringstream idx_html;
    idx_html
        << "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        << "<title>" << html_escape(idx.package.empty() ? "fw" : idx.package) << " API Docs</title>"
        << "<style>" << kCss << "</style></head><body>"
        << "<h1>" << html_escape(idx.package.empty() ? "fw" : idx.package) << " API Reference</h1>"
        << "<p>Version: <code>" << html_escape(idx.version) << "</code>"
        << (idx.fw_version.empty() ? "" : (" &middot; fw <code>" + html_escape(idx.fw_version) + "</code>")) << "</p>"
        << "<input id=\"q\" type=\"search\" placeholder=\"Filter types by ID, C++ name, wire, or group...\" autofocus>"
        << "<table id=\"tbl\"><thead><tr><th>Type ID</th><th>Kind</th><th>Group</th><th>C++</th><th>ROS Wire</th><th>Header</th></tr></thead><tbody>\n";

    for (const auto& t : idx.types) {
        const std::string slug = type_slug(t.id);
        idx_html << "<tr><td><a href=\"types/" << html_escape(slug) << ".html\"><code>" << html_escape(t.id)
                 << "</code></a></td><td><span class=\"badge\">" << html_escape(t.kind) << "</span></td><td>"
                 << html_escape(t.group) << "</td><td><code>" << html_escape(t.cpp) << "</code></td><td>"
                 << (t.wire.empty() ? "&mdash;" : ("<code>" + html_escape(t.wire) + "</code>")) << "</td><td>"
                 << (t.header.empty() ? "&mdash;" : ("<code>" + html_escape(t.header) + "</code>")) << "</td></tr>\n";
    }
    idx_html << "</tbody></table>"
             << "<script>const q=document.getElementById('q'),rows=[...document.querySelectorAll('#tbl tbody tr')];"
             << "q.addEventListener('input',()=>{const v=q.value.trim().toLowerCase();"
             << "rows.forEach(r=>{r.style.display=r.textContent.toLowerCase().includes(v)?'':'none';});});</script>"
             << "</body></html>\n";
    if (!write_if_changed(html_dir / "index.html", idx_html.str(), error)) return false;

    // 2. html/types/<slug>.html
    for (const auto& t : idx.types) {
        std::ostringstream h;
        h << "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
          << "<title>" << html_escape(t.id) << " - " << html_escape(idx.package) << "</title>"
          << "<style>" << kCss << "</style></head><body>"
          << "<p><a href=\"../index.html\">&larr; Back to index</a></p>"
          << "<h1><code>" << html_escape(t.id) << "</code> <span class=\"badge\">" << html_escape(t.kind)
          << "</span></h1>";
        if (!t.description.empty()) h << "<p>" << html_escape(t.description) << "</p>";

        h << "<h2>Metadata</h2><table><tbody>"
          << "<tr><th>Package</th><td><code>" << html_escape(t.package) << "</code></td></tr>"
          << "<tr><th>C++ Name</th><td><code>" << html_escape(t.cpp) << "</code></td></tr>";
        if (!t.header.empty())
            h << "<tr><th>Header</th><td><code>#include \"" << html_escape(t.header) << "\"</code></td></tr>";
        if (!t.cmake_target.empty())
            h << "<tr><th>CMake Target</th><td><code>" << html_escape(t.cmake_target) << "</code></td></tr>";
        h << "<tr><th>ROS Wire</th><td>"
          << (t.wire.empty() ? "<em>in-process only</em>" : ("<code>" + html_escape(t.wire) + "</code>"))
          << "</td></tr>"
          << "<tr><th>Cross-Box</th><td>" << (t.cross_box ? "Yes" : "No (same box only)") << "</td></tr>";
        if (!t.wire.empty())
            h << "<tr><th>Stamped</th><td>" << (t.stamped ? "Yes (timestamp in envelope)" : "No") << "</td></tr>";
        h << "</tbody></table>";

        h << "<h2>Compact Definition</h2><pre><code>" << html_escape(format_compact_definition(idx, t, false))
          << "</code></pre>";
        if (!t.fields.empty()) {
            h << "<h2>Expanded Definition</h2><pre><code>" << html_escape(format_expanded_definition(idx, t))
              << "</code></pre>";
            h << "<h2>Fields</h2><table><thead><tr><th>Field</th><th>C++ Type</th><th>Default</th><th>Unit</th><th>Range</th><th>Description</th></tr></thead><tbody>";
            for (const auto& f : t.fields) {
                h << "<tr><td><code>" << html_escape(f.name) << "</code></td><td><code>" << html_escape(f.cpp_type)
                  << "</code></td><td>"
                  << (f.has_default ? ("<code>" + html_escape(f.default_value) + "</code>") : "&mdash;") << "</td><td>"
                  << (f.unit.empty() ? "&mdash;" : ("<code>" + html_escape(f.unit) + "</code>")) << "</td><td>"
                  << (f.has_range
                          ? ("<code>[" + html_escape(f.range_min) + ", " + html_escape(f.range_max) + "]</code>")
                          : "&mdash;")
                  << "</td><td>" << (f.description.empty() ? "&mdash;" : html_escape(f.description)) << "</td></tr>";
            }
            h << "</tbody></table>";
        }
        if (!t.nested_enums.empty()) {
            h << "<h2>Nested Enums</h2>";
            for (const auto& en : t.nested_enums) {
                h << "<h3><code>" << html_escape(en.name)
                  << "</code></h3><table><thead><tr><th>Name</th><th>Value</th><th>Description</th></tr></thead><tbody>";
                for (const auto& v : en.values)
                    h << "<tr><td><code>" << html_escape(v.name) << "</code></td><td>"
                      << (v.value.empty() ? "&mdash;" : ("<code>" + html_escape(v.value) + "</code>")) << "</td><td>"
                      << html_escape(v.description) << "</td></tr>";
                h << "</tbody></table>";
            }
        }
        if (!t.used_by.empty()) {
            h << "<h2>Used By</h2><ul>";
            for (const auto& u : t.used_by) h << "<li><code>" << html_escape(u) << "</code></li>";
            h << "</ul>";
        }
        h << "</body></html>\n";
        if (!write_if_changed(html_types / (type_slug(t.id) + ".html"), h.str(), error)) return false;
    }
    return true;
}

bool write_all_docs(const DocIndex& idx, const fs::path& out_dir, const std::string& format, std::string& error) {
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    const bool do_json = (format == "all" || format == "json");
    const bool do_md = (format == "all" || format == "md");
    const bool do_html = (format == "all" || format == "html");
    if (!do_json && !do_md && !do_html) {
        error = "unknown docs format '" + format + "' (expected md, html, json, or all)";
        return false;
    }
    if (do_json) {
        // Always write docs_index.json (acts as CMake OUTPUT stamp for fw_builtin_docs)
        std::ofstream out(out_dir / "docs_index.json", std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write " + (out_dir / "docs_index.json").string();
            return false;
        }
        const std::string txt = to_json(idx);
        out.write(txt.data(), static_cast<std::streamsize>(txt.size()));
    }
    if (do_md && !write_markdown_wiki(idx, out_dir, error)) return false;
    if (do_html && !write_html_wiki(idx, out_dir, error)) return false;
    return true;
}

}  // namespace fw::doc
