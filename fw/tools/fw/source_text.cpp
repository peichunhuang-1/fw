#include "source_text.hpp"

#include <algorithm>
#include <utility>

namespace fw_cli {

bool digit_separator(const std::string& s, std::size_t i) {
    return s[i] == '\'' && i > 0 && std::isdigit(uc(s[i - 1]));
}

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

std::string blank_comments(std::string s) {
    for (std::size_t i = 0; i < s.size();) {
        if (literal_at(s, i)) {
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
    return s;
}

PosIndex::PosIndex(const std::string& text) : starts_{0}, size_(text.size()) {
    for (std::size_t i = 0; i < text.size(); ++i)
        if (text[i] == '\n') starts_.push_back(i + 1);
}

TextPos PosIndex::pos(std::size_t offset) const {
    offset = std::min(offset, size_);
    const auto line = static_cast<std::size_t>(std::upper_bound(starts_.begin(), starts_.end(), offset) -
                                               starts_.begin());
    return {static_cast<int>(line), static_cast<int>(offset - starts_[line - 1] + 1)};
}

bool merge_edits(std::size_t text_size, std::vector<RawEdit>& edits, std::string& why) {
    std::stable_sort(edits.begin(), edits.end(),
                     [](const RawEdit& a, const RawEdit& b) {  // inserts at one place: in order
                         return a.start != b.start ? a.start < b.start : a.end < b.end;
                     });
    std::vector<RawEdit> merged;
    merged.reserve(edits.size());
    for (auto& e : edits) {
        if (e.start > e.end || e.end > text_size) {
            why = "an edit is outside the file (a bug of fw's)";
            return false;
        }
        if (!merged.empty() && e.start < merged.back().end) {
            why = "two edits overlap (a bug of fw's)";
            return false;
        }
        if (!merged.empty() && e.start == merged.back().end) {
            merged.back().end = e.end;
            merged.back().text += e.text;
        } else {
            merged.push_back(std::move(e));
        }
    }
    edits = std::move(merged);
    return true;
}

std::string with_edits(std::string text, const std::vector<RawEdit>& edits) {
    for (auto e = edits.rbegin(); e != edits.rend(); ++e) text.replace(e->start, e->end - e->start, e->text);
    return text;
}

}  // namespace fw_cli
