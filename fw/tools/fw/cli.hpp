// What the files of fw (tools/fw/<command>.cpp) share: each declaration in the order fw.cpp had, under the file
// that defines it; the types they share are defined here.
#pragma once

#include <fcntl.h>
#include <spawn.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

#include "fw/agent.hpp"
#include "fw/container.hpp"
#include "fw/data_file.hpp"
#include "fw/graph_file.hpp"
#include "fw/launch_file.hpp"
#include "fw/loader.hpp"
#include "fw/manifest.hpp"
#include "fw/package_index.hpp"
#include "fw/registry.hpp"
#include "fw/robot_file.hpp"
#include "fw/robot_hardware.hpp"
#include "fw/sim_protocol.hpp"
#include "fw/tree_file.hpp"
#include "../../src/bt_xml.hpp"
#include "../../src/package_xml.hpp"
#include "../../src/rec.hpp"
#include "../../src/robot_compare.hpp"
#include "../../src/json.hpp"
#include "../../src/text.hpp"
#include "../../src/write_text.hpp"

namespace fw_cli {
using fw::internal::ament_prefixes;
using fw::internal::bool_or;
using fw::internal::ends_with;
using fw::internal::find_member;
using fw::internal::has;
using fw::internal::joined;
using fw::internal::Json;
using fw::internal::json_string;
using fw::internal::list_of;
using fw::internal::member;
using fw::internal::need;
using fw::internal::need_bool;
using fw::internal::need_num;
using fw::internal::need_str;
using fw::internal::num_or;
using fw::internal::parse_json;
using fw::internal::read_text;
using fw::internal::split;
using fw::internal::starts_with;
using fw::internal::str_or;
using fw::internal::strings_json;
using fw::internal::strings_of;
using fw::internal::trim;
using fw::internal::write_text;
using fw::internal::write_texts;
namespace fs = std::filesystem;
// commands.cpp
struct Command {
    const char* name;
    const char* group;                  // its heading in fw help
    const char* arguments;              // in fw help's list
    const char* summary;                // the same
    int (*run)(int argc, char** argv);  // with what follows the name
    std::string usage;                  // its lines: "fw <name> ..."; one that goes on is indented
    std::string about;                  // what fw help <name> says besides; may be empty
};
const Command* find_command(const std::string& name);  // null: there is none
std::string command_list();                            // fw help's
int print_command_help(const std::string& name);       // "": the list
// What is wrong with the arguments of command ("launch", "spec show"), then its lines of the usage, on stderr; 2
int bad_usage(const std::string& command, const std::string& why);
// An argument that command does not read: an option there is not or with no value after it, or one argument too many
int bad_argument(const std::string& command, const std::string& arg);
int completion(int argc, char** argv);

// cli.cpp
void print_all(const char* prefix, const std::vector<std::string>& lines);

// manifest.cpp
int merged();

// check.cpp
bool target_arg(const char* v, fw::Target& t);
// explain: after the messages, each coded diagnostic's cause and fix (fw check --explain)
std::optional<fw::GraphFile> checked_graph(const std::string& path, std::optional<fw::Target> target = std::nullopt,
                                           bool explain = false);
bool profile_arg(const char* v, fw::Profile& p);
int check(int argc, char** argv);

// launch.cpp
int launch(int argc, char** argv);

// new.cpp
int new_project(int argc, char** argv);

// manifest.cpp
int manifest(int argc, char** argv);

// cli.cpp
std::string project_root_from(const fs::path& start);
// True when rel is a relative path staying strictly inside root (normalized, trailing separator check)
bool is_under_root(const std::string& root, const std::string& rel);
// Reads a JSON map {"<rel>": "<text>"} and validates every key stays under root
bool read_files_map(const Json& node, const std::string& root, std::map<std::string, std::string>& files,
                    std::string& why);
// fw_agent's answer; none, and why in error, when there is no answer or it is not JSON
std::optional<Json> agent_request(const std::string& request, std::string& error);
std::string where_of(const Json& l);

// scaffold.cpp
bool is_identifier(const std::string& s);
std::string message_header(const std::string& name);
// The port types of include/fw/ros/msgs. This tool does not link ROS, so it cannot ask them; check_fw_scaffold.py
// compares this table with those headers.
struct FwMessages {
    std::string header, package;
    std::vector<std::string> names;
};
const std::vector<FwMessages>& fw_messages();
// fw's own port types that are not messages: they stay in the box. Header and library empty: fw/fw.hpp has them
struct FwOwnType {
    std::string id, cpp, header, library;
};
const std::vector<FwOwnType>& fw_own_types();
// Writes a new file of the project (rel to its root) and says so unless quiet; false, with why on stderr, when it
// cannot
bool write_new_file(const std::string& root, const std::string& rel, const std::string& text, bool quiet);
struct TypeRow;
struct ScaffoldTypes {
    std::vector<std::string> includes, ros_packages;
    std::vector<std::pair<std::string, std::string>>
        fw_packages;                        // installed fw packages: {cmake_package, cmake_target}
    std::vector<std::string> fw_libraries;  // fw's own libraries its types need besides fw::ros: fw::image, fw::tf
    bool ros = false;                       // it links fw::ros whatever its types: a ROS boundary, an mcap driver
    // This project's and installed fw packages' types (C++ name and header), by type ID
    std::map<std::string, std::pair<std::string, std::string>> own;
    // External installed fw package metadata by type ID: {cmake_package, cmake_target}
    std::map<std::string, std::pair<std::string, std::string>> own_pkg;
    void know(const TypeRow& t);  // a type as fw types lists it
    // Whether CMakeLists.txt or package.xml must change for it
    bool links_anything() const {
        return !ros_packages.empty() || !fw_packages.empty() || !fw_libraries.empty() || ros;
    }

    void needs(std::vector<std::string>& list, const std::string& item) {
        if (std::find(list.begin(), list.end(), item) == list.end()) list.push_back(item);
    }
    void needs_fw_pkg(const std::string& pkg, const std::string& target) {
        if (pkg.empty()) return;
        for (const auto& [p, _] : fw_packages)
            if (p == pkg) return;
        fw_packages.emplace_back(pkg, target.empty() ? (pkg + "::types") : target);
    }

    // Only a name that says what it is in C++; the rest would be a guess, so it does not compile
    std::string cpp(const std::string& type) {
        if (type == "fw/File") return "fw::File";  // a file resource; fw/fw.hpp declares it
        for (const auto& t : fw_own_types())
            if (t.id == type) {
                if (!t.header.empty()) needs(includes, "#include \"" + t.header + "\"");
                if (!t.library.empty()) needs(fw_libraries, t.library);
                return t.cpp;
            }
        if (type.rfind("fw/", 0) == 0) {
            const std::string message = type.substr(3);
            for (const auto& group : fw_messages())
                if (std::find(group.names.begin(), group.names.end(), message) != group.names.end()) {
                    needs(includes, "#include \"fw/ros/msgs/" + group.header + ".hpp\"");
                    needs(ros_packages, group.package);
                    if (group.header == "image") needs(fw_libraries, "fw::image");
                    return "fw::" + message;
                }
        }
        if (const auto it = own.find(type); it != own.end()) {
            needs(includes, "#include \"" + it->second.second + "\"");
            if (const auto pit = own_pkg.find(type); pit != own_pkg.end())
                needs_fw_pkg(pit->second.first, pit->second.second);
            return it->second.first;
        }
        const auto first = type.find('/'), last = type.rfind('/');
        if (first != std::string::npos && last != first && type.substr(first + 1, last - first - 1) == "msg") {
            const std::string pkg = type.substr(0, first), name = type.substr(last + 1);
            if (is_identifier(pkg) && is_identifier(name)) {
                needs(includes, "#include <" + pkg + "/msg/" + message_header(name) + ".hpp>");
                needs(ros_packages, pkg);
                return pkg + "::msg::" + name;
            }
        }
        std::string todo = "TODO_";
        for (const char c : type.empty() ? std::string("type") : type)
            todo += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
        return todo;
    }
    // A service of CALLS or SERVES: a .srv's ID, <package>/srv/<Name>; empty when it is not one
    std::string srv(const std::string& type) {
        const auto first = type.find('/'), last = type.rfind('/');
        if (first == std::string::npos || last == first || type.substr(first + 1, last - first - 1) != "srv") return {};
        const std::string pkg = type.substr(0, first), name = type.substr(last + 1);
        if (!is_identifier(pkg) || !is_identifier(name)) return {};
        needs(includes, "#include <" + pkg + "/srv/" + message_header(name) + ".hpp>");
        needs(ros_packages, pkg);
        return pkg + "::srv::" + name;
    }
    // A type a spec spells itself ({"cpp"}): written as spelled. Its header is its ID's, or
    // the one of this project's type with that C++ name; a service struct's is its Request's.
    const std::pair<std::string, std::string>* own_by_cpp(std::string spelling) const {
        if (spelling.rfind("::", 0) == 0) spelling = spelling.substr(2);
        for (const auto& [id, row] : own) {
            const std::string c = row.first.rfind("::", 0) == 0 ? row.first.substr(2) : row.first;
            if (c == spelling || c == spelling + "::Request") return &row;
        }
        return nullptr;
    }
    std::string spelled(const std::string& id, const std::string& spelling) {
        if (spelling.empty()) return cpp(id);
        if (!id.empty()) cpp(id);  // its header
        else if (const auto* row = own_by_cpp(spelling)) needs(includes, "#include \"" + row->second + "\"");
        return spelling;
    }
    std::string srv_spelled(const std::string& id, const std::string& spelling) {
        if (spelling.empty()) return srv(id);
        if (!id.empty()) srv(id);
        else if (const auto* row = own_by_cpp(spelling)) needs(includes, "#include \"" + row->second + "\"");
        return spelling;
    }
    // Whether fw can name the type and include what declares it; a spec's type it cannot is a warning
    bool known(const std::string& id, const std::string& spelling, bool service = false) const {
        ScaffoldTypes t = *this;
        if (id.empty()) return own_by_cpp(spelling) != nullptr;
        const std::string c = service ? t.srv(id) : t.cpp(id);
        return !c.empty() && c.rfind("TODO_", 0) != 0;
    }
    // A type's ID from a spec's C++ spelling, as fw spec show finds one: fw's own names, a .msg's, this
    // project's types; empty when there is none
    std::string id_of(std::string spelling) const {
        if (spelling.rfind("::", 0) == 0) spelling = spelling.substr(2);
        static const std::vector<std::pair<std::string, std::string>> builtin = {
            {"bool", "fw/bool"},          {"int", "fw/int32"},     {"std::int32_t", "fw/int32"},
            {"std::int64_t", "fw/int64"}, {"float", "fw/float32"}, {"double", "fw/float64"},
            {"std::string", "fw/string"}, {"fw::File", "fw/File"}};
        for (const auto& [c, id] : builtin)
            if (c == spelling) return id;
        const auto a = spelling.find("::"), b = a == std::string::npos ? a : spelling.find("::", a + 2);
        if (b != std::string::npos && spelling.find("::", b + 2) == std::string::npos) {
            const std::string pkg = spelling.substr(0, a), mid = spelling.substr(a + 2, b - a - 2),
                              name = spelling.substr(b + 2);
            if ((mid == "msg" || mid == "srv") && is_identifier(pkg) && is_identifier(name))
                return pkg + "/" + mid + "/" + name;
        }
        if (spelling.rfind("fw::", 0) == 0)
            for (const auto& group : fw_messages())
                if (std::find(group.names.begin(), group.names.end(), spelling.substr(4)) != group.names.end())
                    return "fw/" + spelling.substr(4);
        for (const auto& [id, row] : own)
            if ((row.first.rfind("::", 0) == 0 ? row.first.substr(2) : row.first) == spelling) return id;
        return {};
    }
};

// registrations.cpp
// A FW_REGISTER_TYPE, FW_ENUM, FW_PARAMS or FW_HARDWARE that starts a line of a header, as it is written there. One
// made by a macro of the project's own is not seen.
struct Registration {
    std::string cpp;   // the C++ type
    std::string id;    // its name in graphs; FW_PARAMS, FW_HARDWARE: the C++ name
    std::string wire;  // the .msg type it crosses boxes as; empty: it cannot
    std::string view;  // the .msg type a tap has it as (VIEW); empty: none
    bool is_enum = false;
    std::vector<std::string> names;  // FW_ENUM's
};
std::vector<Registration> registrations(const std::string& header);
bool is_header(const fs::path& file);

// types.cpp
struct TypeRow {
    std::string id, source, group, wire, cpp, header;  // empty wire: in-process (cannot cross boxes)
    std::vector<std::string> enum_names;
    bool is_enum = false;
    std::string cmake_package = {}, cmake_target = {};  // non-empty for installed external fw packages
    std::string structure = {};  // params or hardware: a built package's FW_PARAMS or FW_HARDWARE
};
// The rows ScaffoldTypes::own takes: a project's own types and those of installed fw packages
inline void ScaffoldTypes::know(const TypeRow& t) {
    if (t.source != "package" || t.header.empty() || t.cpp.empty()) return;
    own[t.id] = {t.cpp, t.header};
    if (!t.cmake_package.empty()) own_pkg[t.id] = {t.cmake_package, t.cmake_target};
}
struct ServiceRow {
    std::string id;  // ROS .srv ID (<pkg>/srv/<Name>); empty for a project service struct (named by cpp)
    std::string source, group, cpp, header, request, response;
};
std::string package_name(const std::string& root);
std::vector<TypeRow> collect_types(const std::string& root, std::vector<std::string>& errors,
                                   const std::map<std::string, std::string>& unsaved = {});
std::vector<ServiceRow> collect_services(const std::string& root,
                                         const std::map<std::string, std::string>& unsaved = {});
int types(int argc, char** argv);

// scaffold_build.cpp
// The file would not build until its packages are found and linked, so they are added where the two files say such
// things already. Only what is missing is added, so a second run changes nothing; a file whose form is not the one
// fw new writes is left as it is, and what it needs is said instead.
struct BuildNeeds {
    std::vector<std::string> added;  // "CMakeLists.txt: added find_package(sensor_msgs REQUIRED)"
    std::vector<std::string> left;   // what was not added, and why
};
void print_needs(const BuildNeeds& needs);
struct BuildFileChange {
    std::string rel;     // "CMakeLists.txt" or "package.xml"
    std::string before;  // original content
    std::string after;   // updated content
};
BuildNeeds add_build_needs(const std::string& root, const ScaffoldTypes& types);
BuildNeeds plan_build_needs(const std::string& root, const ScaffoldTypes& types,
                            const std::map<std::string, std::string>& unsaved, std::vector<BuildFileChange>& changes);
// The project's own message, msg/<Name>.msg, in CMakeLists.txt and package.xml, with the packages its fields use
BuildNeeds add_message_build(const std::string& root, const std::string& msg, const std::vector<std::string>& deps);
BuildNeeds plan_message_build(const std::string& root, const std::string& msg, const std::vector<std::string>& deps,
                              const std::map<std::string, std::string>& unsaved, std::vector<BuildFileChange>& changes);

// scaffold_adapter.cpp
struct AdapterMsg {
    std::string pkg, name;  // sensor_msgs, JointState
    std::string id() const { return pkg + "/msg/" + name; }
    std::string cpp() const { return pkg + "::msg::" + name; }
    std::string include() const { return pkg + "/msg/" + message_header(name) + ".hpp"; }
};
std::string adapter_specialization(const std::string& cpp, const std::string& id, const AdapterMsg& m,
                                   const std::vector<std::string>& members, const std::string& where,
                                   const std::vector<std::string>& fields);
std::string adapter_includes(const AdapterMsg& m);
// types/<name>_ros.hpp: the TypeAdapter of a type that header declares
std::string adapter_file(const std::string& cpp, const std::string& id, const std::string& header, const AdapterMsg& m,
                         const std::vector<std::string>& members, const std::vector<std::string>& fields);
BuildNeeds adapter_build_needs(const std::string& root, const AdapterMsg& m, bool quiet = false);
// why given: what is wrong goes there instead of to stderr (a spec's problem)
std::optional<AdapterMsg> adapter_target(const std::string& to, std::vector<std::string>& fields,
                                         std::string* why = nullptr);
int scaffold_adapter(int argc, char** argv);

// scaffold_struct.cpp
int scaffold_struct(int argc, char** argv);
// Functions that go with a type: declared after it in its header, their bodies to fill in types/<name>.cpp
struct TypeStubs {
    std::vector<std::pair<std::string, std::string>> signatures;  // a function's name, and its declaration
    std::string declared, bodies;
};
TypeStubs view_stubs(const std::string& name, const std::string& function, const std::string& msg);  // VIEW(msg, &fn)
TypeStubs store_stubs(const std::string& name);                                                      // fw_save, fw_load
// types/<name>.cpp with those bodies; ns empty: the global namespace
std::string type_source(const std::string& name, const std::string& ns, const std::string& header, bool view,
                        bool store, const std::string& bodies);

// scaffold.cpp
int scaffold(int argc, char** argv);

// bt.cpp
std::string under_graphs(const fs::path& p, std::string& graphs, const char* what, const char* tool);
int bt(int argc, char** argv);

// data.cpp
int data(int argc, char** argv);

// params.cpp
int params(int argc, char** argv);
int params_edit(int argc, char** argv);  // what follows fw params edit

// graph.cpp
int graph(int argc, char** argv);

// tree.cpp
int tree(int argc, char** argv);

// running.cpp
int ps(int argc, char** argv);
int stop(int argc, char** argv);
int stats(int argc, char** argv);
int tap(int argc, char** argv);
int crashes(int argc, char** argv);
int build(int argc, char** argv);

// packages.cpp
int packages(int argc, char** argv);

// pack.cpp
int pack(int argc, char** argv);

// docs.cpp
std::optional<fs::path> user_docs_dir();
std::optional<fs::path> builtin_api_docs_dir();
int docs(int argc, char** argv);

// doctor.cpp
int doctor(int argc, char** argv);
// explain.cpp
int explain(int argc, char** argv);
// A diagnostic code's cause and minimal fix (fw explain); null for a code it does not know
const char* explanation_cause(const std::string& code);
const char* explanation_fix(const std::string& code);

// robots.cpp
int robots(int argc, char** argv);

// robots_sync.cpp
// A robot of the project: robots/<folder>/robot.yaml
struct OwnRobot {
    std::string name;  // its robot.yaml's; empty: it cannot be read, and errors say why
    fs::path folder;
    std::vector<std::string> errors;
};
std::vector<OwnRobot> own_robots(const std::string& root);  // by folder; none without a project (root empty)
fw::internal::SharedRobot shared_of(const OwnRobot& robot);
// [{"path", "project", "shared"}, ...]
std::string robot_differences_json(const std::vector<fw::internal::RobotDifference>& differences);
int robots_diff(int argc, char** argv);
int robots_sync(int argc, char** argv);

// new.cpp
int skill(int argc, char** argv);

// sim_world.cpp
int sim(int argc, char** argv);
}  // namespace fw_cli
