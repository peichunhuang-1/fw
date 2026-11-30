// fw types.
//
//   fw types [--json] [--root <project>]
//       Every type a port can have, for the editor's type picker (§6 M6 / M8 supplement A1): fw's built-in types,
//       the fw types of the common .msg, the types the blocks of built packages use, and the .msg types of the ROS
//       environment (share/<pkg>/msg under AMENT_PREFIX_PATH). Each with its group, its .msg form (none: it cannot
//       cross boxes), and its C++ name and header when known; a type of this project's package has its header only
//       when it is registered in a header file.
#include "cli.hpp"

namespace fw_cli {
// ---- fw types (§6 M6 / M8 supplement A1): every type a port can have, for the editor's type picker ----

// The package's name in <root>/package.xml; empty when there is none
std::string package_name(const std::string& root) {
    if (root.empty()) return {};
    std::ifstream f(fs::path(root) / "package.xml");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string xml = ss.str();
    const auto b = xml.find("<name>"), e = xml.find("</name>");
    if (b == std::string::npos || e == std::string::npos || e < b) return {};
    std::string n = xml.substr(b + 6, e - b - 6);
    n.erase(0, n.find_first_not_of(" \t\r\n"));
    n.erase(n.find_last_not_of(" \t\r\n") + 1);
    return n;
}
namespace {
bool is_header_file(const std::string& file) {
    const auto ext = fs::path(file).extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

// .msg types of the ROS environment: share/<pkg>/msg/*.msg under each AMENT_PREFIX_PATH prefix; the first wins
void ros_message_types(std::vector<TypeRow>& rows, std::set<std::string>& seen) {
    const char* env = std::getenv("AMENT_PREFIX_PATH");
    std::stringstream prefixes(env ? env : "");
    std::vector<TypeRow> found;
    for (std::string prefix; std::getline(prefixes, prefix, ':');) {
        std::error_code ec;
        const fs::path share = fs::path(prefix) / "share";
        if (prefix.empty() || !fs::is_directory(share, ec)) continue;
        for (const auto& pkg : fs::directory_iterator(share, ec)) {
            const fs::path msg = pkg.path() / "msg";
            if (!fs::is_directory(msg, ec)) continue;
            const std::string p = pkg.path().filename().string();
            for (const auto& f : fs::directory_iterator(msg, ec)) {
                if (f.path().extension() != ".msg") continue;
                const std::string name = f.path().stem().string();
                if (!is_identifier(p) || !is_identifier(name)) continue;
                const std::string id = p + "/msg/" + name;
                if (!seen.insert(id).second) continue;
                found.push_back({id, "ros", p, id, p + "::msg::" + name, p + "/msg/" + message_header(name) + ".hpp", {}, false});
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const TypeRow& a, const TypeRow& b) { return a.id < b.id; });
    rows.insert(rows.end(), found.begin(), found.end());
}

std::string types_json(const std::vector<TypeRow>& rows, const std::vector<std::string>& errors) {
    auto opt = [](const std::string& s) { return s.empty() ? std::string("null") : fw::json_string(s); };
    std::string out = "{\"fw_types\":1,\"types\":[";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        out += std::string(i ? ",\n" : "\n") + "{\"id\":" + fw::json_string(r.id) + ",\"source\":" + fw::json_string(r.source) +
               ",\"group\":" + fw::json_string(r.group) + ",\"wire\":" + opt(r.wire) + ",\"cpp\":" + opt(r.cpp) +
               ",\"header\":" + opt(r.header) + ",\"enum\":" + (r.is_enum ? strings_json(r.enum_names) : std::string("null")) + "}";
    }
    return out + "\n],\"errors\":" + strings_json(errors) + "}\n";
}

// What the headers under params/ and types/ declare and no built block uses yet (so no manifest has it): the first
// argument of a FW_PARAMS, FW_HARDWARE, FW_REGISTER_TYPE or FW_ENUM (with its names: block editor plan 1.6c) that starts
// a line, as it is written. Read from the text:
// one declared elsewhere, or through a macro of the project's own, is not seen and is typed by hand as before.
template <typename Add>
void declared_types(const std::string& root, const std::string& own, Add&& add) {
    if (root.empty()) return;
    std::error_code ec;
    for (const char* dir : {"params", "types"}) {
        std::vector<fs::path> files;
        for (const auto& f : fs::directory_iterator(fs::path(root) / dir, ec))
            if (f.is_regular_file(ec) && is_header_file(f.path().string())) files.push_back(f.path());
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            std::ifstream in(file);
            for (std::string line; std::getline(in, line);) {
                // A robot's hardware (FW_HARDWARE, plan isaac-sim D10) is named as parameters are: by its C++ name
                const bool params = line.rfind("FW_PARAMS(", 0) == 0 || line.rfind("FW_HARDWARE(", 0) == 0;
                const bool is_enum = line.rfind("FW_ENUM(", 0) == 0;
                if (!params && !is_enum && line.rfind("FW_REGISTER_TYPE(", 0) != 0) continue;
                const auto open = line.find('('), end = line.find_first_of(",)", open);
                if (end == std::string::npos) continue;
                auto trimmed = [](std::string v) {
                    v.erase(0, v.find_first_not_of(" \t"));
                    v.erase(v.find_last_not_of(" \t") + 1);
                    return v;
                };
                const std::string cpp = trimmed(line.substr(open + 1, end - open - 1));
                std::string id = cpp, wire;  // FW_PARAMS, FW_HARDWARE: the C++ name is the ID
                std::vector<std::string> names;  // FW_ENUM's
                if (!params) {
                    const auto q1 = line.find('"', end), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                    if (line[end] != ',' || q2 == std::string::npos) continue;
                    id = line.substr(q1 + 1, q2 - q1 - 1);
                    // The third argument, which may be on the lines after: a .msg type is what it crosses boxes as,
                    // a VIEW is only for a tap. One that is not written as <pkg>::msg::<Name> is given as written.
                    std::string rest = line.substr(q2 + 1), third;
                    for (int depth = 1;;) {
                        std::size_t i = 0;
                        for (; i < rest.size() && depth > 0; ++i) depth += rest[i] == '(' ? 1 : rest[i] == ')' ? -1 : 0;
                        third += rest.substr(0, depth > 0 ? i : i - 1);
                        if (depth == 0 || !std::getline(in, rest)) break;
                    }
                    third = trimmed(third);
                    if (!third.empty() && third[0] == ',') third = trimmed(third.substr(1));
                    if (is_enum) {  // the rest are its names
                        for (std::size_t at = 0; at <= third.size();) {
                            const auto comma = third.find(',', at);
                            const std::string n = trimmed(third.substr(at, comma == std::string::npos ? comma : comma - at));
                            if (!n.empty()) names.push_back(n);
                            if (comma == std::string::npos) break;
                            at = comma + 1;
                        }
                    } else if (third.rfind("VIEW", 0) != 0) {
                        if (third.rfind("::", 0) == 0) third.erase(0, 2);
                        const auto a = third.find("::msg::");
                        const bool msg = a != std::string::npos && is_identifier(third.substr(0, a)) && is_identifier(third.substr(a + 7));
                        wire = msg ? third.substr(0, a) + "/msg/" + third.substr(a + 7) : third;
                    }
                }
                if (cpp.empty() || id.empty() || id.find_first_of(" \t") != std::string::npos) continue;
                add(TypeRow{id, "package", own + " (not built)", wire, cpp, std::string(dir) + "/" + file.filename().string(), names, is_enum});
            }
        }
    }
}
}  // namespace

// Every row of fw types for the project at root (empty: none), in its order; what could not be read goes to errors
std::vector<TypeRow> collect_types(const std::string& root, std::vector<std::string>& errors) {
    const std::string own = package_name(root);
    std::vector<TypeRow> rows;
    std::set<std::string> seen;
    auto add = [&](TypeRow r) {
        if (seen.insert(r.id).second) rows.push_back(std::move(r));
    };
    // fw's own: the built-in numeric types (in-process), then the fw types of the common .msg (fw/ros/msgs)
    for (const auto& [id, cpp] : std::vector<std::pair<std::string, std::string>>{
             {"fw/bool", "bool"}, {"fw/int32", "std::int32_t"}, {"fw/int64", "std::int64_t"},
             {"fw/float32", "float"}, {"fw/float64", "double"}, {"fw/string", "std::string"}})
        add({id, "fw", "fw", "", cpp, "", {}, false});
    for (const auto& group : fw_messages())
        for (const auto& n : group.names)
            add({"fw/" + n, "fw_messages", "fw " + group.header, group.package + "/msg/" + n, "fw::" + n,
                 "fw/ros/msgs/" + group.header + ".hpp", {}, false});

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
        for (const auto& t : m["types"]) {
            const std::string id = t["name"].as<std::string>("");
            if (id.empty()) continue;
            if (id.find("/msg/") != std::string::npos || id.find("/srv/") != std::string::npos) {
                later.emplace_back(p.package, t);
                continue;
            }
            auto str = [&](const char* k) { return t[k] && !t[k].IsNull() ? t[k].as<std::string>() : std::string(); };
            TypeRow r{id, "package", p.package, str("wire"), str("cpp"), "", {}, false};
            const std::string file = str("file");
            if (p.package == own && !file.empty() && !fs::path(file).is_absolute() && is_header_file(file)) r.header = file;
            if (t["enum"] && t["enum"].IsSequence()) {
                r.is_enum = true;
                for (const auto& v : t["enum"]) r.enum_names.push_back(v.as<std::string>());
            }
            add(std::move(r));
        }
    }
    // A built type of this project whose manifest row names no header (FW_PARAMS records none) takes what its
    // declaration gives, so a block scaffolded after the build includes it as one scaffolded before does
    std::map<std::string, std::size_t> headerless;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].source == "package" && rows[i].group == own && rows[i].header.empty()) headerless[rows[i].id] = i;
    declared_types(root, own, [&](TypeRow r) {
        if (const auto it = headerless.find(r.id); it != headerless.end()) {
            TypeRow& built = rows[it->second];
            if (built.cpp.empty()) built.cpp = r.cpp;
            built.header = r.header;
        } else {
            add(std::move(r));
        }
    });
    ros_message_types(rows, seen);
    for (const auto& [pkg, t] : later) {  // a .msg type no prefix has (the environment changed since the build)
        const std::string id = t["name"].as<std::string>();
        const auto first = id.find('/'), last = id.rfind('/');
        const std::string p = id.substr(0, first), name = id.substr(last + 1);
        add({id, "ros", p, id, p + "::msg::" + name, p + "/msg/" + message_header(name) + ".hpp", {}, false});
    }
    return rows;
}

int types(int argc, char** argv) {
    bool json = false;
    std::string root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return usage();
    }
    if (root.empty()) root = project_root_from(fs::current_path());
    std::vector<std::string> errors;
    const auto rows = collect_types(root, errors);
    if (json) {
        std::fputs(types_json(rows, errors).c_str(), stdout);
        return 0;
    }
    print_all("fw types: ", errors);
    for (const auto& r : rows)
        std::printf("%-40s %-24s %s\n", r.id.c_str(), r.group.c_str(), r.wire.empty() ? "in-process" : r.wire.c_str());
    return 0;
}
}  // namespace fw_cli
