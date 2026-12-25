// fw scaffold --kind params|type|hardware: a struct of the project and what declares it.
//
//   fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]... [--to <msg>]
//               [--root <project>]
//       A struct of the project with what declares it: params/<name>.hpp with its FW_PARAMS (a field without a default
//       must be in the YAML), or types/<name>.hpp with its FW_REGISTER_TYPE as <package>/<Name>. It is in the
//       package's namespace and compiles as it is; RANGE, DESC, groups and fields of other types are added by hand.
//       A type --to a .msg crosses boxes (and the sim bridges) as that message: its header has the
//       rclcpp::TypeAdapter too, as --kind adapter writes it.
//
//   fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit> | --field <name>:bool|string]...
//               [--root <project>]
//       What an algorithm needs of the robot's hardware, in its own names and units:
//       params/<name>.hpp with its FW_HARDWARE. Its values are the robot's (robot://<robot>/hardware), so a field has
//       no default; a number names its unit (fw/units.hpp). DESC and fields of other types are added by hand.
#include <tuple>

#include "fw/units.hpp"
#include "spec.hpp"

namespace fw_cli {
// ---- fw scaffold --kind params|type: a struct of the project and what declares it ----
// The C++ literal of a field's default, or empty and why it cannot be one
std::string field_literal(const std::string& type, const std::string& v, std::string& why) {
    if (type == "bool") {
        if (v == "true" || v == "false") return v;
        why = "a bool is true or false";
    } else if (type == "int") {
        const std::size_t digits = !v.empty() && v[0] == '-' ? 1 : 0;
        if (v.size() > digits && v.size() <= digits + 9 &&
            std::all_of(v.begin() + digits, v.end(), [](unsigned char c) { return std::isdigit(c); }))
            return v;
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

// A --field's type as fw_spec names it: int is int32, double float64
std::string flag_field_type(const std::string& t) { return t == "int" ? "int32" : t == "double" ? "float64" : t; }

int scaffold_struct(int argc, char** argv) {
    StructRequest r;
    std::string &name = r.name, &kind = r.kind, &root = r.root, &to = r.to;
    std::vector<StructField>& fields = r.fields;
    // The kind decides how a --field reads, and it may come after them
    bool hardware = false;
    for (int i = 0; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--kind") == 0) hardware = std::strcmp(argv[i + 1], "hardware") == 0;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc) {
            kind = argv[++i];
        } else if (a == "--to" && i + 1 < argc) {
            to = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--field" && i + 1 < argc && hardware) {
            // <name>:<type>[:<unit>]: the robot's value, so no default (the same rules as
            // FW_HARDWARE's, fw/params.hpp)
            const std::string v = argv[++i];
            const auto colon = v.find(':');
            StructField f;
            f.name = v.substr(0, colon);
            if (colon != std::string::npos) {
                const std::string rest = v.substr(colon + 1);
                const auto second = rest.find(':');
                f.type = rest.substr(0, second);
                if (second != std::string::npos) f.unit = rest.substr(second + 1);
            }
            const bool number = f.type == "int" || f.type == "double";
            if (!is_identifier(f.name)) {
                std::fprintf(
                    stderr,
                    "fw scaffold: '%s' cannot be a field's name: letters, digits and _, not starting with a digit\n",
                    f.name.c_str());
                return 1;
            }
            if (v.find('=') != std::string::npos) {
                std::fprintf(
                    stderr,
                    "fw scaffold: --field %s: a FW_HARDWARE field has no default: its value comes from the robot "
                    "(robot.yaml hardware:)\n",
                    v.c_str());
                return 1;
            }
            if (!number && f.type != "bool" && f.type != "string") {
                std::fprintf(
                    stderr,
                    "fw scaffold: --field %s: its type is int, double, bool or string, as %s:double:m; another type is "
                    "written by hand\n",
                    v.c_str(), f.name.c_str());
                return 1;
            }
            if (number && f.unit.empty()) {
                std::fprintf(
                    stderr,
                    "fw scaffold: --field %s: a number of FW_HARDWARE names its unit, as %s:%s:m (the units: %s)\n",
                    v.c_str(), f.name.c_str(), f.type.c_str(), fw::unit_names().c_str());
                return 1;
            }
            if (number && !fw::find_unit(f.unit)) {
                std::fprintf(stderr, "fw scaffold: --field %s: there is no unit '%s'; the units are %s\n", v.c_str(),
                             f.unit.c_str(), fw::unit_names().c_str());
                return 1;
            }
            if (!number && !f.unit.empty()) {
                std::fprintf(stderr, "fw scaffold: --field %s: UNIT applies to numbers, not to a bool or a string\n",
                             v.c_str());
                return 1;
            }
            if (std::any_of(fields.begin(), fields.end(), [&](const StructField& o) { return o.name == f.name; })) {
                std::fprintf(stderr, "fw scaffold: field '%s' is given twice\n", f.name.c_str());
                return 1;
            }
            f.type = flag_field_type(f.type);
            fields.push_back(std::move(f));
        } else if (a == "--field" && i + 1 < argc) {
            // <name>:<type>[=<default>]: the default is everything after the first '='
            const std::string v = argv[++i];
            const auto colon = v.find(':'), eq = v.find('=', colon == std::string::npos ? 0 : colon);
            StructField f;
            f.name = v.substr(0, colon);
            f.type = colon == std::string::npos ? ""
                                                : v.substr(colon + 1, eq == std::string::npos ? eq : eq - colon - 1);
            if (!is_identifier(f.name)) {
                std::fprintf(
                    stderr,
                    "fw scaffold: '%s' cannot be a field's name: letters, digits and _, not starting with a digit\n",
                    f.name.c_str());
                return 1;
            }
            if (f.type != "bool" && f.type != "int" && f.type != "double" && f.type != "string") {
                std::fprintf(
                    stderr,
                    "fw scaffold: --field %s: its type is bool, int, double or string, as %s:double=0.5; another type is written by hand\n",
                    v.c_str(), f.name.c_str());
                return 1;
            }
            if (std::any_of(fields.begin(), fields.end(), [&](const StructField& o) { return o.name == f.name; })) {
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
            f.type = flag_field_type(f.type);
            fields.push_back(std::move(f));
        } else if (!a.empty() && a[0] != '-' && name.empty()) {
            name = a;
        } else if (a == "--input" || a == "--output" || a == "--inout" || a == "--resource" || a == "--period" ||
                   a == "--class") {
            std::fprintf(stderr, "fw scaffold: %s is a block's; --kind %s takes --field\n", a.c_str(),
                         kind.empty() ? "params or type" : kind.c_str());
            return 1;
        } else {
            return bad_argument("scaffold", a);
        }
    }
    if (name.empty()) return bad_usage("scaffold", "name the struct");
    SpecResult out;
    return scaffold_struct_request(r, true, out);
}

namespace {
// A struct's checks and its files, from fw scaffold's flags or from a spec, as BlockScaffold is for a block: the same
// checks in the same order, each said to the flags as it always was and to a spec with where in it. write false only
// checks (fw spec check). Each kind is one method; what the kinds share comes first.
class StructScaffold {
public:
    StructScaffold(StructRequest& request, bool write_it, SpecResult& result)
        : r(request), write(write_it), out(result) {}

    int run() {
        const bool ok = r.kind == "file_validator" ? validator()
                        : r.kind == "msg"          ? message()
                        : r.kind == "service"      ? service()
                                                   : structure();
        return ok ? 0 : 1;
    }

private:
    // ---- What the kinds share ----
    bool fail(const std::string& path, const std::string& flag, const std::string& message) {
        return refuse(r.from_spec, write, out, path, flag, message);
    }

    bool find_project() {
        root = project_root_from(r.root.empty() ? fs::current_path() : fs::path(r.root));
        if (root.empty())
            return fail("", "no package.xml in this folder or above; run it in the project or give --root", "");
        pkg = package_name(root);
        return true;
    }

    bool struct_name() {
        if (is_identifier(name)) return true;
        return fail(
            "/name",
            fmt("'%s' cannot be a struct's name: it is a C++ name (letters, digits and _, not starting with a digit)",
                name.c_str()),
            "");
    }

    // A struct is in the package's namespace
    bool struct_namespace() {
        if (!is_identifier(pkg))
            return fail("", fmt("the package's name '%s' (package.xml) cannot be the struct's namespace", pkg.c_str()),
                        "");
        if (!r.edit_mode && !r.ns.empty() && r.ns != pkg)
            return fail(
                "/namespace", "",
                fmt("fw scaffold writes a struct in the package's namespace, %s; another is not written by this fw yet",
                    pkg.c_str()));
        return true;
    }

    // Where the file goes: a new one, or the one that is edited
    bool place(const fs::path& rel) {
        out.file = (r.edit_mode && !r.edit_file.empty() ? fs::path(r.edit_file) : rel).generic_string();
        if (r.edit_mode) return true;
        if (!r.file.empty() && r.file != out.file)
            return fail("/file", "",
                        fmt("fw writes it at %s; another place is not written by this fw yet", out.file.c_str()));
        const fs::path file = fs::path(root) / out.file;
        std::error_code ec;
        if (fs::exists(file, ec))
            return fail("/name", fmt("%s exists; nothing was written", file.string().c_str()),
                        fmt("%s exists", out.file.c_str()));
        return true;
    }

    // The project's types, which the fields name. own: the IDs and C++ names it is to have, which must be free
    bool know_types(const std::set<std::string>& own) {
        std::vector<std::string> unread;
        for (const auto& t : collect_types(root, unread, r.unsaved_files)) {
            listed.insert(t.id);
            if (!r.edit_mode && (own.count(t.id) || own.count(t.cpp))) {
                const std::string there = "there is a " + t.id + " already" +
                                          (t.header.empty() ? "" : " (" + t.header + ")");
                return fail("/name", there + "; nothing was written", there);
            }
            types.know(t);
        }
        return true;
    }

    // Each member's C++: fw's for its FieldType, or the spec's spelling of it, as fw spec show gives it: a FieldType
    // wherever there is one, the spelling only where it is not fw's
    std::vector<std::string> members(std::vector<StructField>& fields) {
        std::vector<std::string> decls;
        for (auto& f : fields) {
            if (!f.cpp.empty() && f.type.empty())
                f.type = field_type_of(f.cpp, [&](const std::string& c) { return types.id_of(c); });
            FieldShape shape;
            std::string why;
            const bool shaped = !f.type.empty() && field_shape(f.type, shape, why);
            ScaffoldTypes scratch = types;
            if (shaped && !f.cpp.empty() && field_cpp(shape, scratch) == f.cpp) f.cpp.clear();
            const std::string c = shaped ? field_cpp(shape, types) : types.spelled("", f.cpp);
            if (shaped && c.find("TODO_") != std::string::npos)
                out.warnings.push_back(
                    {f.path + "/type",
                     fmt("fw cannot name %s (fw types does not list it): it is written as TODO_, which does not build",
                         shape.base.c_str())});
            else if (shaped && unlisted_message(shape.base, listed, root))
                out.warnings.push_back(
                    {f.path + "/type",
                     fmt("fw types does not list %s: it is written as its C++ name, with its #include; the build "
                         "finds it, or fails",
                         shape.base.c_str())});
            decls.push_back(member_declaration(f.cpp.empty() ? c : f.cpp, f.name));
        }
        return decls;
    }

    // Its declaration with its first value: a number's zero when it has none
    static std::string member_line(const StructField& f, const std::string& decl) {
        const std::string first = !f.value.empty() ? f.value : zero_value(f);
        return decl + (first.empty() ? "" : " = " + first) + ";";
    }

    // The #include lines of the standard headers the declarations use, and of the more given
    static std::string standard_includes(const std::vector<std::string>& decls, std::set<std::string> headers = {}) {
        static const std::vector<std::pair<const char*, const char*>> header_of = {{"std::array<", "array"},
                                                                                   {"std::int", "cstdint"},
                                                                                   {"std::uint", "cstdint"},
                                                                                   {"std::string", "string"},
                                                                                   {"std::vector<", "vector"}};
        for (const auto& [word, header] : header_of)
            for (const auto& d : decls)
                if (d.find(word) != std::string::npos) headers.insert(header);
        std::string lines;
        for (const auto& h : headers) lines += "#include <" + h + ">\n";
        return lines.empty() ? "" : lines + "\n";
    }

    // The files so far (out.files), with what the reader should know first
    bool write_files() {
        print_warnings(out, r.from_spec);
        for (const auto& [rel, text] : out.files)
            if (!write_new_file(root, rel, text, r.json_out)) return false;
            else out.wrote.push_back(rel);
        return true;
    }

    void say_type(const std::string& type) const {
        if (!r.json_out) std::printf("fw scaffold: its type is %s\n", type.c_str());
    }

    void add_needs(const BuildNeeds& needs) {
        out.added.insert(out.added.end(), needs.added.begin(), needs.added.end());
        out.left.insert(out.left.end(), needs.left.begin(), needs.left.end());
    }

    // The packages its fields' types come from, in the build's two files
    void needs_of_types() {
        if (types.ros_packages.empty() && types.fw_packages.empty()) return;
        const BuildNeeds needs = add_build_needs(root, types);
        add_needs(needs);
        if (!r.json_out) print_needs(needs);
    }

    // ---- A file validator ----
    // std::string fn(const std::filesystem::path&), empty when the file is fine, else why not, and
    // FW_REGISTER_FILE_VALIDATOR("name", &fn), in types/<name>_validator.cpp. Its name is what the graph's validate:
    // says.
    bool validator() {
        const auto named = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.';
        };
        if (name.empty() || !std::all_of(name.begin(), name.end(), named))
            return fail(
                "/name", "",
                fmt("'%s' cannot be a validator's name: letters, digits, _, - and . (the graph's validate: names it)",
                    name.c_str()));
        std::string stem;  // the file's: lowercase, - and . as _
        for (const char c : name)
            stem += c == '-' || c == '.' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (r.function.empty()) {
            r.function = stem + "_ok";
            if (!is_identifier(r.function))
                return fail("/function", "",
                            fmt("give the function's name (function): %s is not a C++ name", r.function.c_str()));
        }
        if (!is_identifier(r.function))
            return fail("/function", "",
                        fmt("'%s' cannot be a function's name: letters, digits and _, not starting with a digit",
                            r.function.c_str()));
        if (!find_project() || !place(fs::path("types") / (stem + "_validator.cpp"))) return false;
        const std::string signature = "std::string " + r.function + "(const std::filesystem::path& file)";
        out.signatures.push_back({r.function, signature});
        out.files.push_back(
            {out.file,
             "// " + name +
                 ": written by fw scaffold.\n#include <filesystem>\n#include <string>\n\n#include \"fw/fw.hpp\"\n\n"
                 "namespace {\n// Checks a file's content for the data:// plugin (validate: " +
                 name +
                 " in the graph): empty when the file is fine,\n"
                 "// else why not. restore_last_clean picks the backup it restores with it.\n" +
                 signature +
                 " {\n    // TODO: open the file and check it\n    (void)file;\n    return {};\n}\n}  // namespace\n\n"
                 "FW_REGISTER_FILE_VALIDATOR(\"" +
                 name + "\", &" + r.function + ")\n"});
        return !write || write_files();
    }

    // ---- A message of the project's own ----
    // msg/<Name>.msg, its constants then its fields, and rosidl in the build as ekf_nav has it. A field's message of
    // this package is written <Name>; one of another, <package>/<Name>, is a DEPENDENCY.
    bool message() {
        if (!msg_name(name))
            return fail("/name", "",
                        fmt("'%s' cannot be a message's name: a capital letter, then letters and digits (rosidl)",
                            name.c_str()));
        if (!find_project() || !place(fs::path("msg") / (name + ".msg")) || !know_types({})) return false;
        std::vector<std::string> deps;
        for (auto& f : r.fields)
            if (!message_field(f, deps)) return false;
        out.packages = {"rosidl_default_generators"};
        out.packages.insert(out.packages.end(), deps.begin(), deps.end());
        const std::string id = pkg + "/msg/" + name;
        std::string text = "# " + name + ": written by fw scaffold. Its type is " + id + ".\n";
        for (const auto& c : r.constants) text += c.type + " " + c.name + "=" + c.value + "\n";
        if (!r.constants.empty() && !r.fields.empty()) text += "\n";
        for (const auto& f : r.fields) text += f.type + " " + f.name + "\n";
        out.files.push_back({out.file, text});
        if (!write) return true;
        if (!write_files()) return false;
        say_type(id);
        const BuildNeeds needs = add_message_build(root, out.file, deps);
        add_needs(needs);
        if (!r.json_out) print_needs(needs);
        return true;
    }

    // A field's type as the .msg writes it; deps: the packages of the messages it names
    bool message_field(StructField& f, std::vector<std::string>& deps) {
        std::string package, why;
        msg_field_type(f.type, pkg, package, why);
        if (f.type.rfind(pkg + "/", 0) == 0) f.type = f.type.substr(pkg.size() + 1);  // this package's: <Name>
        std::string base = f.type.substr(0, f.type.find('['));
        if (base.find('<') != std::string::npos) base = base.substr(0, base.find('<'));
        const bool named = !base.empty() && base[0] >= 'A' && base[0] <= 'Z',
                   own = named && base.find('/') == std::string::npos;
        if (own && base == name) return fail(f.path + "/type", "", "a message does not hold itself");
        const std::string own_msg = "msg/" + base + ".msg";
        std::error_code ec;
        if (own && !r.unsaved_files.count(own_msg) && !fs::exists(fs::path(root) / own_msg, ec))
            return fail(f.path + "/type", "",
                        fmt("msg/%s.msg is not in this project: write that message first", base.c_str()));
        if (package.empty()) return true;
        const std::string there = package + "/msg/" + base.substr(base.find('/') + 1);
        if (!listed.count(there))
            out.warnings.push_back(
                {f.path + "/type",
                 fmt("fw types does not list %s: rosidl finds it in the build, or the build fails", there.c_str())});
        if (std::find(deps.begin(), deps.end(), package) == deps.end()) deps.push_back(package);
        return true;
    }

    // ---- A service struct of the project's own ----
    // struct <Name> with nested Request and Response structs and paired FW_REGISTER_TYPE registrations in
    // types/<snake>.hpp
    bool service() {
        if (!struct_name() || !find_project() || !struct_namespace()) return false;
        const std::string cpp = pkg + "::" + name, id = pkg + "/" + name;
        if (!know_types({id, id + "_Request", id + "_Response", cpp, cpp + "::Request", cpp + "::Response"}) ||
            !place(fs::path("types") / (message_header(name) + ".hpp")))
            return false;
        std::vector<std::string> request = members(r.request), response = members(r.response);
        std::string text = "\nnamespace " + pkg + " {\n\nstruct " + name + " {\n";
        for (const auto& [inner, list, decls] :
             {std::tuple("Request", &r.request, &request), std::tuple("Response", &r.response, &response)}) {
            text += "    struct " + std::string(inner) + " {\n";
            for (std::size_t k = 0; k < list->size(); ++k)
                text += "        " + member_line((*list)[k], (*decls)[k]) + "\n";
            text += std::string(list->empty() ? "        // its fields\n" : "") + "    };\n";
        }
        text += "};\n\n}  // namespace " + pkg + "\n\n";
        for (const char* inner : {"Request", "Response"})
            text += "FW_REGISTER_TYPE(" + cpp + "::" + inner + ", \"" + id + "_" + inner + "\")\n";
        std::string head = "#pragma once\n// " + name +
                           ": written by fw scaffold. It is a service's request and response (CALLS, SERVES: " + cpp +
                           ").\n\n";
        request.insert(request.end(), response.begin(), response.end());
        head += standard_includes(request) + "#include \"fw/fw.hpp\"\n";
        for (const auto& i : types.includes) head += i + "\n";
        out.packages = types.ros_packages;
        out.fw_packages = types.fw_packages;
        out.files.push_back({out.file, head + text});
        if (!write) return true;
        if (!write_files()) return false;
        if (!r.json_out) std::printf("fw scaffold: its service is %s\n", cpp.c_str());
        needs_of_types();
        return true;
    }

    // ---- A type, an enum, parameters, what is needed of the robot's hardware ----
    bool structure() {
        if (!wire() || !struct_name() || !find_project() || !struct_namespace()) return false;
        cpp_name = pkg + "::" + name;
        id = params || hardware ? cpp_name : pkg + "/" + name;  // FW_PARAMS, FW_HARDWARE: its C++ name
        if (!r.edit_mode && !r.id.empty() && r.id != id)
            return fail("/id", "",
                        fmt("a type of this package has the ID %s; another is not written by this fw yet", id.c_str()));
        if (!view() || !cow_and_tile() || !know_types({id, cpp_name}) ||
            !place(fs::path(params || hardware ? "params" : "types") / (message_header(name) + ".hpp")) ||
            !source_place())
            return false;
        if (r.kind == "enum") {
            out.files.push_back({out.file, enum_text()});
            if (!write) return true;
            if (!write_files()) return false;
            say_type(id);
            return true;
        }
        if (params) group_fields();
        const auto decls = members(r.fields);
        const std::string view_msg = r.view_msg.empty() ? "" : types.cpp(r.view_msg);  // its header, its package
        std::string bodies;
        const std::string text = struct_text(decls, view_msg, bodies);
        out.packages = types.ros_packages;
        out.fw_packages = types.fw_packages;
        if (msg && std::find(out.packages.begin(), out.packages.end(), msg->pkg) == out.packages.end())
            out.packages.push_back(msg->pkg);
        out.files.push_back({out.file, text});
        if (source())
            out.files.push_back({source_rel(), type_source(name, pkg, out.file, !r.view_fn.empty(), r.store, bodies)});
        if (!write) return true;
        if (!write_files()) return false;
        say_type(id + (msg        ? ", crossing as " + msg->id()
                       : hardware ? "; an input of it takes robot://<robot>/hardware only"
                                  : ""));
        if (msg) add_needs(adapter_build_needs(root, *msg, r.json_out));
        needs_of_types();
        return true;
    }

    // The .msg a type crosses as (--to, a spec's wire)
    bool wire() {
        if (r.to.empty()) return true;
        if (params) return fail(r.to_path, "--to is a type's (--kind type): parameters do not cross as a message", "");
        if (hardware)
            return fail(r.to_path, "--to is a type's (--kind type): the robot's hardware does not cross as a message",
                        "");
        std::string why;
        msg = adapter_target(r.to, msg_fields, r.from_spec ? &why : nullptr);  // says why itself to the flags
        return msg || (r.from_spec && fail(r.to_path, why, why));
    }

    // A type's VIEW (type_id.hpp)
    bool view() {
        if (r.view_msg.empty()) return true;
        if (!r.to.empty())
            return fail("/view", "",
                        "VIEW and a wire are both FW_REGISTER_TYPE's third argument: a type has one or the other");
        const auto a = r.view_msg.find('/'), b = r.view_msg.rfind('/');
        if (a == std::string::npos || b == a || r.view_msg.substr(a + 1, b - a - 1) != "msg")
            return fail(r.view_path + "/msg/id", "",
                        fmt("%s is not a .msg type, <package>/msg/<Name>: VIEW records a .msg", r.view_msg.c_str()));
        if (r.edit_mode) return !r.view_fn.empty() || fail(r.view_path + "/fn", "", "view function name is empty");
        std::string fn = r.view_fn;
        if (fn.rfind(pkg + "::", 0) == 0) fn = fn.substr(pkg.size() + 2);
        if (!is_identifier(fn))
            return fail(r.view_path + "/fn", "",
                        fn.find("::") != std::string::npos
                            ? fmt("fw writes the view's function in the type's namespace, %s: give fn or %s::fn",
                                  pkg.c_str(), pkg.c_str())
                            : fmt("'%s' cannot be a function's name: letters, digits and _, not starting with a digit",
                                  fn.c_str()));
        r.view_fn = pkg + "::" + fn;
        return true;
    }

    // FW_COW_TYPE, FW_TILE_* (tiled_map.hpp)
    bool cow_and_tile() {
        if (r.cow && r.fields.empty())
            return fail("/cow", "", "FW_COW_TYPE lists every member, in order: give its fields");
        for (const auto& f : r.fields) {
            FieldShape sh;
            std::string why;
            if (r.cow && !f.type.empty() && field_shape(f.type, sh, why) &&
                (sh.base == "string" || std::find(sh.dims.begin(), sh.dims.end(), "") != sh.dims.end()))
                return fail(
                    f.path + "/type", "",
                    fmt("a FW_COW_TYPE's member is fw::TiledMap, a COW type or trivially copyable without pointers: "
                        "%s would be copied whole on every versioned write",
                        f.type.c_str()));
        }
        if (r.tile == "checked" && r.fields.empty())
            return fail("/tile", "", "FW_TILE_TYPE lists every member, in order: give its fields");
        return true;
    }

    // A view's function and the store's are written in a .cpp of its own
    bool source() const { return !r.view_msg.empty() || r.store; }
    std::string source_rel() const { return "types/" + message_header(name) + ".cpp"; }
    bool source_place() {
        if (!source()) return true;
        out.more_files.push_back(source_rel());
        std::error_code ec;
        if (!r.edit_mode && fs::exists(fs::path(root) / source_rel(), ec))
            return fail("/name", "", fmt("%s exists", source_rel().c_str()));
        return true;
    }

    // enum class Name { A, B }; in the package's namespace, and its FW_ENUM, which gives it its ID and the names a
    // tree file writes
    std::string enum_text() const {
        const std::string values = joined(r.values, ", ");
        return "#pragma once\n// " + name +
               ": written by fw scaffold. A tree file writes its values by name (FW_ENUM); its type is " + id +
               ".\n\n#include \"fw/fw.hpp\"\n\nnamespace " + pkg + " {\n\nenum class " + name + " { " + values +
               " };\n\n}  // namespace " + pkg + "\n\nFW_ENUM(" + cpp_name + ", \"" + id + "\", " + values + ")\n";
    }

    // A group's fields together, where its first is: the order of FW_PARAMS, and of the members; each group listed,
    // with the defaults when the spec gives none
    void group_fields() {
        std::vector<StructField> ordered;
        std::vector<ViewGroup> groups;
        for (const auto& f : r.fields) {
            if (f.group.empty()) {
                ordered.push_back(f);
                continue;
            }
            const auto is_it = [&](const ViewGroup& g) { return g.name == f.group; };
            if (std::any_of(groups.begin(), groups.end(), is_it)) continue;
            const auto given = std::find_if(r.groups.begin(), r.groups.end(), is_it);
            ViewGroup g;
            g.name = f.group;
            groups.push_back(given != r.groups.end() ? *given : g);
            for (const auto& o : r.fields)
                if (o.group == f.group) ordered.push_back(o);
        }
        r.fields = std::move(ordered);
        r.groups = std::move(groups);
    }

    static std::string quoted(const std::string& v) {
        std::string why;
        return field_literal("string", v, why);
    }

    // The clauses of FW_PARAMS or FW_HARDWARE: FIELD(m, DEFAULT(v), RANGE(lo, hi), UNIT("u"), DESC("text"), KEY("k"));
    // a group's inside its GROUP(...)
    std::string field_clauses() const {
        std::string clauses;
        for (std::size_t k = 0; k < r.fields.size(); ++k) {
            const auto& f = r.fields[k];
            const std::string item = "FIELD(" + f.name + (f.value.empty() ? "" : ", DEFAULT(" + f.value + ")") +
                                     (f.min.empty() ? "" : ", RANGE(" + f.min + ", " + f.max + ")") +
                                     (f.unit.empty() ? "" : ", UNIT(" + quoted(f.unit) + ")") +
                                     (f.desc.empty() ? "" : ", DESC(" + quoted(f.desc) + ")") +
                                     (f.key.empty() ? "" : ", KEY(" + quoted(f.key) + ")") + ")";
            if (f.group.empty()) {
                clauses += ",\n          " + item;
                continue;
            }
            const bool first = k == 0 || r.fields[k - 1].group != f.group,
                       last = k + 1 == r.fields.size() || r.fields[k + 1].group != f.group;
            if (first) {
                const auto g = std::find_if(r.groups.begin(), r.groups.end(),
                                            [&](const ViewGroup& x) { return x.name == f.group; });
                clauses += ",\n          GROUP(" + quoted(f.group) + (g->persist == "never" ? ", PERSIST(never)" : "") +
                           (g->apply_immediate ? ", APPLY(immediate)" : "");
            }
            clauses += ",\n                " + item + (last ? ")" : "");
        }
        return clauses;
    }

    // What the struct is, after "written by fw scaffold."; what else it can say, when it says none of it
    std::string struct_heading() const {
        const bool options = std::any_of(r.fields.begin(), r.fields.end(), [](const StructField& f) {
            return !f.min.empty() || !f.desc.empty() || !f.key.empty() || !f.group.empty();
        });
        if (hardware)
            return std::string(
                       "\n// What it needs of the robot's hardware, in its own names and units. Its values are the "
                       "robot's\n// (robot.yaml hardware:, robot://<robot>/hardware), never this project's, so "
                       "FW_HARDWARE has no DEFAULT.\n") +
                   (options ? "" : "// A field can have a DESC(\"text\") too (fw/params.hpp).\n");
        if (params && options) return " Its FW_PARAMS is the form of its YAML (fw/params.hpp).\n";
        if (params) return " Its FW_PARAMS can have RANGE(lo, hi), DESC(\"text\") and GROUP too (fw/params.hpp).\n";
        return " It is a port's or a resource's type as " + id + ".\n";
    }

    // The header. bodies: those of its view's function and the store's, for types/<name>.cpp
    std::string struct_text(const std::vector<std::string>& decls, const std::string& view_msg, std::string& bodies) {
        std::string text = "#pragma once\n// " + name + ": written by fw scaffold." + struct_heading() + "\n" +
                           standard_includes(decls, r.store ? std::set<std::string>{"filesystem"}  // fw_save, fw_load
                                                            : std::set<std::string>{}) +
                           (msg ? adapter_includes(*msg) + "\n" : "") + "#include \"fw/fw.hpp\"\n";
        for (const auto& i : types.includes) text += i + "\n";
        text += "\nnamespace " + pkg + " {\n\nstruct " + name + " {\n";
        std::vector<std::string> names, lines;
        for (std::size_t k = 0; k < r.fields.size(); ++k) {
            const auto& f = r.fields[k];
            text += "    " + member_line(f, decls[k]) +
                    (params && f.value.empty() ? "  // no DEFAULT: the file must give it" : "") +
                    (f.unit.empty() ? "" : "  // " + f.unit) + "\n";
            lines.push_back(decls[k] + ";");
            names.push_back(f.name);
        }
        if (r.fields.empty()) text += "    // its fields\n";
        text += "};\n";
        // Its view's function and the store's, declared here; FW_TILE_* in its namespace
        const auto add = [&](const TypeStubs& s) {
            text += s.declared;
            bodies += s.bodies;
            for (const auto& signature : s.signatures) out.signatures.push_back(signature);
        };
        const auto colons = r.view_fn.rfind("::");
        if (!r.view_fn.empty())
            add(view_stubs(name, r.view_fn.substr(colons == std::string::npos ? 0 : colons + 2), view_msg));
        if (r.store) add(store_stubs(name));
        const std::string listed_names = joined(names, ", ");
        if (r.tile == "checked") text += "\nFW_TILE_TYPE(" + name + ", " + listed_names + ");\n";
        if (r.tile == "unchecked") text += "\nFW_TILE_UNCHECKED(" + name + ");\n";
        text += "\n}  // namespace " + pkg + "\n\n";
        if (msg) text += adapter_specialization(cpp_name, id, *msg, lines, "", msg_fields) + "\n";
        if (r.cow) text += "FW_COW_TYPE(" + cpp_name + ", " + listed_names + ");\n";
        if (params || hardware)
            return text + (hardware ? "FW_HARDWARE(" : "FW_PARAMS(") + cpp_name + field_clauses() + ")\n";
        return text + "FW_REGISTER_TYPE(" + cpp_name + ", \"" + id + "\"" + (msg ? ", " + msg->cpp() : "") +
               (r.view_fn.empty() ? "" : ", VIEW(" + view_msg + ", &" + r.view_fn + ")") + ")\n";
    }

    StructRequest& r;
    const bool write;
    SpecResult& out;
    const std::string& name = r.name;
    const bool params = r.kind == "params", hardware = r.kind == "hardware";

    std::string root, pkg;
    ScaffoldTypes types;                  // the fields' types: this project's are included by their header
    std::set<std::string> listed;         // every ID fw types lists
    std::string cpp_name, id;             // of a type, an enum, parameters or hardware
    std::optional<AdapterMsg> msg;        // what a type crosses as
    std::vector<std::string> msg_fields;  // and its fields
};
}  // namespace

int scaffold_struct_request(StructRequest& r, bool write, SpecResult& out) {
    return StructScaffold(r, write, out).run();
}

TypeStubs view_stubs(const std::string& name, const std::string& function, const std::string& msg) {
    const std::string why = "\n// What a tap records of a " + name + " (VIEW)\n";
    const std::string signature = "void " + function + "(const " + name + "& t, " + msg + "& out)";
    return {{{function, signature}},
            why + signature + ";\n",
            why + signature + " {\n    // TODO: fill out from t\n    (void)t;\n    (void)out;\n}\n"};
}

TypeStubs store_stubs(const std::string& name) {
    const std::string save = "void fw_save(const " + name + "& t, const std::filesystem::path& file)";
    const std::string load = "void fw_load(" + name + "& t, const std::filesystem::path& file)";
    return {{{"fw_save", save}, {"fw_load", load}},
            "\n// Saved to data:// between runs (store): fw_save writes it, fw_load reads it back\n" + save + ";\n" +
                load + ";\n",
            "\n// Saved to data:// between runs (store)\n" + save +
                " {\n    // TODO: write t to file\n    (void)t;\n    (void)file;\n}\n\n" + load +
                " {\n    // TODO: read t back from file; throw when it is not one\n    (void)t;\n    (void)file;\n}\n"};
}

std::string type_source(const std::string& name, const std::string& ns, const std::string& header, bool view,
                        bool store, const std::string& bodies) {
    const std::string what = view && store ? "view and store" : view ? "view" : "store";
    const std::string head = "// " + name + "'s " + what + ": written by fw scaffold.\n#include \"" + header + "\"\n\n";
    if (ns.empty()) return head + bodies;
    return head + "namespace " + ns + " {\n" + bodies + "\n}  // namespace " + ns + "\n";
}
}  // namespace fw_cli
