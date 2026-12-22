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

// fw_add_blocks(LIBRARIES ...) with each of libraries it lacks: after its last, on a line of their own when they are
void with_libraries(std::string& text, const CMakeCall& call, const std::vector<std::string>& libraries,
                    std::vector<std::string>& linked) {
    const auto tokens = tokens_of(text, call.inner, call.close);
    static const std::set<std::string> keywords = {"PACKAGE",   "SOURCE_DIR", "INSTALL_COMPONENT",
                                                   "LIBRARIES", "NO_LAUNCH",  "NO_DOCS"};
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
    if (missing.empty()) return;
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

// find_package(p REQUIRED) for each package it lacks, after the last find_package() before position `before`; false
// when there is none to put them after
bool with_finds(std::string& text, std::size_t before, const std::vector<std::string>& packages,
                std::vector<std::string>& found) {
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
        if (f.at < before) after = f.close;
    if (unfound.empty()) return true;
    if (after == std::string::npos) return false;
    auto eol = text.find('\n', after);
    if (eol == std::string::npos) eol = text.size();
    std::string insert;
    for (const auto& p : unfound) {
        insert += "\nfind_package(" + p + " REQUIRED)";
        found.push_back("CMakeLists.txt: added find_package(" + p + " REQUIRED)");
    }
    text.insert(eol, insert);
    return true;
}

// CMakeLists.txt with the packages found and linked; as it was, with the reason in `needs.left`, when it has not one
// fw_add_blocks() to add them to or no find_package() to put theirs after
std::string cmake_with(const std::string& before, const std::vector<std::string>& ros_packages,
                       const std::vector<std::pair<std::string, std::string>>& fw_packages, bool need_ros, bool image,
                       BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> found, linked;  // what was added, in the file's order
    const auto leave = [&](const std::string& why) {
        needs.left.push_back("CMakeLists.txt was not changed: " + why);
        return before;
    };
    const auto calls = cmake_calls(text, "fw_add_blocks");
    if (calls.size() != 1)
        return leave(calls.empty() ? "it has no fw_add_blocks() call" : "it has more than one fw_add_blocks() call");
    const CMakeCall call = calls[0];

    std::vector<std::string> libraries;
    if (need_ros || !ros_packages.empty()) libraries.push_back("fw::ros");
    if (image) libraries.push_back("fw::image");
    for (const auto& p : ros_packages) libraries.push_back("${" + p + "_TARGETS}");
    for (const auto& [_, target] : fw_packages) libraries.push_back(target);
    with_libraries(text, call, libraries, linked);
    std::vector<std::string> find_pkgs = ros_packages;
    for (const auto& [p, _] : fw_packages)
        if (std::find(find_pkgs.begin(), find_pkgs.end(), p) == find_pkgs.end()) find_pkgs.push_back(p);
    // find_package(): after the last one before fw_add_blocks(), which is above the insertion just made
    if (!with_finds(text, call.at, find_pkgs, found))
        return leave("it has no find_package() before fw_add_blocks() to put the others after");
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
        for (std::size_t at = text.find(">" + p + "</"); at != std::string::npos && !there;
             at = text.find(">" + p + "</", at + 1)) {
            const auto open = text.rfind('<', at);
            there = open != std::string::npos && at >= 6 && text.compare(at - 6, 6, "depend") == 0 &&
                    text.compare(open, 2, "</") != 0;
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

// The project's own message in its CMakeLists.txt, as ekf_nav has it: rosidl_generate_interfaces(
// ${PROJECT_NAME} msg/<Name>.msg DEPENDENCIES ...) after the find_package() calls, its typesupport target, that target
// in fw_add_blocks(LIBRARIES), and find_package() for rosidl_default_generators and the packages its fields use
std::string cmake_with_message(const std::string& before, const std::string& msg, const std::vector<std::string>& deps,
                               BuildNeeds& needs) {
    std::string text = before;
    std::vector<std::string> added;
    const auto leave = [&](const std::string& why) {
        needs.left.push_back("CMakeLists.txt was not changed: " + why);
        return before;
    };
    if (cmake_calls(text, "fw_add_blocks").size() != 1) return leave("it has not one fw_add_blocks() call");
    const auto gens = cmake_calls(text, "rosidl_generate_interfaces");
    if (gens.size() > 1) return leave("it has more than one rosidl_generate_interfaces() call");
    std::string target = "own_msgs_target";
    if (gens.empty()) {
        // After the last find_package() before fw_add_blocks(), with a line between, as ekf_nav's
        const auto blocks = cmake_calls(text, "fw_add_blocks");
        std::size_t after = std::string::npos;
        for (const auto& f : cmake_calls(text, "find_package"))
            if (f.at < blocks[0].at) after = f.close;
        if (after == std::string::npos)
            return leave("it has no find_package() before fw_add_blocks() to put rosidl's after");
        auto eol = text.find('\n', after);
        if (eol == std::string::npos) eol = text.size();
        text.insert(eol, "\n\nrosidl_generate_interfaces(${PROJECT_NAME}\n  " + msg +
                             (deps.empty() ? "" : "\n  DEPENDENCIES " + joined(deps, " ")) +
                             ")\nrosidl_get_typesupport_target(" + target + " ${PROJECT_NAME} rosidl_typesupport_cpp)");
        added.push_back("CMakeLists.txt: added rosidl_generate_interfaces(${PROJECT_NAME} " + msg +
                        (deps.empty() ? "" : " DEPENDENCIES " + joined(deps, " ")) +
                        ") and rosidl_get_typesupport_target(" + target + ")");
    } else {
        // Its files: msg/<Name>.msg after the last, on a line of its own when they are
        auto tokens = tokens_of(text, gens[0].inner, gens[0].close);
        if (std::none_of(tokens.begin(), tokens.end(), [&](const Token& t) { return t.text == msg; })) {
            std::size_t last = tokens.size();
            for (std::size_t i = 0; i < tokens.size(); ++i)
                for (const char* ext : {".msg", ".srv", ".action", ".idl"})
                    if (fw::internal::ends_with(tokens[i].text, ext)) last = i;
            if (last == tokens.size())
                return leave("its rosidl_generate_interfaces() lists no file to put " + msg + " after");
            const auto line = text.rfind('\n', tokens[last].at);
            const bool own_line = line != std::string::npos && line > gens[0].inner &&
                                  text.find_first_not_of(" \t", line + 1) == tokens[last].at;
            text.insert(tokens[last].at + tokens[last].text.size(),
                        (own_line ? "\n" + text.substr(line + 1, tokens[last].at - line - 1) : " ") + msg);
            added.push_back("CMakeLists.txt: added " + msg + " to rosidl_generate_interfaces()");
        }
        // The packages its fields use, in DEPENDENCIES
        const auto g = cmake_calls(text, "rosidl_generate_interfaces")[0];
        tokens = tokens_of(text, g.inner, g.close);
        static const std::set<std::string> keywords = {"DEPENDENCIES", "LIBRARY_NAME", "ADD_LINTER_TESTS",
                                                       "SKIP_INSTALL", "SKIP_GROUP_MEMBERSHIP_CHECK"};
        std::size_t first = tokens.size(), last = tokens.size();
        for (std::size_t i = 0; i < tokens.size(); ++i)
            if (tokens[i].text == "DEPENDENCIES") {
                first = last = i;
                while (last + 1 < tokens.size() && !keywords.count(tokens[last + 1].text)) ++last;
            }
        std::vector<std::string> missing;
        for (const auto& d : deps) {
            bool there = false;
            for (std::size_t i = first + 1; i <= last && i < tokens.size(); ++i) there = there || tokens[i].text == d;
            if (!there) missing.push_back(d);
        }
        if (!missing.empty()) {
            const std::size_t at = first == tokens.size() ? tokens.back().at + tokens.back().text.size()
                                                          : tokens[last].at + tokens[last].text.size();
            text.insert(at, std::string(first == tokens.size() ? " DEPENDENCIES " : " ") + joined(missing, " "));
            added.push_back("CMakeLists.txt: added " + joined(missing, " ") +
                            " to rosidl_generate_interfaces(DEPENDENCIES)");
        }
        // Its typesupport target, which the blocks link
        const auto ts = cmake_calls(text, "rosidl_get_typesupport_target");
        if (!ts.empty()) {
            const auto t = tokens_of(text, ts[0].inner, ts[0].close);
            if (!t.empty()) target = t[0].text;
        } else {
            const auto g2 = cmake_calls(text, "rosidl_generate_interfaces")[0];
            text.insert(g2.close + 1,
                        "\nrosidl_get_typesupport_target(" + target + " ${PROJECT_NAME} rosidl_typesupport_cpp)");
            added.push_back("CMakeLists.txt: added rosidl_get_typesupport_target(" + target + ")");
        }
    }
    std::vector<std::string> found, linked;
    with_libraries(text, cmake_calls(text, "fw_add_blocks")[0], {"${" + target + "}"}, linked);
    std::vector<std::string> packages = {"rosidl_default_generators"};
    packages.insert(packages.end(), deps.begin(), deps.end());
    if (!with_finds(text, cmake_calls(text, "rosidl_generate_interfaces")[0].at, packages, found))
        return leave("it has no find_package() before rosidl_generate_interfaces() to put the others after");
    needs.added.insert(needs.added.end(), found.begin(), found.end());
    needs.added.insert(needs.added.end(), added.begin(), added.end());
    needs.added.insert(needs.added.end(), linked.begin(), linked.end());
    return text;
}

// package.xml for the project's own messages: rosidl's buildtool_depend, exec_depend and member_of_group after
// its last buildtool_depend; a <depend> for each package its fields use
std::string package_xml_with_message(const std::string& before, const std::vector<std::string>& deps,
                                     BuildNeeds& needs) {
    std::string text = before;
    std::string insert, indent = "  ";
    std::size_t at = text.rfind("</buildtool_depend>");
    if (at == std::string::npos) {
        needs.left.push_back(
            "package.xml was not changed for the message: it has no <buildtool_depend> to put rosidl's after");
        return before;
    }
    const auto line = text.rfind('\n', at);
    const auto start = line == std::string::npos ? 0 : line + 1;
    indent = text.substr(start, text.find('<', start) - start);
    at = text.find('\n', at);
    if (at == std::string::npos) at = text.size();
    for (const auto& [tag, value] :
         std::vector<std::pair<std::string, std::string>>{{"buildtool_depend", "rosidl_default_generators"},
                                                          {"exec_depend", "rosidl_default_runtime"},
                                                          {"member_of_group", "rosidl_interface_packages"}})
        if (text.find(">" + value + "</" + tag + ">") == std::string::npos) {
            insert += "\n" + indent + "<" + tag + ">" + value + "</" + tag + ">";
            needs.added.push_back("package.xml: added <" + tag + ">" + value + "</" + tag + ">");
        }
    text.insert(at, insert);
    return deps.empty() ? text : package_xml_with(text, deps, needs);
}
}  // namespace

// Both files, for what the scaffolded file uses. This package's own messages are generated in it, which is more than a
// line to add: they are left to be said. write: false only computes needs (for fw spec check).
BuildNeeds add_build_needs(const std::string& root, const ScaffoldTypes& types, bool write) {
    BuildNeeds needs;
    const std::string own = package_name(root);
    std::vector<std::string> packages;
    for (const auto& p : types.ros_packages)
        if (p != own) packages.push_back(p);
    std::vector<std::pair<std::string, std::string>> fw_pkgs;
    for (const auto& kv : types.fw_packages)
        if (kv.first != own) fw_pkgs.push_back(kv);
    std::vector<std::string> xml_pkgs = packages;
    for (const auto& [p, _] : fw_pkgs)
        if (std::find(xml_pkgs.begin(), xml_pkgs.end(), p) == xml_pkgs.end()) xml_pkgs.push_back(p);
    const fs::path cmake = fs::path(root) / "CMakeLists.txt", xml = fs::path(root) / "package.xml";
    std::string cmake_text, xml_text;
    if (!read_text(cmake, cmake_text)) {
        needs.left.push_back("CMakeLists.txt was not changed: it cannot be read");
    } else {
        if (packages.size() != types.ros_packages.size() &&
            cmake_calls(cmake_text, "rosidl_generate_interfaces").empty())
            needs.left.push_back("CMakeLists.txt was not changed for " + own +
                                 "'s own messages: it has no rosidl_generate_interfaces()");
        const std::string now = packages.empty() && fw_pkgs.empty() && !types.ros
                                    ? cmake_text
                                    : cmake_with(cmake_text, packages, fw_pkgs, types.ros, types.image, needs);
        if (write && now != cmake_text && !(std::ofstream(cmake, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("CMakeLists.txt was not changed: it cannot be written");
    }
    if (xml_pkgs.empty()) return needs;
    if (!read_text(xml, xml_text)) {
        needs.left.push_back("package.xml was not changed: it cannot be read");
    } else {
        const std::string now = package_xml_with(xml_text, xml_pkgs, needs);
        if (write && now != xml_text && !(std::ofstream(xml, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back("package.xml was not changed: it cannot be written");
    }
    return needs;
}
BuildNeeds plan_build_needs(const std::string& root, const ScaffoldTypes& types,
                            const std::map<std::string, std::string>& unsaved, std::vector<BuildFileChange>& changes) {
    BuildNeeds needs;
    const std::string own = package_name(root);
    std::vector<std::string> packages;
    for (const auto& p : types.ros_packages)
        if (p != own) packages.push_back(p);
    std::vector<std::pair<std::string, std::string>> fw_pkgs;
    for (const auto& kv : types.fw_packages)
        if (kv.first != own) fw_pkgs.push_back(kv);
    std::vector<std::string> xml_pkgs = packages;
    for (const auto& [p, _] : fw_pkgs)
        if (std::find(xml_pkgs.begin(), xml_pkgs.end(), p) == xml_pkgs.end()) xml_pkgs.push_back(p);
    auto load_file = [&](const std::string& rel, std::string& out) -> bool {
        if (const auto it = unsaved.find(rel); it != unsaved.end()) {
            out = it->second;
            return true;
        }
        return read_text(fs::path(root) / rel, out);
    };
    std::string cmake_text;
    if (!load_file("CMakeLists.txt", cmake_text)) {
        needs.left.push_back("CMakeLists.txt was not changed: it cannot be read");
    } else {
        if (packages.size() != types.ros_packages.size() &&
            cmake_calls(cmake_text, "rosidl_generate_interfaces").empty())
            needs.left.push_back("CMakeLists.txt was not changed for " + own +
                                 "'s own messages: it has no rosidl_generate_interfaces()");
        const std::string now = packages.empty() && fw_pkgs.empty() && !types.ros
                                    ? cmake_text
                                    : cmake_with(cmake_text, packages, fw_pkgs, types.ros, types.image, needs);
        if (now != cmake_text) changes.push_back({"CMakeLists.txt", cmake_text, now});
    }
    if (xml_pkgs.empty()) return needs;
    std::string xml_text;
    if (!load_file("package.xml", xml_text)) {
        needs.left.push_back("package.xml was not changed: it cannot be read");
    } else {
        const std::string now = package_xml_with(xml_text, xml_pkgs, needs);
        if (now != xml_text) changes.push_back({"package.xml", xml_text, now});
    }
    return needs;
}
// The project's own message in both files
BuildNeeds add_message_build(const std::string& root, const std::string& msg, const std::vector<std::string>& deps) {
    BuildNeeds needs;
    for (const bool cmake : {true, false}) {
        const fs::path file = fs::path(root) / (cmake ? "CMakeLists.txt" : "package.xml");
        std::string text;
        if (!read_text(file, text)) {
            needs.left.push_back(file.filename().string() + " was not changed: it cannot be read");
            continue;
        }
        const std::string now = cmake ? cmake_with_message(text, msg, deps, needs)
                                      : package_xml_with_message(text, deps, needs);
        if (now != text && !(std::ofstream(file, std::ios::binary | std::ios::trunc) << now).flush())
            needs.left.push_back(file.filename().string() + " was not changed: it cannot be written");
    }
    return needs;
}
BuildNeeds plan_message_build(const std::string& root, const std::string& msg, const std::vector<std::string>& deps,
                              const std::map<std::string, std::string>& unsaved,
                              std::vector<BuildFileChange>& changes) {
    BuildNeeds needs;
    for (const bool cmake : {true, false}) {
        const std::string rel = cmake ? "CMakeLists.txt" : "package.xml";
        std::string text;
        if (const auto it = unsaved.find(rel); it != unsaved.end()) {
            text = it->second;
        } else if (!read_text(fs::path(root) / rel, text)) {
            needs.left.push_back(rel + " was not changed: it cannot be read");
            continue;
        }
        const std::string now = cmake ? cmake_with_message(text, msg, deps, needs)
                                      : package_xml_with_message(text, deps, needs);
        if (now != text) changes.push_back({rel, text, now});
    }
    return needs;
}
}  // namespace fw_cli
