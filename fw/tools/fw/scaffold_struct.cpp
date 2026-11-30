// fw scaffold --kind params|type: a struct of the project and what declares it.
//
//   fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>] [--root <project>]
//       A struct of the project with what declares it: params/<name>.hpp with its FW_PARAMS (a field without a default
//       must be in the YAML), or types/<name>.hpp with its FW_REGISTER_TYPE as <package>/<Name>. It is in the
//       package's namespace and compiles as it is; RANGE, DESC, groups and fields of other types are added by hand.
//       A type --to a .msg crosses boxes (and the sim bridges) as that message: its header has the
//       rclcpp::TypeAdapter too, as --kind adapter writes it.
#include "cli.hpp"

namespace fw_cli {
namespace {
// ---- fw scaffold --kind params|type: a struct of the project and what declares it ----
struct ScaffoldField {
    std::string name, type, value;  // value: a C++ literal; empty when no default was given
};

// The C++ literal of a field's default, or empty and why it cannot be one
std::string field_literal(const std::string& type, const std::string& v, std::string& why) {
    if (type == "bool") {
        if (v == "true" || v == "false") return v;
        why = "a bool is true or false";
    } else if (type == "int") {
        const std::size_t digits = !v.empty() && v[0] == '-' ? 1 : 0;
        if (v.size() > digits && v.size() <= digits + 9 && std::all_of(v.begin() + digits, v.end(), [](unsigned char c) { return std::isdigit(c); })) return v;
        why = "an int is a whole number of at most 9 digits";
    } else if (type == "double") {
        // A plain decimal number, so that the YAML and the C++ read the same
        std::size_t i = !v.empty() && v[0] == '-' ? 1 : 0, whole = 0, part = 0;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) ++i, ++whole;
        const bool dot = i < v.size() && v[i] == '.';
        if (dot) ++i;
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) ++i, ++part;
        if (i == v.size() && whole > 0 && (!dot || part > 0)) return dot ? v : v + ".0";
        why = "a double is a decimal number, as 0.5 or -3";
    } else {
        std::string out = "\"";
        for (const char c : v) {
            if (static_cast<unsigned char>(c) < 0x20) {
                why = "a string's default is one line of text";
                return {};
            }
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + "\"";
    }
    return {};
}
}  // namespace

int scaffold_struct(int argc, char** argv) {
    std::string name, kind, root, to;
    std::vector<ScaffoldField> fields;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--to" && i + 1 < argc) {
            to = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--field" && i + 1 < argc) {
            // <name>:<type>[=<default>]: the default is everything after the first '='
            const std::string v = argv[++i];
            const auto colon = v.find(':'), eq = v.find('=', colon == std::string::npos ? 0 : colon);
            ScaffoldField f{v.substr(0, colon), colon == std::string::npos ? "" : v.substr(colon + 1, eq == std::string::npos ? eq : eq - colon - 1), ""};
            if (!is_identifier(f.name)) {
                std::fprintf(stderr, "fw scaffold: '%s' cannot be a field's name: letters, digits and _, not starting with a digit\n", f.name.c_str());
                return 1;
            }
            if (f.type != "bool" && f.type != "int" && f.type != "double" && f.type != "string") {
                std::fprintf(stderr, "fw scaffold: --field %s: its type is bool, int, double or string, as %s:double=0.5; another type is written by hand\n",
                             v.c_str(), f.name.c_str());
                return 1;
            }
            if (std::any_of(fields.begin(), fields.end(), [&](const ScaffoldField& o) { return o.name == f.name; })) {
                std::fprintf(stderr, "fw scaffold: field '%s' is given twice\n", f.name.c_str());
                return 1;
            }
            if (eq != std::string::npos) {
                std::string why;
                f.value = field_literal(f.type, v.substr(eq + 1), why);
                if (f.value.empty()) {
                    std::fprintf(stderr, "fw scaffold: --field %s: %s\n", v.c_str(), why.c_str());
                    return 1;
                }
            }
            fields.push_back(std::move(f));
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else if (a == "--input" || a == "--output" || a == "--inout" || a == "--resource" || a == "--period" || a == "--class") {
            std::fprintf(stderr, "fw scaffold: %s is a block's; --kind %s takes --field\n", a.c_str(), kind.empty() ? "params or type" : kind.c_str());
            return 1;
        } else {
            return usage();
        }
    }
    const bool params = kind == "params";
    if (name.empty()) return usage();
    if (params && !to.empty()) {
        std::fprintf(stderr, "fw scaffold: --to is a type's (--kind type): parameters do not cross as a message\n");
        return 1;
    }
    std::vector<std::string> msg_fields_of;
    std::optional<AdapterMsg> msg;
    if (!to.empty() && !(msg = adapter_target(to, msg_fields_of))) return 1;
    if (!is_identifier(name)) {
        std::fprintf(stderr, "fw scaffold: '%s' cannot be a struct's name: it is a C++ name (letters, digits and _, not starting with a digit)\n", name.c_str());
        return 1;
    }
    root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (root.empty()) {
        std::fprintf(stderr, "fw scaffold: no package.xml in this folder or above; run it in the project or give --root\n");
        return 1;
    }
    const std::string pkg = package_name(root);
    if (!is_identifier(pkg)) {
        std::fprintf(stderr, "fw scaffold: the package's name '%s' (package.xml) cannot be the struct's namespace\n", pkg.c_str());
        return 1;
    }
    const std::string cpp = pkg + "::" + name, id = params ? cpp : pkg + "/" + name;
    std::vector<std::string> unread;
    for (const auto& r : collect_types(root, unread))
        if (r.id == id || r.cpp == cpp) {
            std::fprintf(stderr, "fw scaffold: there is a %s already%s; nothing was written\n", r.id.c_str(),
                         r.header.empty() ? "" : (" (" + r.header + ")").c_str());
            return 1;
        }
    const fs::path file = fs::path(root) / (params ? "params" : "types") / (message_header(name) + ".hpp");
    std::error_code ec;
    if (fs::exists(file, ec)) {
        std::fprintf(stderr, "fw scaffold: %s exists; nothing was written\n", file.string().c_str());
        return 1;
    }
    const bool strings = std::any_of(fields.begin(), fields.end(), [](const ScaffoldField& f) { return f.type == "string"; });
    std::string text = "#pragma once\n// " + name + ": written by fw scaffold." +
                       (params ? " RANGE(lo, hi), DESC(\"text\") and GROUP are added to its FW_PARAMS by hand (fw/params.hpp).\n"
                               : " It is a port's or a resource's type as " + id + ".\n") +
                       "\n" + (strings ? "#include <string>\n\n" : "") + (msg ? adapter_includes(*msg) + "\n" : "") +
                       "#include \"fw/fw.hpp\"\n\nnamespace " + pkg + " {\n\nstruct " + name + " {\n";
    std::vector<std::string> members;
    std::string declared;
    for (const auto& f : fields) {
        const std::string zero = f.type == "bool" ? " = false" : f.type == "string" ? "" : " = 0";
        text += "    " + (f.type == "string" ? std::string("std::string") : f.type) + " " + f.name +
                (f.value.empty() ? zero : " = " + f.value) + ";" +
                (params && f.value.empty() ? "  // no DEFAULT: the file must give it" : "") + "\n";
        members.push_back((f.type == "string" ? std::string("std::string") : f.type) + " " + f.name + ";");
        declared += ",\n          FIELD(" + f.name + (f.value.empty() ? "" : ", DEFAULT(" + f.value + ")") + ")";
    }
    if (fields.empty()) text += "    // its fields\n";
    text += "};\n\n}  // namespace " + pkg + "\n\n";
    if (msg) text += adapter_specialization(cpp, id, *msg, members, "", msg_fields_of) + "\n";
    text += params ? "FW_PARAMS(" + cpp + declared + ")\n"
                   : "FW_REGISTER_TYPE(" + cpp + ", \"" + id + "\"" + (msg ? ", " + msg->cpp() : std::string()) + ")\n";
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    std::printf("fw scaffold: its type is %s%s\n", id.c_str(), msg ? (", crossing as " + msg->id()).c_str() : "");
    if (msg) adapter_build_needs(root, *msg);
    return 0;
}
}  // namespace fw_cli
