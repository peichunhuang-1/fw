// fw scaffold --kind adapter, and --kind type --to: a rclcpp::TypeAdapter.
//
//   fw scaffold <Type> --kind adapter --to <msg> [--root <project>]
//       A rclcpp::TypeAdapter between a type of the project and a .msg:
//       types/<name>_ros.hpp, its two conversions to fill in, each with the fields of both sides as comments. The
//       type's own header includes it, and its FW_REGISTER_TYPE gets the message as the third argument, when that
//       registration starts a line and ends on it (as --kind type writes it); otherwise what to change there by hand
//       is printed.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- TypeAdapter scaffolding (fw scaffold --kind adapter, --kind type --to) ----

// sensor_msgs/msg/JointState, sensor_msgs/JointState or sensor_msgs::msg::JointState
std::optional<AdapterMsg> adapter_msg(std::string s) {
    if (s.rfind("::", 0) == 0) s.erase(0, 2);
    AdapterMsg m;
    if (const auto a = s.find("::msg::"); a != std::string::npos) {
        m = {s.substr(0, a), s.substr(a + 7)};
    } else if (const auto b = s.find("/msg/"); b != std::string::npos) {
        m = {s.substr(0, b), s.substr(b + 5)};
    } else if (const auto c = s.find('/'); c != std::string::npos && s.find('/', c + 1) == std::string::npos) {
        m = {s.substr(0, c), s.substr(c + 1)};
    }
    if (!is_identifier(m.pkg) || !is_identifier(m.name)) return std::nullopt;
    return m;
}

// A .msg's file under the prefixes of AMENT_PREFIX_PATH (the first has it), or empty
fs::path msg_file(const AdapterMsg& m) {
    const char* env = std::getenv("AMENT_PREFIX_PATH");
    std::stringstream prefixes(env ? env : "");
    for (std::string prefix; std::getline(prefixes, prefix, ':');) {
        std::error_code ec;
        const fs::path f = fs::path(prefix) / "share" / m.pkg / "msg" / (m.name + ".msg");
        if (!prefix.empty() && fs::is_regular_file(f, ec)) return f;
    }
    return {};
}

std::string trimmed_text(std::string v) {
    v.erase(0, v.find_first_not_of(" \t\r"));
    v.erase(v.find_last_not_of(" \t\r") + 1);
    return v;
}

// A .msg's fields as its file writes them (type and name; comments and constants left out)
std::vector<std::string> msg_fields(const fs::path& file) {
    std::vector<std::string> out;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        line = trimmed_text(line.substr(0, line.find('#')));
        if (line.empty() || line.find('=') != std::string::npos) continue;
        std::stringstream words(line);
        std::string type, name;
        if (words >> type >> name) out.push_back(type + " " + name);
    }
    return out;
}

// The members of `struct <name> {...}` as the header writes them, one line each: what is directly inside its braces
// and ends a declaration with ';' (no functions, no nested bodies). Empty when it is not found there.
std::vector<std::string> struct_members(const fs::path& header, const std::string& name) {
    std::ifstream in(header);
    std::vector<std::string> out;
    int depth = 0;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        const std::string t = trimmed_text(line);
        if (!inside) {
            const std::string head = "struct " + name;
            const auto at = t.find(head);
            if (at == std::string::npos) continue;
            const std::string rest = trimmed_text(t.substr(at + head.size()));
            if (rest.empty() || rest[0] != '{') continue;  // a declaration, or another name that starts with it
            inside = true;
            depth = 0;
        }
        const int before = depth;
        for (const char c : t) depth += c == '{' ? 1 : c == '}' ? -1 : 0;
        if (before == 1 && depth == 1 && !t.empty() && t.rfind("//", 0) != 0) {
            const std::string code = trimmed_text(t.substr(0, t.find("//")));
            if (!code.empty() && code.back() == ';' && code.find('(') == std::string::npos) out.push_back(t);
        }
        if (inside && depth <= 0 && t.find('}') != std::string::npos) break;
    }
    return out;
}
}  // namespace

// The specialization: the two conversions to fill in, each with what both sides hold as comments. `members` are the
// type's (empty: not read; `where` says where it is)
std::string adapter_specialization(const std::string& cpp, const std::string& id, const AdapterMsg& m,
                                   const std::vector<std::string>& members, const std::string& where,
                                   const std::vector<std::string>& fields) {
    std::string own = "        //   " + cpp + (where.empty() ? "" : " (" + where + ")") + ":\n";
    for (const auto& f : members) own += "        //     " + f + "\n";
    if (members.empty()) own += "        //     (its fields)\n";
    std::string msg = "        //   " + m.id() + ":\n";
    bool header = false;
    for (const auto& f : fields) {
        const bool h = f == "std_msgs/Header header" || f == "Header header";
        header = header || h;
        msg += "        //     " + f + (h ? "   (leave header.stamp: fw writes it)" : "") + "\n";
    }
    if (fields.empty()) msg += "        //     (its fields: share/" + m.pkg + "/msg/" + m.name + ".msg)\n";
    std::string text =
        "// " + id + " <-> " + m.id() + " (REP 2007):\n// " + id +
        " crosses boxes and the sim bridges as this message.\n"
        "// Fill in the two conversions. A value the other side cannot hold: throw std::invalid_argument.\n";
    if (header)
        text +=
            "// header.stamp is not set here: fw writes the envelope's stamp into it when sent and reads it back\n"
            "// when received.\n";
    text +=
        "template <>\n"
        "struct rclcpp::TypeAdapter<" +
        cpp + ", " + m.cpp() +
        "> {\n"
        "    using is_specialized = std::true_type;\n"
        "    using custom_type = " +
        cpp +
        ";\n"
        "    using ros_message_type = " +
        m.cpp() +
        ";\n"
        "    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {\n"
        "        // TODO: dst from src\n" +
        own + msg +
        "        (void)src;\n"
        "        (void)dst;\n"
        "    }\n"
        "    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {\n"
        "        // TODO: dst from src\n" +
        msg + own +
        "        (void)src;\n"
        "        (void)dst;\n"
        "    }\n"
        "};\n";
    return text;
}

// The includes the specialization needs
std::string adapter_includes(const AdapterMsg& m) {
    return "#include <stdexcept>\n#include <type_traits>\n\n#include <" + m.include() +
           ">\n#include <rclcpp/type_adapter.hpp>\n";
}

std::string adapter_file(const std::string& cpp, const std::string& id, const std::string& header, const AdapterMsg& m,
                         const std::vector<std::string>& members, const std::vector<std::string>& fields) {
    return "#pragma once\n// The TypeAdapter of " + id + ": written by fw scaffold --kind adapter.\n// " + header +
           " includes it after the struct, before its FW_REGISTER_TYPE (which names " + m.cpp() + "):\n// it needs " +
           cpp + " declared, and does not include its header.\n\n" + adapter_includes(m) + "\n" +
           adapter_specialization(cpp, id, m, members, header, fields);
}

// The package finds and links the message's package (CMakeLists.txt, package.xml), as a block's scaffold does
BuildNeeds adapter_build_needs(const std::string& root, const AdapterMsg& m, bool quiet) {
    ScaffoldTypes t;
    t.ros_packages.push_back(m.pkg);
    const BuildNeeds needs = add_build_needs(root, t);
    if (!quiet) {
        for (const auto& x : needs.added) std::printf("fw scaffold: %s\n", x.c_str());
        for (const auto& x : needs.left) std::printf("fw scaffold: %s\n", x.c_str());
    }
    return needs;
}
namespace {
// The type's registration, for its new adapter: in its header, the one
// FW_REGISTER_TYPE(<type>, "<id>") that starts a line and ends on it, as fw scaffold --kind type writes it, gets the
// message as its third argument, and the adapter's include goes on the line before (FW_REGISTER_TYPE is at the file's
// top level, after the struct, so the include is too). The header in another form (the registration folded over lines,
// written twice, not there) is left as it was: false, and what to do is said instead. So is one that cannot be written.
bool register_adapter(const fs::path& header, const std::string& cpp, const std::string& id, const std::string& include,
                      const std::string& msg_cpp) {
    std::string text;
    {
        std::ifstream in(header, std::ios::binary);
        if (!in) return false;
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    auto bare = [](std::string v) {
        v = trimmed_text(v);
        if (v.rfind("::", 0) == 0) v.erase(0, 2);
        return v;
    };
    const std::string head = "FW_REGISTER_TYPE(";
    std::size_t line_at = 0, close_at = 0;  // the registration's line, and its ')'
    int found = 0;
    bool included = false, crlf = false;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line = text.substr(start, end - start);
        const bool cr = !line.empty() && line.back() == '\r';
        if (cr) line.pop_back();
        if (trimmed_text(line) == include) included = true;
        const auto comma = line.rfind(head, 0) == 0 ? line.find(',', head.size()) : std::string::npos;
        const auto q1 = comma == std::string::npos ? comma : line.find('"', comma);
        const auto q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
        const auto shut = q2 == std::string::npos ? q2 : line.find_first_not_of(" \t", q2 + 1);
        if (shut != std::string::npos && line[shut] == ')' &&
            trimmed_text(line.substr(comma + 1, q1 - comma - 1)).empty() &&
            bare(line.substr(head.size(), comma - head.size())) == bare(cpp) &&
            line.substr(q1 + 1, q2 - q1 - 1) == id) {
            std::string rest = trimmed_text(line.substr(shut + 1));
            if (!rest.empty() && rest[0] == ';') rest = trimmed_text(rest.substr(1));
            if (rest.empty() || rest.rfind("//", 0) == 0) {
                ++found;
                line_at = start;
                close_at = start + shut;
                crlf = cr;
            }
        }
        start = end + 1;
    }
    if (found != 1) return false;
    text.insert(close_at, ", " + msg_cpp);
    if (!included) text.insert(line_at, include + (crlf ? "\r\n" : "\n"));
    // Written beside it and moved over it, so that a failed write leaves the header as it was
    const fs::path next = header.string() + ".fw-scaffold";
    std::error_code ignored, moved;
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            fs::remove(next, ignored);
            return false;
        }
    }
    const auto perms = fs::status(header, ignored).permissions();
    if (perms != fs::perms::unknown) fs::permissions(next, perms, ignored);
    fs::rename(next, header, moved);
    if (!moved) return true;
    fs::remove(next, ignored);
    return false;
}
}  // namespace

// The .msg of --to, or why not
std::optional<AdapterMsg> adapter_target(const std::string& to, std::vector<std::string>& fields, std::string* why) {
    const auto m = adapter_msg(to);
    if (!m) {
        if (why)
            *why = "'" + to +
                   "' is not a .msg type: it is written as <package>/msg/<Name>, e.g. sensor_msgs/msg/JointState";
        else
            std::fprintf(
                stderr,
                "fw scaffold: --to %s: a .msg type is written as <package>/msg/<Name>, e.g. sensor_msgs/msg/JointState\n",
                to.c_str());
        return std::nullopt;
    }
    const fs::path f = msg_file(*m);
    if (f.empty()) {
        const std::string text = "no prefix of AMENT_PREFIX_PATH has " + m->id() + " (share/" + m->pkg + "/msg/" +
                                 m->name + ".msg): source the ROS 2 environment that builds it";
        if (why) *why = text;
        else std::fprintf(stderr, "fw scaffold: %s\n", text.c_str());
        return std::nullopt;
    }
    fields = msg_fields(f);
    return m;
}

int scaffold_adapter(int argc, char** argv) {
    std::string type, to, root;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc) ++i;
        else if (a == "--to" && i + 1 < argc) to = argv[++i];
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (!a.empty() && a[0] != '-' && type.empty()) type = a;
        else return usage();
    }
    if (type.empty() || to.empty()) {
        std::fprintf(
            stderr,
            "fw scaffold: --kind adapter takes the type and the message: fw scaffold <pkg>/<Type> --kind adapter --to <pkg>/msg/<Name>\n");
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr,
                     "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string pkg = package_name(root);
    std::vector<std::string> fields;
    const auto m = adapter_target(to, fields);
    if (!m) return 1;
    // The type: its ID (<pkg>/<Name>), its bare name in this package, or its C++ name
    const std::string id = type.find('/') == std::string::npos && type.find("::") == std::string::npos
                               ? pkg + "/" + type
                               : type;
    std::vector<std::string> unread;
    std::optional<TypeRow> row;
    for (const auto& r : collect_types(root, unread))
        if (r.id == id || r.cpp == type || r.cpp == "::" + type) row = r;
    if (!row) {
        std::fprintf(
            stderr,
            "fw scaffold: the project has no type %s; a new one with its adapter: fw scaffold <Name> --kind type --to %s\n",
            id.c_str(), m->id().c_str());
        return 1;
    }
    const bool own = row->source == "package" && (row->group == pkg || row->group == pkg + " (not built)");
    if (!own || row->cpp.empty() || row->header.empty()) {
        std::fprintf(
            stderr,
            "fw scaffold: %s is not a type of this project's types/ (%s): its adapter is written where it is declared\n",
            row->id.c_str(), row->group.c_str());
        return 1;
    }
    if (row->wire == m->id()) {
        std::fprintf(stderr, "fw scaffold: %s crosses as %s already; nothing was written\n", row->id.c_str(),
                     m->id().c_str());
        return 1;
    }
    if (!row->wire.empty()) {
        std::fprintf(
            stderr,
            "fw scaffold: %s crosses as %s (its FW_REGISTER_TYPE's third argument); a type has one .msg form; nothing was written\n",
            row->id.c_str(), row->wire.c_str());
        return 1;
    }
    const std::string name = row->cpp.substr(row->cpp.rfind(':') == std::string::npos ? 0 : row->cpp.rfind(':') + 1);
    const std::string rel = "types/" + message_header(name) + "_ros.hpp";
    const fs::path file = fs::path(root) / rel;
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    const auto members = struct_members(fs::path(root) / row->header, name);
    const std::string text = adapter_file(row->cpp, row->id, row->header, *m, members, fields);
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    const std::string include = "#include \"" + rel + "\"";
    const std::string registration = "FW_REGISTER_TYPE(" + row->cpp + ", \"" + row->id + "\", " + m->cpp() + ")";
    if (register_adapter(fs::path(root) / row->header, row->cpp, row->id, include, m->cpp()))
        std::printf(
            "fw scaffold: %s includes it now, before its FW_REGISTER_TYPE, which names the message:\n    %s\n    %s\n",
            row->header.c_str(), include.c_str(), registration.c_str());
    else
        std::printf(
            "fw scaffold: by hand, in %s: include it before the type's FW_REGISTER_TYPE, at the file's top level "
            "(after its namespace closes), and give that the message:\n    %s\n    %s\n",
            row->header.c_str(), include.c_str(), registration.c_str());
    adapter_build_needs(root, *m);
    return 0;
}
}  // namespace fw_cli
