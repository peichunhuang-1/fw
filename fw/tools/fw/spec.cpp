// fw spec, and fw scaffold --spec: fw_spec 1.4, docs/plans/2026-11-30-plan-block-editor-spec.md.
//
//   fw spec schema [--json]
//       What a spec may say: each kind's keys and what each is in the registration.
//       --json: a JSON Schema (draft 2020-12) with fw's notes (x-fw-*); the editor's property panel is drawn from it.
//   fw spec check [--json] [--stdin-files] [--root <project>]
//       Reads a spec on stdin (or {"spec": {...}, "files": {...}} with --stdin-files) and says whether fw scaffold
//       --spec would write it: the first problem (where in the spec, as a JSON pointer, and why), or the spec as fw
//       reads it and what fw derives from it (the form, whether it writes a device, the files and their previews, the
//       ROS packages). Writes nothing; exit 1 with a problem.
//   fw scaffold --spec <file | -> [--json] [--root <project>]
//       Writes what the spec says, through the code that writes fw scaffold's flags.
//
// Every key is in kKeys. A spec is read strictly: a key not there is an error, so what a spec says is never dropped.
#include "spec.hpp"

#include <cstdarg>
#include <tuple>

#include "block_text.hpp"
#include "fw/units.hpp"

namespace fw_cli {
std::string fmt(const char* format, ...) {
    va_list a;
    va_start(a, format);
    va_list b;
    va_copy(b, a);
    const int n = std::vsnprintf(nullptr, 0, format, a);
    va_end(a);
    std::string out(n > 0 ? static_cast<std::size_t>(n) : 0, '\0');
    if (n > 0) std::vsnprintf(out.data(), out.size() + 1, format, b);
    va_end(b);
    return out;
}

// A duration in ns as a std::chrono expression, in the largest unit that divides it
std::string chrono_of_ns(long long ns) {
    static const std::pair<long long, const char*> units[] = {
        {1000000000LL, "seconds"}, {1000000LL, "milliseconds"}, {1000LL, "microseconds"}, {1LL, "nanoseconds"}};
    for (const auto& [n, unit] : units)
        if (ns % n == 0) return "std::chrono::" + std::string(unit) + "(" + std::to_string(ns / n) + ")";
    return {};
}

// A JSON number's text: -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?
bool json_number(const std::string& v) {
    std::size_t i = v.size() > 0 && v[0] == '-' ? 1 : 0;
    auto digit = [&](std::size_t at) { return at < v.size() && std::isdigit(static_cast<unsigned char>(v[at])); };
    if (!digit(i)) return false;
    if (v[i] == '0') ++i;
    else
        while (digit(i)) ++i;
    if (i < v.size() && v[i] == '.') {
        if (!digit(++i)) return false;
        while (digit(i)) ++i;
    }
    if (i < v.size() && (v[i] == 'e' || v[i] == 'E')) {
        if (++i < v.size() && (v[i] == '+' || v[i] == '-')) ++i;
        if (!digit(i)) return false;
        while (digit(i)) ++i;
    }
    return i == v.size();
}

// ---- Fields ----
namespace {
const std::vector<std::string> kNumberTypes = {"int8",   "int16",  "int32",  "int64",   "uint8",
                                               "uint16", "uint32", "uint64", "float32", "float64"};
bool digits_only(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}
// Where a C array's dimensions start in a spelling (double[9]): the first [ outside <...> and (...); npos: none
std::size_t array_dims_at(const std::string& c) {
    int depth = 0;
    for (std::size_t i = 0; i < c.size(); ++i) {
        if (c[i] == '<' || c[i] == '(') ++depth;
        else if (c[i] == '>' || c[i] == ')') --depth;
        else if (c[i] == '[' && depth == 0) return i;
    }
    return std::string::npos;
}
// The parts of a list between top-level commas: a template's arguments, a brace list's values (strings skipped)
std::vector<std::string> top_level(const std::string& s, bool angles) {
    std::vector<std::string> out;
    int depth = 0;
    std::size_t from = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            for (++i; i < s.size() && s[i] != c; ++i)
                if (s[i] == '\\') ++i;
            continue;
        }
        if (c == '(' || c == '{' || c == '[' || (angles && c == '<')) ++depth;
        else if (c == ')' || c == '}' || c == ']' || (angles && c == '>')) --depth;
        else if (c == ',' && depth == 0) {
            out.push_back(trim(s.substr(from, i - from)));
            from = i + 1;
        }
    }
    out.push_back(trim(s.substr(from)));
    return out;
}
}  // namespace

bool FieldShape::number() const {
    return std::find(kNumberTypes.begin(), kNumberTypes.end(), base) != kNumberTypes.end();
}
bool FieldShape::scalar() const { return number() || base == "bool" || base == "string"; }

bool field_shape(const std::string& type, FieldShape& out, std::string& why) {
    out = FieldShape{};
    const auto open = type.find('[');
    out.base = type.substr(0, open);
    for (std::size_t i = open; i != std::string::npos && i < type.size();) {
        const auto close = type.find(']', i);
        const std::string n = close == std::string::npos ? "" : type.substr(i + 1, close - i - 1);
        if (type[i] != '[' || close == std::string::npos ||
            (!n.empty() && (n.size() > 9 || n[0] == '0' || !digits_only(n)))) {
            why = fmt("'%s' is not a FieldType: its sizes are [] or [N], N a whole number above 0", type.c_str());
            return false;
        }
        out.dims.push_back(n);
        i = close + 1;
    }
    if (out.scalar()) return true;
    // A type ID: <package>/<Name>, <package>/msg/<Name>, or a FW_PARAMS struct's C++ name, its ID, in a namespace or in
    // none. C++'s own names are no IDs: float64 is meant where double is written.
    static const std::set<std::string> cpp_names = {"int",  "long",     "short",  "double", "float",
                                                    "char", "unsigned", "signed", "auto",   "void"};
    auto parts = [&](const std::string& sep) {
        std::size_t at = 0, n = 0;
        for (;; ++n) {
            const auto next = out.base.find(sep, at);
            if (!is_identifier(out.base.substr(at, next == std::string::npos ? next : next - at))) return false;
            if (next == std::string::npos) return n >= 1;
            at = next + sep.size();
        }
    };
    if (out.base.find('/') != std::string::npos    ? parts("/")
        : out.base.find("::") != std::string::npos ? parts("::")
                                                   : is_identifier(out.base) && !cpp_names.count(out.base))
        return true;
    why = fmt(
        "'%s' is not a FieldType: bool, string, int8..int64, uint8..uint64, float32, float64 or a type ID, then [] or [N]",
        type.c_str());
    return false;
}

std::string field_cpp(const FieldShape& f, ScaffoldTypes& types) {
    static const std::map<std::string, std::string> names = {
        {"bool", "bool"}, {"string", "std::string"}, {"int32", "int"}, {"float64", "double"}, {"float32", "float"}};
    std::string c;
    if (const auto it = names.find(f.base); it != names.end()) c = it->second;
    else if (f.number()) c = "std::" + f.base + "_t";
    else c = types.cpp(f.base);
    for (const auto& d : f.dims) c = d.empty() ? "std::vector<" + c + ">" : "std::array<" + c + ", " + d + ">";
    return c;
}

std::string member_declaration(const std::string& cpp, const std::string& name) {
    const auto at = array_dims_at(cpp);
    return at == std::string::npos ? cpp + " " + name : trim(cpp.substr(0, at)) + " " + name + cpp.substr(at);
}

std::string field_type_of(const std::string& spelling, const std::function<std::string(const std::string&)>& id_of) {
    std::string c = trim(spelling);
    if (c.rfind("::", 0) == 0) c = c.substr(2);
    // A C array, T[A][B]: A of (B of T), so the FieldType is T[B][A]
    if (const auto at = array_dims_at(c); at != std::string::npos) {
        std::string t = field_type_of(c.substr(0, at), id_of), dims;
        for (std::size_t i = at; i < c.size();) {
            const auto close = c.find(']', i);
            const std::string n = close == std::string::npos ? "" : trim(c.substr(i + 1, close - i - 1));
            if (c[i] != '[' || close == std::string::npos || n.size() > 9 || n[0] == '0' || !digits_only(n)) return {};
            dims = "[" + n + "]" + dims;
            i = close + 1;
        }
        return t.empty() ? "" : t + dims;
    }
    static const std::map<std::string, std::string> names = {
        {"bool", "bool"}, {"int", "int32"}, {"double", "float64"}, {"float", "float32"}, {"std::string", "string"}};
    if (const auto it = names.find(c); it != names.end()) return it->second;
    for (const auto& n : kNumberTypes)
        if (n[0] != 'f' && (c == "std::" + n + "_t" || c == n + "_t")) return n;
    for (const char* list : {"std::vector<", "std::array<"}) {
        if (c.rfind(list, 0) != 0 || c.back() != '>') continue;
        const auto args = top_level(c.substr(std::strlen(list), c.size() - std::strlen(list) - 1), true);
        const std::string t = field_type_of(args[0], id_of);
        if (t.empty()) return {};
        if (list[5] == 'v') return args.size() == 1 ? t + "[]" : "";
        return args.size() == 2 && args[1].size() <= 9 && digits_only(args[1]) && args[1][0] != '0'
                   ? t + "[" + args[1] + "]"
                   : "";
    }
    const std::string id = id_of(c);
    FieldShape s;
    std::string why;
    return !id.empty() && field_shape(id, s, why) && s.dims.empty() ? id : "";
}

std::string zero_value(const StructField& f) {
    FieldShape s;
    std::string why;
    if (f.type.empty() || !field_shape(f.type, s, why)) return {};
    if (!s.dims.empty()) return s.dims.back().empty() ? "" : "{}";
    return s.number() ? "0" : s.base == "bool" ? "false" : "";
}

bool is_block_kind(const std::string& k) {
    return k != "params" && k != "hardware" && k != "type" && k != "enum" && k != "msg" && k != "service" &&
           k != "file_validator";
}
bool is_bt_kind(const std::string& k) { return k == "bt_action" || k == "bt_stateful" || k == "bt_condition"; }

namespace {
constexpr const char* kVersion = "1.4";
const std::vector<std::string> kKinds = {
    "algorithm", "bt_action", "bt_stateful", "bt_condition", "device",         "driver",          "mcap_driver",
    "fs_plugin", "ros_input", "ros_output",  "tf_output",    "ros_service_in", "ros_service_out", "params",
    "hardware",  "type",      "enum",        "msg",          "service",        "file_validator"};

// One key of fw_spec. value: string, integer, number, boolean, strings, any, type, cpp, duration, value,
// field_type, enum:<a|b>, object:<object>, array:<object>. kinds: the kinds of spec it applies to ("*": all; empty: its
// object's).
// when: where else it applies, as x-fw-when says it: "role=trigger|sync", by the value of another key of the object, or
// of a path of the spec, where * is any item and derived is what fw spec check gives; "!": any other value; ";" between
// several, which all hold. types: the types a key takes, by kind, as x-fw-types says them: "tf_output=<ID>|<ID>",
// "*=params". why: "<one of when's keys>=<text>", why it does not apply where that one does not hold: the editor shows
// it greyed there, with the text, as x-fw-why says; without it, it is not shown. What they say is for the editor to
// offer; the rules are in scaffold_block.cpp, and check_fw_spec.py holds the two together.
// by_default: the value fw takes when none is given, where a menu has it among the others.
struct Key {
    const char* object;
    const char* name;
    const char* value;
    const char* kinds;
    const char* clause;
    const char* doc;
    bool required;
    const char* when = "";
    const char* types = "";
    const char* why = "";
    const char* by_default = "";
};
const Key kKeys[] = {
    {"spec", "fw_spec", "string", "*", "", "the version the spec is written in, major.minor", true},
    {"spec", "kind",
     "enum:algorithm|bt_action|bt_stateful|bt_condition|device|driver|mcap_driver|fs_plugin|ros_input|ros_output|tf_output|ros_service_in|ros_service_out|params|hardware|type|enum|msg|service|file_validator",
     "*", "FW_REGISTER_*, FW_PARAMS, FW_HARDWARE, FW_ENUM", "what it registers", true},
    {"spec", "name", "string", "*", "the registration's first argument",
     "a block: its function or class; a struct: its C++ name", true},
    {"spec", "file", "string", "*", "", "where it is; a new one goes where fw puts its kind", false},
    {"spec", "namespace", "string", "params,hardware,type,enum,service", "", "the struct's namespace", false},
    {"spec", "form", "enum:function|class", "algorithm,bt_action,bt_condition", "FW_REGISTER_*(_CLASS)",
     "a function, or a class whose members keep state", false},
    {"spec", "inputs", "array:input",
     "algorithm,bt_action,bt_stateful,bt_condition,device,fs_plugin,ros_output,tf_output",
     "INPUTS, ON, ON_SYNC, ON_EMERGENCY", "what it reads", false},
    {"spec", "outputs", "array:output", "algorithm,bt_action,bt_stateful,device,driver,mcap_driver,fs_plugin,ros_input",
     "OUTPUTS", "what it sends", false},
    {"spec", "resources", "array:resource", "algorithm,bt_action,bt_stateful,bt_condition", "RESOURCES",
     "the shared state it uses", false},
    {"spec", "calls", "array:call", "algorithm", "CALLS", "the services it calls", false},
    {"spec", "serves", "array:serve", "algorithm,fs_plugin", "SERVES", "the services it provides", false},
    {"spec", "handlers", "array:handler", "algorithm,bt_action,bt_stateful,bt_condition,device,fs_plugin",
     "ON, ON_PERIOD, ON_EOS, ON_CONFIGURE, ...", "a class's handlers", false},
    {"spec", "period", "object:period", "algorithm,device", "PERIOD(t, catchup)",
     "a timer: what starts a function with no trigger input; how often a device reads outside a group", false},
    {"spec", "options", "object:options", "algorithm,bt_action,bt_stateful", "OPTIONS(...)", "the block's options",
     false},
    {"spec", "params", "type", "driver,fs_plugin", "PARAMS(T)", "its parameters' structure", false, "", "*=params"},
    {"spec", "prefix", "string", "fs_plugin", "PREFIX(\"x\")", "the URI prefix and folder", false},
    {"spec", "one_instance", "boolean", "fs_plugin", "ONE_INSTANCE", "one instance of a file in the whole graph",
     false},
    {"spec", "srv", "type", "ros_service_in,ros_service_out", "the registration's second argument", "the service type",
     false, "", "*=srv"},
    {"spec", "on_error", "string", "ros_service_in", "the registration's third argument",
     "the function that answers when the call fails", false},
    {"spec", "hints", "object:hints", "driver", "", "what only a new file's body uses; not read back", false},
    {"spec", "id", "string", "type,enum", "FW_REGISTER_TYPE, FW_ENUM", "its type ID, <package>/<Name>", false},
    {"spec", "fields", "array:field", "params,hardware,type,msg", "FIELD(...), the struct's members", "its fields",
     false},
    {"spec", "groups", "array:group", "params", "GROUP(...)", "its groups", false},
    {"spec", "wire", "type", "type", "FW_REGISTER_TYPE's third argument", "the .msg it crosses boxes as", false, "",
     "*=message"},
    {"spec", "adapter", "boolean", "type", "rclcpp::TypeAdapter",
     "its TypeAdapter to the wire .msg: in its header when it is new", false},
    {"spec", "view", "object:view", "type", "VIEW(msg, &fn)", "what a tap records of it", false},
    {"spec", "cow", "boolean", "type", "FW_COW_TYPE", "copy on write: every member, in order", false},
    {"spec", "tile", "enum:checked|unchecked", "type", "FW_TILE_TYPE, FW_TILE_UNCHECKED", "a tile type", false},
    {"spec", "store", "boolean", "type", "fw_save, fw_load", "stored in data://", false},
    {"spec", "values", "strings", "enum", "FW_ENUM's names", "its values", false},
    {"spec", "constants", "array:constant", "msg", "the .msg's constants", "its constants", false},
    {"spec", "request", "array:field", "service", "struct Request's members", "the service's request fields", false},
    {"spec", "response", "array:field", "service", "struct Response's members", "the service's response fields", false},
    {"spec", "function", "string", "file_validator", "FW_REGISTER_FILE_VALIDATOR's function",
     "the function that checks a file", false},
    {"spec", "derived", "any", "*", "", "what fw spec check derives; ignored when read", false},

    {"type", "id", "string", "", "", "the type ID: fw types lists them", false},
    {"type", "cpp", "string", "", "", "the C++ spelling, as a file has it; written as it is, so it may not build",
     false},
    {"cpp", "cpp", "string", "", "", "C++ as written; only the build checks it", true},

    {"input", "name", "string", "", "the port's name", "the port's name", true},
    {"input", "type", "type", "", "the port's type", "the type it reads", false, "",
     "ros_output=wire;tf_output=geometry_msgs/msg/TransformStamped|tf2_msgs/msg/TFMessage"},
    {"input", "role", "enum:trigger|latest|sync|inout", "algorithm,bt_action,bt_stateful,bt_condition,device",
     "trigger, latest, sync, inout", "how the block takes its values", false},
    {"input", "queue", "object:queue", "algorithm,fs_plugin", "QUEUE(n, policy)", "its queue", false,
     "role=trigger|sync"},
    {"input", "max_wait", "duration", "algorithm", "MAX_WAIT(t)", "how long its data may wait before a warning", false,
     "role=trigger"},
    {"input", "init", "value", "algorithm,bt_action,bt_stateful,bt_condition,device", "INIT(v)",
     "its value before any comes", false, "role=latest"},
    {"input", "coalesce", "boolean", "fs_plugin", "COALESCE", "only the latest matters", false},
    {"input", "optional", "boolean", "algorithm,bt_action,bt_condition", "fw::Optional<const T&>",
     "a latest input the one handler of a function or operator() may run without (1.1)", false, "role=latest"},
    {"input", "watchdog", "duration", "algorithm", "WATCHDOG(\"port\", t)",
     "a command's watchdog: SAFE_STOP when none comes for this long", false, "role=trigger;/derived/actuator=true"},

    {"output", "name", "string", "", "the port's name", "the port's name", true},
    {"output", "type", "type", "", "the port's type", "the type it sends", false, "",
     "ros_input=wire;mcap_driver=wire"},
    {"output", "stream", "integer", "", "STREAM(n)", "a stream: the depth of the queues it feeds", false},
    {"output", "guaranteed", "boolean", "fs_plugin", "GUARANTEED", "it has a value once configure is done", false},
    {"output", "device", "boolean", "algorithm", "SAFE_STOP's EMITS",
     "what a device is written: SAFE_STOP sends its stop value", false},

    {"resource", "name", "string", "", "the port's name", "the port's name", true},
    {"resource", "type", "type", "", "the resource's type", "the resource's type", false},
    {"resource", "access", "enum:read|write|read_write", "", "read, write, read_write", "how the block uses it", false},
    {"resource", "nonblocking", "boolean", "", "NONBLOCKING", "read without waiting for a writer", false,
     "access=read;type/id=!fw/File"},

    {"call", "name", "string", "", "the call port's name", "the call port's name", true},
    {"call", "srv", "type", "", "the service type", "the service type", true, "", "*=service"},
    {"call", "max_inflight", "integer", "", "MAX_INFLIGHT(n)", "calls at once", false},
    {"call", "timeout", "duration", "", "TIMEOUT(t)", "how long a reply may take", false},

    {"serve", "name", "string", "", "the serve port's name", "the serve port's name", true},
    {"serve", "srv", "type", "", "the service type", "the service type", true, "", "*=service"},

    {"handler", "kind",
     "enum:data|sync|sync_timeout|period|eos|configure|activate|deactivate|cleanup|reply|serve|emergency|safe_stop|read|tick|start|running|halted|file_changed",
     "",
     "ON, ON_SYNC, SYNC_TIMEOUT, ON_PERIOD, ON_EOS, ON_CONFIGURE, ON_ACTIVATE, ON_DEACTIVATE, ON_CLEANUP, CALLS, SERVES, ON_EMERGENCY, SAFE_STOP, ON_READ, ON_TICK, ON_START, ON_RUNNING, ON_HALTED, ON_FILE_CHANGED",
     "what runs it", true},
    {"handler", "method", "string", "", "&Cls::method", "the member function", false},
    {"handler", "triggers", "strings", "", "the ports that run it",
     "the trigger port, or the sync inputs of its group; a block may have several groups (1.4)", false,
     "kind=data|sync|sync_timeout|emergency"},
    {"handler", "period", "duration", "algorithm", "ON_PERIOD(t, ...)", "its timer", false, "kind=period"},
    {"handler", "catchup", "boolean", "algorithm", "catchup", "a missed period is run, not skipped", false,
     "kind=period"},
    {"handler", "timeout", "duration", "algorithm", "SYNC_TIMEOUT(t, ...)", "how long a sync group waits", false,
     "kind=sync_timeout"},
    {"handler", "sync_exact", "boolean", "algorithm", "SYNC_EXACT",
     "this group pairs equal times only; not given: as the options say (1.4)", false, "kind=sync"},
    {"handler", "sync_slop", "duration", "algorithm", "SYNC_SLOP(t)",
     "the widest span this group pairs; not given: as the options say (1.4)", false, "kind=sync;sync_exact=!true", "",
     "sync_exact=sync_exact pairs equal times only: there is no slop"},
    {"handler", "uses", "array:use", "", "USES(...)", "the latest inputs, resources and call ports it uses", false},
    {"handler", "emits", "strings", "", "EMITS(...)", "the outputs it may send", false},
    {"handler", "max_wait", "duration", "algorithm", "MAX_WAIT(t)", "how long its data may wait before a warning",
     false, "kind=data|sync|reply|serve"},
    {"handler", "call", "string", "algorithm", "CALLS", "the call port whose replies it handles", false, "kind=reply"},
    {"handler", "serve", "string", "algorithm,fs_plugin", "SERVES", "the serve port whose requests it handles", false,
     "kind=serve"},

    {"use", "port", "string", "", "USES(\"port\")", "a latest input, a resource or a call port", true},
    {"use", "optional", "boolean", "", "fw::Optional", "it may run without a value", false},

    {"period", "period", "duration", "", "PERIOD(t)", "the period", true},
    {"period", "catchup", "boolean", "algorithm", "catchup", "a missed period is run, not skipped", false},

    {"options", "threads", "integer", "", "THREADS(n)", "its thread budget", false},
    {"options", "reentrant", "boolean", "algorithm", "FW_REENTRANT", "it may run more than once at a time", false},
    {"options", "restart_process", "boolean", "algorithm", "RESTART_PROCESS", "a restart restarts the whole process",
     false},
    {"options", "sync_exact", "boolean", "algorithm", "SYNC_EXACT",
     "every sync group pairs equal times only, but one that says its own", false, "/inputs/*/role=sync"},
    {"options", "sync_slop", "duration", "algorithm", "SYNC_SLOP(t)",
     "the widest span each sync group pairs, but one that says its own", false, "/inputs/*/role=sync;sync_exact=!true",
     "", "sync_exact=sync_exact pairs equal times only: there is no slop"},
    {"options", "max_wait", "duration", "algorithm", "MAX_WAIT(t)", "how long its data may wait before a warning",
     false},

    {"queue", "depth", "integer", "", "QUEUE(n, ...)", "how many it holds", true},
    {"queue", "policy", "enum:drop_oldest|drop_newest", "", "QUEUE(..., policy)", "what goes when it is full", true},

    {"hints", "loop_period", "duration", "", "ctx.sleep_period(...) in the driver's body", "how often its loop runs",
     false},

    {"field", "name", "string", "", "FIELD(name, ...), the member", "the member's name", true},
    {"field", "type", "field_type", "", "the member's type",
     "bool, string, float32, float64, int8..int64, uint8..uint64, a type ID; T[], T[N]; or {id, cpp} with the file's spelling (1.2)",
     true},
    {"field", "default", "field_value", "params", "DEFAULT(v) and the member's first value", "a parameter's default",
     false},
    {"field", "init", "field_value", "type,service", "the member's first value", "a type's member's first value",
     false},
    {"field", "min", "number", "params", "RANGE(min, ...)", "its smallest value", false},
    {"field", "max", "number", "params", "RANGE(..., max)", "its largest value", false},
    {"field", "desc", "string", "params,hardware", "DESC(\"...\")", "what it is", false},
    {"field", "key", "string", "params,hardware", "KEY(\"k\")", "its key in the YAML when it is not its name", false},
    {"field", "unit", "string", "params,hardware", "UNIT(\"m\")", "a number's unit (fw/units.hpp)", false},
    {"field", "group", "string", "params", "GROUP(\"g\", ...)", "its group", false},

    {"group", "name", "string", "", "GROUP(\"g\", ...)", "the group's name", true},
    {"group", "persist", "enum:ask|never", "", "PERSIST(ask|never)", "whether a change is offered to be kept", false,
     "", "", "", "ask"},
    {"group", "apply_immediate", "boolean", "", "APPLY(immediate)", "a proposal applies at once", false},

    {"view", "msg", "type", "", "VIEW(msg, ...)", "the .msg a tap records", true, "", "*=message"},
    {"view", "fn", "string", "", "VIEW(..., &fn)", "the function that makes it", true},

    {"constant", "name", "string", "", "the constant's name", "the constant's name", true},
    {"constant", "type",
     "enum:bool|byte|char|float32|float64|int8|uint8|int16|uint16|int32|uint32|int64|uint64|string|wstring", "",
     "the constant's type", "the constant's type", true},
    {"constant", "value", "value", "", "the constant's value", "the constant's value", true},
};

// What a value of an enum key is, for the editor's menus: x-fw-values. kinds, when and why: where it may be chosen, as
// a Key's. Of a type key: a type it takes that fw types does not list.
struct Value {
    const char* object;
    const char* name;
    const char* value;
    const char* doc;
    const char* kinds = "";
    const char* when = "";
    const char* why = "";
};
const Value kValues[] = {
    {"spec", "kind", "algorithm", "computes: an input, a timer or a call starts it"},
    {"spec", "kind", "bt_action", "a behavior tree's leaf: does its work in one tick"},
    {"spec", "kind", "bt_stateful", "a behavior tree's leaf whose work takes many ticks: start, running, halted"},
    {"spec", "kind", "bt_condition", "a behavior tree's leaf: answers yes or no, writes nothing"},
    {"spec", "kind", "device", "the hardware itself: reads it each period, writes what it is sent"},
    {"spec", "kind", "driver", "a source with a loop of its own: a sensor's SDK, a socket"},
    {"spec", "kind", "mcap_driver", "plays a recording's topics (bags://); no code"},
    {"spec", "kind", "fs_plugin", "files of a kind, read and written through <prefix>://"},
    {"spec", "kind", "ros_input", "ROS topics into the graph; no code"},
    {"spec", "kind", "ros_output", "the graph's data out to ROS topics; no code"},
    {"spec", "kind", "tf_output", "transforms out to /tf; no code"},
    {"spec", "kind", "ros_service_in", "a ROS service that outside programs call: a block of the graph answers"},
    {"spec", "kind", "ros_service_out", "an outside ROS service, for the calls of the graph's blocks; no code"},
    {"spec", "kind", "params", "parameters, read from a YAML file and changed while it runs"},
    {"spec", "kind", "hardware", "what the robot is made of: its sizes and limits, from robot.yaml"},
    {"spec", "kind", "type", "a C++ struct that blocks send each other"},
    {"spec", "kind", "enum", "a list of names, as a type"},
    {"spec", "kind", "msg", "a ROS message: msg/<Name>.msg"},
    {"spec", "kind", "service", "a request and its response in C++, for calls between blocks"},
    {"spec", "kind", "file_validator", "says whether a file of data:// is good, so that a broken one is not loaded"},
    {"spec", "form", "function", "one function; nothing is kept between two runs"},
    {"spec", "form", "class", "members keep state between two runs; it may have several handlers"},
    {"spec", "tile", "checked", "the build checks that no member shares what may change"},
    {"spec", "tile", "unchecked", "you vouch for it: a tile is only ever replaced whole"},
    {"input", "role", "trigger", "each new value runs a handler", "algorithm,device"},
    {"input", "role", "latest", "the newest value, read when a handler runs"},
    {"input", "role", "sync", "paired with the other sync inputs of its group by time stamp", "algorithm"},
    {"input", "role", "inout", "read and written: a key of the behavior tree", "bt_action,bt_stateful"},
    {"resource", "type", "fw/File", "a file that a library reads and writes itself"},
    {"resource", "access", "read", "shared with other readers"},
    {"resource", "access", "write", "alone", "algorithm,bt_action,bt_stateful", "type/id=!fw/File",
     "type/id=a fw/File is read or read_write"},
    {"resource", "access", "read_write", "a file, read and written", "algorithm,bt_action,bt_stateful",
     "type/id=fw/File", "type/id=for a fw/File only: a shared resource is read or write"},
    {"handler", "kind", "data", "a trigger input has a new value"},
    {"handler", "kind", "sync", "the sync inputs of its group have values of one time"},
    {"handler", "kind", "sync_timeout", "the sync inputs of its group did not pair in time"},
    {"handler", "kind", "period", "the block's period has passed"},
    {"handler", "kind", "eos", "the data has ended: what to send last"},
    {"handler", "kind", "configure", "once, before the data flows: load, open, allocate"},
    {"handler", "kind", "activate", "before each start: reset the state"},
    {"handler", "kind", "deactivate", "when it stops"},
    {"handler", "kind", "cleanup", "last: release what configure took"},
    {"handler", "kind", "reply", "a call's reply has come"},
    {"handler", "kind", "serve", "a request has come"},
    {"handler", "kind", "emergency", "one input that can stop what writes the device"},
    {"handler", "kind", "safe_stop", "makes the hardware safe: at a stop, an emergency, a command that does not come"},
    {"handler", "kind", "read", "each period: read the hardware"},
    {"handler", "kind", "tick", "the tree ticks the leaf"},
    {"handler", "kind", "start", "the leaf's first tick"},
    {"handler", "kind", "running", "each tick after the first, until it is done"},
    {"handler", "kind", "halted", "the tree stopped it before it was done"},
    {"handler", "kind", "file_changed", "another program changed its file"},
    {"queue", "policy", "drop_oldest", "when full, the oldest goes"},
    {"queue", "policy", "drop_newest", "when full, the new one goes"},
    {"group", "persist", "ask", "a change is offered to be written to its file"},
    {"group", "persist", "never", "a change is never written to its file"},
};

const Key* find_key(const std::string& object, const std::string& name) {
    for (const auto& k : kKeys)
        if (object == k.object && name == k.name) return &k;
    return nullptr;
}
std::vector<std::string> kinds_of(const Key& k) { return std::string(k.kinds) == "*" ? kKinds : split(k.kinds, ','); }
bool applies(const Key& k, const std::string& kind) {
    const auto ks = kinds_of(k);
    return std::find(ks.begin(), ks.end(), kind) != ks.end();
}
// A key in a JSON pointer (RFC 6901)
std::string pointer(const std::string& key) {
    std::string out;
    for (const char c : key) out += c == '~' ? std::string("~0") : c == '/' ? std::string("~1") : std::string(1, c);
    return out;
}

// ---- fw spec schema ----
// Key's when as x-fw-when: {"role":["trigger","sync"],"type/id":{"not":["fw/File"]}}
std::string when_json(const std::string& when) {
    std::vector<std::string> all;
    for (const auto& condition : split(when, ';')) {
        const auto eq = condition.find('=');
        const bool other = condition[eq + 1] == '!';
        std::vector<std::string> values;
        for (const auto& v : split(condition.substr(eq + (other ? 2 : 1)), '|'))
            values.push_back(v == "true" ? v : json_string(v));
        const std::string list = "[" + joined(values, ",") + "]";
        all.push_back(json_string(condition.substr(0, eq)) + ":" + (other ? "{\"not\":" + list + "}" : list));
    }
    return "{" + joined(all, ",") + "}";
}
// Key's why as x-fw-why: {"sync_exact":"..."}
std::string why_json(const std::string& why) {
    const auto eq = why.find('=');
    return "{" + json_string(why.substr(0, eq)) + ":" + json_string(why.substr(eq + 1)) + "}";
}
std::string schema_property(const Key& k) {
    const std::string v = k.value;
    std::string s = "{";
    if (v == "integer") s += "\"type\":\"integer\",\"minimum\":1,";  // each counts something there is one of at least
    else if (v == "string" || v == "number" || v == "boolean") s += "\"type\":\"" + v + "\",";
    else if (v == "strings") s += "\"type\":\"array\",\"items\":{\"type\":\"string\"},";
    else if (v.rfind("enum:", 0) == 0) s += "\"enum\":" + strings_json(split(v.substr(5), '|')) + ",";
    else if (v.rfind("object:", 0) == 0) s += "\"$ref\":\"#/$defs/" + v.substr(7) + "\",";
    else if (v.rfind("array:", 0) == 0) s += "\"type\":\"array\",\"items\":{\"$ref\":\"#/$defs/" + v.substr(6) + "\"},";
    else if (v != "any") s += "\"$ref\":\"#/$defs/" + v + "\",";
    s += "\"description\":" + json_string(k.doc) + ",\"x-fw-clause\":" + json_string(k.clause);
    if (k.kinds[0] != '\0') s += ",\"x-fw-kinds\":" + strings_json(kinds_of(k));
    if (k.when[0] != '\0') s += ",\"x-fw-when\":" + when_json(k.when);
    if (k.why[0] != '\0') s += ",\"x-fw-why\":" + why_json(k.why);
    if (k.types[0] != '\0') s += ",\"x-fw-types\":" + when_json(k.types);
    if (k.by_default[0] != '\0') s += ",\"default\":" + json_string(k.by_default);
    std::vector<std::string> values;
    for (const auto& x : kValues)
        if (std::string(x.object) == k.object && std::string(x.name) == k.name)
            values.push_back(json_string(x.value) + ":{\"description\":" + json_string(x.doc) +
                             (x.kinds[0] ? ",\"x-fw-kinds\":" + strings_json(split(x.kinds, ',')) : "") +
                             (x.when[0] ? ",\"x-fw-when\":" + when_json(x.when) : "") +
                             (x.why[0] ? ",\"x-fw-why\":" + why_json(x.why) : "") + "}");
    if (!values.empty()) s += ",\"x-fw-values\":{" + joined(values, ",") + "}";
    return s + "}";
}
std::string schema_json() {
    std::vector<std::string> objects;
    for (const auto& k : kKeys)
        if (std::find(objects.begin(), objects.end(), k.object) == objects.end()) objects.push_back(k.object);
    std::string s =
        "{\"$schema\":\"https://json-schema.org/draft/2020-12/schema\",\"$id\":\"fw_spec-1.0\",\"title\":\"fw_spec 1.0\","
        "\"description\":\"What fw scaffold makes, as fw spec reads it\","
        "\"x-fw-version\":\"" +
        std::string(kVersion) + "\",\"x-fw-kinds\":" + strings_json(kKinds) + ",\"$ref\":\"#/$defs/spec\",\"$defs\":{";
    for (const auto& o : objects) {
        std::string props, required;
        for (const auto& k : kKeys) {
            if (o != k.object) continue;
            props += std::string(props.empty() ? "" : ",") + json_string(k.name) + ":" + schema_property(k);
            if (k.required) required += std::string(required.empty() ? "" : ",") + json_string(k.name);
        }
        s += json_string(o) + ":{\"type\":\"object\",\"additionalProperties\":false," +
             (o == "type" ? "\"minProperties\":1," : "") + "\"properties\":{" + props + "}" +
             (required.empty() ? "" : ",\"required\":[" + required + "]") + "},";
    }
    s +=
        "\"duration\":{\"description\":\"ns; MAX_WAIT also unbounded\",\"oneOf\":[{\"type\":\"integer\",\"minimum\":1},"
        "{\"$ref\":\"#/$defs/cpp\"},{\"const\":\"unbounded\"}]},"
        "\"value\":{\"oneOf\":[{\"type\":[\"number\",\"boolean\",\"string\"]},{\"$ref\":\"#/$defs/cpp\"}]},"
        "\"field_type\":{\"description\":\"bool, string, float32, float64, int8..int64, uint8..uint64, or a type ID; then [] or [N]; "
        "or {id, cpp}: the file's spelling of it\",\"oneOf\":[{\"type\":\"string\"},{\"$ref\":\"#/$defs/type\"}]},"
        "\"field_value\":{\"description\":\"a literal of the field's type, a list's as a JSON array, or C++\","
        "\"oneOf\":[{\"type\":[\"number\",\"boolean\",\"string\"]},{\"type\":\"array\",\"items\":{\"$ref\":\"#/$defs/field_value\"}},"
        "{\"$ref\":\"#/$defs/cpp\"}]}}}";
    return s;
}
std::string schema_text() {
    std::string s = std::string("fw_spec ") + kVersion +
                    ": the keys of each kind (fw spec schema --json: the JSON Schema)\n";
    for (const auto& kind : kKinds) {
        s += "  " + kind + ":";
        for (const auto& k : kKeys)
            if (std::string(k.object) == "spec" && applies(k, kind) && std::string(k.name) != "derived")
                s += " " + std::string(k.name);
        s += "\n";
    }
    std::vector<std::string> objects;
    for (const auto& k : kKeys)
        if (std::string(k.object) != "spec" && std::find(objects.begin(), objects.end(), k.object) == objects.end())
            objects.push_back(k.object);
    for (const auto& o : objects) {
        s += "  " + o + ":";
        for (const auto& k : kKeys)
            if (o == k.object) s += " " + std::string(k.name);
        s += "\n";
    }
    return s;
}

// ---- Reading a spec: strictly, the first problem only ----
struct Reader {
    SpecResult& out;
    std::string kind;

    bool fail(const std::string& path, const std::string& why) {
        out.path = path;
        out.problem = why;
        return false;
    }
    // JSON's own types: a string is quoted, a number or true / false is plain
    static bool quoted(const Json& n) { return n.is_string(); }
    static bool plain(const Json& n) { return n.is_number() || n.is_boolean(); }
    // A string's text; a number's as JSON writes it, the shortest that reads back the same (1.50 is 1.5, 1e3 is
    // 1000.0; a whole number as it was given); true or false
    static std::string text(const Json& n) { return n.is_string() ? n.get<std::string>() : n.dump(); }
    bool string(const Json& n, const std::string& path, std::string& v) {
        if (!quoted(n)) return fail(path, "expected a string");
        v = n.get<std::string>();
        return true;
    }
    bool boolean(const Json& n, const std::string& path, bool& v) {
        if (!n.is_boolean()) return fail(path, "expected true or false");
        v = n.get<bool>();
        return true;
    }
    // A JSON number, as its text (RANGE's bounds)
    bool number(const Json& n, const std::string& path, std::string& v) {
        if (!n.is_number()) return fail(path, "expected a number");
        v = text(n);
        return true;
    }
    bool integer(const Json& n, const std::string& path, long long& v) {
        const std::string s = n.is_number_integer() ? text(n) : "";
        const std::size_t sign = !s.empty() && s[0] == '-' ? 1 : 0;
        if (s.size() <= sign || s.size() > sign + 18 ||
            !std::all_of(s.begin() + static_cast<long>(sign), s.end(), [](unsigned char c) { return std::isdigit(c); }))
            return fail(path, "expected a whole number");
        v = std::stoll(s);
        return true;
    }
    // A map's keys against kKeys: one it does not have, one of another kind; then the ones it must have
    bool keys(const Json& n, const std::string& object, const std::string& path) {
        if (!n.is_object()) return fail(path.empty() ? "" : path, "expected an object");
        const bool top = object == "spec";
        for (auto kv = n.begin(); kv != n.end(); ++kv) {
            const std::string& key = kv.key();
            const std::string at = path + "/" + pointer(key);
            const Key* k = find_key(object, key);
            if (!k) return fail(at, fmt("unknown key '%s'", key.c_str()));
            if (top && !applies(*k, kind))
                return fail(at, fmt("'%s' does not apply to a %s", key.c_str(), kind.c_str()));
        }
        for (const auto& k : kKeys)
            if (object == k.object && k.required && (!top || applies(k, kind)) && !has(n, k.name))
                return fail(path, fmt("'%s' is missing", k.name));
        return true;
    }
    // A type: its ID, and its spelling (cpp) where a key takes one: written as it is. what: to be chosen
    bool type(const Json& n, const std::string& path, const std::string& what, std::string& id,
              std::string* cpp = nullptr, const char* why_id = nullptr) {
        if (!keys(n, "type", path)) return false;
        if (has(n, "cpp") && !cpp)
            return fail(path + "/cpp", fmt("fw writes %s's C++ itself: give its ID only", why_id ? why_id : "it"));
        if (has(n, "cpp") && !spelling(member(n, "cpp"), path + "/cpp", *cpp)) return false;
        if (!has(n, "id") && !(cpp && has(n, "cpp"))) return fail(path, "a type is given by its ID ('id')");
        if (has(n, "id") && !string(member(n, "id"), path + "/id", id)) return false;
        if (has(n, "id") && id.empty()) return fail(path + "/id", fmt("choose %s: its ID is empty", what.c_str()));
        return true;
    }
    // A C++ spelling of a type: one line, no ; or braces, which would end the declaration it goes in
    bool spelling(const Json& n, const std::string& path, std::string& cpp) {
        if (!string(n, path, cpp)) return false;
        if (cpp.empty() || cpp.find_first_of("\n\r;{}") != std::string::npos)
            return fail(path, "a type's C++ is one line, without ; { or }");
        return true;
    }
    // ns above 0, as a std::chrono expression; or C++ as written ({"cpp": ...}), which only the build checks
    bool duration(const Json& n, const std::string& path, std::string& chrono, bool unbounded = false) {
        if (n.is_object()) return keys(n, "cpp", path) && string(member(n, "cpp"), path + "/cpp", chrono);
        if (unbounded && quoted(n) && text(n) == "unbounded") {
            chrono = "fw::unbounded";
            return true;
        }
        long long ns = 0;
        if (!integer(n, path, ns) || ns < 1) return fail(path, "a duration in ns above 0, or {\"cpp\": \"...\"}");
        chrono = chrono_of_ns(ns);
        return true;
    }
    // A value (INIT, a default): a JSON literal as its C++ literal, or C++ as written ({"cpp": ...})
    bool value(const Json& n, const std::string& path, std::string& cpp) {
        if (n.is_object()) return keys(n, "cpp", path) && string(member(n, "cpp"), path + "/cpp", cpp);
        if (!quoted(n) && !plain(n))
            return fail(path, "expected a value: a number, true or false, a string, or {\"cpp\": \"...\"}");
        if (plain(n)) {
            cpp = text(n);
            return true;
        }
        cpp = json_string(text(n));  // a JSON string's escapes are C++'s (\" \\ \n \t \uXXXX aside)
        if (cpp.find("\\u") != std::string::npos)
            return fail(path, "a string with \\u escapes is not written by this fw yet; give {\"cpp\": ...}");
        return true;
    }
    template <class F>
    // A list's items; none when it is left out (nullptr, find_member()), but null is not a list
    bool each(const Json* list, const std::string& path, F&& f) {
        if (!list) return true;
        if (!list->is_array()) return fail(path, "expected a list");
        for (std::size_t i = 0; i < list->size(); ++i)
            if (!f((*list)[i], path + "/" + std::to_string(i))) return false;
        return true;
    }
};

bool read_block(Reader& rd, const Json& doc, BlockRequest& r) {
    r.from_spec = true;
    r.kind = rd.kind;
    if (!rd.string(member(doc, "name"), "/name", r.name)) return false;
    if (has(doc, "file") && !rd.string(member(doc, "file"), "/file", r.file)) return false;
    if (has(doc, "form")) {
        if (!rd.string(member(doc, "form"), "/form", r.form)) return false;
        if (r.form != "function" && r.form != "class") return rd.fail("/form", "a function or a class");
        r.as_class = r.form == "class";
    }
    // A port's name: a C++ name, its own within the block
    std::vector<std::string> names;
    auto port = [&](const Json& p, const std::string& at, const char* object, ScaffoldPort& out) {
        if (!rd.keys(p, object, at) || !rd.string(member(p, "name"), at + "/name", out.name)) return false;
        if (!is_identifier(out.name))
            return rd.fail(at + "/name",
                           fmt("'%s' cannot be a port's name: letters, digits and _, not starting with a digit",
                               out.name.c_str()));
        if (std::find(names.begin(), names.end(), out.name) != names.end())
            return rd.fail(at + "/name",
                           fmt("port '%s' is given twice: a block's ports have names of their own", out.name.c_str()));
        names.push_back(out.name);
        out.path = at;
        return !has(p, "type") ||
               rd.type(member(p, "type"), at + "/type", find_key(object, "type")->doc, out.type, &out.cpp);
    };
    if (!rd.each(find_member(doc, "inputs"), "/inputs", [&](const Json& p, const std::string& at) {
            ScaffoldPort in;
            if (!port(p, at, "input", in)) return false;
            if (has(p, "role")) {
                if (!rd.string(member(p, "role"), at + "/role", in.role)) return false;
                if (in.role != "trigger" && in.role != "latest" && in.role != "sync" && in.role != "inout")
                    return rd.fail(at + "/role", "an input is trigger, latest, sync or inout");
            }
            if (has(p, "watchdog")) {
                std::string chrono;
                if (!rd.duration(member(p, "watchdog"), at + "/watchdog", chrono)) return false;
                r.watchdogs.push_back({in.name, chrono, at + "/watchdog"});
            }
            if (has(p, "queue")) {
                long long depth = 0;
                if (!rd.keys(member(p, "queue"), "queue", at + "/queue") ||
                    !rd.integer(member(member(p, "queue"), "depth"), at + "/queue/depth", depth) ||
                    !rd.string(member(member(p, "queue"), "policy"), at + "/queue/policy", in.queue_policy))
                    return false;
                if (depth < 1) return rd.fail(at + "/queue/depth", "a queue holds one or more");
                if (in.queue_policy != "drop_oldest" && in.queue_policy != "drop_newest")
                    return rd.fail(at + "/queue/policy", "drop_oldest or drop_newest");
                in.queue_depth = std::to_string(depth);
            }
            if (has(p, "max_wait") && !rd.duration(member(p, "max_wait"), at + "/max_wait", in.max_wait, true))
                return false;
            if (has(p, "init") && !rd.value(member(p, "init"), at + "/init", in.init)) return false;
            if (has(p, "optional") && !rd.boolean(member(p, "optional"), at + "/optional", in.optional)) return false;
            if (has(p, "coalesce") && !rd.boolean(member(p, "coalesce"), at + "/coalesce", in.coalesce)) return false;
            if (in.optional && in.role == "inout")
                return rd.fail(at + "/optional", "optional is a latest input's; an inout port is fw::InOut<T>&");
            if (in.role == "inout") {
                in.role.clear();
                r.inouts.push_back(std::move(in));
            } else {
                r.inputs.push_back(std::move(in));
            }
            return true;
        }))
        return false;
    if (!rd.each(find_member(doc, "outputs"), "/outputs", [&](const Json& p, const std::string& at) {
            ScaffoldPort out;
            if (!port(p, at, "output", out)) return false;
            bool device = false;
            if (has(p, "device") && !rd.boolean(member(p, "device"), at + "/device", device)) return false;
            if (device) out.role = "device";
            if (has(p, "guaranteed") && !rd.boolean(member(p, "guaranteed"), at + "/guaranteed", out.guaranteed))
                return false;
            if (has(p, "stream")) {
                long long n = 0;
                if (!rd.integer(member(p, "stream"), at + "/stream", n)) return false;
                if (n < 1) return rd.fail(at + "/stream", "a stream holds one or more");
                out.stream = std::to_string(n);
            }
            r.outputs.push_back(std::move(out));
            return true;
        }))
        return false;
    // Call and serve ports: a name of their own, and a .srv
    auto service = [&](const Json& p, const std::string& at, const char* object, CallPort& c) {
        if (!rd.keys(p, object, at) || !rd.string(member(p, "name"), at + "/name", c.name)) return false;
        if (!is_identifier(c.name))
            return rd.fail(
                at + "/name",
                fmt("'%s' cannot be a port's name: letters, digits and _, not starting with a digit", c.name.c_str()));
        if (std::find(names.begin(), names.end(), c.name) != names.end())
            return rd.fail(at + "/name",
                           fmt("port '%s' is given twice: a block's ports have names of their own", c.name.c_str()));
        names.push_back(c.name);
        c.path = at;
        return rd.type(member(p, "srv"), at + "/srv", find_key(object, "srv")->doc, c.srv, &c.srv_cpp);
    };
    if (!rd.each(find_member(doc, "calls"), "/calls", [&](const Json& p, const std::string& at) {
            CallPort c;
            if (!service(p, at, "call", c)) return false;
            if (has(p, "max_inflight")) {
                long long n = 0;
                if (!rd.integer(member(p, "max_inflight"), at + "/max_inflight", n)) return false;
                if (n < 1) return rd.fail(at + "/max_inflight", "MAX_INFLIGHT is one call or more");
                c.max_inflight = std::to_string(n);
            }
            if (has(p, "timeout") && !rd.duration(member(p, "timeout"), at + "/timeout", c.timeout)) return false;
            r.calls.push_back(std::move(c));
            return true;
        }))
        return false;
    if (!rd.each(find_member(doc, "serves"), "/serves", [&](const Json& p, const std::string& at) {
            CallPort c;
            if (!service(p, at, "serve", c)) return false;
            r.serves.push_back(std::move(c));
            return true;
        }))
        return false;
    if (const Json* op = find_member(doc, "options")) {
        const Json& o = *op;
        SpecOptions& x = r.options;
        if (!rd.keys(o, "options", "/options")) return false;
        x.given = true;
        r.options_path = "/options";
        if (has(o, "threads")) {
            long long n = 0;
            if (!rd.integer(member(o, "threads"), "/options/threads", n)) return false;
            if (n < 1) return rd.fail("/options/threads", "THREADS is one thread or more");
            x.threads = std::to_string(n);
        }
        if (has(o, "reentrant") && !rd.boolean(member(o, "reentrant"), "/options/reentrant", x.reentrant)) return false;
        if (has(o, "restart_process") &&
            !rd.boolean(member(o, "restart_process"), "/options/restart_process", x.restart_process))
            return false;
        if (has(o, "sync_exact") && !rd.boolean(member(o, "sync_exact"), "/options/sync_exact", x.sync_exact))
            return false;
        if (has(o, "sync_slop") && !rd.duration(member(o, "sync_slop"), "/options/sync_slop", x.sync_slop))
            return false;
        if (has(o, "max_wait") && !rd.duration(member(o, "max_wait"), "/options/max_wait", x.max_wait, true))
            return false;
    }
    if (!rd.each(find_member(doc, "resources"), "/resources", [&](const Json& p, const std::string& at) {
            ScaffoldPort res;
            if (!port(p, at, "resource", res)) return false;
            if (has(p, "access")) {
                if (!rd.string(member(p, "access"), at + "/access", res.role)) return false;
                if (res.role != "read" && res.role != "write" && res.role != "read_write")
                    return rd.fail(at + "/access", "a resource is read, write or read_write");
            }
            if (has(p, "nonblocking") && !rd.boolean(member(p, "nonblocking"), at + "/nonblocking", res.nonblocking))
                return false;
            r.resources.push_back(std::move(res));
            return true;
        }))
        return false;
    // Handlers: written as given; what one leaves out is none, but a method it does not name
    // is fw's, and a sync handler with no triggers pairs the sync inputs no other one names. fw writes its own for each
    // start source none of them takes (scaffold_block). An emergency handler also says which input is the emergency's,
    // and a period handler a class's timer.
    static const std::vector<std::string> handler_kinds = {
        "data",       "sync",    "sync_timeout", "period", "eos",         "configure", "activate",
        "deactivate", "cleanup", "reply",        "serve",  "emergency",   "safe_stop", "read",
        "tick",       "start",   "running",      "halted", "file_changed"};
    std::string period_handler;
    r.handlers_given = has(doc, "handlers");
    if (!rd.each(find_member(doc, "handlers"), "/handlers", [&](const Json& h, const std::string& at) {
            ViewHandler v;
            v.path = at;
            if (!rd.keys(h, "handler", at) || !rd.string(member(h, "kind"), at + "/kind", v.kind)) return false;
            if (std::find(handler_kinds.begin(), handler_kinds.end(), v.kind) == handler_kinds.end())
                return rd.fail(at + "/kind", fmt("unknown handler kind '%s': %s", v.kind.c_str(),
                                                 joined(handler_kinds, ", ").c_str()));
            if (has(h, "method")) {
                if (!(v.has_method = rd.string(member(h, "method"), at + "/method", v.method))) return false;
                if (!is_identifier(v.method))
                    return rd.fail(
                        at + "/method",
                        fmt("'%s' cannot be a method's name: letters, digits and _, not starting with a digit",
                            v.method.c_str()));
            }
            auto names = [&](const char* key, std::vector<std::string>& out) {
                return rd.each(find_member(h, key), at + "/" + key, [&](const Json& s, const std::string& s_at) {
                    std::string x;
                    if (!rd.string(s, s_at, x)) return false;
                    out.push_back(std::move(x));
                    return true;
                });
            };
            if (has(h, "triggers") && !(v.has_triggers = names("triggers", v.triggers))) return false;
            if (has(h, "emits") && !names("emits", v.emits)) return false;
            if (!rd.each(find_member(h, "uses"), at + "/uses", [&](const Json& u, const std::string& u_at) {
                    ViewUse use;
                    use.path = u_at;
                    if (!rd.keys(u, "use", u_at) || !rd.string(member(u, "port"), u_at + "/port", use.port))
                        return false;
                    if (has(u, "optional") &&
                        !(use.has_optional = rd.boolean(member(u, "optional"), u_at + "/optional", use.optional)))
                        return false;
                    v.uses.push_back(std::move(use));
                    return true;
                }))
                return false;
            if ((v.kind == "data" || v.kind == "emergency") && !has(h, "triggers"))
                return rd.fail(at, fmt("a %s handler names its trigger input (triggers)", v.kind.c_str()));
            if (has(h, "period")) {
                if (v.kind != "period") return rd.fail(at + "/period", "only a period handler has a period");
                if (!rd.duration(member(h, "period"), at + "/period", v.period)) return false;
                if (!period_handler.empty()) return rd.fail(at, "a class has one period handler");
                period_handler = at;
                r.period_cpp = v.period;
                r.period_path = at + "/period";
            } else if (v.kind == "period") {
                return rd.fail(at, "a period handler gives its period");
            }
            if (has(h, "catchup")) {
                if (v.kind != "period") return rd.fail(at + "/catchup", "only a period handler has catchup");
                if (!rd.boolean(member(h, "catchup"), at + "/catchup", v.catchup)) return false;
                r.period_catchup = v.catchup;
            }
            if (has(h, "timeout")) {
                if (v.kind != "sync_timeout")
                    return rd.fail(at + "/timeout", "only a sync_timeout handler has a timeout");
                if (!rd.duration(member(h, "timeout"), at + "/timeout", v.timeout)) return false;
            } else if (v.kind == "sync_timeout") {
                return rd.fail(at, "a sync_timeout handler gives its timeout");
            }
            for (const char* key : {"sync_exact", "sync_slop"})
                if (has(h, key) && v.kind != "sync")
                    return rd.fail(at + "/" + key, "how inputs pair is a sync handler's (ON_SYNC), or the options'");
            if (has(h, "sync_exact") && !rd.boolean(member(h, "sync_exact"), at + "/sync_exact", v.sync_exact))
                return false;
            if (has(h, "sync_slop") && !rd.duration(member(h, "sync_slop"), at + "/sync_slop", v.sync_slop))
                return false;
            if (has(h, "max_wait")) {
                if (v.kind != "data" && v.kind != "sync" && v.kind != "reply" && v.kind != "serve")
                    return rd.fail(at + "/max_wait",
                                   "MAX_WAIT is a data, sync, reply or serve handler's (ON, ON_SYNC, CALLS, SERVES)");
                if (!rd.duration(member(h, "max_wait"), at + "/max_wait", v.max_wait, true)) return false;
            }
            // A reply handler's call port, a serve handler's serve port
            for (const auto& [key, kind, port] :
                 {std::tuple<const char*, const char*, std::string*>{"call", "reply", &v.call},
                  std::tuple<const char*, const char*, std::string*>{"serve", "serve", &v.serve}}) {
                if (has(h, key)) {
                    if (v.kind != kind)
                        return rd.fail(at + "/" + key, fmt("only a %s handler has a %s port", kind, key));
                    if (!rd.string(member(h, key), at + "/" + key, *port)) return false;
                } else if (v.kind == kind) {
                    return rd.fail(at, fmt("a %s handler names its %s port (%s)", kind, key, key));
                }
            }
            if (v.kind == "emergency") {
                if (v.triggers.size() != 1)
                    return rd.fail(at + "/triggers", "an emergency handler has one trigger input");
                const std::string& name = v.triggers[0];
                const auto in = std::find_if(r.inputs.begin(), r.inputs.end(),
                                             [&](const ScaffoldPort& p) { return p.name == name; });
                if (in == r.inputs.end()) return rd.fail(at + "/triggers/0", fmt("'%s' is not an input", name.c_str()));
                if (!in->role.empty() && in->role != "trigger")
                    return rd.fail(in->path + "/role", "an emergency input is a trigger");
                ScaffoldPort e = *in;
                e.role.clear();
                e.path = at;
                r.inputs.erase(in);
                r.emergencies.push_back(std::move(e));
            }
            r.handlers.push_back(std::move(v));
            return true;
        }))
        return false;
    if (has(doc, "period")) {
        if (!period_handler.empty())
            return rd.fail("/period", "the period is given twice: here and in a period handler");
        if (!rd.keys(member(doc, "period"), "period", "/period") ||
            !rd.duration(member(member(doc, "period"), "period"), "/period/period", r.period_cpp))
            return false;
        r.period_path = "/period/period";
        if (has(member(doc, "period"), "catchup") &&
            !rd.boolean(member(member(doc, "period"), "catchup"), "/period/catchup", r.period_catchup))
            return false;
    }
    // A ROS service's .srv, and ROS_SERVICE_IN's function that answers a call that does not end ok
    if (has(doc, "srv")) {
        if (!rd.type(member(doc, "srv"), "/srv", find_key("spec", "srv")->doc, r.srv, nullptr, "a ROS service's .srv"))
            return false;
        r.srv_path = "/srv/id";
    }
    if (has(doc, "on_error")) {
        if (!rd.string(member(doc, "on_error"), "/on_error", r.on_error)) return false;
        if (!is_identifier(r.on_error))
            return rd.fail("/on_error",
                           fmt("'%s' cannot be a function's name: letters, digits and _, not starting with a digit",
                               r.on_error.c_str()));
    }
    if (has(doc, "params") && r.kind == "fs_plugin") {  // a filesystem plugin's PARAMS(T), beside its write ports
        if (!rd.type(member(doc, "params"), "/params", find_key("spec", "params")->doc, r.plugin_params,
                     &r.plugin_params_cpp))
            return false;
        r.plugin_params_path = "/params/id";
    } else if (has(doc, "params")) {  // a driver's PARAMS(T): fw scaffold's input params
        std::string id, cpp;
        if (!rd.type(member(doc, "params"), "/params", find_key("spec", "params")->doc, id, &cpp)) return false;
        r.inputs.insert(r.inputs.begin(), scaffold_port("params", id, "", "/params"));
        r.inputs.front().cpp = cpp;
    }
    if (has(doc, "prefix")) {
        if (!rd.string(member(doc, "prefix"), "/prefix", r.prefix)) return false;
        r.prefix_path = "/prefix";
    }
    if (has(doc, "one_instance") && !rd.boolean(member(doc, "one_instance"), "/one_instance", r.one_instance))
        return false;
    if (has(doc, "hints")) {
        if (!rd.keys(member(doc, "hints"), "hints", "/hints")) return false;
        if (has(member(doc, "hints"), "loop_period")) {
            if (!rd.duration(member(member(doc, "hints"), "loop_period"), "/hints/loop_period", r.period_cpp))
                return false;
            r.period_path = "/hints/loop_period";
        }
    }
    return true;
}

// A whole number of a FieldType's width (int8..int64, uint8..uint64) as its C++ literal; empty and why when it is not
// one. int64's smallest is left out: its literal is not one in C++.
std::string integer_literal(const std::string& base, const std::string& v, std::string& why) {
    const bool sign = base[0] == 'i';
    const int bits = std::stoi(base.substr(sign ? 3 : 4));
    const unsigned long long hi = sign ? (1ULL << (bits - 1)) - 1 : bits == 64 ? ~0ULL : (1ULL << bits) - 1;
    const bool neg = !v.empty() && v[0] == '-';
    const std::string d = v.substr(neg ? 1 : 0);
    bool ok = digits_only(d) && d.size() <= 20 && (d.size() == 1 || d[0] != '0') && (sign || !neg);
    unsigned long long n = 0;
    if (ok) {
        try {
            n = std::stoull(d);
        } catch (const std::exception&) { ok = false; }
    }
    if (ok && n <= (neg && bits < 64 ? hi + 1 : hi)) return v + (n > 9223372036854775807ULL ? "u" : "");
    why = fmt("a %s is a whole number from %s to %llu", base.c_str(),
              sign ? ("-" + std::to_string(bits == 64 ? hi : hi + 1)).c_str() : "0", hi);
    return {};
}

// A field's value: a literal of its type, a list's as a JSON array, or C++ as written
bool field_value(Reader& rd, const Json& v, const std::string& at, const FieldShape* shape, std::size_t dims,
                 std::string& out) {
    if (v.is_object()) {
        if (!rd.keys(v, "cpp", at) || !rd.string(member(v, "cpp"), at + "/cpp", out)) return false;
        return !out.empty() || rd.fail(at + "/cpp", "C++ as written is not empty");
    }
    if (!shape) return rd.fail(at, "a field given only in C++ takes its value in C++ ({\"cpp\": ...})");
    if (dims > 0) {
        if (!v.is_array()) return rd.fail(at, "a list's value is a JSON array, or C++ ({\"cpp\": ...})");
        const std::string& n = shape->dims[dims - 1];
        if (!n.empty() && v.size() > std::stoul(n))
            return rd.fail(at, fmt("%zu values for %s of them", v.size(), n.c_str()));
        std::vector<std::string> items(v.size());
        for (std::size_t i = 0; i < v.size(); ++i)
            if (!field_value(rd, v[i], at + "/" + std::to_string(i), shape, dims - 1, items[i])) return false;
        out = "{" + joined(items, ", ") + "}";
        return true;
    }
    const std::string& b = shape->base;
    if (v.is_array()) return rd.fail(at, fmt("a %s is one value, not a list", b.c_str()));
    if (!shape->scalar()) return rd.fail(at, fmt("a value of %s is written in C++ ({\"cpp\": ...})", b.c_str()));
    if (b == "string" ? !Reader::quoted(v) : !Reader::plain(v))
        return rd.fail(at, fmt("a %s's value is %s", b.c_str(),
                               b == "string" ? "a string"
                               : b == "bool" ? "true or false"
                                             : "a number"));
    // bool, int32, float32, float64 and string as fw scaffold's flags write them
    std::string why;
    const bool flag = b == "bool" || b == "string" || b == "int32" || b == "float32" || b == "float64";
    out = flag ? field_literal(b == "int32"  ? "int"
                               : b[0] == 'f' ? "double"
                                             : b,
                               Reader::text(v), why)
               : integer_literal(b, Reader::text(v), why);
    return !out.empty() || rd.fail(at, why);
}

// A text that goes into a C++ string: one line
bool one_line(Reader& rd, const std::string& v, const std::string& at, const char* what) {
    return std::none_of(v.begin(), v.end(), [](unsigned char c) { return c < 0x20; }) ||
           rd.fail(at, fmt("%s is one line of text", what));
}
// A default's numbers within RANGE (fw checks it when the YAML is read, so a default outside never loads)
bool in_range(Reader& rd, const Json& v, const std::string& at, double lo, double hi, const std::string& range) {
    if (v.is_array()) {
        for (std::size_t i = 0; i < v.size(); ++i)
            if (!in_range(rd, v[i], at + "/" + std::to_string(i), lo, hi, range)) return false;
        return true;
    }
    if (!v.is_number()) return true;  // C++ ({cpp}) is the build's
    const double d = v.get<double>();
    return (d >= lo && d <= hi) || rd.fail(at, fmt("%s is outside RANGE(%s)", Reader::text(v).c_str(), range.c_str()));
}

// A msg: its fields as .msg writes them, and its constants
bool read_msg(Reader& rd, const Json& doc, StructRequest& r) {
    if (!rd.each(find_member(doc, "fields"), "/fields", [&](const Json& p, const std::string& at) {
            StructField f;
            f.path = at;
            if (!rd.keys(p, "field", at) || !rd.string(member(p, "name"), at + "/name", f.name)) return false;
            if (!msg_field_name(f.name))
                return rd.fail(
                    at + "/name",
                    fmt("'%s' cannot be a .msg field's name: lowercase letters, digits and _, starting with a letter, "
                        "with no __ and no _ at the end (rosidl)",
                        f.name.c_str()));
            if (std::any_of(r.fields.begin(), r.fields.end(), [&](const StructField& o) { return o.name == f.name; }))
                return rd.fail(at + "/name", fmt("field '%s' is given twice", f.name.c_str()));
            if (member(p, "type").is_object())
                return rd.fail(
                    at + "/type",
                    "a .msg field's type is written as .msg writes it: float64, geometry_msgs/Pose, float64[3]");
            if (!rd.string(member(p, "type"), at + "/type", f.type)) return false;
            std::string package, why;
            if (!msg_field_type(f.type, "", package, why)) return rd.fail(at + "/type", why);
            for (const char* k : {"default", "init"})
                if (has(p, k))
                    return rd.fail(at + "/" + k,
                                   "a .msg field's default value (float64 x 1.0) is not written by this fw");
            for (const char* k : {"min", "max", "desc", "key", "group", "unit"})
                if (has(p, k)) return rd.fail(at + "/" + k, fmt("%s is a parameter's or a FW_HARDWARE field's", k));
            r.fields.push_back(std::move(f));
            return true;
        }))
        return false;
    return rd.each(find_member(doc, "constants"), "/constants", [&](const Json& c, const std::string& at) {
        MsgConstant x;
        x.path = at;
        if (!rd.keys(c, "constant", at) || !rd.string(member(c, "name"), at + "/name", x.name) ||
            !rd.string(member(c, "type"), at + "/type", x.type))
            return false;
        if (!msg_constant_name(x.name))
            return rd.fail(
                at + "/name",
                fmt("'%s' cannot be a .msg constant's name: capital letters, digits and _, starting with a letter, "
                    "with no __ and no _ at the end (rosidl)",
                    x.name.c_str()));
        if (std::any_of(r.constants.begin(), r.constants.end(), [&](const MsgConstant& o) { return o.name == x.name; }))
            return rd.fail(at + "/name", fmt("constant '%s' is given twice", x.name.c_str()));
        const Json& v = member(c, "value");
        if (!Reader::quoted(v) && !Reader::plain(v))
            return rd.fail(at + "/value", "a constant's value is a number, true or false, or a string");
        std::string why;
        x.value = msg_constant_value(x.type, Reader::text(v), Reader::quoted(v), why);
        if (x.value.empty())
            return rd.fail(why.rfind("type:", 0) == 0 ? at + "/type" : at + "/value",
                           why.substr(why.rfind("type:", 0) == 0 ? 6 : 0));
        r.constants.push_back(std::move(x));
        return true;
    });
}

bool read_struct(Reader& rd, const Json& doc, StructRequest& r) {
    r.from_spec = true;
    r.kind = rd.kind;
    if (!rd.string(member(doc, "name"), "/name", r.name)) return false;
    if (has(doc, "file") && !rd.string(member(doc, "file"), "/file", r.file)) return false;
    if (has(doc, "namespace") && !rd.string(member(doc, "namespace"), "/namespace", r.ns)) return false;
    if (has(doc, "id") && !rd.string(member(doc, "id"), "/id", r.id)) return false;
    if (has(doc, "function") && !rd.string(member(doc, "function"), "/function", r.function)) return false;
    if (r.kind == "msg") return read_msg(rd, doc, r);
    const bool params = r.kind == "params", hardware = r.kind == "hardware", service = r.kind == "service";
    auto read_fields = [&](const Json* list, const std::string& list_path, std::vector<StructField>& dst) {
        return rd.each(list, list_path, [&](const Json& p, const std::string& at) {
            StructField f;
            f.path = at;
            if (!rd.keys(p, "field", at) || !rd.string(member(p, "name"), at + "/name", f.name)) return false;
            if (!is_identifier(f.name))
                return rd.fail(at + "/name",
                               fmt("'%s' cannot be a field's name: letters, digits and _, not starting with a digit",
                                   f.name.c_str()));
            if (std::any_of(dst.begin(), dst.end(), [&](const StructField& o) { return o.name == f.name; }))
                return rd.fail(at + "/name", fmt("field '%s' is given twice", f.name.c_str()));
            // Its type: a FieldType, or {id, cpp} with the file's spelling, written as it is
            std::string type_at = at + "/type";
            if (member(p, "type").is_object()) {
                if (!rd.type(member(p, "type"), type_at, "the member's type", f.type, &f.cpp)) return false;
                if (!f.type.empty()) type_at += "/id";
            } else if (!rd.string(member(p, "type"), type_at, f.type)) {
                return false;
            }
            FieldShape shape;
            std::string why;
            const bool shaped = !f.type.empty();
            if (shaped && !field_shape(f.type, shape, why)) return rd.fail(type_at, why);
            if (params || hardware) {  // read from YAML by its type
                if (!shaped)
                    return rd.fail(at + "/type",
                                   fmt("a %s field is read from YAML by its type: give its FieldType (id)",
                                       params ? "FW_PARAMS" : "FW_HARDWARE"));
                // Another FW_PARAMS struct: its ID is its C++ name, so it has no '/'
                if (params && !shape.scalar() && shape.base.find('/') != std::string::npos)
                    return rd.fail(
                        type_at,
                        fmt("a FW_PARAMS field is a number, bool, string, a list of them or another FW_PARAMS struct: %s is none",
                            shape.base.c_str()));
                if (hardware &&
                    (!shape.scalar() || shape.dims.size() > 1 || (shape.dims.size() == 1 && !shape.number())))
                    return rd.fail(type_at, "a FW_HARDWARE field is a number, bool, string or a list of numbers");
            }
            const bool number = shaped && shape.number();
            const Json *def = find_member(p, "default"), *init = find_member(p, "init"), *unit = find_member(p, "unit");
            if (def && !params)
                return rd.fail(
                    at + "/default",
                    hardware
                        ? "a FW_HARDWARE field has no default: its value comes from the robot (robot.yaml hardware:)"
                        : "a type's member has no default; its first value is init");
            if (init && r.kind != "type" && !service)
                return rd.fail(at + "/init",
                               fmt("init is a type's member's first value; a %s's field %s", r.kind.c_str(),
                                   params ? "has a default" : "has none: its value comes from the robot"));
            if (const Json* v = def ? def : init)
                if (!field_value(rd, *v, at + (def ? "/default" : "/init"), shaped ? &shape : nullptr,
                                 shape.dims.size(), f.value))
                    return false;
            if (unit) {
                if (!params && !hardware)
                    return rd.fail(at + "/unit", "a unit is a parameter's or a FW_HARDWARE field's (UNIT)");
                if (!rd.string(*unit, at + "/unit", f.unit) || !one_line(rd, f.unit, at + "/unit", "a unit"))
                    return false;
            }
            // A parameter's options: RANGE, DESC, KEY, its GROUP
            if (!params && !hardware)
                for (const char* k : {"min", "max", "desc", "key", "group"})
                    if (has(p, k)) return rd.fail(at + "/" + k, fmt("%s is a parameter's or a FW_HARDWARE field's", k));
            if (hardware && (has(p, "min") || has(p, "max")))
                return rd.fail(at + (has(p, "min") ? "/min" : "/max"),
                               "a FW_HARDWARE field has no RANGE: the robot's value is what it is");
            if (hardware && has(p, "group"))
                return rd.fail(at + "/group", "FW_HARDWARE takes FIELDs only: no GROUP (it is never persisted or set)");
            if (has(p, "min") || has(p, "max")) {
                if (!has(p, "min") || !has(p, "max")) return rd.fail(at, "RANGE takes both min and max");
                if (!rd.number(member(p, "min"), at + "/min", f.min) ||
                    !rd.number(member(p, "max"), at + "/max", f.max))
                    return false;
                if (!shaped || !shape.number())
                    return rd.fail(at + "/min", "RANGE applies to numbers (and lists of numbers)");
                if (std::stod(f.min) > std::stod(f.max))
                    return rd.fail(at + "/min", fmt("min (%s) is above max (%s)", f.min.c_str(), f.max.c_str()));
                if (def &&
                    !in_range(rd, *def, at + "/default", std::stod(f.min), std::stod(f.max), f.min + ", " + f.max))
                    return false;
            }
            if (has(p, "desc") &&
                (!rd.string(member(p, "desc"), at + "/desc", f.desc) || !one_line(rd, f.desc, at + "/desc", "DESC")))
                return false;
            if (has(p, "key")) {
                if (!rd.string(member(p, "key"), at + "/key", f.key) || !one_line(rd, f.key, at + "/key", "a YAML key"))
                    return false;
                if (f.key.empty()) return rd.fail(at + "/key", "a YAML key is not empty");
            }
            const std::string yaml_key = f.key.empty() ? f.name : f.key;
            for (const auto& o : dst)
                if ((o.key.empty() ? o.name : o.key) == yaml_key)
                    return rd.fail(
                        at + (f.key.empty() ? "/name" : "/key"),
                        fmt("the YAML key '%s' is given twice (field %s's)", yaml_key.c_str(), o.name.c_str()));
            if (has(p, "group")) {
                if (!rd.string(member(p, "group"), at + "/group", f.group) ||
                    !one_line(rd, f.group, at + "/group", "a group's name"))
                    return false;
                if (f.group.empty())
                    return rd.fail(at + "/group", "a group has a name; a field outside one has no group");
            }
            if (hardware && number && f.unit.empty())
                return rd.fail(at,
                               fmt("a number of FW_HARDWARE names its unit (the units: %s)", fw::unit_names().c_str()));
            if (hardware && number && !fw::find_unit(f.unit))
                return rd.fail(at + "/unit", fmt("there is no unit '%s'; the units are %s", f.unit.c_str(),
                                                 fw::unit_names().c_str()));
            if (hardware && !number && !f.unit.empty())
                return rd.fail(at + "/unit", "UNIT applies to numbers, not to a bool or a string");
            dst.push_back(std::move(f));
            return true;
        });
    };
    if (service)
        return read_fields(find_member(doc, "request"), "/request", r.request) &&
               read_fields(find_member(doc, "response"), "/response", r.response);
    if (!read_fields(find_member(doc, "fields"), "/fields", r.fields)) return false;
    // FW_PARAMS's GROUPs: each named by a field; one a field names and the list does not has the defaults
    if (!rd.each(find_member(doc, "groups"), "/groups", [&](const Json& g, const std::string& at) {
            ViewGroup x;
            x.path = at;
            if (!rd.keys(g, "group", at) || !rd.string(member(g, "name"), at + "/name", x.name) ||
                !one_line(rd, x.name, at + "/name", "a group's name"))
                return false;
            if (x.name.empty()) return rd.fail(at + "/name", "a group has a name");
            if (std::any_of(r.groups.begin(), r.groups.end(), [&](const ViewGroup& o) { return o.name == x.name; }))
                return rd.fail(at + "/name", fmt("group '%s' is given twice", x.name.c_str()));
            if (has(g, "persist")) {
                if (!rd.string(member(g, "persist"), at + "/persist", x.persist)) return false;
                if (x.persist != "ask" && x.persist != "never")
                    return rd.fail(at + "/persist", "PERSIST is ask or never");
            }
            if (has(g, "apply_immediate") &&
                !rd.boolean(member(g, "apply_immediate"), at + "/apply_immediate", x.apply_immediate))
                return false;
            if (std::none_of(r.fields.begin(), r.fields.end(), [&](const StructField& f) { return f.group == x.name; }))
                return rd.fail(at, fmt("group '%s' has no field: a GROUP lists its fields", x.name.c_str()));
            r.groups.push_back(std::move(x));
            return true;
        }))
        return false;
    // A type's VIEW, FW_COW_TYPE, FW_TILE_*, fw_save / fw_load; an enum's values
    if (const Json* vp = find_member(doc, "view")) {
        const Json& v = *vp;
        if (!rd.keys(v, "view", "/view") ||
            !rd.type(member(v, "msg"), "/view/msg", find_key("view", "msg")->doc, r.view_msg, nullptr,
                     "a view's .msg") ||
            !rd.string(member(v, "fn"), "/view/fn", r.view_fn))
            return false;
        r.view_path = "/view";
    }
    if (has(doc, "cow") && !rd.boolean(member(doc, "cow"), "/cow", r.cow)) return false;
    if (has(doc, "tile")) {
        if (!rd.string(member(doc, "tile"), "/tile", r.tile)) return false;
        if (r.tile != "checked" && r.tile != "unchecked")
            return rd.fail("/tile", "a tile is checked (FW_TILE_TYPE) or unchecked (FW_TILE_UNCHECKED)");
    }
    if (has(doc, "store") && !rd.boolean(member(doc, "store"), "/store", r.store)) return false;
    if (r.kind == "enum") {
        if (!has(doc, "values")) return rd.fail("/values", "an enum has its values (FW_ENUM's names)");
        if (!rd.each(find_member(doc, "values"), "/values", [&](const Json& n, const std::string& at) {
                std::string x;
                if (!rd.string(n, at, x)) return false;
                if (!is_identifier(x))
                    return rd.fail(
                        at, fmt("'%s' cannot be a value's name: letters, digits and _, not starting with a digit",
                                x.c_str()));
                if (std::find(r.values.begin(), r.values.end(), x) != r.values.end())
                    return rd.fail(at, fmt("'%s' is given twice", x.c_str()));
                r.values.push_back(x);
                return true;
            }))
            return false;
        if (r.values.empty() || r.values.size() > 24) return rd.fail("/values", "FW_ENUM takes 1 to 24 names");
    }
    if (has(doc, "wire")) {
        if (!rd.type(member(doc, "wire"), "/wire", find_key("spec", "wire")->doc, r.to, nullptr, "a wire .msg"))
            return false;
        r.to_path = "/wire/id";
    }
    if (has(doc, "adapter")) {
        bool adapter = true;
        if (!rd.boolean(member(doc, "adapter"), "/adapter", adapter)) return false;
        if (!adapter)
            return rd.fail(
                "/adapter",
                "a type with a wire and no TypeAdapter is not written by this fw yet: its adapter is written with it");
        if (r.to.empty()) return rd.fail("/adapter", "an adapter converts to the .msg the type crosses as: give wire");
    }
    return true;
}

// A parsed JSON node as a request; false and the first problem when it cannot be
bool read_spec_node(const Json& doc, BlockRequest& block, StructRequest& structure, bool& is_block, SpecResult& out) {
    Reader rd{out, ""};
    if (!doc.is_object()) return rd.fail("", "a spec is a JSON object");
    std::string version;
    if (!has(doc, "fw_spec"))
        return rd.fail("/fw_spec", "'fw_spec' is missing: the version the spec is written in, as \"1.0\"");
    if (!rd.string(member(doc, "fw_spec"), "/fw_spec", version)) return false;
    if (version.rfind("1.", 0) != 0 || version.size() == 2 ||
        !std::all_of(version.begin() + 2, version.end(), [](unsigned char c) { return std::isdigit(c); }))
        return rd.fail("/fw_spec", fmt("this fw reads fw_spec 1 (%s), not %s", kVersion, version.c_str()));
    if (!has(doc, "kind")) return rd.fail("/kind", "'kind' is missing");
    if (!rd.string(member(doc, "kind"), "/kind", rd.kind)) return false;
    if (std::find(kKinds.begin(), kKinds.end(), rd.kind) == kKinds.end())
        return rd.fail("/kind", fmt("unknown kind '%s'", rd.kind.c_str()));
    if (!rd.keys(doc, "spec", "")) return false;
    is_block = is_block_kind(rd.kind);
    return is_block ? read_block(rd, doc, block) : read_struct(rd, doc, structure);
}

// The spec's text as a request; false and the first problem when it cannot be
bool read_spec(const std::string& text, BlockRequest& block, StructRequest& structure, bool& is_block,
               SpecResult& out) {
    Reader rd{out, ""};
    std::string why;
    const auto doc = parse_json(text, &why);
    if (!doc) return rd.fail("", "the spec is not JSON: " + why);
    return read_spec_node(*doc, block, structure, is_block, out);
}

std::vector<std::string> port_names(const std::vector<ScaffoldPort>& ports, const char* role = nullptr) {
    std::vector<std::string> out;
    for (const auto& p : ports)
        if (!role || p.role == role) out.push_back(p.name);
    return out;
}
std::vector<std::string> cat(std::vector<std::string> a, const std::vector<std::string>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
// A handler as a spec has it, without its braces
std::string handler_keys(const ViewHandler& h) {
    std::vector<std::string> uses;
    for (const auto& u : h.uses)
        uses.push_back("{\"port\":" + json_string(u.port) + (u.optional ? ",\"optional\":true" : "") + "}");
    auto wait = [](const std::string& chrono) {
        return chrono == "fw::unbounded" ? std::string("\"unbounded\"") : duration_json(chrono);
    };
    return "\"kind\":" + json_string(h.kind) + ",\"method\":" + json_string(h.method) +
           (h.triggers.empty() ? "" : ",\"triggers\":" + strings_json(h.triggers)) +
           (uses.empty() ? "" : ",\"uses\":[" + joined(uses, ",") + "]") +
           (h.emits.empty() ? "" : ",\"emits\":" + strings_json(h.emits)) +
           (h.period.empty() ? "" : ",\"period\":" + duration_json(h.period)) + (h.catchup ? ",\"catchup\":true" : "") +
           (h.timeout.empty() ? "" : ",\"timeout\":" + duration_json(h.timeout)) +
           (h.sync_exact ? ",\"sync_exact\":true" : "") +
           (h.sync_slop.empty() ? "" : ",\"sync_slop\":" + duration_json(h.sync_slop)) +
           (h.max_wait.empty() ? "" : ",\"max_wait\":" + wait(h.max_wait)) +
           (h.call.empty() ? "" : ",\"call\":" + json_string(h.call)) +
           (h.serve.empty() ? "" : ",\"serve\":" + json_string(h.serve));
}

// A function's or operator()'s one handler, named after the block or operator(): it USES every latest input, inout port
// and resource, EMITS every output; a BT leaf's ticks, an algorithm's runs on its trigger inputs, its sync group or its
// timer
ViewHandler one_handler(const SpecView& v, bool call_operator) {
    ViewHandler h;
    h.method = call_operator ? "operator()" : v.name;
    std::vector<std::string> syncs;
    for (const auto& p : v.inputs) {
        if (p.role == "latest" || p.role == "inout") h.uses.push_back({p.name, p.optional, true, ""});
        if (p.role == "trigger") h.triggers.push_back(p.name);
        if (p.role == "sync") syncs.push_back(p.name);
    }
    for (const auto& x : v.resources) h.uses.push_back({x.name, false, false, ""});
    for (const auto& o : v.outputs) h.emits.push_back(o.name);
    h.kind = is_bt_kind(v.kind) ? "tick" : !h.triggers.empty() ? "data" : !syncs.empty() ? "sync" : "period";
    if (h.kind == "sync") h.triggers = syncs;
    if (h.kind == "period") {
        h.period = v.period;
        h.catchup = v.period_catchup;
    }
    return h;
}
bool one_handled(const SpecView& v, bool call_operator) { return v.form == "function" || call_operator; }

// A row of the handler matrix. always: a port, the timer or a tree brings it, so fw writes it whether the spec gives it
// or not; the others are there because the spec gives them (or, of a device or a plugin, gives none)
struct MatrixRow {
    ViewHandler handler;
    bool always;
};
std::vector<MatrixRow> matrix_rows(const BlockRequest& r, const SpecView& v, bool actuator) {
    std::vector<MatrixRow> rows;
    if (one_handled(v, r.call_operator)) rows.push_back({one_handler(v, r.call_operator), true});
    const bool writes_device = std::any_of(r.outputs.begin(), r.outputs.end(),
                                           [](const ScaffoldPort& o) { return o.role == "device"; });
    const std::vector<ViewHandler> own = derived_handlers(r, actuator, r.period_cpp);
    for (const auto& h : r.handlers) {
        // An emergency handler, and SAFE_STOP with no output that writes a device, are the spec's own. A sync input
        // left without a handler gets fw's
        const bool always = h.kind == "sync" || (h.kind != "emergency" && (h.kind != "safe_stop" || writes_device) &&
                                                 !is_lifecycle(h.kind) &&
                                                 std::any_of(own.begin(), own.end(),
                                                             [&](const ViewHandler& o) { return same_source(o, h); }));
        rows.push_back({h, always});
    }
    return rows;
}
// The handlers that can still be added: those that no port, timer or tree brings (to a function: it becomes a class)
std::vector<std::string> can_add(const BlockRequest& r, bool actuator) {
    if (!applies(*find_key("spec", "handlers"), r.kind)) return {};
    auto has = [&](const char* kind) {
        return std::any_of(r.handlers.begin(), r.handlers.end(), [&](const ViewHandler& h) { return h.kind == kind; });
    };
    const auto syncs = port_names(r.inputs, "sync");
    const auto handlers_of = [&](const char* kind) {
        return std::count_if(r.handlers.begin(), r.handlers.end(),
                             [&](const ViewHandler& h) { return h.kind == kind; });
    };
    const auto commands = std::count_if(r.inputs.begin(), r.inputs.end(),
                                        [](const ScaffoldPort& i) { return i.role.empty() || i.role == "trigger"; });
    std::vector<std::string> kinds;
    for (const auto& k : handler_kinds(r.kind, actuator)) {
        const bool can = k == "sync_timeout" ? !syncs.empty()  // one for each group
                         : k == "eos"        ? r.kind != "fs_plugin" || !r.inputs.empty() || !r.serves.empty()
                         : k == "emergency"  ? commands > 1  // one input stops it, another commands it
                                             : is_lifecycle(k) || k == "file_changed";
        const bool all = k == "sync_timeout" ? handlers_of("sync_timeout") >= std::max<long>(1, handlers_of("sync"))
                                             : has(k.c_str());
        if (can && !all) kinds.push_back(k);
    }
    // SAFE_STOP makes an algorithm one that writes a device: its commands start it, and it has no eos
    if (r.kind == "algorithm" && !actuator && commands > 0 && syncs.empty() && !has("eos"))
        kinds.push_back("safe_stop");
    return kinds;
}

// The cells of the matrix that may be ticked (the editor draws them, it decides none): for each row, each port:
// trigger (its own), uses (a latest input, which may be optional; an inout port, not in the lifecycle; a resource; a
// call port), emits (an output, from a handler that sends). A function takes them all: only optional may be ticked
std::string matrix_json(const BlockRequest& r, const std::vector<MatrixRow>& handlers, bool function) {
    const bool bt = is_bt_kind(r.kind), device = r.kind == "device";
    std::vector<std::string> rows;
    for (const auto& row : handlers) {
        const ViewHandler& h = row.handler;
        const bool lifecycle = is_lifecycle(h.kind);
        const bool sends = !function && !lifecycle && h.kind != "emergency" && h.kind != "safe_stop" &&
                           h.kind != "read" && !(device && h.kind == "data") &&
                           r.kind != "fs_plugin";  // a plugin's handlers send with ctx.emit
        const std::vector<std::string> uses = function ? std::vector<std::string>{} : std::vector<std::string>{"uses"};
        std::vector<std::string> cells;
        auto cell = [&](const std::string& port, std::vector<std::string> can) {
            cells.push_back(json_string(port) + ":" + strings_json(can));
        };
        auto mine = [&](const std::string& port) {
            return std::find(h.triggers.begin(), h.triggers.end(), port) != h.triggers.end();
        };
        for (const auto& i : r.inputs) {
            const std::string role = !i.role.empty() ? i.role : bt ? "latest" : "trigger";
            cell(i.name, mine(i.name)       ? std::vector<std::string>{"trigger"}
                         : role == "latest" ? cat(uses, {"optional"})
                                            : std::vector<std::string>{});
        }
        for (const auto& e : r.emergencies)
            cell(e.name, mine(e.name) ? std::vector<std::string>{"trigger"} : std::vector<std::string>{});
        for (const auto& i : r.inouts) cell(i.name, lifecycle ? std::vector<std::string>{} : uses);
        for (const auto& x : r.resources) cell(x.name, uses);
        // A call port: the reply handler's trigger, and used by what calls it. A serve port: its serve handler's
        // trigger only.
        for (const auto& c : r.calls) {
            std::vector<std::string> can;
            if (h.kind == "reply" && h.call == c.name) can.push_back("trigger");
            if (may_call(h.kind)) can.push_back("uses");
            cell(c.name, can);
        }
        for (const auto& x : r.serves)
            cell(x.name, h.kind == "serve" && h.serve == x.name ? std::vector<std::string>{"trigger"}
                                                                : std::vector<std::string>{});
        for (const auto& o : r.outputs)
            cell(o.name, sends ? std::vector<std::string>{"emits"} : std::vector<std::string>{});
        rows.push_back(json_string(h.method) + ":{" + joined(cells, ",") + "}");
    }
    return "{" + joined(rows, ",") + "}";
}

// ---- manifest_view ----
// The block's entry in its package's built manifest, as write_block writes it, for what the spec decides: fw spec
// check's derived.manifest. The tests compare it with the built manifest of what fw scaffold writes, and of a package's
// own sources. What only the build knows is left out: a type given as C++ only (and so whether it is
// a FW_PARAMS structure), a resource's cow and store, the source line, a ROS port's defaults. A value given as C++
// is {"cpp": ...}, which is not compared.
std::string count_json(const std::string& n) {
    const bool digits = !n.empty() && n.size() <= 18 &&
                        std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); });
    return digits ? n : "{\"cpp\":" + json_string(n) + "}";
}
std::string wait_json(const std::string& chrono) {
    return chrono.empty() ? "null" : chrono == "fw::unbounded" ? "\"unbounded\"" : duration_json(chrono);
}
std::string manifest_view(const SpecView& v, bool call_operator) {
    const std::string& k = v.kind;
    const bool bt = is_bt_kind(k);
    const bool boundary = k == "ros_input" || k == "ros_output" || k == "tf_output" || k == "ros_service_in" ||
                          k == "ros_service_out";
    auto b = [](bool x) { return std::string(x ? "true" : "false"); };
    auto type = [](const ViewType& t) { return t.id.empty() ? std::string() : "\"type\":" + json_string(t.id) + ","; };
    auto find = [](const std::vector<ViewPort>& ports, const std::string& n) -> const ViewPort* {
        for (const auto& p : ports)
            if (p.name == n) return &p;
        return nullptr;
    };
    std::vector<std::string> syncs, outputs, devices;
    for (const auto& p : v.inputs)
        if (p.role == "sync") syncs.push_back(p.name);
    for (const auto& o : v.outputs) {
        outputs.push_back(o.name);
        if (o.device) devices.push_back(o.name);
    }
    // MAX_WAIT: on a port's tuple; a data or sync handler's is on its first trigger port, a reply or serve handler's
    // on its call or serve port
    std::map<std::string, std::string> waits;
    for (const auto& h : v.handlers) {
        if (h.max_wait.empty()) continue;
        if (h.kind == "data" || h.kind == "sync") {
            const auto& t = h.triggers.empty() && h.kind == "sync" ? syncs : h.triggers;
            if (!t.empty()) waits[t[0]] = h.max_wait;
        }
        if (h.kind == "reply") waits["call " + h.call] = h.max_wait;
        if (h.kind == "serve") waits["serve " + h.serve] = h.max_wait;
    }
    // An input; params: its FW_PARAMS structure, whose ID is its C++ name (a type ID has a '/'); "?" when its type is
    // C++ only
    std::vector<std::string> inputs;
    auto input = [&](const std::string& name, const ViewType& t, const std::string& trigger, bool inout,
                     const ViewPort* p) {
        const std::string params = t.id.empty() ? "?" : t.id.find('/') == std::string::npos ? t.id : "";
        std::string s = "{\"name\":" + json_string(name) + "," + type(t) +
                        (trigger.empty() ? "" : "\"trigger\":\"" + trigger + "\",") + "\"inout\":" + b(inout);
        s += ",\"queue\":" + (p && !p->queue_depth.empty() ? "{\"depth\":" + count_json(p->queue_depth) +
                                                                 ",\"policy\":" + json_string(p->queue_policy) + "}"
                                                           : std::string("null"));
        s += ",\"coalesce\":" + b(p && p->coalesce);
        s += ",\"max_wait_ns\":" + wait_json(p && !p->max_wait.empty() ? p->max_wait
                                             : waits.count(name)       ? waits[name]
                                                                       : "");
        s += ",\"init\":" + b(p && !p->init.empty());
        if (params != "?") s += ",\"params\":" + (params.empty() ? std::string("null") : json_string(params));
        s += ",\"generic\":false,\"watchdog_ns\":" + wait_json(p ? p->watchdog : "") + "}";
        inputs.push_back(s);
    };
    for (const auto& p : v.inputs) input(p.name, p.type, p.role == "inout" ? "latest" : p.role, p.role == "inout", &p);
    // A driver's or a plugin's PARAMS(T); an mcap driver's play settings
    if (k == "mcap_driver") input("params", {"fw::ros::McapPlay", ""}, "latest", false, nullptr);
    else if (!v.params.id.empty() || !v.params.cpp.empty()) input("params", v.params, "latest", false, nullptr);
    std::vector<std::string> outs, calls, serves, resources;
    for (const auto& o : v.outputs)
        outs.push_back("{\"name\":" + json_string(o.name) + "," + type(o.type) +
                       "\"stream\":" + (o.stream.empty() ? "null" : count_json(o.stream)) +
                       ",\"guaranteed\":" + b(o.guaranteed) + ",\"generic\":false}");
    // A service's request and response are <id>_Request and <id>_Response; a call's MAX_INFLIGHT is 1, its TIMEOUT 1 s
    // when not given
    auto srv = [](const ViewType& t) {
        return t.id.empty() ? std::string()
                            : "\"request\":" + json_string(t.id + "_Request") +
                                  ",\"response\":" + json_string(t.id + "_Response") + ",";
    };
    for (const auto& c : v.calls)
        calls.push_back("{\"name\":" + json_string(c.name) + "," + srv(c.srv) +
                        "\"max_inflight\":" + (c.max_inflight.empty() ? "1" : count_json(c.max_inflight)) +
                        ",\"timeout_ns\":" + (c.timeout.empty() ? "1000000000" : wait_json(c.timeout)) +
                        ",\"max_wait_ns\":" + wait_json(waits["call " + c.name]) + "}");
    if (k == "ros_service_in")
        calls.push_back("{\"name\":\"call\"," + srv(v.srv) +
                        "\"max_inflight\":1,\"timeout_ns\":1000000000,\"max_wait_ns\":null}");
    for (const auto& s : v.serves)
        serves.push_back("{\"name\":" + json_string(s.name) + "," + srv(s.srv) +
                         "\"max_wait_ns\":" + wait_json(waits["serve " + s.name]) + "}");
    if (k == "ros_service_out") serves.push_back("{\"name\":\"serve\"," + srv(v.srv) + "\"max_wait_ns\":null}");
    for (const auto& x : v.resources)
        resources.push_back("{\"name\":" + json_string(x.name) + "," + type(x.type) + "\"write\":" +
                            b(x.role == "write" || x.role == "read_write") + ",\"nonblocking\":" + b(x.nonblocking) +
                            (x.type.id.empty() ? "" : ",\"file\":" + b(x.type.id == "fw/File")) + "}");
    // The handlers: what each uses, split as the manifest has it (inputs, resources, call ports); an inout port is
    // optional there
    std::vector<std::string> handlers;
    auto handler = [&](const std::string& name, const std::string& kind, const std::vector<std::string>& triggers,
                       const std::vector<ViewUse>& uses, const std::vector<std::string>& emits,
                       const std::string& period, bool catchup, const std::string& timeout, bool emergency,
                       const std::string& call, const std::string& serve, bool exact, const std::string& slop) {
        std::vector<std::string> in, res, called;
        for (const auto& u : uses) {
            if (const ViewPort* p = find(v.inputs, u.port))
                in.push_back("{\"port\":" + json_string(u.port) +
                             ",\"optional\":" + b(p->role == "inout" || u.optional) + "}");
            else if (find(v.resources, u.port)) res.push_back(u.port);
            else called.push_back(u.port);
        }
        handlers.push_back("{\"name\":" + json_string(name) + ",\"kind\":\"" + kind +
                           "\",\"triggers\":" + strings_json(triggers) + ",\"sync_timeout_ns\":" + wait_json(timeout) +
                           ",\"sync_exact\":" + b(exact) + ",\"sync_slop_ns\":" + wait_json(slop) + ",\"period\":" +
                           (period.empty()
                                ? std::string("null")
                                : "{\"period_ns\":" + wait_json(period) + ",\"catchup\":" + b(catchup) + "}") +
                           ",\"uses\":[" + joined(in, ",") + "],\"emits\":" + strings_json(emits) +
                           ",\"calls\":" + strings_json(called) + ",\"resources\":" + strings_json(res) +
                           ",\"call_port\":" + (call.empty() ? "null" : json_string(call)) + ",\"serve_port\":" +
                           (serve.empty() ? "null" : json_string(serve)) + ",\"emergency\":" + b(emergency) + "}");
    };
    static const std::map<std::string, std::string> kinds = {{"data", "data"},
                                                             {"sync", "data"},
                                                             {"sync_timeout", "data"},
                                                             {"emergency", "data"},
                                                             {"period", "period"},
                                                             {"read", "period"},
                                                             {"eos", "eos"},
                                                             {"configure", "configure"},
                                                             {"activate", "activate"},
                                                             {"deactivate", "deactivate"},
                                                             {"cleanup", "cleanup"},
                                                             {"reply", "reply"},
                                                             {"serve", "serve"},
                                                             {"safe_stop", "safe_stop"},
                                                             {"tick", "bt_tick"},
                                                             {"start", "bt_start"},
                                                             {"running", "bt_running"},
                                                             {"halted", "bt_halted"}};
    bool watches = false;
    std::vector<ViewHandler> all = v.handlers;
    if (one_handled(v, call_operator)) all.insert(all.begin(), one_handler(v, call_operator));
    for (const auto& h : all) {
        if (h.kind == "file_changed") {
            watches = true;  // the block's watches_file
            continue;
        }
        if (k == "fs_plugin" && is_lifecycle(h.kind)) continue;  // in the plugin's own thunk table, not the handlers
        const auto kind = kinds.find(h.kind);
        if (kind == kinds.end()) continue;
        // SAFE_STOP sends what writes a device; a device's read sends every output (no EMITS)
        const auto& emits = h.kind == "safe_stop" ? devices : h.kind == "read" ? outputs : h.emits;
        const auto& triggers = h.kind == "sync" && h.triggers.empty() ? syncs : h.triggers;
        // How a group pairs: its own, else the block's
        const bool pairs = h.kind == "sync", own = h.sync_exact || !h.sync_slop.empty();
        handler(h.method, kind->second, triggers, h.uses, emits,
                h.kind == "period" ? h.period
                : h.kind == "read" ? v.period
                                   : "",
                h.kind == "period" ? h.catchup : h.kind == "read" && v.period_catchup,
                h.kind == "sync_timeout" ? h.timeout : "", h.kind == "emergency", h.kind == "reply" ? h.call : "",
                h.kind == "serve" ? h.serve : "", pairs && (own ? h.sync_exact : v.options.sync_exact),
                !pairs ? ""
                : own  ? h.sync_slop
                       : v.options.sync_slop);
    }
    const auto& o = v.options;
    return "{\"name\":" + json_string(v.name) + ",\"kind\":\"" +
           (bt                   ? "algorithm"
            : k == "mcap_driver" ? "driver"
            : k == "tf_output"   ? "ros_output"
                                 : k) +
           "\",\"bt_kind\":\"" +
           (k == "bt_action"      ? "action"
            : k == "bt_stateful"  ? "stateful"
            : k == "bt_condition" ? "condition"
                                  : "none") +
           "\",\"inputs\":[" + joined(inputs, ",") + "],\"outputs\":[" + joined(outs, ",") + "],\"calls\":[" +
           joined(calls, ",") + "],\"resources\":[" + joined(resources, ",") + "],\"serves\":[" + joined(serves, ",") +
           "],\"handlers\":[" + joined(handlers, ",") + "],\"options\":{\"reentrant\":" + b(o.reentrant) +
           ",\"threads\":" + (o.threads.empty() ? "1" : count_json(o.threads)) +
           ",\"restart_process\":" + b(o.restart_process) + ",\"sync_exact\":" + b(o.sync_exact) +
           ",\"sync_slop_ns\":" + wait_json(o.sync_slop) + ",\"max_wait_ns\":" + wait_json(o.max_wait) +
           "},\"prefix\":" + (k == "fs_plugin" ? json_string(v.prefix) : "null") +
           ",\"one_instance\":" + b(v.one_instance) + ",\"watches_file\":" + b(watches) + ",\"ros\":" +
           (boundary
                ? "{\"tf_output\":" + b(k == "tf_output") + ",\"service_error_reply\":" + b(!v.on_error.empty()) + "}"
                : std::string("null")) +
           "}";
}

std::string derived_json(const BlockRequest& block, bool is_block, const SpecResult& out) {
    std::string s = "{\"actuator\":" + std::string(out.actuator ? "true" : "false");
    // The ROS boundary and mcap drivers have no code of their own, so no form
    static const std::vector<std::string> formless = {"mcap_driver", "ros_input",      "ros_output",
                                                      "tf_output",   "ros_service_in", "ros_service_out"};
    if (is_block && std::find(formless.begin(), formless.end(), block.kind) == formless.end()) {
        const bool cls = block.as_class || out.actuator || block.kind == "device" || block.kind == "bt_stateful" ||
                         block.kind == "fs_plugin";
        s += ",\"form\":{\"value\":\"" +
             std::string(block.kind == "driver" ? "function"
                         : cls                  ? "class"
                                                : "function") +
             "\",\"forced_by\":" + (out.forced_by.empty() ? "null" : json_string(out.forced_by)) + "}";
    }
    if (is_block || !out.signatures.empty()) {  // a file validator's function too
        std::vector<std::string> sigs;
        for (const auto& [fn, sig] : out.signatures) sigs.push_back(json_string(fn) + ":" + json_string(sig));
        s += ",\"signatures\":{" + joined(sigs, ",") + "}";
    }
    if (is_block) {
        const SpecView v = block_view(block, out);
        const auto rows = matrix_rows(block, v, out.actuator);
        std::vector<std::string> handlers;
        for (const auto& row : rows)
            handlers.push_back("{" + handler_keys(row.handler) +
                               ",\"always\":" + std::string(row.always ? "true" : "false") + "}");
        s += ",\"handlers\":[" + joined(handlers, ",") + "],\"can_add\":" + strings_json(can_add(block, out.actuator)) +
             ",\"matrix\":" + matrix_json(block, rows, v.form == "function") +
             ",\"manifest\":" + manifest_view(v, block.call_operator);
    }
    std::vector<std::string> writes;
    if (!out.file.empty()) writes.push_back(out.file);
    writes.insert(writes.end(), out.more_files.begin(), out.more_files.end());  // a type's .cpp
    std::vector<std::string> files_kv;
    for (const auto& [rel, content] : out.files) files_kv.push_back(json_string(rel) + ":" + json_string(content));
    std::vector<std::string> build = out.packages;
    for (const auto& [p, _] : out.fw_packages) build.push_back(p);
    return s + ",\"writes\":" + strings_json(writes) + ",\"files\":{" + joined(files_kv, ",") +
           "},\"build\":" + strings_json(build) + "}";
}
}  // namespace

// ---- The spec as fw derives it and shows it: SpecView, written by spec_json ----
// A duration fw wrote or a file has: std::chrono::<unit>(n) or a literal (20ms), in ns; otherwise C++ as written
std::string duration_json(const std::string& chrono) {
    auto digits = [](const std::string& n) {
        return !n.empty() && n.size() <= 12 &&
               std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); });
    };
    static const std::pair<const char*, long long> units[] = {{"hours", 3600000000000LL}, {"minutes", 60000000000LL},
                                                              {"seconds", 1000000000LL},  {"milliseconds", 1000000LL},
                                                              {"microseconds", 1000LL},   {"nanoseconds", 1LL}};
    for (const auto& [unit, ns] : units) {
        const std::string head = "std::chrono::" + std::string(unit) + "(";
        if (chrono.rfind(head, 0) != 0 || chrono.back() != ')') continue;
        const std::string n = chrono.substr(head.size(), chrono.size() - head.size() - 1);
        if (digits(n)) return std::to_string(std::stoll(n) * ns);
    }
    // std::chrono_literals, the longest suffix first (20ms is not 20m s)
    static const std::pair<const char*, long long> literals[] = {{"ns", 1LL},         {"us", 1000LL},
                                                                 {"ms", 1000000LL},   {"min", 60000000000LL},
                                                                 {"s", 1000000000LL}, {"h", 3600000000000LL}};
    for (const auto& [suffix, ns] : literals) {
        const std::string s = suffix;
        if (chrono.size() <= s.size() || !ends_with(chrono, s)) continue;
        const std::string n = chrono.substr(0, chrono.size() - s.size());
        if (digits(n)) return std::to_string(std::stoll(n) * ns);
    }
    return "{\"cpp\":" + json_string(chrono) + "}";
}

namespace {
// A JSON literal as fw writes C++ ones: a number, true / false, or a string with only \" and \\ escaped
bool json_literal(const std::string& v) {
    if (v == "true" || v == "false") return true;
    if (!v.empty() && v.front() == '"') {
        if (v.size() < 2 || v.back() != '"') return false;
        for (std::size_t i = 1; i + 1 < v.size(); ++i) {
            const auto c = static_cast<unsigned char>(v[i]);
            if (c < 0x20 || c == '"') return false;
            if (c == '\\') {  // the escapes JSON and C++ share
                if (i + 2 >= v.size() || std::string("\"\\nrtbf").find(v[i + 1]) == std::string::npos) return false;
                ++i;
            }
        }
        return true;
    }
    return json_number(v);
}
std::string value_json(const std::string& v) { return json_literal(v) ? v : "{\"cpp\":" + json_string(v) + "}"; }
// A list's value, {1, 0, 0}, as a JSON array when each of its values is a literal; false otherwise
bool list_json(const std::string& v, std::size_t dims, std::string& out) {
    const std::string t = trim(v);
    if (t.size() < 2 || t.front() != '{' || t.back() != '}') return false;
    std::vector<std::string> items;
    if (!trim(t.substr(1, t.size() - 2)).empty())
        for (const auto& x : top_level(t.substr(1, t.size() - 2), false)) {
            std::string item = x;
            if (dims > 1 ? !list_json(x, dims - 1, item) : !json_literal(x)) return false;
            items.push_back(item);
        }
    out = "[" + joined(items, ",") + "]";
    return true;
}
// A field's value: a list's as a JSON array, else as value_json
std::string field_value_json(const std::string& v, const std::string& type) {
    FieldShape s;
    std::string why, out;
    if (!type.empty() && field_shape(type, s, why) && !s.dims.empty() && list_json(v, s.dims.size(), out)) return out;
    return value_json(v);
}
std::string type_json(const ViewType& t) {
    if (t.id.empty()) return "{\"cpp\":" + json_string(t.cpp) + "}";
    return "{\"id\":" + json_string(t.id) + (t.cpp.empty() ? "" : ",\"cpp\":" + json_string(t.cpp)) + "}";
}
// Ports a handler uses; latest: the latest inputs among them, taken as fw::Optional when optional
std::vector<ViewUse> use_list(const std::vector<std::string>& ports, const std::vector<std::string>& latest = {},
                              bool optional = false) {
    std::vector<ViewUse> out;
    for (const auto& p : ports) {
        ViewUse u;
        u.port = p;
        u.optional = optional && std::find(latest.begin(), latest.end(), p) != latest.end();
        out.push_back(std::move(u));
    }
    return out;
}
ViewHandler handler(const char* kind, const std::string& method, std::vector<std::string> triggers,
                    std::vector<ViewUse> uses, std::vector<std::string> emits, const std::string& period = "") {
    ViewHandler h;
    h.kind = kind;
    h.method = method;
    h.triggers = std::move(triggers);
    h.uses = std::move(uses);
    h.emits = std::move(emits);
    h.period = period;
    return h;
}
}  // namespace

namespace {
// fw's own handlers use every latest input and resource and send every output: which one needs which is the block's
// design. Those that data or the timer starts may call each call port too; in a block nothing else starts, its serve
// handlers may.

// One for each thing that starts an algorithm by itself: a trigger input, the sync inputs that no given handler pairs,
// the timer
std::vector<ViewHandler> start_handlers(const BlockRequest& r, const std::string& period,
                                        const std::vector<std::string>& uses, const std::vector<std::string>& outputs) {
    std::vector<ViewHandler> out;
    std::vector<std::string> all = uses;
    for (const auto& c : r.calls) all.push_back(c.name);
    for (const auto& i : r.inputs)
        if (i.role.empty() || i.role == "trigger")
            out.push_back(handler("data", "on_" + i.name, {i.name}, use_list(all), outputs));
    if (const auto syncs = unpaired_syncs(r); !syncs.empty()) {
        out.push_back(handler("sync", "", syncs, use_list(all), outputs));
        out.back().method = handler_method(r.kind, out.back(), syncs.size() == port_names(r.inputs, "sync").size());
    }
    if (!period.empty()) {
        out.push_back(handler("period", "on_period", {}, use_list(all), outputs, period));
        out.back().catchup = r.period_catchup;
    }
    return out;
}
// A reply handler for each call port, a serve handler for each serve port
void services(const BlockRequest& r, const std::vector<std::string>& uses, const std::vector<std::string>& outputs,
              std::vector<ViewHandler>& out) {
    std::vector<std::string> serving = uses;
    if (out.empty())
        for (const auto& c : r.calls) serving.push_back(c.name);
    for (const auto& c : r.calls) {
        out.push_back(handler("reply", "on_" + c.name + "_reply", {}, use_list(uses), outputs));
        out.back().call = c.name;
    }
    for (const auto& s : r.serves) {
        out.push_back(handler("serve", "on_" + s.name, {}, use_list(serving), outputs));
        out.back().serve = s.name;
    }
}
}  // namespace

std::vector<std::string> handler_kinds(const std::string& block_kind, bool actuator) {
    if (block_kind == "fs_plugin")
        return {"data", "serve", "eos", "configure", "activate", "deactivate", "cleanup", "file_changed"};
    if (block_kind == "device") return {"read", "data", "configure", "activate", "deactivate", "cleanup"};
    if (block_kind == "bt_stateful")
        return {"start", "running", "halted", "configure", "activate", "deactivate", "cleanup"};
    if (is_bt_kind(block_kind)) return {"tick", "configure", "activate", "deactivate", "cleanup"};
    if (actuator)
        return {"data",      "period",    "reply",    "serve",      "emergency",
                "safe_stop", "configure", "activate", "deactivate", "cleanup"};
    return {"data", "sync",      "sync_timeout", "period",     "reply",  "serve",
            "eos",  "configure", "activate",     "deactivate", "cleanup"};
}
bool may_call(const std::string& handler_kind) {
    return !is_lifecycle(handler_kind) && handler_kind != "eos" && handler_kind != "safe_stop";
}
bool same_source(const ViewHandler& a, const ViewHandler& b) {
    const bool by_triggers = a.kind == "data" || a.kind == "sync" || a.kind == "sync_timeout";
    return a.kind == b.kind && (!by_triggers || a.triggers == b.triggers) && a.call == b.call && a.serve == b.serve;
}

std::vector<std::string> unpaired_syncs(const BlockRequest& r) {
    std::vector<std::string> out;
    for (const auto& name : port_names(r.inputs, "sync"))
        if (std::none_of(r.handlers.begin(), r.handlers.end(), [&](const ViewHandler& h) {
                return h.kind == "sync" && std::find(h.triggers.begin(), h.triggers.end(), name) != h.triggers.end();
            }))
            out.push_back(name);
    return out;
}

std::string handler_method(const std::string& block_kind, const ViewHandler& h, bool one_group) {
    const std::string& k = h.kind;
    const std::string trigger = h.triggers.empty() ? "" : h.triggers[0];
    if (k == "data") return (block_kind == "device" ? "write_" : "on_") + trigger;
    if (k == "emergency") return "on_" + trigger;
    if ((k == "sync" || k == "sync_timeout") && !one_group)
        return "on_" + joined(h.triggers, "_") + (k == "sync" ? "" : "_timeout");
    if (k == "sync") return "on_synced";
    if (k == "reply") return "on_" + h.call + "_reply";
    if (k == "serve") return "on_" + h.serve;
    if (block_kind == "device" && k == "configure") return "open";
    if (block_kind == "device" && k == "cleanup") return "close";
    if (k == "safe_stop" || k == "read" || k == "tick" || k == "start" || k == "running" || k == "halted") return k;
    return "on_" + k;  // on_sync_timeout, on_period, on_eos, on_configure, on_activate, on_deactivate, on_cleanup
}

ViewHandler operator_as_handler(const SpecView& v) {
    ViewHandler h = one_handler(v, true);
    h.method = handler_method(v.kind, h);
    return h;
}

// What scaffold.cpp writes (scaffold_text, actuator_scaffold_text, device_scaffold_text, bt_scaffold_text), in the
// order of its clauses
std::vector<ViewHandler> derived_handlers(const BlockRequest& r, bool actuator, const std::string& period) {
    std::vector<ViewHandler> out;
    const auto outputs = port_names(r.outputs), resources = port_names(r.resources),
               latest = port_names(r.inputs, "latest");
    if (is_bt_kind(r.kind)) {
        if (r.kind != "bt_stateful" && !r.as_class) return out;  // a function
        const auto ins = cat(port_names(r.inputs), port_names(r.inouts));
        if (r.kind != "bt_stateful") {
            out.push_back(handler("tick", "tick", {}, use_list(cat(ins, resources)), outputs));
        } else {
            out.push_back(handler("start", "start", {}, use_list(cat(ins, resources)), outputs));
            out.push_back(handler("running", "running", {}, use_list(cat(ins, resources)), outputs));
            // It is called whether its inputs have values or not; a BT leaf's inputs are all latest
            out.push_back(handler("halted", "halted", {}, use_list(ins, port_names(r.inputs), true), outputs));
        }
        return out;
    }
    if (r.kind ==
        "fs_plugin") {  // a write per write port, a serve per serve port; what reads its file sends at configure
        for (const auto& i : r.inputs) out.push_back(handler("data", "on_" + i.name, {i.name}, {}, {}));
        services(r, {}, {}, out);
        if (!r.outputs.empty()) out.push_back(handler("configure", "on_configure", {}, {}, {}));
        return out;
    }
    if (r.kind == "device") {
        if (!r.outputs.empty()) out.push_back(handler("read", "read", {}, {}, {}));
        for (const auto& i : r.inputs)
            if (i.role != "latest") out.push_back(handler("data", "write_" + i.name, {i.name}, {}, {}));
        out.push_back(handler("configure", "open", {}, use_list(latest), {}));
        out.push_back(handler("cleanup", "close", {}, {}, {}));
        return out;
    }
    if (r.kind != "algorithm" || (!r.as_class && !actuator)) return out;  // a function has none
    const auto uses = cat(latest, resources);
    if (!r.call_operator) out = start_handlers(r, period, uses, outputs);  // operator() takes its one start source
    services(r, uses, outputs, out);
    if (!actuator) return out;
    if (!r.emergencies.empty())
        out.push_back(handler("emergency", "on_" + r.emergencies[0].name, {r.emergencies[0].name}, use_list(uses), {}));
    // It may come before any command: its latest inputs are Optional; what it EMITS is the outputs' device
    out.push_back(handler("safe_stop", "safe_stop", {}, use_list(uses, latest, true), {}));
    return out;
}

namespace {
ViewPort view_port(const ScaffoldPort& s, const std::string& role) {
    ViewPort p;
    p.name = s.name;
    p.type = {s.type, s.cpp};
    p.role = role;
    p.queue_depth = s.queue_depth;
    p.queue_policy = s.queue_policy;
    p.max_wait = s.max_wait;
    p.init = s.init;
    p.stream = s.stream;
    p.nonblocking = s.nonblocking;
    p.optional = s.optional;
    p.coalesce = s.coalesce;
    p.guaranteed = s.guaranteed;
    return p;
}
}  // namespace

// fw spec check's spec: the request as fw normalized it, with the handlers fw writes
SpecView block_view(const BlockRequest& r, const SpecResult& out) {
    SpecView v;
    v.kind = r.kind;
    v.name = r.name;
    v.file = out.file;
    const bool bt = is_bt_kind(r.kind);
    const bool cls = r.as_class || out.actuator;
    if (r.kind == "algorithm" || r.kind == "bt_action" || r.kind == "bt_condition") v.form = cls ? "class" : "function";
    const std::string period = !r.period_cpp.empty()  ? r.period_cpp
                               : r.period_arg.empty() ? ""
                                                      : chrono_period(r.period_arg);
    if (r.kind == "driver") {
        if (!r.inputs.empty()) v.params = {r.inputs[0].type, r.inputs[0].cpp};
        v.loop_period = period;
    } else {
        for (const auto& i : r.inputs) {
            // The role fw writes: one not given is the only input's trigger, a class's trigger, a BT leaf's latest;
            // otherwise it is left to the file (TODO_)
            ViewPort p = view_port(i, !i.role.empty()                        ? i.role
                                      : bt                                   ? "latest"
                                      : (r.as_class || r.inputs.size() == 1) ? "trigger"
                                                                             : "");
            for (const auto& w : r.watchdogs)
                if (w[0] == i.name) p.watchdog = w[1];
            v.inputs.push_back(p);
        }
        for (const auto& i : r.inouts) v.inputs.push_back(view_port(i, "inout"));
        for (const auto& e : r.emergencies) v.inputs.push_back(view_port(e, "trigger"));
        // A function's, operator()'s or a device's timer is the block's; a class's is its period handler
        if (!period.empty() && (!cls || r.call_operator || r.kind == "device")) {
            v.period = period;
            v.period_catchup = r.period_catchup;
        }
    }
    for (const auto& o : r.outputs) {
        ViewPort p = view_port(o, "");
        p.device = o.role == "device";
        v.outputs.push_back(p);
    }
    for (const auto& x : r.resources) v.resources.push_back(view_port(x, x.role));
    for (const auto& c : r.calls) v.calls.push_back({c.name, {c.srv, c.srv_cpp}, c.max_inflight, c.timeout});
    for (const auto& s : r.serves) v.serves.push_back({s.name, {s.srv, s.srv_cpp}, "", ""});
    if (!r.srv.empty()) v.srv = {r.srv, ""};
    v.on_error = r.on_error;
    v.prefix = r.prefix;
    v.one_instance = r.one_instance;
    if (!r.plugin_params.empty() || !r.plugin_params_cpp.empty()) v.params = {r.plugin_params, r.plugin_params_cpp};
    v.options = r.options;
    v.handlers = r.handlers;  // as scaffold_block resolved them
    v.handlers_given = r.handlers_given;
    return v;
}

SpecView struct_view(const StructRequest& r, const SpecResult& out, const std::string& pkg) {
    SpecView v;
    v.kind = r.kind;
    v.name = r.name;
    v.file = out.file;
    if (r.kind == "file_validator") {  // a function and its registration, no struct
        v.function = r.function;
        return v;
    }
    v.ns = r.edit_mode ? r.ns : (!r.ns.empty() ? r.ns : pkg);
    if (r.kind == "type") v.id = !r.id.empty() ? r.id : (pkg + "/" + r.name);
    for (const auto& f : r.fields) {
        ViewField x{f.name, {f.type, f.cpp}, "", f.unit, f.min, f.max, f.desc, f.key, f.group};
        // A parameter's default; a type's member's first value, which fw writes as zero (or {}) when none is given
        if (r.kind == "params") x.value = f.value;
        if (r.kind == "type") x.value = !f.value.empty() ? f.value : zero_value(f);
        v.fields.push_back(x);
    }
    if (!r.to.empty()) v.wire = {r.to, ""};
    v.groups = r.groups;  // each, as scaffold_struct_request lists them
    if (!r.view_msg.empty()) v.view_msg = {r.view_msg, ""};
    v.view_fn = r.view_fn;  // ns::fn, as scaffold_struct_request makes it
    v.cow = r.cow;
    v.tile = r.tile;
    v.store = r.store;
    if (r.kind == "enum") {
        v.id = !r.id.empty() ? r.id : (pkg + "/" + r.name);
        v.values = r.values;
    }
    if (r.kind == "msg") {  // no namespace: a .msg is the package's
        v.ns.clear();
        v.fields.clear();
        for (const auto& f : r.fields) v.fields.push_back({f.name, {f.type, ""}, "", "", "", "", "", "", ""});
        v.constants = r.constants;
    }
    if (r.kind == "service") {  // nested Request and Response structs
        auto conv = [](const std::vector<StructField>& src) {
            std::vector<ViewField> dst;
            for (const auto& f : src)
                dst.push_back(
                    {f.name, {f.type, f.cpp}, !f.value.empty() ? f.value : zero_value(f), "", "", "", "", "", ""});
            return dst;
        };
        v.request = conv(r.request);
        v.response = conv(r.response);
    }
    return v;
}

std::string handler_json(const ViewHandler& h) { return "{" + handler_keys(h) + "}"; }

std::string spec_json(const SpecView& v) {
    std::string s = "{\"fw_spec\":\"" + std::string(kVersion) + "\",\"kind\":" + json_string(v.kind) +
                    ",\"name\":" + json_string(v.name) + ",\"file\":" + json_string(v.file);
    if (!v.form.empty()) s += ",\"form\":" + json_string(v.form);
    if (!v.ns.empty()) s += ",\"namespace\":" + json_string(v.ns);
    if (!v.id.empty()) s += ",\"id\":" + json_string(v.id);
    auto ports = [&](const char* key, const std::vector<ViewPort>& list, const char* role) {
        if (list.empty()) return;
        std::vector<std::string> items;
        for (const auto& p : list)
            items.push_back(
                "{\"name\":" + json_string(p.name) +
                (p.type.id.empty() && p.type.cpp.empty() ? "" : ",\"type\":" + type_json(p.type)) +
                (p.role.empty() ? "" : ",\"" + std::string(role) + "\":" + json_string(p.role)) +
                (p.device ? ",\"device\":true" : "") +
                (p.watchdog.empty() ? "" : ",\"watchdog\":" + duration_json(p.watchdog)) +
                (p.queue_depth.empty()
                     ? ""
                     : ",\"queue\":{\"depth\":" + p.queue_depth + ",\"policy\":" + json_string(p.queue_policy) + "}") +
                (p.max_wait.empty() ? ""
                                    : ",\"max_wait\":" + (p.max_wait == "fw::unbounded" ? std::string("\"unbounded\"")
                                                                                        : duration_json(p.max_wait))) +
                (p.init.empty() ? "" : ",\"init\":" + value_json(p.init)) +
                (p.stream.empty() ? "" : ",\"stream\":" + p.stream) + (p.nonblocking ? ",\"nonblocking\":true" : "") +
                (p.optional ? ",\"optional\":true" : "") + (p.coalesce ? ",\"coalesce\":true" : "") +
                (p.guaranteed ? ",\"guaranteed\":true" : "") + "}");
        s += ",\"" + std::string(key) + "\":[" + joined(items, ",") + "]";
    };
    ports("inputs", v.inputs, "role");
    ports("outputs", v.outputs, "role");
    ports("resources", v.resources, "access");
    auto service_list = [&](const char* key, const std::vector<ViewCall>& list) {
        if (list.empty()) return;
        std::vector<std::string> items;
        for (const auto& c : list)
            items.push_back("{\"name\":" + json_string(c.name) + ",\"srv\":" + type_json(c.srv) +
                            (c.max_inflight.empty() ? "" : ",\"max_inflight\":" + c.max_inflight) +
                            (c.timeout.empty() ? "" : ",\"timeout\":" + duration_json(c.timeout)) + "}");
        s += ",\"" + std::string(key) + "\":[" + joined(items, ",") + "]";
    };
    service_list("calls", v.calls);
    service_list("serves", v.serves);
    if (!v.handlers.empty()) {
        std::vector<std::string> items;
        for (const auto& h : v.handlers) items.push_back(handler_json(h));
        s += ",\"handlers\":[" + joined(items, ",") + "]";
    }
    if (!v.period.empty())
        s += ",\"period\":{\"period\":" + duration_json(v.period) + (v.period_catchup ? ",\"catchup\":true" : "") + "}";
    if (v.options.any()) {
        const SpecOptions& o = v.options;
        std::vector<std::string> items;
        if (!o.threads.empty()) items.push_back("\"threads\":" + o.threads);
        if (o.reentrant) items.push_back("\"reentrant\":true");
        if (o.restart_process) items.push_back("\"restart_process\":true");
        if (o.sync_exact) items.push_back("\"sync_exact\":true");
        if (!o.sync_slop.empty()) items.push_back("\"sync_slop\":" + duration_json(o.sync_slop));
        if (!o.max_wait.empty())
            items.push_back("\"max_wait\":" +
                            (o.max_wait == "fw::unbounded" ? std::string("\"unbounded\"") : duration_json(o.max_wait)));
        s += ",\"options\":{" + joined(items, ",") + "}";
    }
    if (!v.params.id.empty() || !v.params.cpp.empty()) s += ",\"params\":" + type_json(v.params);
    if (!v.srv.id.empty() || !v.srv.cpp.empty()) s += ",\"srv\":" + type_json(v.srv);
    if (!v.on_error.empty()) s += ",\"on_error\":" + json_string(v.on_error);
    if (!v.prefix.empty()) s += ",\"prefix\":" + json_string(v.prefix);
    if (v.one_instance) s += ",\"one_instance\":true";
    if (!v.function.empty()) s += ",\"function\":" + json_string(v.function);
    if (!v.loop_period.empty()) s += ",\"hints\":{\"loop_period\":" + duration_json(v.loop_period) + "}";
    auto fields_json = [&](const char* key, const std::vector<ViewField>& list) {
        if (list.empty()) return;
        std::vector<std::string> items;
        for (const auto& f : list)
            items.push_back("{\"name\":" + json_string(f.name) +
                            ",\"type\":" + (f.type.cpp.empty() ? json_string(f.type.id) : type_json(f.type)) +
                            (f.value.empty() ? ""
                                             : std::string(",\"") + (v.kind == "params" ? "default" : "init") +
                                                   "\":" + field_value_json(f.value, f.type.id)) +
                            (f.min.empty() ? "" : ",\"min\":" + f.min + ",\"max\":" + f.max) +
                            (f.unit.empty() ? "" : ",\"unit\":" + json_string(f.unit)) +
                            (f.desc.empty() ? "" : ",\"desc\":" + json_string(f.desc)) +
                            (f.key.empty() ? "" : ",\"key\":" + json_string(f.key)) +
                            (f.group.empty() ? "" : ",\"group\":" + json_string(f.group)) + "}");
        s += ",\"" + std::string(key) + "\":[" + joined(items, ",") + "]";
    };
    fields_json("fields", v.fields);
    fields_json("request", v.request);
    fields_json("response", v.response);
    if (!v.groups.empty()) {
        std::vector<std::string> items;
        for (const auto& g : v.groups)
            items.push_back("{\"name\":" + json_string(g.name) + ",\"persist\":" + json_string(g.persist) +
                            ",\"apply_immediate\":" + (g.apply_immediate ? "true" : "false") + "}");
        s += ",\"groups\":[" + joined(items, ",") + "]";
    }
    if (!v.wire.id.empty() || !v.wire.cpp.empty()) s += ",\"wire\":" + type_json(v.wire) + ",\"adapter\":true";
    if (!v.view_msg.id.empty() || !v.view_msg.cpp.empty())
        s += ",\"view\":{\"msg\":" + type_json(v.view_msg) + ",\"fn\":" + json_string(v.view_fn) + "}";
    if (v.cow) s += ",\"cow\":true";
    if (!v.tile.empty()) s += ",\"tile\":" + json_string(v.tile);
    if (v.store) s += ",\"store\":true";
    if (!v.values.empty()) s += ",\"values\":" + strings_json(v.values);
    if (!v.constants.empty()) {
        std::vector<std::string> items;
        for (const auto& c : v.constants)
            items.push_back("{\"name\":" + json_string(c.name) + ",\"type\":" + json_string(c.type) +
                            ",\"value\":" + c.value + "}");
        s += ",\"constants\":[" + joined(items, ",") + "]";
    }
    return s + "}";
}

bool parse_spec_node(const Json& doc, BlockRequest& block, StructRequest& structure, bool& is_block, SpecResult& out) {
    return read_spec_node(doc, block, structure, is_block, out);
}

int scaffold_spec(int argc, char** argv) {
    std::string spec_file, root;
    bool json = false, edits_only = false, stdin_files = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--spec" && i + 1 < argc) spec_file = argv[++i];
        else if (a == "--json") json = true;
        else if (a == "--edits") edits_only = true;
        else if (a == "--stdin-files") stdin_files = true;
        else if (a == "--root" && i + 1 < argc) root = argv[++i];
        else return bad_argument("scaffold", a);
    }
    if (spec_file.empty()) return bad_usage("scaffold", "--spec needs a file, or - for the standard input");
    std::string text;
    if (spec_file == "-") {
        text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    } else if (!read_text(spec_file, text)) {
        std::fprintf(stderr, "fw scaffold: cannot read %s\n", spec_file.c_str());
        return 1;
    }
    const std::string resolved_root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    BlockRequest block;
    StructRequest structure;
    bool is_block = false;
    SpecResult out;
    std::map<std::string, std::string> unsaved;
    bool parsed = false;
    if (stdin_files) {
        std::string why;
        if (const auto env = parse_json(text, &why); !env) {
            out.problem = "--stdin-files: not JSON: " + why;
        } else if (!has(*env, "spec")) {
            out.problem = "--stdin-files reads {\"spec\": {...}, \"files\": {<path>: <text>}}";
        } else if (has(*env, "files") && !read_files_map(member(*env, "files"), resolved_root, unsaved, why)) {
            out.problem = "--stdin-files: " + why;
        } else {
            block.unsaved_files = structure.unsaved_files = unsaved;
            parsed = read_spec_node(member(*env, "spec"), block, structure, is_block, out);
        }
    } else {
        parsed = read_spec(text, block, structure, is_block, out);
    }
    if (!parsed) {
        if (edits_only) {
            EditPlan plan;
            plan.level = "refused";
            plan.problems.push_back({"error", out.path, out.problem});
            std::printf("%s\n", apply_plan_json(plan).c_str());
        } else {
            std::fprintf(stderr, "fw scaffold: %s: %s\n", out.path.empty() ? "/" : out.path.c_str(),
                         out.problem.c_str());
        }
        return 1;
    }
    block.root = structure.root = root;
    block.json_out = structure.json_out = json || edits_only;
    if (edits_only) {
        EditPlan plan;
        const int rc = is_block ? scaffold_block(block, false, out) : scaffold_struct_request(structure, false, out);
        if (rc != 0) {
            plan.level = "refused";
            plan.problems.push_back({"error", out.path, out.problem});
            std::printf("%s\n", apply_plan_json(plan).c_str());
            return 1;
        }
        for (const auto& [rel, content] : out.files) { plan.creates.push_back({rel, content}); }
        std::vector<BuildFileChange> build_changes;
        BuildNeeds needs;
        if (!is_block && structure.kind == "msg") {
            std::vector<std::string> deps;
            for (const auto& p : out.packages)
                if (p != "rosidl_default_generators") deps.push_back(p);
            needs = plan_message_build(resolved_root, out.file, deps, unsaved, build_changes);
        } else if (!out.packages.empty() || !out.fw_packages.empty() || !out.fw_libraries.empty() || out.ros_build) {
            ScaffoldTypes st;
            st.ros_packages = out.packages;
            st.fw_packages = out.fw_packages;
            st.ros = out.ros_build;
            st.fw_libraries = out.fw_libraries;
            needs = plan_build_needs(resolved_root, st, unsaved, build_changes);
        }
        for (const auto& ch : build_changes) plan.edits.push_back(diff_to_edit(ch.rel, ch.before, ch.after));
        plan.added = needs.added;
        plan.unmodified_notes = needs.left;
        std::printf("%s\n", apply_plan_json(plan).c_str());
        return 0;
    }
    const int rc = is_block ? scaffold_block(block, true, out) : scaffold_struct_request(structure, true, out);
    if (rc == 0 && json)
        std::printf("{\"wrote\":%s,\"added\":%s,\"left\":%s}\n", strings_json(out.wrote).c_str(),
                    strings_json(out.added).c_str(), strings_json(out.left).c_str());
    return rc;
}

int spec(int argc, char** argv) {
    const std::string sub = argc > 0 ? argv[0] : "", command = "spec " + sub;
    if (sub != "schema" && sub != "check" && sub != "show" && sub != "list" && sub != "apply")
        return bad_usage("spec", argc > 0 ? "there is no '" + sub + "': schema, check, show, list or apply"
                                          : "schema, check, show, list or apply?");
    bool json = false, stdin_files = false, edits_only = false;
    std::string root, target, edit_target;
    std::vector<RenamePair> cli_renames;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--root" && sub != "schema" && i + 1 < argc) root = argv[++i];
        else if (a == "--stdin-files" && (sub == "show" || sub == "list" || sub == "check" || sub == "apply"))
            stdin_files = true;
        else if (a == "--edit" && sub == "check" && i + 1 < argc) edit_target = argv[++i];
        else if (a == "--edits" && sub == "apply") edits_only = true;
        else if (a == "--rename" && (sub == "apply" || sub == "check") && i + 1 < argc) {
            const std::string pair = argv[++i];
            const auto eq = pair.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 >= pair.size())
                return bad_usage(command, "--rename " + pair + ": it takes <old>=<new>");
            cli_renames.push_back({pair.substr(0, eq), pair.substr(eq + 1)});
        } else if (!a.empty() && a[0] != '-' && (sub == "show" || sub == "apply") && target.empty()) target = a;
        else return bad_argument(command, a);
    }
    if (sub == "schema") {
        std::printf("%s%s", json ? schema_json().c_str() : schema_text().c_str(), json ? "\n" : "");
        return 0;
    }
    if (sub == "list") return spec_list(json, stdin_files, root);
    if ((sub == "show" || sub == "apply") && target.empty())
        return bad_usage(command, "name the file: <file>[#<name>]");
    if (sub == "show") return spec_show(target, json, stdin_files, root);
    if (sub == "apply") return spec_apply(target, json, stdin_files, edits_only, cli_renames, root);
    const std::string text(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>{});
    BlockRequest block;
    StructRequest structure;
    bool is_block = false;
    SpecResult out;
    bool ok = false;
    std::map<std::string, std::string> unsaved;
    std::vector<RenamePair> renames = cli_renames;
    const std::string resolved_root = root.empty() ? project_root_from(fs::current_path()) : project_root_from(root);
    if (stdin_files) {
        std::string why;
        if (const auto env = parse_json(text, &why); !env) {
            out.problem = "--stdin-files: not JSON: " + why;
        } else if (!has(*env, "spec") || !has(*env, "files")) {
            out.problem = "--stdin-files reads {\"spec\": {...}, \"files\": {<path>: <text>}}";
        } else if (!read_files_map(member(*env, "files"), resolved_root, unsaved, why)) {
            out.problem = "--stdin-files: " + why;
        } else {
            for (const auto& rn : list_of(*env, "renames"))
                if (member(rn, "from").is_string() && member(rn, "to").is_string())
                    renames.push_back({need_str(rn, "from"), need_str(rn, "to")});
            block.unsaved_files = structure.unsaved_files = unsaved;
            ok = read_spec_node(member(*env, "spec"), block, structure, is_block, out);
        }
    } else {
        ok = read_spec(text, block, structure, is_block, out);
    }

    const bool has_edit = !edit_target.empty();
    Shown old_shown;
    EditPlan edit_plan;
    std::string edit_file_text;
    if (has_edit && ok) {
        std::string rel_file, why;
        if (!load_edit_target(resolved_root, edit_target, unsaved, old_shown, rel_file, edit_file_text, why)) {
            ok = false;
            out.path = "/file";
            out.problem = why;
            edit_plan.level = "refused";
        } else {
            edit_in_place(old_shown, rel_file, block, structure);
        }
    }
    if (ok) {
        block.root = structure.root = root;
        ok = (is_block ? scaffold_block(block, false, out) : scaffold_struct_request(structure, false, out)) == 0;
    }
    const std::string pkg = package_name(resolved_root);
    if (has_edit && ok) {
        const SpecView new_view = is_block ? block_view(block, out) : struct_view(structure, out, pkg);
        bool is_noop = false;
        classify_edit(old_shown, edit_file_text, new_view, renames, edit_plan, is_noop);
        if (edit_plan.level == "refused") ok = false;
    }
    if (json) {
        // The first error, or what may not build (warnings)
        std::vector<std::string> problems;
        if (!ok && !out.problem.empty())
            problems.push_back("{\"severity\":\"error\",\"path\":" + json_string(out.path) +
                               ",\"message\":" + json_string(out.problem) + "}");
        for (const auto& p : edit_plan.problems)
            problems.push_back("{\"severity\":" + json_string(p.severity) + ",\"path\":" + json_string(p.path) +
                               ",\"message\":" + json_string(p.message) + "}");
        for (const auto& [path, message] :
             (ok || edit_plan.level == "refused") ? out.warnings : decltype(out.warnings){})
            problems.push_back("{\"severity\":\"warning\",\"path\":" + json_string(path) +
                               ",\"message\":" + json_string(message) + "}");
        const bool partial = !ok && is_block && block.handlers_resolved;  // the handler matrix, to mend it in
        const bool emit_spec = ok || partial || (has_edit && edit_plan.level == "refused" && out.problem.empty());
        std::string extra;
        if (has_edit) {
            extra = ",\"level\":" + json_string(edit_plan.level) + ",\"todo\":" + todos_json(edit_plan.todo);
        }
        std::printf(
            "{\"fw_spec_check\":1,\"problems\":[%s],\"spec\":%s,\"derived\":%s%s}\n", joined(problems, ",").c_str(),
            !emit_spec ? "null"
                       : spec_json(is_block ? block_view(block, out) : struct_view(structure, out, pkg)).c_str(),
            !emit_spec ? "null" : derived_json(block, is_block, out).c_str(), extra.c_str());
    } else if (ok) {
        for (const auto& [path, message] : out.warnings)
            std::fprintf(stderr, "fw spec check: %s: warning: %s\n", path.c_str(), message.c_str());
        if (has_edit) std::printf("fw spec check: %s (%s)\n", out.file.c_str(), edit_plan.level.c_str());
        else std::printf("fw spec check: it writes %s\n", out.file.c_str());
    } else {
        if (!out.problem.empty())
            std::fprintf(stderr, "fw spec check: %s: %s\n", out.path.empty() ? "/" : out.path.c_str(),
                         out.problem.c_str());
        for (const auto& p : edit_plan.problems)
            std::fprintf(stderr, "fw spec check: %s: %s\n", p.path.empty() ? "/" : p.path.c_str(), p.message.c_str());
    }
    return ok ? 0 : 1;
}

// ---- A .msg's grammar: rosidl's ----
namespace {
const std::vector<std::string> kMsgPrimitives = {"bool",   "byte",  "char",   "float32", "float64",
                                                 "int8",   "uint8", "int16",  "uint16",  "int32",
                                                 "uint32", "int64", "uint64", "string",  "wstring"};
bool lower_word(const std::string& s) {
    return !s.empty() && s[0] >= 'a' && s[0] <= 'z' && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}
}  // namespace

bool msg_name(const std::string& n) {
    return !n.empty() && n[0] >= 'A' && n[0] <= 'Z' &&
           std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isalnum(c); });
}
bool msg_field_name(const std::string& n) {
    return lower_word(n) && n.find("__") == std::string::npos && n.back() != '_';
}
bool msg_constant_name(const std::string& n) {
    return !n.empty() && n[0] >= 'A' && n[0] <= 'Z' && n.find("__") == std::string::npos && n.back() != '_' &&
           std::all_of(n.begin(), n.end(),
                       [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; });
}
bool msg_field_type(const std::string& type, const std::string& own, std::string& package, std::string& why) {
    package.clear();
    why = fmt(
        "'%s' is not a .msg field's type: bool .. uint64, string, string<=N, <Name> of this package or <package>/<Name>, "
        "then [], [N] or [<=N]",
        type.c_str());
    std::string base = type;
    if (!base.empty() && base.back() == ']') {  // a list: [], [N], [<=N]
        const auto open = base.rfind('[');
        if (open == std::string::npos) return false;
        std::string n = base.substr(open + 1, base.size() - open - 2);
        const bool bounded = n.rfind("<=", 0) == 0;
        if (bounded) n = n.substr(2);
        if ((bounded || !n.empty()) && (!digits_only(n) || n[0] == '0' || n.size() > 9)) return false;
        base = base.substr(0, open);
    }
    for (const char* s : {"string<=", "wstring<="})
        if (base.rfind(s, 0) == 0) {
            const std::string n = base.substr(std::strlen(s));
            if (!digits_only(n) || n[0] == '0' || n.size() > 9) return false;
            base = base.substr(0, std::strlen(s) - 2);
        }
    if (std::find(kMsgPrimitives.begin(), kMsgPrimitives.end(), base) != kMsgPrimitives.end()) return true;
    const auto slash = base.find('/');
    const std::string pkg = slash == std::string::npos ? "" : base.substr(0, slash),
                      name = slash == std::string::npos ? base : base.substr(slash + 1);
    if ((slash != std::string::npos && !lower_word(pkg)) || !msg_name(name)) return false;
    if (pkg != own) package = pkg;
    return true;
}
std::string msg_constant_value(const std::string& type, const std::string& v, bool quoted, std::string& why) {
    if (type == "string" || type == "wstring") {
        if (!quoted ||
            std::any_of(v.begin(), v.end(), [](unsigned char c) { return c < 0x20 || c == '"' || c == '\\'; })) {
            why = "a string constant's value is a string, one line without \" or \\";
            return {};
        }
        return "\"" + v + "\"";
    }
    if (type == "bool") {
        if (!quoted && (v == "true" || v == "false")) return v;
        why = "a bool constant is true or false";
        return {};
    }
    if (type == "float32" || type == "float64") {
        if (!quoted && json_number(v)) return v;
        why = fmt("a %s constant's value is a number", type.c_str());
        return {};
    }
    const bool integer = type == "byte" || type == "char" ||
                         (type.find("int") != std::string::npos &&
                          std::find(kMsgPrimitives.begin(), kMsgPrimitives.end(), type) != kMsgPrimitives.end());
    if (!integer) {
        why = fmt("type: a constant's type is bool, byte, char, a number or string, and %s is none", type.c_str());
        return {};
    }
    std::string lit = quoted ? "" : integer_literal(type == "byte" || type == "char" ? "uint8" : type, v, why);
    if (quoted) why = fmt("a %s constant's value is a whole number", type.c_str());
    if (!lit.empty() && lit.back() == 'u') lit.pop_back();  // integer_literal's C++ suffix
    return lit;
}
}  // namespace fw_cli
