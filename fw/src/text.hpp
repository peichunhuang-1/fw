#pragma once

// Small text helpers the libraries and the tools share: header-only, so that each of them has these without a
// dependency on another library.

#include <cctype>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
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

// What package.xml of the folder says between <tag> and </tag>: its name, its version. Empty when it does not say.
inline std::string package_xml(const std::filesystem::path& folder, const std::string& tag) {
    std::string xml;
    if (!read_text(folder / "package.xml", xml)) return {};
    const auto open = xml.find("<" + tag + ">"), close = xml.find("</" + tag + ">");
    if (open == std::string::npos || close == std::string::npos || close < open) return {};
    const auto from = open + tag.size() + 2;
    return trim(std::string_view(xml).substr(from, close - from));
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

// A JSON string literal, quotes included
inline std::string json_string(const std::string& s) {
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
