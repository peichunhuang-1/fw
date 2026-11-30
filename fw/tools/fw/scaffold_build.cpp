// What a scaffolded file needs of the build: added to CMakeLists.txt and package.xml.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- What a scaffolded file needs of the build: added to CMakeLists.txt and package.xml ----

struct CMakeCall {
    std::size_t at = 0, inner = 0, close = 0;  // the command's name, the first character after "(", and the ")"
};

// The uncommented calls of a command. Its arguments here have no ")" of their own (${x_TARGETS}, names).
std::vector<CMakeCall> cmake_calls(const std::string& text, const std::string& name) {
    std::vector<CMakeCall> out;
    for (std::size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
        if (at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_')) continue;
        std::size_t open = at + name.size();
        while (open < text.size() && (text[open] == ' ' || text[open] == '\t')) ++open;
        if (open >= text.size() || text[open] != '(') continue;
        const auto line = text.rfind('\n', at);
        const auto hash = text.find('#', line == std::string::npos ? 0 : line + 1);
        if (hash != std::string::npos && hash < at) continue;
        const auto close = text.find(')', open);
        if (close == std::string::npos) continue;
        out.push_back({at, open + 1, close});
    }
    return out;
}

struct Token {
    std::string text;
    std::size_t at = 0;
};

std::vector<Token> tokens_of(const std::string& text, std::size_t from, std::size_t to) {
    std::vector<Token> out;
    for (std::size_t i = from; i < to;) {
        if (std::isspace(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        std::size_t e = i;
        while (e < to && !std::isspace(static_cast<unsigned char>(text[e]))) ++e;
        out.push_back({text.substr(i, e - i), i});
        i = e;
    }
    return out;
}

// CMakeLists.txt with the packages found and linked; as it was, with the reason in `needs.left`, when it has not one
// fw_add_blocks() to add them to or no find_package() to put theirs after
std::string cmake_with(const std::string& before, const std::vector<std::string>& packages, bool image, BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> found, linked;  // what was added, in the file's order
    const auto leave = [&](const std::string& why) {
        needs.left.push_back("CMakeLists.txt was not changed: " + why);
        return before;
    };
    const auto calls = cmake_calls(text, "fw_add_blocks");
    if (calls.size() != 1) return leave(calls.empty() ? "it has no fw_add_blocks() call" : "it has more than one fw_add_blocks() call");
    const CMakeCall call = calls[0];

    std::vector<std::string> libraries = {"fw::ros"};
    if (image) libraries.push_back("fw::image");
    for (const auto& p : packages) libraries.push_back("${" + p + "_TARGETS}");
    const auto tokens = tokens_of(text, call.inner, call.close);
    static const std::set<std::string> keywords = {"PACKAGE", "SOURCE_DIR", "INSTALL_COMPONENT", "LIBRARIES"};
    std::size_t first = tokens.size(), last = tokens.size();  // the LIBRARIES keyword, and the last of its values
    for (std::size_t i = 0; i < tokens.size(); ++i)
        if (tokens[i].text == "LIBRARIES") {
            first = last = i;
            while (last + 1 < tokens.size() && !keywords.count(tokens[last + 1].text)) ++last;
            break;
        }
    std::vector<std::string> missing;
    for (const auto& l : libraries) {
        bool there = false;
        for (std::size_t i = first + 1; i <= last && i < tokens.size(); ++i) there = there || tokens[i].text == l;
        if (!there) missing.push_back(l);
    }
    if (!missing.empty()) {
        std::string insert;
        std::size_t at;
        if (first == tokens.size()) {  // no LIBRARIES yet: at the end of the arguments
            at = tokens.empty() ? call.inner : tokens.back().at + tokens.back().text.size();
            insert = std::string(tokens.empty() ? "" : " ") + "LIBRARIES";
            for (const auto& l : missing) insert += " " + l;
        } else {  // after the last one, on a line of its own when they are
            at = tokens[last].at + tokens[last].text.size();
            const auto line = text.rfind('\n', tokens[last].at);
            const bool own_line = last > first && line != std::string::npos && line > call.inner &&
                                  text.find_first_not_of(" \t", line + 1) == tokens[last].at;
            const std::string sep = own_line ? "\n" + text.substr(line + 1, tokens[last].at - line - 1) : " ";
            for (const auto& l : missing) insert += sep + l;
        }
        text.insert(at, insert);
        for (const auto& l : missing) linked.push_back("CMakeLists.txt: added " + l + " to fw_add_blocks(LIBRARIES)");
    }

    // find_package(): after the last one before fw_add_blocks(), which is above the insertion just made
    const auto finds = cmake_calls(text, "find_package");
    std::size_t after = std::string::npos;
    std::vector<std::string> unfound;
    for (const auto& p : packages) {
        bool there = false;
        for (const auto& f : finds) {
            const auto t = tokens_of(text, f.inner, f.close);
            there = there || (!t.empty() && t[0].text == p);
        }
        if (!there) unfound.push_back(p);
    }
    for (const auto& f : finds)
        if (f.at < call.at) after = f.close;
    if (!unfound.empty()) {
        if (after == std::string::npos) return leave("it has no find_package() before fw_add_blocks() to put the others after");
        auto eol = text.find('\n', after);
        if (eol == std::string::npos) eol = text.size();
        std::string insert;
        for (const auto& p : unfound) {
            insert += "\nfind_package(" + p + " REQUIRED)";
            found.push_back("CMakeLists.txt: added find_package(" + p + " REQUIRED)");
        }
        text.insert(eol, insert);
    }
    needs.added.insert(needs.added.end(), found.begin(), found.end());
    needs.added.insert(needs.added.end(), linked.begin(), linked.end());
    return text;
}

// package.xml with a <depend> for each package it has none for (of any kind: depend, build_depend, exec_depend)
std::string package_xml_with(const std::string& before, const std::vector<std::string>& packages, BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> missing;
    for (const auto& p : packages) {
        bool there = false;
        for (std::size_t at = text.find(">" + p + "</"); at != std::string::npos && !there; at = text.find(">" + p + "</", at + 1)) {
            const auto open = text.rfind('<', at);
            there = open != std::string::npos && at >= 6 && text.compare(at - 6, 6, "depend") == 0 && text.compare(open, 2, "</") != 0;
        }
        if (!there) missing.push_back(p);
    }
    if (missing.empty()) return text;
    // After the last dependency there is; with none, before <export>, or else before the end
    std::size_t at = std::string::npos;
    for (const char* tag : {"</depend>", "</build_depend>", "</exec_depend>", "</buildtool_depend>"}) {
        const auto last = text.rfind(tag);
        if (last != std::string::npos && (at == std::string::npos || last > at)) at = last;
    }
    std::string indent = "  ", insert;
    if (at != std::string::npos) {
        const auto line = text.rfind('\n', at);
        const auto start = line == std::string::npos ? 0 : line + 1;
        indent = text.substr(start, text.find('<', start) - start);
        at = text.find('\n', at);
        if (at == std::string::npos) at = text.size();
        for (const auto& p : missing) insert += "\n" + indent + "<depend>" + p + "</depend>";
    } else {
        for (const char* tag : {"<export>", "</package>"})
            if (at == std::string::npos && text.find(tag) != std::string::npos) at = text.find(tag);
        if (at == std::string::npos) {
            needs.left.push_back("package.xml was not changed: it has no <package> to put a <depend> in");
            return before;
        }
        const auto line = text.rfind('\n', at);
        at = line == std::string::npos ? 0 : line + 1;  // the start of that tag's line
        for (const auto& p : missing) insert += indent + "<depend>" + p + "</depend>\n";
    }
    text.insert(at, insert);
    for (const auto& p : missing) needs.added.push_back("package.xml: added <depend>" + p + "</depend>");
    return text;
}
}  // namespace

// Both files, for what the scaffolded file uses. This package's own messages are generated in it, which is more than a
// line to add: they are left to be said.
BuildNeeds add_build_needs(const std::string& root, const ScaffoldTypes& types) {
    BuildNeeds needs;
    const std::string own = package_name(root);
    std::vector<std::string> packages;
    for (const auto& p : types.ros_packages)
        if (p != own) packages.push_back(p);
    const fs::path cmake = fs::path(root) / "CMakeLists.txt", xml = fs::path(root) / "package.xml";
    std::string cmake_text, xml_text;
    if (!read_text(cmake, cmake_text)) {
        needs.left.push_back("CMakeLists.txt was not changed: it cannot be read");
    } else {
        if (packages.size() != types.ros_packages.size() && cmake_calls(cmake_text, "rosidl_generate_interfaces").empty())
            needs.left.push_back("CMakeLists.txt was not changed for " + own + "'s own messages: it has no rosidl_generate_interfaces()");
        const std::string now = packages.empty() && !types.ros ? cmake_text : cmake_with(cmake_text, packages, types.image, needs);
        if (now != cmake_text && !(std::ofstream(cmake, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("CMakeLists.txt was not changed: it cannot be written");
    }
    if (packages.empty()) return needs;
    if (!read_text(xml, xml_text)) {
        needs.left.push_back("package.xml was not changed: it cannot be read");
    } else {
        const std::string now = package_xml_with(xml_text, packages, needs);
        if (now != xml_text && !(std::ofstream(xml, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("package.xml was not changed: it cannot be written");
    }
    return needs;
}
}  // namespace fw_cli
