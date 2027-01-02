#pragma once

// Small text helpers the libraries and the tools share: header-only, so that each of them has these without a
// dependency on another library.

#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace fw::internal {

// A file's bytes; false when it cannot be opened (out is then as it was)
inline bool read_text(const std::filesystem::path& file, std::string& out) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// A folder's absolute path, with no "." or ".." in it and no / after it (but / itself): one folder is one text, also
// where it is compared as text, or put in front of a file's path
inline std::filesystem::path folder_path(const std::filesystem::path& folder) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::absolute(folder, ec).lexically_normal();
    return p.has_filename() || p == p.root_path() ? p : p.parent_path();
}

inline bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }
inline bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

// Without the spaces, tabs and line ends around it
inline std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return std::string(s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1));
}

// A name in a graph or a tree (a block's, a port's), and a segment of a ROS name: a letter, then letters, digits and _
inline bool plain_name(std::string_view s) {
    if (s.empty() || !std::isalpha(static_cast<unsigned char>(s[0]))) return false;
    for (const char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    return true;
}

inline std::string joined(const std::vector<std::string>& parts, const std::string& by) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? by : "") + parts[i];
    return out;
}

// The parts of s between the separators, empty ones too: "a,,b" has three, "" has one
inline std::vector<std::string> split(std::string_view s, char separator) {
    std::vector<std::string> out;
    for (std::size_t from = 0;;) {
        const auto to = s.find(separator, from);
        out.emplace_back(s.substr(from, to == std::string_view::npos ? to : to - from));
        if (to == std::string_view::npos) return out;
        from = to + 1;
    }
}

// Every line of the text ends with \r\n, as Windows editors write
inline bool windows_line_ends(std::string_view text) {
    bool any = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\n') continue;
        if (i == 0 || text[i - 1] != '\r') return false;
        any = true;
    }
    return any;
}

// The text with \r\n for each \n
inline std::string with_windows_line_ends(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    for (const char c : text) {
        if (c == '\n' && (out.empty() || out.back() != '\r')) out += '\r';
        out += c;
    }
    return out;
}

// The byte order mark some Windows editors put before a UTF-8 text
inline constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";

// The folders of AMENT_PREFIX_PATH, in its order
inline std::vector<std::string> ament_prefixes() {
    const char* env = std::getenv("AMENT_PREFIX_PATH");
    std::vector<std::string> out;
    for (auto& p : split(env ? env : "", ':'))
        if (!p.empty()) out.push_back(std::move(p));
    return out;
}

// A JSON string literal, quotes included
inline std::string json_string(std::string_view s) {
    std::string q = "\"";
    for (const unsigned char c : s) {
        switch (c) {
            case '"': q += "\\\""; break;
            case '\\': q += "\\\\"; break;
            case '\n': q += "\\n"; break;
            case '\t': q += "\\t"; break;
            case '\r': q += "\\r"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    q += b;
                } else {
                    q += static_cast<char>(c);
                }
        }
    }
    return q + "\"";
}

// A JSON array of strings
inline std::string strings_json(const std::vector<std::string>& v) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + json_string(v[i]);
    return s + "]";
}

}  // namespace fw::internal
