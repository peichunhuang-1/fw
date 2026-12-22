#pragma once

// package.xml read as text, without an XML parser: its elements by name. What is in a comment does not count.

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "text.hpp"

namespace fw::internal {

// A comment that is not closed reaches the end
inline std::string without_xml_comments(const std::string& xml) {
    std::string out;
    for (std::size_t from = 0;;) {
        const auto open = xml.find("<!--", from);
        out += xml.substr(from, open == std::string::npos ? open : open - from);
        const auto close = open == std::string::npos ? open : xml.find("-->", open + 4);
        if (close == std::string::npos) return out;
        from = close + 3;
    }
}

// The text without the five entities XML has for its own characters: R&amp;D is R&D
inline std::string xml_text(std::string_view s) {
    static constexpr std::pair<std::string_view, char> entities[] = {
        {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    std::string out;
    while (!s.empty()) {
        std::size_t taken = 1;
        char c = s[0];
        for (const auto& [entity, stands_for] : entities)
            if (starts_with(s, entity)) {
                c = stands_for;
                taken = entity.size();
            }
        out += c;
        s.remove_prefix(taken);
    }
    return out;
}

struct XmlElement {
    std::string attributes, text;  // <tag attributes>text</tag>, the text without the spaces around it
};

inline std::vector<XmlElement> xml_elements(const std::string& xml, const std::string& tag) {
    std::vector<XmlElement> out;
    const std::string open = "<" + tag, close = "</" + tag + ">";
    for (std::size_t at = xml.find(open); at != std::string::npos; at = xml.find(open, at + 1)) {
        const std::size_t after = at + open.size();
        if (after >= xml.size() || !(xml[after] == '>' || std::isspace(static_cast<unsigned char>(xml[after]))))
            continue;  // another tag, whose name starts so
        const auto gt = xml.find('>', after);
        const auto end = gt == std::string::npos ? gt : xml.find(close, gt + 1);
        if (end == std::string::npos) break;
        out.push_back(
            {xml.substr(after, gt - after), xml_text(trim(std::string_view(xml).substr(gt + 1, end - gt - 1)))});
    }
    return out;
}

// What package.xml of the folder says in <tag>: its name, its version. Empty when it does not say.
inline std::string package_xml(const std::filesystem::path& folder, const std::string& tag) {
    std::string xml;
    if (!read_text(folder / "package.xml", xml)) return {};
    const auto found = xml_elements(without_xml_comments(xml), tag);
    return found.empty() ? std::string() : found.front().text;
}

}  // namespace fw::internal
