// fw scaffold: the command, for a block (algorithm, driver, device, bt_*), and what the scaffolders share. The checks
// and the writing are scaffold_block.cpp's, the C++ text block_text.cpp's.
//
//   fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
//               [--input <port>[=<type>][:trigger|latest|sync]]... [--output <port>[=<type>][:device]]...
//               [--inout <port>[=<type>]]... [--resource <port>[=<type>][:read|write]]...
//               [--period <n>ns|us|ms|s] [--emergency <port>[=<type>]] [--watchdog <port>=<n>ns|us|ms|s]...
//               [--class] [--root <project>]
//       A block's source file with its registration, under algorithms/<name>/ or drivers/<name>/; a file that
//       exists stays as it is. What it cannot know is written so that it does not compile; with every type known (fw
//       types: a header of this project's own types) and every role given, it compiles as it is.
//       An input not given its role triggers when it is the only one or in a class. --period is an algorithm's
//       PERIOD when no input starts it, a class's ON_PERIOD, or a driver's loop. --class writes an algorithm as a
//       class: a handler per trigger input, one for the sync group and one for --period, each using every latest
//       input and resource. The bt_ kinds are BT leaves: --input is latest, --inout is fw::InOut; a stateful
//       action is always a class. An algorithm with an :device output writes a device (an actuator): it is a
//       class with an ON handler per trigger input, --emergency its ON_EMERGENCY, --watchdog a command port's
//       WATCHDOG, and a SAFE_STOP that EMITS its :device outputs (the stop values). A device (devices/<name>/)
//       is a class: --output what it reads (ON_READ), each trigger --input what it writes (ON), :latest inputs its
//       parameters (ON_CONFIGURE opens it with them, ON_CLEANUP closes it); --period how often it reads alone.
#include "spec.hpp"

namespace fw_cli {
bool is_identifier(const std::string& s) {
    if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0]))) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

// The file rosidl generates for a message: PoseStamped -> pose_stamped, TFMessage -> tf_message
std::string message_header(const std::string& name) {
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (std::isupper(c) && i > 0) {
            const auto before = static_cast<unsigned char>(name[i - 1]);
            const bool word_ends = std::isupper(before) && i + 1 < name.size() &&
                                   std::islower(static_cast<unsigned char>(name[i + 1]));
            if (std::islower(before) || std::isdigit(before) || word_ends) out += '_';
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

const std::vector<FwMessages>& fw_messages() {
    static const std::vector<FwMessages> table = {
#include "builtin_types.inc"
    };
    return table;
}

const std::vector<FwOwnType>& fw_own_types() {
    static const std::vector<FwOwnType> table = {
        {"fw/bool", "bool", "", ""},
        {"fw/int32", "std::int32_t", "", ""},
        {"fw/int64", "std::int64_t", "", ""},
        {"fw/float32", "float", "", ""},
        {"fw/float64", "double", "", ""},
        {"fw/string", "std::string", "", ""},
        {"fw/TfBuffer", "fw::TfBuffer", "fw/ros/tf.hpp", "fw::tf"},  // what the built-in tf_buffer gives
    };
    return table;
}

// --period: a whole number and its unit, as a std::chrono expression; empty when it is not one
std::string chrono_period(const std::string& v) {
    static const std::vector<std::pair<std::string, std::string>> units = {
        {"ns", "nanoseconds"}, {"us", "microseconds"}, {"ms", "milliseconds"}, {"s", "seconds"}};
    for (const auto& [unit, name] : units) {
        if (v.size() <= unit.size() || !ends_with(v, unit)) continue;
        const std::string n = v.substr(0, v.size() - unit.size());
        if (!std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); })) continue;
        if (n.size() > 12 || std::stoll(n) == 0) return {};
        return "std::chrono::" + name + "(" + std::to_string(std::stoll(n)) + ")";
    }
    return {};
}

int scaffold(int argc, char** argv) {
    // --spec: what to make is a spec's (fw_spec 1.0), which names its kind itself
    for (int i = 0; i < argc; ++i)
        if (std::strcmp(argv[i], "--spec") == 0) return scaffold_spec(argc, argv);
    for (int i = 0; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--kind") == 0 &&
            (std::strcmp(argv[i + 1], "params") == 0 || std::strcmp(argv[i + 1], "type") == 0 ||
             std::strcmp(argv[i + 1], "hardware") == 0))
            return scaffold_struct(argc, argv);
        else if (std::strcmp(argv[i], "--kind") == 0 && std::strcmp(argv[i + 1], "adapter") == 0)
            return scaffold_adapter(argc, argv);
    BlockRequest r;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        std::vector<ScaffoldPort>* ports = a == "--input"       ? &r.inputs
                                           : a == "--output"    ? &r.outputs
                                           : a == "--resource"  ? &r.resources
                                           : a == "--inout"     ? &r.inouts
                                           : a == "--emergency" ? &r.emergencies
                                                                : nullptr;
        if (ports && i + 1 < argc) {
            // <port>[=<type>][:<role>]: neither a port's name nor a type ID has a ':'; a C++ name's '::' is not a role
            const std::string v = argv[++i];
            auto colon = v.rfind(':');
            if (colon != std::string::npos && colon > 0 && v[colon - 1] == ':') colon = std::string::npos;
            const std::string head = v.substr(0, colon);
            const auto eq = head.find('=');
            ScaffoldPort port = scaffold_port(head.substr(0, eq), eq == std::string::npos ? "" : head.substr(eq + 1),
                                              colon == std::string::npos ? "" : v.substr(colon + 1), "");
            if (!is_identifier(port.name)) {
                std::fprintf(
                    stderr,
                    "fw scaffold: '%s' cannot be a port's name: letters, digits and _, not starting with a digit\n",
                    port.name.c_str());
                return 1;
            }
            const bool role_ok = colon == std::string::npos ||
                                 (ports == &r.inputs &&
                                  (port.role == "trigger" || port.role == "latest" || port.role == "sync")) ||
                                 (ports == &r.outputs && port.role == "device") ||
                                 (ports == &r.resources && (port.role == "read" || port.role == "write"));
            if (!role_ok) {
                std::fprintf(stderr, "fw scaffold: '%s' of %s: %s\n", port.role.c_str(), port.name.c_str(),
                             ports == &r.inputs      ? "an input is trigger, latest or sync"
                             : ports == &r.resources ? "a resource is read or write"
                             : ports == &r.outputs
                                 ? "an output is :device when it writes a device, else it says nothing"
                                 : "only an input, an output or a resource says how it is used");
                return 1;
            }
            // Unique within the block, whatever their kind (register.hpp checks it too, in a harder message)
            for (const auto* list : {&r.inputs, &r.outputs, &r.resources, &r.inouts, &r.emergencies})
                if (std::any_of(list->begin(), list->end(),
                                [&](const ScaffoldPort& p) { return p.name == port.name; })) {
                    std::fprintf(stderr,
                                 "fw scaffold: port '%s' is given twice: a block's ports have names of their own\n",
                                 port.name.c_str());
                    return 1;
                }
            ports->push_back(std::move(port));
        } else if (a == "--watchdog" && i + 1 < argc) {  // <port>=<duration>: of an algorithm that writes a device
            const std::string v = argv[++i];
            const auto eq = v.find('=');
            if (eq == std::string::npos || eq == 0) {
                std::fprintf(stderr, "fw scaffold: --watchdog %s: give the command port and its time, as cmd=200ms\n",
                             v.c_str());
                return 1;
            }
            r.watchdogs.push_back({v.substr(0, eq), v.substr(eq + 1), ""});
        } else if (a == "--kind" && i + 1 < argc) {
            r.kind = argv[++i];
        } else if (a == "--root" && i + 1 < argc) {
            r.root = argv[++i];
        } else if (a == "--period" && i + 1 < argc) {
            r.period_arg = argv[++i];
        } else if (a == "--class") {
            r.as_class = true;
        } else if (!a.empty() && a[0] != '-' && r.name.empty()) {
            r.name = a;
        } else {
            return bad_argument("scaffold", a);
        }
    }
    if (r.name.empty()) return bad_usage("scaffold", "name what to make");
    if (r.kind != "algorithm" && r.kind != "driver" && r.kind != "device" && !is_bt_kind(r.kind))
        return bad_usage("scaffold", r.kind.empty() ? "give its --kind" : "there is no kind '" + r.kind + "'");
    SpecResult out;
    return scaffold_block(r, true, out);
}

// ---- What the scaffolders of blocks and of structs share ----
bool unlisted_message(const std::string& id, const std::set<std::string>& listed, const std::string& root) {
    const auto first = id.find('/'), last = id.rfind('/');
    if (first == std::string::npos || last == first || id.substr(first + 1, last - first - 1) != "msg" ||
        listed.count(id))
        return false;
    std::error_code ec;
    return !(id.substr(0, first) == package_name(root) &&
             fs::exists(fs::path(root) / "msg" / (id.substr(last + 1) + ".msg"), ec));
}

void print_warnings(const SpecResult& out, bool from_spec) {
    for (const auto& [path, message] : out.warnings)
        if (from_spec && !path.empty())
            std::fprintf(stderr, "fw scaffold: %s: warning: %s\n", path.c_str(), message.c_str());
        else std::fprintf(stderr, "fw scaffold: warning: %s\n", message.c_str());
}

bool refuse(bool from_spec, bool write, SpecResult& out, const std::string& path, const std::string& flag,
            const std::string& message) {
    if (!from_spec) {
        std::fprintf(stderr, "fw scaffold: %s\n", flag.c_str());
        return false;
    }
    out.path = path;
    out.problem = message.empty() ? flag : message;
    if (write) std::fprintf(stderr, "fw scaffold: %s: %s\n", path.empty() ? "/" : path.c_str(), out.problem.c_str());
    return false;
}

bool write_new_file(const std::string& root, const std::string& rel, const std::string& text, bool quiet) {
    const fs::path file = fs::path(root) / rel;
    if (const auto why = write_text(file, text); !why.empty()) {
        std::fprintf(stderr, "fw scaffold: %s\n", why.c_str());
        return false;
    }
    if (!quiet) std::printf("fw scaffold: wrote %s\n", file.string().c_str());
    return true;
}

void print_needs(const BuildNeeds& needs) {
    for (const auto& a : needs.added) std::printf("fw scaffold: %s\n", a.c_str());
    for (const auto& l : needs.left) std::printf("fw scaffold: %s\n", l.c_str());
}
}  // namespace fw_cli
