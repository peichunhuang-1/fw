// A file's text by byte offsets: C++ as the compiler skips it, positions of an editor, and edits of ranges.
#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

namespace fw_cli {

inline unsigned char uc(char c) { return static_cast<unsigned char>(c); }
inline bool is_word_char(char c) { return std::isalnum(uc(c)) || c == '_'; }

// ---- C++ ----
// A quote that is C++14's digit separator (1'000), not a character literal
bool digit_separator(const std::string& s, std::size_t i);
// A string or a character literal starts at i
inline bool literal_at(const std::string& s, std::size_t i) {
    return (s[i] == '"' || s[i] == '\'') && !digit_separator(s, i);
}
// The index after the literal that starts at i, raw strings too
std::size_t after_literal(const std::string& s, std::size_t i);
// The text with its comments blanked: offsets, lines and columns stay
std::string blank_comments(std::string text);

// ---- Positions ----
struct SourceSpan {
    std::size_t start = 0, end = 0;  // UTF-8 byte offsets [start, end)
};
struct TextPos {
    int line = 1, col = 1;  // 1-based line, 1-based UTF-8 byte column
};
// Where each line of a text starts
class PosIndex {
public:
    explicit PosIndex(const std::string& text);
    TextPos pos(std::size_t offset) const;
    std::size_t lines() const { return starts_.size(); }
    std::size_t start(std::size_t line) const { return starts_[line]; }  // from 0

private:
    std::vector<std::size_t> starts_;
    std::size_t size_;
};

// ---- Edits ----
struct RawEdit {
    std::size_t start = 0, end = 0;
    std::string text;
};
// Sorts the edits of a text of that size and joins the ones that touch, so that an editor never gets two edits at
// one position. False, and why, when two overlap.
bool merge_edits(std::size_t text_size, std::vector<RawEdit>& edits, std::string& why);
// The text with the (merged) edits made
std::string with_edits(std::string text, const std::vector<RawEdit>& edits);

}  // namespace fw_cli
