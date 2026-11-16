#pragma once

// Small text helpers the libraries and the tools share: header-only, so that each of them has these without a
// dependency on another library.

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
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

inline bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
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
