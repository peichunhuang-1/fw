#pragma once

// Shared C++ lexical helpers: comment stripping, C++14 digit separators, and string/raw-string skipping.
// Preserves byte offsets and newlines so editors, doc_engine, and CLI scanners share one implementation.

#include <cctype>
#include <cstddef>
#include <string>

namespace fw::internal {

inline bool is_cpp_digit_separator(const std::string& s, std::size_t i) {
    if (s[i] != '\'' || i == 0) return false;
    const unsigned char prev = static_cast<unsigned char>(s[i - 1]);
    if (!std::isxdigit(prev)) return false;
    // Exclude UTF-8 character literal prefix u8'x'
    if (i >= 2 && s[i - 2] == 'u' && s[i - 1] == '8') return false;
    return true;
}

inline bool is_cpp_literal_at(const std::string& s, std::size_t i) {
    return (s[i] == '"' || s[i] == '\'') && !is_cpp_digit_separator(s, i);
}

inline bool is_cpp_raw_string_at(const std::string& s, std::size_t i) {
    return s[i] == '"' && i > 0 && s[i - 1] == 'R' &&
           (i == 1 || !(std::isalnum(static_cast<unsigned char>(s[i - 2])) || s[i - 2] == '_') || s[i - 2] == 'u' ||
            s[i - 2] == 'U' || s[i - 2] == 'L' || s[i - 2] == '8');
}

// The index after the literal starting at i (handles C++11 R"delim(...)delim" raw strings too).
inline std::size_t after_cpp_literal(const std::string& s, std::size_t i) {
    if (is_cpp_raw_string_at(s, i)) {
        const auto open = s.find('(', i + 1);
        if (open == std::string::npos) return s.size();
        const std::string end = ")" + s.substr(i + 1, open - i - 1) + "\"";
        const auto close = s.find(end, open + 1);
        return close == std::string::npos ? s.size() : close + end.size();
    }
    for (std::size_t j = i + 1; j < s.size(); ++j) {
        if (s[j] == '\\') ++j;
        else if (s[j] == s[i] || s[j] == '\n') return j + 1;
    }
    return s.size();
}

// Replaces // and /* ... */ comments with spaces while keeping byte offsets and newlines intact.
inline std::string blank_cpp_comments(std::string s) {
    for (std::size_t i = 0; i < s.size();) {
        if (is_cpp_literal_at(s, i)) {
            i = after_cpp_literal(s, i);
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
    return s;
}

// Like blank_cpp_comments, and also blanks the contents of C++11 R"delim(...)delim" raw string literals
// (preserving quotes/newlines) so line-based macro scanners do not mistake raw-string text for real macros.
inline std::string blank_cpp_comments_and_raw_strings(std::string s) {
    for (std::size_t i = 0; i < s.size();) {
        if (is_cpp_raw_string_at(s, i)) {
            const std::size_t next = after_cpp_literal(s, i);
            for (std::size_t j = i + 1; j + 1 < next; ++j)
                if (s[j] != '\n') s[j] = ' ';
            i = next;
        } else if (is_cpp_literal_at(s, i)) {
            i = after_cpp_literal(s, i);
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
    return s;
}

}  // namespace fw::internal
