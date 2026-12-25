// fw types.
//
//   fw types [--json] [--stdin-files] [--root <project>]
//       Every type a port can have, for the editor's type picker: fw's built-in types,
//       the fw types of the common .msg, the types the blocks of built packages use, unbuilt project headers and
//       msg/*.msg, and the .msg types of the ROS environment (share/<pkg>/msg under AMENT_PREFIX_PATH). With --json,
//       also lists services (ROS share/<pkg>/srv/*.srv and the project's own service structs with Request/Response).
//       Each with its group, its .msg form (none: it cannot cross boxes), and its C++ name and header when known; a
//       type of this project's package has its header only when it is registered in a header file. A built package's
//       FW_PARAMS or FW_HARDWARE says so ("struct": params or hardware): its ID, a C++ name, does not.
#include "cli.hpp"

namespace fw_cli {
// ---- fw types: every type a port can have, for the editor's type picker ----

// The package's name in <root>/package.xml; empty when there is none
std::string package_name(const std::string& root) {
    return root.empty() ? "" : fw::internal::package_xml(root, "name");
}
namespace {
// The interfaces of the ROS environment, sorted by ID: share/<pkg>/<kind>/*.<kind> (kind: msg or srv) under each prefix
// of AMENT_PREFIX_PATH; the first prefix that has one wins, and one in `seen` is left out
struct RosInterface {
    std::string id, pkg, name;
};
std::vector<RosInterface> ros_interfaces(const std::string& kind, std::set<std::string>& seen) {
    std::vector<RosInterface> found;
    for (const auto& prefix : ament_prefixes()) {
        std::error_code ec;
        const fs::path share = fs::path(prefix) / "share";
        if (!fs::is_directory(share, ec)) continue;
        for (const auto& pkg : fs::directory_iterator(share, ec)) {
            const fs::path folder = pkg.path() / kind;
            const std::string p = pkg.path().filename().string();
            if (!is_identifier(p) || !fs::is_directory(folder, ec)) continue;
            for (const auto& f : fs::directory_iterator(folder, ec)) {
                const std::string name = f.path().stem().string();
                if (f.path().extension() != "." + kind || !is_identifier(name)) continue;
                std::string id = p + "/" + kind + "/" + name;
                if (seen.insert(id).second) found.push_back({std::move(id), p, name});
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return found;
}

TypeRow message_row(const std::string& pkg, const std::string& name, const std::string& group) {
    const std::string id = pkg + "/msg/" + name;
    return {id, "ros", group, id, pkg + "::msg::" + name, pkg + "/msg/" + message_header(name) + ".hpp", {}, false};
}

ServiceRow service_row(const std::string& pkg, const std::string& name) {
    const std::string id = pkg + "/srv/" + name;
    return {id,
            "ros",
            pkg,
            pkg + "::srv::" + name,
            pkg + "/srv/" + message_header(name) + ".hpp",
            id + "_Request",
            id + "_Response"};
}

std::string types_json(const std::vector<TypeRow>& rows, const std::vector<ServiceRow>& services,
                       const std::vector<std::string>& errors) {
    auto opt = [](const std::string& s) { return s.empty() ? std::string("null") : fw::json_string(s); };
    std::string out = "{\"fw_types\":1,\"types\":[";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        out += std::string(i ? ",\n" : "\n") + "{\"id\":" + fw::json_string(r.id) +
               ",\"source\":" + fw::json_string(r.source) + ",\"group\":" + fw::json_string(r.group) +
               ",\"wire\":" + opt(r.wire) + ",\"cpp\":" + opt(r.cpp) + ",\"header\":" + opt(r.header) +
               ",\"enum\":" + (r.is_enum ? strings_json(r.enum_names) : std::string("null"));
        if (!r.cmake_package.empty())
            out += ",\"cmake_package\":" + fw::json_string(r.cmake_package) +
                   ",\"cmake_target\":" + opt(r.cmake_target);
        if (!r.structure.empty()) out += ",\"struct\":" + fw::json_string(r.structure);
        out += "}";
    }
    out += "\n],\"services\":[";
    for (std::size_t i = 0; i < services.size(); ++i) {
        const auto& s = services[i];
        out += std::string(i ? ",\n" : "\n") + "{\"id\":" + opt(s.id) + ",\"source\":" + fw::json_string(s.source) +
               ",\"group\":" + fw::json_string(s.group) + ",\"cpp\":" + opt(s.cpp) + ",\"header\":" + opt(s.header) +
               ",\"request\":" + opt(s.request) + ",\"response\":" + opt(s.response) + "}";
    }
    return out + "\n],\"errors\":" + strings_json(errors) + "}\n";
}

// What the headers under params/ and types/ register and no built block uses yet (so no manifest has it). Read from
// the text (unsaved text overrides disk, and adds unsaved headers): one declared elsewhere is typed by hand
template <typename Add>
void declared_types(const std::string& root, const std::string& own, const std::map<std::string, std::string>& unsaved,
                    Add&& add) {
    if (root.empty()) return;
    std::error_code ec;
    for (const char* dir : {"params", "types"}) {
        const std::string prefix = std::string(dir) + "/";
        std::map<std::string, std::optional<std::string>> sources;
        for (const auto& f : fs::directory_iterator(fs::path(root) / dir, ec))
            if (f.is_regular_file(ec) && is_header(f.path()))
                sources.emplace(prefix + f.path().filename().string(), std::nullopt);
        for (const auto& [rel, text] : unsaved)
            if (starts_with(rel, prefix) && rel.find('/', prefix.size()) == std::string::npos && is_header(rel))
                sources[rel] = text;
        for (const auto& [rel, override_text] : sources) {
            std::string disk;
            if (!override_text && !read_text(fs::path(root) / rel, disk)) continue;
            for (auto& r : registrations(override_text ? *override_text : disk))
                add(TypeRow{std::move(r.id), "package", own + " (not built)", std::move(r.wire), std::move(r.cpp), rel,
                            std::move(r.names), r.is_enum});
        }
    }
}

// The project's own msg/*.msg not built yet: listed as ROS messages under "<own> (not built)"
// after ros_message_types so built ones keep "<own>".
template <typename Add>
void declared_messages(const std::string& root, const std::string& own,
                       const std::map<std::string, std::string>& unsaved, Add&& add) {
    if (root.empty() || own.empty() || !is_identifier(own)) return;
    std::set<std::string> names;
    std::error_code ec;
    const fs::path msg_dir = fs::path(root) / "msg";
    if (fs::is_directory(msg_dir, ec)) {
        for (const auto& f : fs::directory_iterator(msg_dir, ec))
            if (f.is_regular_file(ec) && f.path().extension() == ".msg") names.insert(f.path().stem().string());
    }
    for (const auto& [rel, _] : unsaved) {
        if (rel.rfind("msg/", 0) == 0 && rel.find('/', 4) == std::string::npos && fs::path(rel).extension() == ".msg")
            names.insert(fs::path(rel).stem().string());
    }
    for (const auto& name : names) {
        if (!is_identifier(name)) continue;
        add(message_row(own, name, own + " (not built)"));
    }
}
}  // namespace

// Every row of fw types for the project at root (empty: none), in its order; what could not be read goes to errors
std::vector<TypeRow> collect_types(const std::string& root, std::vector<std::string>& errors,
                                   const std::map<std::string, std::string>& unsaved) {
    const std::string own = package_name(root);
    std::vector<TypeRow> rows;
    std::set<std::string> seen;
    auto add = [&](TypeRow r) {
        if (seen.insert(r.id).second) rows.push_back(std::move(r));
    };
    // fw's own: the built-in numeric types (in-process), then the fw types of the common .msg (fw/ros/msgs)
    for (const auto& [id, cpp] : std::vector<std::pair<std::string, std::string>>{{"fw/bool", "bool"},
                                                                                  {"fw/int32", "std::int32_t"},
                                                                                  {"fw/int64", "std::int64_t"},
                                                                                  {"fw/float32", "float"},
                                                                                  {"fw/float64", "double"},
                                                                                  {"fw/string", "std::string"}})
        add({id, "fw", "fw", "", cpp, "", {}, false});
    for (const auto& group : fw_messages())
        for (const auto& n : group.names)
            add({"fw/" + n,
                 "fw_messages",
                 "fw " + group.header,
                 group.package + "/msg/" + n,
                 "fw::" + n,
                 "fw/ros/msgs/" + group.header + ".hpp",
                 {},
                 false});

    // Built packages: the types their blocks use. A header is given only for this project's package, where the
    // registration's file is relative to the package root, which is on the include path (fw_add_blocks)
    const auto idx = fw::read_package_index();
    errors.insert(errors.end(), idx.errors.begin(), idx.errors.end());
    std::vector<std::pair<std::string, YAML::Node>> later;  // .msg types: after the ROS scan
    for (const auto& p : idx.packages) {
        YAML::Node m;
        try {
            m = YAML::Load(p.json);
        } catch (const std::exception& e) {
            errors.push_back(p.manifest_path + ": " + e.what());
            continue;
        }
        std::map<std::string, std::string> structures;  // of the types below, those that are FW_PARAMS or FW_HARDWARE
        for (const auto& s : m["params"])
            structures[s["type"].as<std::string>("")] = s["hardware"].as<bool>(false) ? "hardware" : "params";
        for (const auto& t : m["types"]) {
            const std::string id = t["name"].as<std::string>("");
            if (id.empty()) continue;
            if (id.find("/msg/") != std::string::npos || id.find("/srv/") != std::string::npos) {
                later.emplace_back(p.package, t);
                continue;
            }
            auto str = [&](const char* k) { return t[k] && !t[k].IsNull() ? t[k].as<std::string>() : std::string(); };
            TypeRow r{id, "package", p.package, str("wire"), str("cpp"), "", {}, false, "", ""};
            const std::string file = str("file");
            const std::string pub_hdr = str("public_header");
            if (p.package == own && !file.empty() && !fs::path(file).is_absolute() && is_header(file)) {
                r.header = file;
            } else if (p.package != own && !pub_hdr.empty() && is_header(pub_hdr)) {
                r.header = pub_hdr;
                r.cmake_package = p.cmake_package.empty() ? p.package : p.cmake_package;
                r.cmake_target = p.cmake_types_target.empty() ? (r.cmake_package + "::types") : p.cmake_types_target;
            }
            if (t["enum"] && t["enum"].IsSequence()) {
                r.is_enum = true;
                for (const auto& v : t["enum"]) r.enum_names.push_back(v.as<std::string>());
            }
            if (const auto s = structures.find(id); s != structures.end()) r.structure = s->second;
            add(std::move(r));
        }
    }
    // A built type of this project whose manifest row names no header (FW_PARAMS records none) takes what its
    // declaration gives, so a block scaffolded after the build includes it as one scaffolded before does
    std::map<std::string, std::size_t> headerless;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].source == "package" && rows[i].group == own && rows[i].header.empty()) headerless[rows[i].id] = i;
    declared_types(root, own, unsaved, [&](TypeRow r) {
        if (const auto it = headerless.find(r.id); it != headerless.end()) {
            TypeRow& built = rows[it->second];
            if (built.cpp.empty()) built.cpp = r.cpp;
            built.header = r.header;
        } else {
            add(std::move(r));
        }
    });
    for (const auto& i : ros_interfaces("msg", seen)) rows.push_back(message_row(i.pkg, i.name, i.pkg));
    for (const auto& [pkg, t] : later) {  // a .msg type no prefix has (the environment changed since the build)
        const std::string id = t["name"].as<std::string>(), p = id.substr(0, id.find('/'));
        add(message_row(p, id.substr(id.rfind('/') + 1), p));
    }
    declared_messages(root, own, unsaved, add);
    return rows;
}

// Every service for CALLS, SERVES and ROS service boundaries: the project's own service
// structs (paired Request/Response in types/*.hpp), then ROS share/<pkg>/srv/*.srv under AMENT_PREFIX_PATH.
std::vector<ServiceRow> collect_services(const std::string& root, const std::map<std::string, std::string>& unsaved) {
    const std::string own = package_name(root);
    std::vector<ServiceRow> rows;
    std::set<std::string> seen_srv;
    std::set<std::pair<std::string, std::string>> built_own;
    std::vector<std::string> later_srv;

    const auto idx = fw::read_package_index();
    for (const auto& p : idx.packages) {
        YAML::Node m;
        try {
            m = YAML::Load(p.json);
        } catch (const std::exception&) { continue; }
        for (const auto& b : m["blocks"]) {
            for (const char* key : {"calls", "serves"}) {
                if (!b[key] || !b[key].IsSequence()) continue;
                for (const auto& c : b[key]) {
                    const std::string req = c["request"].as<std::string>(""), res = c["response"].as<std::string>("");
                    if (req.empty() || res.empty()) continue;
                    if (p.package == own) built_own.insert({req, res});
                    if (req.find("/srv/") != std::string::npos && req.size() > 8 &&
                        req.compare(req.size() - 8, 8, "_Request") == 0)
                        later_srv.push_back(req.substr(0, req.size() - 8));
                }
            }
        }
    }

    // Paired FW_REGISTER_TYPE(<Outer>::Request, ...) and <Outer>::Response in types/
    std::map<std::string, std::pair<std::string, std::string>> reqs, ress;
    declared_types(root, own, unsaved, [&](TypeRow r) {
        if (r.is_enum || r.header.rfind("types/", 0) != 0) return;
        std::string c = r.cpp;
        if (c.rfind("::", 0) == 0) c.erase(0, 2);
        if (c.size() > 9 && c.compare(c.size() - 9, 9, "::Request") == 0)
            reqs.emplace(c.substr(0, c.size() - 9), std::make_pair(r.id, r.header));
        else if (c.size() > 10 && c.compare(c.size() - 10, 10, "::Response") == 0)
            ress.emplace(c.substr(0, c.size() - 10), std::make_pair(r.id, r.header));
    });
    for (const auto& [outer, rq] : reqs) {
        const auto it = ress.find(outer);
        if (it == ress.end()) continue;
        const bool built = built_own.count({rq.first, it->second.first}) > 0;
        const std::string group = own.empty() ? "package" : built ? own : (own + " (not built)");
        rows.push_back({"", "package", group, outer, rq.second, rq.first, it->second.first});
    }

    for (const auto& i : ros_interfaces("srv", seen_srv)) rows.push_back(service_row(i.pkg, i.name));
    for (const auto& id : later_srv) {
        if (!seen_srv.insert(id).second) continue;
        const auto first = id.find('/'), last = id.rfind('/');
        if (first == std::string::npos || last == first) continue;
        const std::string p = id.substr(0, first), name = id.substr(last + 1);
        if (!is_identifier(p) || !is_identifier(name)) continue;
        rows.push_back(service_row(p, name));
    }
    return rows;
}

int types(int argc, char** argv) {
    bool json = false, stdin_files = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--stdin-files") stdin_files = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return bad_argument("types", a);
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    std::map<std::string, std::string> unsaved;
    if (stdin_files) {
        const std::string text(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
        try {
            const YAML::Node doc = YAML::Load(text);
            std::string why;
            if (!doc.IsMap() || !read_files_map(doc["files"], root, unsaved, why)) {
                std::fprintf(stderr, "fw types: --stdin-files: %s\n",
                             why.empty() ? "reads {\"files\": {<path>: <text>}}" : why.c_str());
                return 1;
            }
        } catch (const YAML::Exception& e) {
            std::fprintf(stderr, "fw types: --stdin-files: not JSON: %s\n", e.what());
            return 1;
        }
    }
    std::vector<std::string> errors;
    const auto rows = collect_types(root, errors, unsaved);
    if (json) {
        const auto services = collect_services(root, unsaved);
        std::fputs(types_json(rows, services, errors).c_str(), stdout);
        return 0;
    }
    print_all("fw types: ", errors);
    for (const auto& r : rows)
        std::printf("%-40s %-24s %s\n", r.id.c_str(), r.group.c_str(), r.wire.empty() ? "in-process" : r.wire.c_str());
    return 0;
}
}  // namespace fw_cli
