#include "edit_operations.hpp"

#include <algorithm>

#include "../../src/text.hpp"
#include "cli.hpp"

namespace fw_cli {

using fw::internal::joined;
using fw::internal::split;
using fw::internal::trim;
using Kind = Parameter::Kind;

namespace {

const char* said(Kind k) {
    switch (k) {
        case Kind::text: return "text";
        case Kind::number: return "a whole number";
        case Kind::flag: return "true or false";
        case Kind::list: return "a list of names";
        case Kind::map: return "a map of text to text";
        case Kind::edges: return "a list of {\"from\", \"to\"}";
    }
    return "";
}
bool of_kind(const Json& v, Kind k) {
    const auto texts = [&] { return std::all_of(v.begin(), v.end(), [](const Json& x) { return x.is_string(); }); };
    switch (k) {
        case Kind::text: return v.is_string();
        case Kind::number: return v.is_number_integer();
        case Kind::flag: return v.is_boolean();
        case Kind::list: return v.is_array() && texts();
        case Kind::map: return v.is_object() && texts();
        case Kind::edges:
            return v.is_array() && std::all_of(v.begin(), v.end(), [](const Json& e) {
                       return fw::internal::member(e, "from").is_string() && fw::internal::member(e, "to").is_string();
                   });
    }
    return false;
}
const Parameter* find_parameter(const Operation& op, const std::string& name) {
    for (const auto& p : op.parameters)
        if (name == p.name) return &p;
    return nullptr;
}
std::string parameter_names(const Operation& op) {
    std::vector<std::string> out;
    for (const auto& p : op.parameters) out.push_back(p.name);
    return joined(out, ", ");
}

std::string run_one(const std::vector<Operation>& all, const std::string& text, const Json& o) {
    const auto name = fw::internal::str_or(o, "op");
    const Operation* op = find_operation(all, name);
    if (!op) throw EditError(name.empty() ? "an operation needs its \"op\"" : "there is no operation '" + name + "'");
    for (const auto& [key, value] : o.items()) {
        if (key == "op") continue;
        const Parameter* p = find_parameter(*op, key);
        if (!p) throw EditError(name + " has no '" + key + "': it takes " + parameter_names(*op));
        if (!value.is_null() && !of_kind(value, p->kind)) throw EditError(name + ": '" + key + "' is " + said(p->kind));
    }
    for (const auto& p : op->parameters)
        if (p.required && fw::internal::member(o, p.name).is_null())
            throw EditError(name + " needs '" + p.name + "': " + p.about);
    const auto now = op->run(text, Arguments(o));
    // What an operation leaves reads as YAML: a file it would break stays as it was
    try {
        yaml_text::Doc{now};
    } catch (const EditError& e) {
        throw EditError(name + " cannot change what is written here: do it in the text (" + e.what() + ")");
    }
    return now;
}

}  // namespace

const Operation* find_operation(const std::vector<Operation>& all, const std::string& name) {
    for (const auto& o : all)
        if (name == o.name) return &o;
    return nullptr;
}

std::string run_operations(const std::vector<Operation>& all, std::string text, const Json& ops) {
    if (!ops.is_array()) throw EditError("the operations are a list");
    for (std::size_t i = 0; i < ops.size(); ++i) try {
            text = run_one(all, text, ops[i]);
        } catch (const EditError& e) {
            if (ops.size() == 1) throw;
            throw EditError("operation " + std::to_string(i + 1) + " of " + std::to_string(ops.size()) + ": " +
                            e.what());
        }
    return text;
}

void read_argument(const Operation& op, const std::string& argument, Json& out) {
    const auto eq = argument.find('=');
    const auto name = argument.substr(0, eq);
    const Parameter* p = find_parameter(op, name);
    if (eq == std::string::npos || !p)
        throw EditError(std::string(op.name) + ": '" + argument + "': it takes <name>=<value>, with " +
                        parameter_names(op));
    if (out.contains(name)) throw EditError(std::string(op.name) + ": '" + name + "' is given twice");
    const auto value = argument.substr(eq + 1);
    const auto wrong = [&] {
        throw EditError(std::string(op.name) + ": '" + name + "' is " + said(p->kind) + ", not '" + value + "'");
    };
    if (value.empty()) {
        out[name] = p->kind == Kind::list && p->required ? Json::array() : Json();
        return;
    }
    switch (p->kind) {
        case Kind::text: out[name] = value; break;
        case Kind::number:
            if (value.size() > 9 ||
                value.find_first_not_of("0123456789", value[0] == '-' ? 1 : 0) != std::string::npos || value == "-")
                wrong();
            out[name] = std::stoi(value);
            break;
        case Kind::flag:
            if (value != "true" && value != "false") wrong();
            out[name] = value == "true";
            break;
        case Kind::list: out[name] = split(value, ','); break;
        case Kind::map:
            for (const auto& item : split(value, ',')) {
                const auto at = item.find('=');
                if (at == std::string::npos) wrong();
                out[name][item.substr(0, at)] = item.substr(at + 1);
            }
            break;
        case Kind::edges:
            for (const auto& item : split(value, ',')) {
                const auto at = item.find("->");
                if (at == std::string::npos) wrong();
                out[name].push_back(Json{{"from", trim(item.substr(0, at))}, {"to", trim(item.substr(at + 2))}});
            }
            break;
    }
}

std::string operation_list(const std::vector<Operation>& all, bool json) {
    static const char* const kinds[] = {"text", "number", "flag", "list", "map", "edges"};
    Json out = Json::array();
    std::string lines;
    for (const auto& o : all) {
        Json parameters = Json::array();
        lines += std::string(o.name) + ": " + o.about + "\n";
        for (const auto& p : o.parameters) {
            const std::string kind = kinds[static_cast<int>(p.kind)];
            parameters.push_back(Json{{"name", p.name}, {"kind", kind}, {"required", p.required}, {"about", p.about}});
            const std::string name = p.required ? std::string(p.name) + "=" : "[" + std::string(p.name) + "=]";
            lines += "    " + name + std::string(name.size() < 16 ? 16 - name.size() : 1, ' ') + p.about + "\n";
        }
        out.push_back(Json{{"op", o.name}, {"about", o.about}, {"parameters", parameters}});
    }
    return json ? out.dump() + "\n" : lines;
}

// ---- As commands ----

int edit_failed(const std::string& command, const std::string& why) {
    std::fprintf(stderr, "fw %s: %s\n", command.c_str(), why.c_str());
    return 1;
}
int new_file(const std::string& command, const std::string& file, const std::string& text) {
    std::error_code ec;
    if (fs::exists(file, ec)) return edit_failed(command, file + " is there already");
    if (const auto folder = fs::path(file).parent_path(); !folder.empty()) fs::create_directories(folder, ec);
    if (const auto why = write_text(file, text); !why.empty()) return edit_failed(command, why);
    std::printf("wrote %s\n", file.c_str());
    return 0;
}
int edit_answer(const Json& j) {
    std::printf("%s\n", j.dump().c_str());
    return 0;
}
std::string all_of_stdin() { return {std::istreambuf_iterator<char>(std::cin), {}}; }

int edit_file(const std::string& what, const std::string& file, const std::vector<std::string>& args,
              const std::string& ops_file, bool json, const std::vector<Operation>& operations,
              const std::function<std::string(const std::string& text, const Json& ops)>& edit) {
    const std::string command = what + " edit";
    try {
        if (json) {
            std::string why;
            const auto in = parse_json(all_of_stdin(), &why);
            if (!in || !member(*in, "text").is_string())
                return edit_answer(
                    Json{{"error", "stdin is {\"text\": ..., \"ops\": [...]}" + (why.empty() ? "" : ": " + why)}});
            return edit_answer(Json{{"text", edit(need_str(*in, "text"), member(*in, "ops"))}});
        }
        Json ops = Json::array();
        if (!ops_file.empty()) {
            std::string text, why;
            if (ops_file == "-") text = all_of_stdin();
            else if (!read_text(ops_file, text)) return edit_failed(command, "cannot read " + ops_file);
            const auto in = parse_json(text, &why);
            if (!in) return edit_failed(command, ops_file + ": not JSON: " + why);
            ops = *in;
        } else {
            const Operation* op = find_operation(operations, args[0]);
            if (!op)
                return edit_failed(command,
                                   "there is no operation '" + args[0] + "': fw " + what + " operations lists them");
            Json one{{"op", op->name}};
            for (std::size_t i = 1; i < args.size(); ++i) read_argument(*op, args[i], one);
            ops.push_back(one);
        }
        std::string text;
        if (!read_text(file, text)) return edit_failed(command, "cannot read " + file);
        const auto now = edit(text, ops);
        if (now == text) {
            std::printf("%s: nothing to change\n", file.c_str());
            return 0;
        }
        if (const auto why = write_text(file, now); !why.empty()) return edit_failed(command, why);
        std::printf("%s: changed\n", file.c_str());
        return 0;
    } catch (const std::exception& e) {
        if (json) return edit_answer(Json{{"error", e.what()}});
        return edit_failed(command, e.what());
    }
}

}  // namespace fw_cli
