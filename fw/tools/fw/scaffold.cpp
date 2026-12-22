// fw scaffold of a block (algorithm, driver, device, bt_*): the file's text and the command.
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
// ---- fw scaffold: a block's source file, with the one copy of its template here as fw new's is ----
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
namespace {
// A resource's parameter and how it is used, as given; not given, they do not compile
std::string resource_param(const ScaffoldPort& r, const std::string& t) {
    // A fw::File takes no lock: its handle, read_write or read; a read that does not wait may have no value
    if (r.type == "fw/File") return (r.role == "read_write" ? "fw::File& " : "const fw::File& ") + r.name;
    if (r.nonblocking) return "fw::Optional<fw::Read<" + t + ">> " + r.name;
    return (r.role == "read"    ? "fw::Read<"
            : r.role == "write" ? "fw::Write<"
                                : "TODO_Read_or_Write<") +
           t + "> " + r.name;
}
// A port's options in its tuple, as given (ports.md): an input's QUEUE, MAX_WAIT and INIT, an
// output's STREAM, a read resource's NONBLOCKING. Flags give none.
std::string port_options(const ScaffoldPort& p) {
    std::string s;
    if (!p.queue_depth.empty()) s += ", QUEUE(" + p.queue_depth + ", " + p.queue_policy + ")";
    if (!p.max_wait.empty()) s += ", MAX_WAIT(" + p.max_wait + ")";
    if (!p.init.empty()) s += ", INIT(" + p.init + ")";
    if (!p.stream.empty()) s += ", STREAM(" + p.stream + ")";
    if (p.nonblocking) s += ", NONBLOCKING";
    if (p.coalesce) s += ", COALESCE";  // a filesystem plugin's write port's, its output's
    if (p.guaranteed) s += ", GUARANTEED";
    return s;
}
std::string resource_use(const ScaffoldPort& r) { return r.role.empty() ? "TODO_read_or_write" : r.role; }

// The file's first lines: it says that it stops the build only when it does
std::string scaffold_heading(const std::string& name, const std::string& rest) {
    return "// " + name + ": written by fw scaffold." +
           (rest.find("TODO_") != std::string::npos ? " Each TODO_ name stops the build until it is replaced." : "") +
           "\n";
}

std::string ros_needs(const ScaffoldTypes& types) {
    if (types.ros_packages.empty() && types.fw_packages.empty() && !types.ros) return {};
    if (types.ros_packages.empty() && types.fw_packages.empty())
        return "// CMakeLists.txt needs fw_add_blocks(LIBRARIES fw::ros).\n";
    std::vector<std::string> all_pkgs = types.ros_packages;
    for (const auto& [p, _] : types.fw_packages)
        if (std::find(all_pkgs.begin(), all_pkgs.end(), p) == all_pkgs.end()) all_pkgs.push_back(p);
    std::string vars;
    if (types.ros || !types.ros_packages.empty()) vars += " fw::ros";
    if (types.image) vars += " fw::image";
    for (const auto& p : types.ros_packages) vars += " ${" + p + "_TARGETS}";
    for (const auto& [_, target] : types.fw_packages) vars += " " + target;
    return "// CMakeLists.txt needs find_package() of " + joined(all_pkgs, ", ") + " and fw_add_blocks(LIBRARIES" +
           vars + ");\n// package.xml needs its <depend>.\n";
}

bool is_lifecycle(const std::string& kind) {
    return kind == "configure" || kind == "activate" || kind == "deactivate" || kind == "cleanup";
}
// The clause of a handler that takes only its method and options
std::string clause_of(const std::string& kind) {
    return kind == "eos"            ? "ON_EOS"
           : kind == "configure"    ? "ON_CONFIGURE"
           : kind == "activate"     ? "ON_ACTIVATE"
           : kind == "deactivate"   ? "ON_DEACTIVATE"
           : kind == "cleanup"      ? "ON_CLEANUP"
           : kind == "tick"         ? "ON_TICK"
           : kind == "start"        ? "ON_START"
           : kind == "running"      ? "ON_RUNNING"
           : kind == "file_changed" ? "ON_FILE_CHANGED"
                                    : "ON_HALTED";
}
// What a new handler of the end of the data or of the lifecycle is for
std::string lifecycle_todo(const std::string& kind) {
    return kind == "eos" ? "the end of the data: what to send last (live sources never end; a stop is deactivate)"
           : kind == "configure"  ? "once, before the data flows: load, open, allocate"
           : kind == "activate"   ? "before each start: reset the state"
           : kind == "deactivate" ? "when it stops"
                                  : "last: release what configure took";
}
// A C++ expression a block's file uses std::chrono for: it includes <chrono>
bool chrono_in(const std::string& s) { return s.find("std::chrono") != std::string::npos; }
bool any_chrono(const BlockRequest& r) {
    for (const auto* list : {&r.inputs, &r.emergencies})
        for (const auto& p : *list)
            if (chrono_in(p.max_wait)) return true;
    if (chrono_in(r.options.sync_slop) || chrono_in(r.options.max_wait)) return true;
    for (const auto& c : r.calls)
        if (chrono_in(c.timeout)) return true;
    return std::any_of(r.handlers.begin(), r.handlers.end(), [](const ViewHandler& h) {
        return chrono_in(h.period) || chrono_in(h.timeout) || chrono_in(h.max_wait);
    });
}

// A handler's parameters and its clause's options, from the ports it names: a latest input is const T& or
// fw::Optional<const T&>, an inout port fw::InOut<T>&, a resource as resource_param; an output fw::Optional<T>&, or
// T& when it is written whatever the handler does (a BT leaf's tick)
struct Ports {
    const BlockRequest& r;
    ScaffoldTypes& types;
    std::vector<std::pair<std::string, std::string>>& signatures;

    // A function's or member function's signature as written, kept for fw spec check's derived signatures
    std::string signature(const std::string& ret, const std::string& fn, const std::vector<std::string>& params) {
        std::string s = ret + " " + fn + "(" + joined(params, ", ") + ")";
        signatures.push_back({fn, s});
        return s;
    }

    static const ScaffoldPort* find(const std::vector<ScaffoldPort>& list, const std::string& name) {
        for (const auto& p : list)
            if (p.name == name) return &p;
        return nullptr;
    }
    static const CallPort* find_call(const std::vector<CallPort>& list, const std::string& name) {
        for (const auto& c : list)
            if (c.name == name) return &c;
        return nullptr;
    }
    // A handler that uses a call port calls it: fw::Context& comes first
    bool calls(const ViewHandler& h) const {
        return std::any_of(h.uses.begin(), h.uses.end(),
                           [&](const ViewUse& u) { return find_call(r.calls, u.port) != nullptr; });
    }
    const ScaffoldPort& input(const std::string& name) const {  // a trigger, sync or emergency input
        const ScaffoldPort* p = find(r.inputs, name);
        return p ? *p : *find(r.emergencies, name);
    }
    std::string input_param(const ScaffoldPort& i, bool optional) {
        const std::string t = types.spelled(i.type, i.cpp);
        return optional ? "fw::Optional<const " + t + "&> " + i.name : "const " + t + "& " + i.name;
    }
    std::vector<std::string> uses(const ViewHandler& h) {
        std::vector<std::string> out;
        for (const auto& u : h.uses) {
            if (find_call(r.calls, u.port)) continue;  // a call port is a permission, not a parameter
            if (const auto* x = find(r.resources, u.port))
                out.push_back(resource_param(*x, types.spelled(x->type, x->cpp)));
            else if (const auto* io = find(r.inouts, u.port))
                out.push_back("fw::InOut<" + types.spelled(io->type, io->cpp) + ">& " + io->name);
            else if (const auto* in = find(r.inputs, u.port)) out.push_back(input_param(*in, u.optional));
        }
        return out;
    }
    std::vector<std::string> emits(const std::vector<std::string>& names, bool plain) {
        std::vector<std::string> out;
        for (const auto& n : names) {
            const std::string t = types.spelled(find(r.outputs, n)->type, find(r.outputs, n)->cpp);
            out.push_back(plain ? t + "& " + n : "fw::Optional<" + t + ">& " + n);
        }
        return out;
    }
    // Its trigger's parameters, then USES, then EMITS
    std::vector<std::string> params(std::vector<std::string> first, const ViewHandler& h,
                                    const std::vector<std::string>& sent, bool plain) {
        if (calls(h)) first.insert(first.begin(), "fw::Context& ctx");
        const auto u = uses(h), e = emits(sent, plain);
        first.insert(first.end(), u.begin(), u.end());
        first.insert(first.end(), e.begin(), e.end());
        return first;
    }
    // After the method: catchup, USES, EMITS, MAX_WAIT
    static std::string options(const ViewHandler& h, const std::vector<std::string>& sent) {
        std::string s;
        if (h.catchup) s += ", catchup";
        std::vector<std::string> u, e;
        for (const auto& x : h.uses) u.push_back("\"" + x.port + "\"");
        for (const auto& x : sent) e.push_back("\"" + x + "\"");
        if (!u.empty()) s += ", USES(" + joined(u, ", ") + ")";
        if (!e.empty()) s += ", EMITS(" + joined(e, ", ") + ")";
        if (!h.max_wait.empty()) s += ", MAX_WAIT(" + h.max_wait + ")";
        return s;
    }
    // A reply or a serve handler: its method and its clause, CALLS or SERVES
    void service(const ViewHandler& h, std::string& body, std::vector<std::string>& clauses) {
        const bool reply = h.kind == "reply";
        const CallPort& c = *find_call(reply ? r.calls : r.serves, reply ? h.call : h.serve);
        const std::string srv = types.srv_spelled(c.srv, c.srv_cpp);
        std::string tuple = "(\"" + c.name + "\", " + srv;
        if (!c.max_inflight.empty()) tuple += ", MAX_INFLIGHT(" + c.max_inflight + ")";
        if (!c.timeout.empty()) tuple += ", TIMEOUT(" + c.timeout + ")";
        tuple += ")";
        const std::vector<std::string> first = reply ? std::vector<std::string>{"const fw::Reply<" + srv + ">& reply"}
                                                     : std::vector<std::string>{"const " + srv + "::Request& request",
                                                                                "fw::Responder<" + srv + "> responder"};
        body += "    " + signature("void", h.method, params(first, h, h.emits, false)) + " {\n        // TODO: " +
                (reply ? "the reply: reply.ok() and reply.response(), or reply.status() and reply.error()"
                       : "answer with responder.reply(...) or responder.fail(\"why\"), now or later (keep responder)") +
                "\n    }\n";
        clauses.push_back(std::string(reply ? "CALLS(" : "SERVES(") + tuple + ", &" + r.name + "::" + h.method +
                          options(h, h.emits) + ")");
    }
    // OPTIONS(...), last
    static void block_options(const SpecOptions& o, std::vector<std::string>& clauses) {
        std::vector<std::string> said;
        if (!o.threads.empty()) said.push_back("THREADS(" + o.threads + ")");
        if (o.reentrant) said.push_back("FW_REENTRANT");
        if (o.restart_process) said.push_back("RESTART_PROCESS");
        if (o.sync_exact) said.push_back("SYNC_EXACT");
        if (!o.sync_slop.empty()) said.push_back("SYNC_SLOP(" + o.sync_slop + ")");
        if (!o.max_wait.empty()) said.push_back("MAX_WAIT(" + o.max_wait + ")");
        if (!said.empty()) clauses.push_back("OPTIONS(" + joined(said, ", ") + ")");
    }
    // A handler of the end of the data or of the lifecycle: its method and its clause
    void lifecycle(const ViewHandler& h, std::string& body, std::vector<std::string>& clauses) {
        body += "    " + signature("void", h.method, params({}, h, h.emits, false)) +
                " {\n        // TODO: " + lifecycle_todo(h.kind) + "\n    }\n";
        clauses.push_back(clause_of(h.kind) + "(&" + r.name + "::" + h.method + options(h, h.emits) + ")");
    }
};

// An algorithm or a driver. period: a std::chrono expression (--period), empty when not given. A class has the
// handlers r.handlers holds; operator() is the one of a class with one start source.
std::string scaffold_text(const BlockRequest& r, bool driver, const std::string& period, ScaffoldTypes& types,
                          SpecResult& result) {
    const std::string& name = r.name;
    const auto& inputs = r.inputs;
    const auto& outputs = r.outputs;
    const auto& resources = r.resources;
    std::vector<std::string> clauses, outs;
    for (const auto& i : inputs) types.spelled(i.type, i.cpp);  // the headers in the order of the ports, inputs first
    for (const auto& o : outputs)
        outs.push_back("(\"" + o.name + "\", " + types.spelled(o.type, o.cpp) + port_options(o) + ")");
    std::string body;
    bool chrono = driver || !period.empty() || any_chrono(r);
    Ports ports{r, types, result.signatures};
    if (driver) {
        if (!inputs.empty()) clauses.push_back("PARAMS(" + types.spelled(inputs[0].type, inputs[0].cpp) + ")");
        clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        std::string params = inputs.empty() ? ""
                                            : "    // Its parameters: ctx.params<" +
                                                  types.spelled(inputs[0].type, inputs[0].cpp) + ">()\n";
        std::string send;
        for (const auto& o : outputs) send += "    // ctx.emit(\"" + o.name + "\", value, stamp);\n";
        body = ports.signature("void", name, {"fw::DriverContext& ctx"}) + " {\n" + params + send +
               "    while (ctx.sleep_period(" + (period.empty() ? "std::chrono::milliseconds(100)" : period) +
               ")) {\n        // TODO: read the source and send what it gives\n    }\n}\n";
    } else if (r.as_class && !r.call_operator) {
        // Every trigger input has its own handler, a sync group one, the period one (or the spec's handlers). Which
        // handler sends what is the block's design, so each may send every output, as an Optional: a handler left as
        // it is sends nothing rather than a default-constructed value. Latest inputs and resources are used by every
        // handler.
        std::vector<std::string> ins, res;
        for (const auto& i : inputs) {
            const std::string t = types.spelled(i.type, i.cpp);
            if (i.role == "latest") ins.push_back("(\"" + i.name + "\", " + t + ", latest" + port_options(i) + ")");
        }
        for (const auto& x : resources)
            res.push_back("(\"" + x.name + "\", " + types.spelled(x.type, x.cpp) + ", " + resource_use(x) +
                          port_options(x) + ")");
        for (const auto* list : {&r.calls, &r.serves})
            for (const auto& c : *list) types.srv_spelled(c.srv, c.srv_cpp);  // its headers after the ports'
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        body =
            "class " + name +
            " {\n  public:\n"
            "    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.\n"
            "    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.\n";
        for (const auto& h : r.handlers) {
            const std::string fn = "&" + name + "::" + h.method;
            std::vector<std::string> first;
            std::string todo = "the handler's work";
            if (h.kind == "data") {
                const ScaffoldPort& i = ports.input(h.triggers[0]);
                const std::string t = types.spelled(i.type, i.cpp);
                first.push_back("const " + t + "& " + i.name);
                clauses.push_back("ON((\"" + i.name + "\", " + t + ", trigger" + port_options(i) + "), " + fn +
                                  Ports::options(h, h.emits) + ")");
            } else if (h.kind == "sync" || h.kind == "sync_timeout") {
                std::vector<std::string> group;
                for (const auto& s : h.triggers) {
                    const ScaffoldPort& i = ports.input(s);
                    first.push_back(ports.input_param(i, h.kind == "sync_timeout"));  // a port may have nothing
                    group.push_back("(\"" + i.name + "\", " + types.spelled(i.type, i.cpp) + port_options(i) + ")");
                }
                if (h.kind == "sync") {
                    clauses.push_back("ON_SYNC((" + joined(group, ", ") + "), " + fn + Ports::options(h, h.emits) +
                                      ")");
                } else {
                    clauses.push_back("SYNC_TIMEOUT(" + h.timeout + ", " + fn + Ports::options(h, h.emits) + ")");
                    todo = "the group did not pair in time: each port has its value or none";
                }
            } else if (h.kind == "period") {
                clauses.push_back("ON_PERIOD(" + h.period + ", " + fn + Ports::options(h, h.emits) + ")");
            } else if (h.kind == "reply" || h.kind == "serve") {
                ports.service(h, body, clauses);
                continue;
            } else {
                ports.lifecycle(h, body, clauses);
                continue;
            }
            body += "    " + ports.signature("void", h.method, ports.params(first, h, h.emits, false)) +
                    " {\n        // TODO: " + todo + "\n    }\n";
        }
        body += "};\n";
    } else {
        // A function, or operator(): its inputs, resources and outputs in their order
        std::vector<std::string> args, ins, res;
        bool started = false;  // by an input; none (all latest, or no input) is a PERIOD
        for (const auto& i : inputs) {
            // One input can only be what starts it; of several, which ones do is the block's design unless given (in
            // a class each input not given its role triggers)
            const std::string role = !i.role.empty()                           ? i.role
                                     : (inputs.size() == 1 || r.call_operator) ? "trigger"
                                                                               : "TODO_trigger_or_latest";
            if (role != "latest") started = true;
            const std::string t = types.spelled(i.type, i.cpp);
            args.push_back(ports.input_param(i, i.optional));
            ins.push_back("(\"" + i.name + "\", " + t + ", " + role + port_options(i) + ")");
        }
        for (const auto& x : resources) {
            const std::string t = types.spelled(x.type, x.cpp);
            args.push_back(resource_param(x, t));
            res.push_back("(\"" + x.name + "\", " + t + ", " + resource_use(x) + port_options(x) + ")");
        }
        for (const auto& o : outputs) args.push_back(types.spelled(o.type, o.cpp) + "& " + o.name);
        if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
        if (!started)
            clauses.push_back(
                "PERIOD(" +
                (period.empty() ? std::string("TODO_period") : period + (r.period_catchup ? ", catchup" : "")) + ")");
        if (!resources.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
        if (!outputs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
        if (!r.call_operator) {
            body = ports.signature("void", name, args) + " {\n    // TODO: the block's work\n}\n";
        } else {
            body =
                "class " + name +
                " {\n  public:\n"
                "    // One call runs at a time, so members need no lock; they keep their values from one call to the next.\n"
                "    " +
                ports.signature("void", "operator()", args) + " {\n        // TODO: the block's work\n    }\n";
            for (const auto& h : r.handlers) ports.lifecycle(h, body, clauses);
            body += "};\n";
        }
    }
    if (!driver) Ports::block_options(r.options, clauses);
    std::string out = ros_needs(types);
    if (chrono) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    out += std::string(driver       ? "FW_REGISTER_DRIVER("
                       : r.as_class ? "FW_REGISTER_ALGORITHM_CLASS("
                                    : "FW_REGISTER_ALGORITHM(") +
           name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// An algorithm that writes devices (an actuator): a class with an ON handler per trigger input (or operator()
// for its one command), ON_EMERGENCY, WATCHDOG, and SAFE_STOP, which EMITS the :device outputs (the stop values its
// devices are sent). SAFE_STOP takes the latest inputs it uses as Optional (it may come before any value).
std::string actuator_scaffold_text(const BlockRequest& r,
                                   const std::vector<std::pair<std::string, std::string>>& watchdogs,
                                   ScaffoldTypes& types, SpecResult& result) {
    const std::string& name = r.name;
    Ports ports{r, types, result.signatures};
    std::vector<std::string> clauses, ins, res, outs, stop_emits;
    for (const auto& i : r.inputs) {
        const std::string t = types.spelled(i.type, i.cpp);
        if (i.role == "latest" || r.call_operator)
            ins.push_back("(\"" + i.name + "\", " + t + ", " + i.role + port_options(i) + ")");
    }
    for (const auto& x : r.resources)
        res.push_back("(\"" + x.name + "\", " + types.spelled(x.type, x.cpp) + ", " + resource_use(x) +
                      port_options(x) + ")");
    for (const auto& o : r.outputs) {
        outs.push_back("(\"" + o.name + "\", " + types.spelled(o.type, o.cpp) + port_options(o) + ")");
        if (o.role == "device") stop_emits.push_back(o.name);
    }
    for (const auto* list : {&r.calls, &r.serves})
        for (const auto& c : *list) types.srv_spelled(c.srv, c.srv_cpp);
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    if (!outs.empty())
        clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");  // none: a SAFE_STOP that writes no device
    std::string body = "class " + name +
                       " {\n  public:\n"
                       "    // One handler of a block runs at a time, SAFE_STOP included, so members need no lock.\n";
    auto command = [&](const std::string& signature, const std::vector<std::string>& sent) {
        body += "    " + signature +
                " {\n        // TODO: what to send the device for this command (limits, kinematics)\n";
        for (const auto& o : sent) body += "        // " + o + " = ...;\n";
        body += "    }\n";
    };
    if (r.call_operator) {  // its inputs, resources and outputs in their order
        std::vector<std::string> args, sent;
        for (const auto& i : r.inputs) args.push_back(ports.input_param(i, i.optional));
        for (const auto& x : r.resources) args.push_back(resource_param(x, types.spelled(x.type, x.cpp)));
        for (const auto& o : r.outputs) {
            args.push_back(types.spelled(o.type, o.cpp) + "& " + o.name);
            sent.push_back(o.name);
        }
        command(ports.signature("void", "operator()", args), sent);
    }
    for (const auto& h : r.handlers) {
        const std::string fn = "&" + name + "::" + h.method;
        if (h.kind == "data") {
            const ScaffoldPort& c = ports.input(h.triggers[0]);
            const std::string t = types.spelled(c.type, c.cpp);
            command(ports.signature("void", h.method, ports.params({"const " + t + "& " + c.name}, h, h.emits, false)),
                    h.emits);
            clauses.push_back("ON((\"" + c.name + "\", " + t + ", trigger" + port_options(c) + "), " + fn +
                              Ports::options(h, h.emits) + ")");
        } else if (h.kind == "emergency") {
            const ScaffoldPort& e = ports.input(h.triggers[0]);
            const std::string t = types.spelled(e.type, e.cpp);
            body += "    " +
                    ports.signature("bool", h.method, ports.params({"const " + t + "& " + e.name}, h, {}, false)) +
                    " {\n        // TODO: true stops it (SAFE_STOP(emergency)); commands wait for the next activate\n"
                    "        return false;\n    }\n";
            clauses.push_back("ON_EMERGENCY((\"" + e.name + "\", " + t + ", trigger" + port_options(e) + "), " + fn +
                              Ports::options(h, {}) + ")");
        } else if (h.kind == "safe_stop") {
            body +=
                "    // Called whenever commands stop: deactivate, a handler that threw, the watchdog, an emergency, the end of the\n"
                "    // data (why says which), once each time. What it emits is written to the devices at once. It may come before\n"
                "    // any command: make it safe to call at any time.\n"
                "    " +
                ports.signature("void", h.method, ports.params({"fw::StopReason why"}, h, stop_emits, false)) +
                " {\n"
                "        // TODO: the stop values: zero speed, brake\n";
            for (const auto& o : stop_emits) body += "        // " + o + " = ...;\n";
            body += "        (void)why;\n    }\n";
            clauses.push_back("SAFE_STOP(" + fn + Ports::options(h, stop_emits) + ")");
        } else if (h.kind == "reply" || h.kind == "serve") {
            ports.service(h, body, clauses);
        } else {
            ports.lifecycle(h, body, clauses);
        }
    }
    body += "};\n";
    for (const auto& [port, period] : watchdogs) clauses.push_back("WATCHDOG(\"" + port + "\", " + period + ")");
    Ports::block_options(r.options, clauses);
    std::string out = ros_needs(types);
    if (!watchdogs.empty() || any_chrono(r)) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_ALGORITHM_CLASS(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A device: a class; ON_READ emits its outputs (what it reads), an ON handler per trigger input writes it,
// ON_CONFIGURE opens it with its latest inputs (its parameters), ON_CLEANUP closes it. Its methods: the lifecycle,
// then read, then the writes; its clauses in fw's order.
std::string device_scaffold_text(const BlockRequest& r, const std::string& period, ScaffoldTypes& types,
                                 SpecResult& result) {
    const std::string& name = r.name;
    Ports ports{r, types, result.signatures};
    std::vector<std::string> clauses, ins, outs;
    for (const auto& i : r.inputs) {
        const std::string t = types.spelled(i.type, i.cpp);
        if (i.role == "latest") ins.push_back("(\"" + i.name + "\", " + t + ", latest" + port_options(i) + ")");
    }
    for (const auto& o : r.outputs)
        outs.push_back("(\"" + o.name + "\", " + types.spelled(o.type, o.cpp) + port_options(o) + ")");
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    std::string lifecycle, read, writes;
    for (const auto& h : r.handlers) {
        const std::string fn = "&" + name + "::" + h.method;
        std::string voided;
        for (const auto& u : h.uses) voided += "        (void)" + u.port + ";\n";
        if (h.kind == "read") {
            read += "    " + ports.signature("void", h.method, ports.params({"fw::ReadContext& ctx"}, h, {}, false)) +
                    " {\n"
                    "        // TODO: read once and send it; return soon: it is called again next cycle\n";
            for (const auto& o : r.outputs)
                read += "        // ctx.emit(\"" + o.name + "\", value, ctx.now());  // or the reading's own time\n";
            read += "        (void)ctx;\n" + voided + "    }\n";
            clauses.push_back("ON_READ(" + fn + Ports::options(h, {}) + ")");
        } else if (h.kind == "data") {
            const ScaffoldPort& w = ports.input(h.triggers[0]);
            const std::string t = types.spelled(w.type, w.cpp);
            writes += "    " +
                      ports.signature("void", h.method, ports.params({"const " + t + "& " + w.name}, h, {}, false)) +
                      " {\n"
                      "        // TODO: send it to the hardware\n        (void)" +
                      w.name + ";\n" + voided + "    }\n";
            clauses.push_back("ON((\"" + w.name + "\", " + t + ", trigger" + port_options(w) + "), " + fn +
                              Ports::options(h, {}) + ")");
        } else {
            const std::string todo = h.kind == "configure" ? "open the connection; throw if it cannot be"
                                     : h.kind == "cleanup" ? "close the connection"
                                                           : lifecycle_todo(h.kind);
            lifecycle += "    " + ports.signature("void", h.method, ports.params({}, h, {}, false)) +
                         " {\n        // TODO: " + todo + "\n" + voided + "    }\n";
            clauses.push_back(clause_of(h.kind) + "(" + fn + Ports::options(h, {}) + ")");
        }
    }
    const std::string body =
        "class " + name +
        " {\n  public:\n"
        "    // None of a device's calls overlap, so members need no lock. It is the only code that calls the\n"
        "    // hardware; while the graph replays it is not opened at all.\n" +
        lifecycle + read + writes + "};\n";
    if (!period.empty()) clauses.push_back("PERIOD(" + period + (r.period_catchup ? ", catchup" : "") + ")");
    std::string out = ros_needs(types);
    if (!period.empty()) out += "#include <chrono>\n\n";
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_DEVICE(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A BT leaf: action, stateful action or condition. Latest inputs are const T& (FAILURE without a value),
// inout ports fw::InOut<T>&; the stateful handlers send outputs as fw::Optional, so one left empty sends nothing.
std::string bt_scaffold_text(const BlockRequest& r, ScaffoldTypes& types, SpecResult& result) {
    const std::string& name = r.name;
    const std::string& kind = r.kind;
    Ports ports{r, types, result.signatures};
    std::vector<std::string> ins, res, outs, in_args, res_args, out_args;
    for (const auto& i : r.inputs) {
        ins.push_back("(\"" + i.name + "\", " + types.spelled(i.type, i.cpp) + ", latest" + port_options(i) + ")");
        in_args.push_back(ports.input_param(i, i.optional));
    }
    for (const auto& i : r.inouts) {
        const std::string t = types.spelled(i.type, i.cpp);
        ins.push_back("(\"" + i.name + "\", " + t + ", inout" + port_options(i) + ")");
        in_args.push_back("fw::InOut<" + t + ">& " + i.name);
    }
    for (const auto& x : r.resources) {
        const std::string t = types.spelled(x.type, x.cpp);
        res.push_back("(\"" + x.name + "\", " + t + ", " + resource_use(x) + port_options(x) + ")");
        res_args.push_back(resource_param(x, t));
    }
    for (const auto& o : r.outputs) {
        const std::string t = types.spelled(o.type, o.cpp);
        outs.push_back("(\"" + o.name + "\", " + t + port_options(o) + ")");
        out_args.push_back(t + "& " + o.name);
    }
    std::vector<std::string> clauses;
    if (!ins.empty()) clauses.push_back("INPUTS(" + joined(ins, ", ") + ")");
    if (!res.empty()) clauses.push_back("RESOURCES(" + joined(res, ", ") + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    const bool condition = kind == "bt_condition";
    const std::string what = condition ? "the condition" : "the action";
    const bool cls = r.as_class || kind == "bt_stateful";
    std::string body;
    if (cls) {
        body =
            "class " + name + " {\n  public:\n" +
            (kind == "bt_stateful"
                 ? "    // A stateful action: start on the first tick, running on the next ones until it is done, halted\n"
                   "    // when its parent no longer needs it. One handler runs at a time, so members need no lock.\n"
                 : "    // One handler runs at a time, so members need no lock. Outputs are written whatever it returns.\n");
        for (const auto& h : r.handlers) {
            if (is_lifecycle(h.kind)) {
                ports.lifecycle(h, body, clauses);
                continue;
            }
            // A tick's outputs are written whatever it returns; a stateful handler's are Optional
            const std::string sig = ports.signature(h.kind == "halted" ? "void" : "fw::bt::Status", h.method,
                                                    ports.params({}, h, h.emits, h.kind == "tick"));
            if (h.kind == "tick")
                body += "    " + sig + " {\n        // TODO: " + what +
                        "'s work\n        return fw::bt::Status::SUCCESS;\n    }\n";
            else if (h.kind == "start")
                body += "    " + sig +
                        " {\n        // TODO: begin the work\n        return fw::bt::Status::RUNNING;\n    }\n";
            else if (h.kind == "running")
                body +=
                    "    " + sig +
                    " {\n        // TODO: SUCCESS or FAILURE when done, RUNNING until then\n        return fw::bt::Status::SUCCESS;\n    }\n";
            else
                body += "    " + sig +
                        " {\n        // TODO: stop the work (its inputs may have no value here)\n    }\n";
            clauses.push_back(clause_of(h.kind) + "(&" + name + "::" + h.method + Ports::options(h, h.emits) + ")");
        }
        body += "};\n";
    } else {
        std::vector<std::string> args = in_args;
        args.insert(args.end(), res_args.begin(), res_args.end());
        args.insert(args.end(), out_args.begin(), out_args.end());
        body = ports.signature("fw::bt::Status", name, args) +
               " {\n"
               "    // TODO: " +
               what + "'s work" + (outs.empty() ? "" : "; the outputs are written whatever it returns") +
               "\n    return fw::bt::Status::SUCCESS;\n}\n";
    }
    Ports::block_options(r.options, clauses);
    std::string out = "// A BT leaf: it runs in tree files only (graphs/trees/*.tree.yaml).\n" + ros_needs(types);
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\n";
    out += std::string(condition ? (cls ? "FW_REGISTER_BT_CONDITION_CLASS(" : "FW_REGISTER_BT_CONDITION(")
                                 : (cls ? "FW_REGISTER_BT_ACTION_CLASS(" : "FW_REGISTER_BT_ACTION(")) +
           name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// The ROS boundary and an mcap driver: a registration of ports and types, with no code
// of its own but ROS_SERVICE_IN's function for a call that does not end ok. Topics, services and files are the graph's.
std::string boundary_scaffold_text(const BlockRequest& r, ScaffoldTypes& types, SpecResult& result) {
    const std::string& name = r.name;
    const std::string& kind = r.kind;
    Ports ports{r, types, result.signatures};
    types.ros = true;
    std::vector<std::string> said;
    for (const auto& i : r.inputs)
        said.push_back("(\"" + i.name + "\", " + types.spelled(i.type, i.cpp) + ", trigger" + port_options(i) + ")");
    for (const auto& o : r.outputs)
        said.push_back("(\"" + o.name + "\", " + types.spelled(o.type, o.cpp) + port_options(o) + ")");
    const bool service = kind == "ros_service_in" || kind == "ros_service_out";
    std::vector<std::string> args;
    std::string body, about;
    if (service) {
        const std::string srv = types.srv(r.srv);
        args.push_back(srv);
        if (!r.on_error.empty()) {
            args.push_back("&" + r.on_error);
            body =
                "// Answers the outside caller when the call in the graph does not end ok (failed, timeout, busy...): a ROS service\n"
                "// has no channel for errors\n" +
                ports.signature("void", r.on_error,
                                {"fw::CallStatus status", "const std::string& error", srv + "::Response& response"}) +
                " {\n    // TODO: fill the response from the status and the error\n    (void)status;\n    (void)error;\n    (void)response;\n}\n";
        }
        about =
            kind == "ros_service_in"
                ? "// The graph names the outside service and its timeout (service: {name:, timeout:}), and the SERVES it goes to.\n"
                : "// The graph names the outside service (service: {name:}); a CALLS in the graph calls it.\n";
    } else {
        args.push_back(std::string(r.inputs.empty() ? "OUTPUTS(" : "INPUTS(") + joined(said, ", ") + ")");
        about =
            kind == "mcap_driver"
                ? "// It plays an mcap file: the graph names the file and each port's channel (file:, topics:).\n"
            : kind == "ros_input" ? "// Its ports bring ROS topics in: the graph names them (ros: " + name +
                                        ", topics: {<port>: <topic>}).\n"
            : kind == "tf_output"
                ? "// What comes to its ports is published on /tf, or /tf_static for a port the graph marks static.\n"
                : "// What comes to its ports is published on ROS topics: the graph names them (ros: " + name +
                      ", topics: {<port>: <topic>}).\n";
    }
    const std::string macro = kind == "mcap_driver"      ? "FW_REGISTER_MCAP_DRIVER"
                              : kind == "ros_input"      ? "FW_REGISTER_ROS_INPUT"
                              : kind == "tf_output"      ? "FW_REGISTER_TF_OUTPUT"
                              : kind == "ros_output"     ? "FW_REGISTER_ROS_OUTPUT"
                              : kind == "ros_service_in" ? "FW_REGISTER_ROS_SERVICE_IN"
                                                         : "FW_REGISTER_ROS_SERVICE_OUT";
    std::string out = ros_needs(types);
    out += "#include \"fw/fw.hpp\"\n#include \"" +
           std::string(kind == "mcap_driver" ? "fw/ros/mcap_driver.hpp"
                       : service             ? "fw/ros/service.hpp"
                                             : "fw/ros_io.hpp") +
           "\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    if (!body.empty()) out += "\nnamespace {\n" + body + "}  // namespace\n";
    out += "\n" + about + macro + "(" + name;
    for (const auto& a : args) out += ",\n    " + a;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// A filesystem plugin: a class whose handlers take fw::PluginContext& first and no USES or
// EMITS (they send with ctx.emit); its files are <prefix>://<file>, in the project's <prefix>/ folder
std::string plugin_scaffold_text(const BlockRequest& r, ScaffoldTypes& types, SpecResult& result) {
    const std::string& name = r.name;
    Ports ports{r, types, result.signatures};
    std::vector<std::string> clauses{"PREFIX(\"" + r.prefix + "\")"}, outs;
    if (r.one_instance) clauses.push_back("ONE_INSTANCE");
    for (const auto& i : r.inputs) types.spelled(i.type, i.cpp);  // the headers in the order of the ports, inputs first
    for (const auto& o : r.outputs)
        outs.push_back("(\"" + o.name + "\", " + types.spelled(o.type, o.cpp) + port_options(o) + ")");
    for (const auto& s : r.serves) types.srv_spelled(s.srv, s.srv_cpp);
    if (!r.plugin_params.empty() || !r.plugin_params_cpp.empty())
        clauses.push_back("PARAMS(" + types.spelled(r.plugin_params, r.plugin_params_cpp) + ")");
    if (!outs.empty()) clauses.push_back("OUTPUTS(" + joined(outs, ", ") + ")");
    std::string body =
        "class " + name +
        " {\n  public:\n"
        "    // A filesystem plugin: its files are " +
        r.prefix + "://<file>, in the project's " + r.prefix +
        "/ folder. Its\n"
        "    // handlers run one at a time, each with the file's fw::PluginContext: ctx.path(), ctx.emit(), ctx.params<T>().\n";
    for (const auto& h : r.handlers) {
        const std::string fn = "&" + name + "::" + h.method;
        std::vector<std::string> params{"fw::PluginContext& ctx"};
        std::string todo, voided = "        (void)ctx;\n";
        if (h.kind == "data") {
            const ScaffoldPort& w = ports.input(h.triggers[0]);
            const std::string t = types.spelled(w.type, w.cpp);
            params.push_back("const " + t + "& " + w.name);
            todo = "write it to the file (ctx.path()); ctx.wrote(bytes) counts what was written";
            voided += "        (void)" + w.name + ";\n";
            clauses.push_back("ON((\"" + w.name + "\", " + t + ", trigger" + port_options(w) + "), " + fn +
                              Ports::options(h, {}) + ")");
        } else if (h.kind == "serve") {
            const CallPort& c = *Ports::find_call(r.serves, h.serve);
            const std::string srv = types.srv_spelled(c.srv, c.srv_cpp);
            params.push_back("const " + srv + "::Request& request");
            params.push_back("fw::Responder<" + srv + "> responder");
            todo = "answer with responder.reply(...) or responder.fail(\"why\"), now or later (keep responder)";
            voided += "        (void)request;\n        (void)responder;\n";
            clauses.push_back("SERVES((\"" + c.name + "\", " + srv + "), " + fn + Ports::options(h, {}) + ")");
        } else {
            todo = h.kind == "configure"
                       ? (r.outputs.empty() ? "open the file (ctx.path())"
                                            : "read the file (ctx.path()) and send what it holds: ctx.emit(\"" +
                                                  r.outputs[0].name + "\", value)")
                   : h.kind == "file_changed" ? "the file changed: read it again and send it"
                   : h.kind == "eos"          ? "the end of the data: write what is left and close the file"
                                              : lifecycle_todo(h.kind);
            clauses.push_back(clause_of(h.kind) + "(" + fn + ")");
        }
        body += "    " + ports.signature("void", h.method, params) + " {\n        // TODO: " + todo + "\n" + voided +
                "    }\n";
    }
    body += "};\n";
    std::string out = ros_needs(types);
    out += "#include \"fw/fw.hpp\"\n";
    for (const auto& i : types.includes) out += i + "\n";
    out += "\nnamespace {\n" + body + "}  // namespace\n\nFW_REGISTER_FS_PLUGIN(" + name;
    for (const auto& c : clauses) out += ",\n    " + c;
    out += ");\n";
    return scaffold_heading(name, out) + out;
}

// The handlers fw writes for a spec, into r.handlers: each one the spec gives, as given (a
// method it does not name is fw's), and fw's own for each start source none of them takes; a device's open and close
// only when the spec gives no handlers. A class the spec says is a class, with one start source and no handler for
// it, is operator(). In fw's order: what starts it, then the end of the data and the lifecycle. False,
// with where and why, when one cannot be written.
bool resolve_handlers(BlockRequest& r, bool actuator, const std::string& period, std::string& at, std::string& why) {
    auto no = [&](const std::string& path, const std::string& message) {
        at = path;
        why = message;
        return false;
    };
    const std::string& kind = r.kind;
    const bool device = kind == "device", stateful = kind == "bt_stateful";
    const bool bt = stateful || kind == "bt_action" || kind == "bt_condition";
    const auto find = Ports::find;
    // An input's role as fw writes it: one not given triggers a class; a BT leaf's is latest
    auto role = [&](const ScaffoldPort& p) {
        return !p.role.empty() ? p.role : bt ? std::string("latest") : std::string("trigger");
    };
    // The handlers each kind has (register.hpp, device.hpp)
    const bool plugin = kind == "fs_plugin";
    const std::vector<std::string> kinds =
        plugin   ? std::vector<std::string>{"data",     "serve",      "eos",     "configure",
                                            "activate", "deactivate", "cleanup", "file_changed"}
        : device ? std::vector<std::string>{"read", "data", "configure", "activate", "deactivate", "cleanup"}
        : stateful
            ? std::vector<std::string>{"start", "running", "halted", "configure", "activate", "deactivate", "cleanup"}
        : bt       ? std::vector<std::string>{"tick", "configure", "activate", "deactivate", "cleanup"}
        : actuator ? std::vector<std::string>{"data",      "reply",    "serve",      "emergency", "safe_stop",
                                              "configure", "activate", "deactivate", "cleanup"}
                   : std::vector<std::string>{"data", "sync",      "sync_timeout", "period",     "reply",  "serve",
                                              "eos",  "configure", "activate",     "deactivate", "cleanup"};
    const std::string what = plugin     ? "a filesystem plugin"
                             : device   ? "a device"
                             : stateful ? "a stateful action"
                             : bt       ? "a BT leaf"
                             : actuator ? "an algorithm that writes a device"
                                        : "an algorithm";
    std::vector<std::string> group;  // the sync inputs
    for (const auto& i : r.inputs)
        if (i.role == "sync") group.push_back(i.name);
    for (std::size_t n = 0; n < r.handlers.size(); ++n) {
        ViewHandler& h = r.handlers[n];
        if (actuator && h.kind == "eos")
            return no(
                h.path + "/kind",
                "an algorithm that writes a device ends with SAFE_STOP(eos), called in place of ON_EOS: it has no eos handler");
        if (std::find(kinds.begin(), kinds.end(), h.kind) == kinds.end())
            return no(h.path + "/kind", fmt("%s has no %s handler; its handlers are %s", what.c_str(), h.kind.c_str(),
                                            joined(kinds, ", ").c_str()));
        // A plugin's handlers take fw::PluginContext& and send with ctx.emit; its ON_EOS ends its writes
        if (plugin && (!h.uses.empty() || !h.emits.empty()))
            return no(h.path + (h.uses.empty() ? "/emits" : "/uses"),
                      "a filesystem plugin's handlers have no uses or emits: they take fw::PluginContext& and "
                      "send with ctx.emit");
        if (plugin && h.kind == "eos" && r.inputs.empty() && r.serves.empty())
            return no(h.path + "/kind", "a plugin's ON_EOS goes with its write ports (inputs) or its serve ports");
        // A reply handler's call port, a serve handler's serve port
        if (h.kind == "reply" && !Ports::find_call(r.calls, h.call))
            return no(h.path + "/call", fmt("'%s' is not a call port", h.call.c_str()));
        if (h.kind == "serve" && !Ports::find_call(r.serves, h.serve))
            return no(h.path + "/serve", fmt("'%s' is not a serve port", h.serve.c_str()));
        for (std::size_t m = 0; m < n; ++m) {
            const ViewHandler& o = r.handlers[m];
            if (o.kind != h.kind || (h.kind == "data" && o.triggers != h.triggers) || o.call != h.call ||
                o.serve != h.serve)
                continue;
            if (h.kind == "data")
                return no(h.path + "/triggers/0", fmt("'%s' has a data handler already", h.triggers[0].c_str()));
            if (h.kind == "reply" || h.kind == "serve")
                return no(h.path + "/" + (h.kind == "reply" ? "call" : "serve"),
                          fmt("'%s' has a %s handler already", (h.call + h.serve).c_str(), h.kind.c_str()));
            return no(h.path, fmt("a block has one %s handler", h.kind.c_str()));
        }
        // Its triggers: a data handler's trigger input, a sync or sync_timeout handler's group
        if (h.kind == "data") {
            if (h.triggers.size() != 1) return no(h.path + "/triggers", "a data handler has one trigger input");
            const std::string& t = h.triggers[0];
            const ScaffoldPort* in = find(r.inputs, t);
            if (!in)
                return no(h.path + "/triggers/0", find(r.emergencies, t)
                                                      ? fmt("'%s' is the emergency's input", t.c_str())
                                                      : fmt("'%s' is not an input", t.c_str()));
            if (role(*in) != "trigger")
                return no(h.path + "/triggers/0",
                          fmt("'%s' is %s: a data handler's trigger is a trigger input", t.c_str(), role(*in).c_str()));
        } else if (h.kind == "sync" || h.kind == "sync_timeout") {
            if (group.empty())
                return no(h.path, fmt("a %s handler is the sync group's, and there is no sync input", h.kind.c_str()));
            if (h.has_triggers && h.triggers != group)
                return no(h.path + "/triggers", fmt("a %s handler's triggers are the sync inputs, in their order: %s",
                                                    h.kind.c_str(), joined(group, ", ").c_str()));
            h.triggers = group;
        } else if (h.kind != "emergency" && h.has_triggers) {
            return no(h.path + "/triggers", "only a data, sync, sync_timeout or emergency handler has triggers");
        }
        if (!h.has_method) h.method = handler_method(kind, h);
        // What it uses: latest inputs, a BT leaf's inout ports, resources
        for (std::size_t k = 0; k < h.uses.size(); ++k) {
            ViewUse& u = h.uses[k];
            const std::string port_at = u.path + "/port";
            for (std::size_t j = 0; j < k; ++j)
                if (h.uses[j].port == u.port) return no(port_at, fmt("'%s' is used twice", u.port.c_str()));
            if (Ports::find_call(r.calls, u.port)) {
                if (is_lifecycle(h.kind) || h.kind == "eos" || h.kind == "safe_stop")
                    return no(port_at, "the end of the data, the lifecycle and SAFE_STOP cannot use a call port");
                if (u.optional)
                    return no(u.path + "/optional",
                              "optional is a latest input's: a call port is a permission to call");
                continue;
            }
            if (Ports::find_call(r.serves, u.port))
                return no(port_at,
                          fmt("'%s' is a serve port: its requests are its serve handler's, not something to use",
                              u.port.c_str()));
            const ScaffoldPort* in = find(r.inputs, u.port);
            const bool latest = in && role(*in) == "latest", inout = find(r.inouts, u.port) != nullptr,
                       resource = find(r.resources, u.port) != nullptr;
            if (in && !latest)
                return no(
                    port_at,
                    fmt("'%s' is %s: a handler uses latest inputs and resources, and a trigger is its own handler's",
                        u.port.c_str(), role(*in).c_str()));
            if (find(r.emergencies, u.port))
                return no(port_at, fmt("'%s' is the emergency's input: a handler uses latest inputs and resources",
                                       u.port.c_str()));
            if (!latest && !inout && !resource)
                return no(port_at, find(r.outputs, u.port)
                                       ? fmt("'%s' is an output: a handler emits it", u.port.c_str())
                                       : fmt("'%s' is not a port of this block", u.port.c_str()));
            if (inout && is_lifecycle(h.kind))
                return no(port_at, "a lifecycle handler cannot use an inout port: only a tick writes its key");
            if (u.optional && !latest)
                return no(u.path + "/optional",
                          "optional is a latest input's: an inout port and a resource have forms of their own");
            if (latest && (h.kind == "safe_stop" || h.kind == "halted")) {
                if (u.has_optional && !u.optional)
                    return no(
                        u.path + "/optional",
                        h.kind == "safe_stop"
                            ? "SAFE_STOP may come before any command: it takes each latest input as fw::Optional"
                            : "ON_HALTED is called whether its inputs have values or not: it takes each latest input as fw::Optional");
                u.optional = true;
            }
        }
        // What it sends: outputs, from a handler that sends
        if (!h.emits.empty()) {
            const char* not_here =
                h.kind == "emergency" ? "an emergency handler returns whether to stop; SAFE_STOP sends the stop values"
                : h.kind == "safe_stop"
                    ? "SAFE_STOP sends the outputs that write a device: their device: true says which"
                : h.kind == "read" ? "a device's read sends every output with ctx.emit"
                : device           ? "a device's data handler writes the hardware and sends nothing"
                : is_lifecycle(h.kind)
                    ? "a lifecycle handler sends nothing; what is sent at the end of the data is the eos handler's"
                    : nullptr;
            if (not_here) return no(h.path + "/emits", not_here);
        }
        for (std::size_t k = 0; k < h.emits.size(); ++k) {
            const std::string emit_at = h.path + "/emits/" + std::to_string(k);
            if (!find(r.outputs, h.emits[k])) return no(emit_at, fmt("'%s' is not an output", h.emits[k].c_str()));
            for (std::size_t j = 0; j < k; ++j)
                if (h.emits[j] == h.emits[k]) return no(emit_at, fmt("'%s' is emitted twice", h.emits[k].c_str()));
        }
        // MAX_WAIT: an algorithm's data or sync handler's, or its trigger port's, not both
        if (!h.max_wait.empty()) {
            if (device)
                return no(h.path + "/max_wait", "MAX_WAIT is an algorithm's data, sync, reply or serve handler's");
            for (const auto& t : h.triggers)
                if (const ScaffoldPort* in = find(r.inputs, t); in && !in->max_wait.empty())
                    return no(h.path + "/max_wait",
                              fmt("max_wait is given twice: on the input '%s' and on its handler", t.c_str()));
        }
    }
    // operator(): a class the spec says is a class, whose one start source no given handler takes
    std::size_t sources = group.empty() ? 0 : 1;
    sources += period.empty() ? 0 : 1;
    for (const auto& i : r.inputs) sources += role(i) == "trigger" ? 1 : 0;
    const bool source_given = std::any_of(r.handlers.begin(), r.handlers.end(), [](const ViewHandler& h) {
        return h.kind == "data" || h.kind == "sync" || h.kind == "sync_timeout" || h.kind == "period" ||
               h.kind == "emergency";
    });
    r.call_operator = kind == "algorithm" && r.form == "class" && sources == 1 && !source_given && r.calls.empty() &&
                      r.serves.empty();
    // fw's own for each start source none of them takes
    std::vector<ViewHandler> all = r.handlers;
    for (auto& d : derived_handlers(r, actuator, period)) {
        const bool taken = std::any_of(r.handlers.begin(), r.handlers.end(),
                                       [&](const ViewHandler& h) {
                                           return h.kind == d.kind && (d.kind != "data" || h.triggers == d.triggers) &&
                                                  h.call == d.call && h.serve == d.serve;
                                       }) ||
                           ((device || plugin) && r.handlers_given && (d.kind == "configure" || d.kind == "cleanup"));
        if (!taken) all.push_back(std::move(d));
    }
    const std::vector<std::string> order =
        plugin   ? std::vector<std::string>{"data",     "serve",      "eos",     "configure",
                                            "activate", "deactivate", "cleanup", "file_changed"}
        : device ? std::vector<std::string>{"read", "data", "configure", "activate", "deactivate", "cleanup"}
        : bt     ? std::vector<std::string>{"tick",      "start",    "running",    "halted",
                                            "configure", "activate", "deactivate", "cleanup"}
                 : std::vector<std::string>{"data",     "sync",       "sync_timeout", "period", "reply",
                                            "serve",    "emergency",  "safe_stop",    "eos",    "configure",
                                            "activate", "deactivate", "cleanup"};
    auto place = [&](const ViewHandler& h) {
        const auto rank = std::find(order.begin(), order.end(), h.kind) - order.begin();
        long input = 0;  // a data handler's trigger, a reply's call port, a serve handler's port: in their order
        if (h.kind == "data")
            for (std::size_t i = 0; i < r.inputs.size(); ++i)
                if (r.inputs[i].name == h.triggers[0]) input = static_cast<long>(i);
        for (const auto* list : {&r.calls, &r.serves})
            for (std::size_t i = 0; i < list->size(); ++i)
                if ((*list)[i].name == (h.kind == "reply" ? h.call : h.kind == "serve" ? h.serve : std::string()))
                    input = static_cast<long>(i);
        return std::make_pair(static_cast<long>(rank), input);
    };
    std::stable_sort(all.begin(), all.end(),
                     [&](const ViewHandler& a, const ViewHandler& b) { return place(a) < place(b); });
    for (std::size_t n = 0; n < all.size(); ++n)
        for (std::size_t m = 0; m < n; ++m)
            if (all[n].method == all[m].method) {
                const ViewHandler& given = all[n].path.empty() ? all[m] : all[n];
                return no(given.path + (given.has_method ? "/method" : ""),
                          fmt("'%s' is the method of another handler: each handler is a member function of its own",
                              given.method.c_str()));
            }
    // Keep the resolved handlers on `r` even if a later uses/emits check fails, so `fw spec check --json`
    // can still return `derived.matrix` for the editor to tick the missing uses/emits cell.
    r.handlers = all;
    // Each latest input, inout port and resource is used, and each output sent, by a handler (register.hpp:
    // all_latest_used, all_resources_used, all_outputs_emitted); operator() and a function take them all
    const bool multi = !r.call_operator && (kind == "algorithm" ? r.as_class || actuator
                                            : bt                ? r.as_class || stateful
                                                                : device);
    if (multi) {
        auto used = [&](const std::string& port) {
            return std::any_of(all.begin(), all.end(), [&](const ViewHandler& h) {
                return std::any_of(h.uses.begin(), h.uses.end(), [&](const ViewUse& u) { return u.port == port; });
            });
        };
        auto sent = [&](const ScaffoldPort& o) {
            return std::any_of(all.begin(), all.end(), [&](const ViewHandler& h) {
                return h.kind == "safe_stop" ? o.role == "device"
                                             : std::find(h.emits.begin(), h.emits.end(), o.name) != h.emits.end();
            });
        };
        for (const auto* list : {&r.inputs, &r.inouts, &r.resources})
            for (const auto& p : *list)
                if ((list != &r.inputs || role(p) == "latest") && (list != &r.resources || !device) && !used(p.name))
                    return no(p.path, fmt("'%s' is used by no handler: add it to a handler's uses, or remove it",
                                          p.name.c_str()));
        if (!device)
            for (const auto& o : r.outputs)
                if (!sent(o))
                    return no(o.path, fmt("'%s' is sent by no handler: add it to a handler's emits, or remove it",
                                          o.name.c_str()));
        for (const auto& c : r.calls)
            if (!used(c.name))
                return no(c.path, fmt("'%s' is used by no handler: add it to the uses of the handler that calls it",
                                      c.name.c_str()));
    }
    return true;
}
}  // namespace

// --period: a whole number and its unit, as a std::chrono expression; empty when it is not one
std::string chrono_period(const std::string& v) {
    static const std::vector<std::pair<std::string, std::string>> units = {
        {"ns", "nanoseconds"}, {"us", "microseconds"}, {"ms", "milliseconds"}, {"s", "seconds"}};
    for (const auto& [unit, name] : units) {
        if (v.size() <= unit.size() || v.compare(v.size() - unit.size(), unit.size(), unit) != 0) continue;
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
            return usage();
        }
    }
    const bool bt = r.kind == "bt_action" || r.kind == "bt_stateful" || r.kind == "bt_condition";
    if (r.name.empty() || (r.kind != "algorithm" && r.kind != "driver" && r.kind != "device" && !bt)) return usage();
    SpecResult out;
    return scaffold_block(r, true, out);
}

// A block's checks and its file, from fw scaffold's flags or from a spec: the same checks in the same order. Each says
// what it always said to the flags, and to a spec where in it and in its own words (empty: the same words). write false
// only checks, for fw spec check: nothing is written, and what fw derives goes to out.
namespace {
// A type a spec spells itself, as fw spec show gives it: its ID wherever fw knows
// one, the spelling kept only where fw writes that ID otherwise
void canonical_type(const ScaffoldTypes& types, std::string& id, std::string& cpp, bool service) {
    if (cpp.empty()) return;
    if (id.empty()) {
        const std::string found = types.id_of(cpp);
        if (service == (found.find("/srv/") != std::string::npos)) id = found;
    }
    ScaffoldTypes t = types;
    if (!id.empty() && (service ? t.srv(id) : t.cpp(id)) == cpp) cpp.clear();
}
void canonical_types(BlockRequest& r, const ScaffoldTypes& types) {
    for (auto* list : {&r.inputs, &r.outputs, &r.resources, &r.inouts, &r.emergencies})
        for (auto& p : *list) canonical_type(types, p.type, p.cpp, false);
    for (auto* list : {&r.calls, &r.serves})
        for (auto& c : *list) canonical_type(types, c.srv, c.srv_cpp, true);
    canonical_type(types, r.plugin_params, r.plugin_params_cpp, false);
}
// What may not build: a type fw cannot name (it writes TODO_), a spelling whose header it does not know, a .msg
// fw types does not list
std::vector<std::pair<std::string, std::string>> type_warnings(const BlockRequest& r, const ScaffoldTypes& types,
                                                               const std::set<std::string>& listed,
                                                               const std::string& root) {
    std::vector<std::pair<std::string, std::string>> out;
    auto warn = [&](const std::string& path, const std::string& id, const std::string& cpp, bool service) {
        if (types.known(id, cpp, service)) {
            if (!service && unlisted_message(id, listed, root))
                out.push_back(
                    {path,
                     fmt("fw types does not list %s: it is written as its C++ name, with its #include; the build finds it, or fails",
                         id.c_str())});
            return;
        }
        out.push_back(
            {path,
             !id.empty()
                 ? fmt("fw cannot name %s (fw types does not list it): it is written as TODO_, which does not build",
                       id.c_str())
                 : fmt("%s is written as it is, with no #include: fw types lists no type of that C++ name",
                       cpp.c_str())});
    };
    for (const auto* list : {&r.inputs, &r.outputs, &r.resources, &r.inouts, &r.emergencies})
        for (const auto& p : *list)
            if (!p.type.empty() || !p.cpp.empty())
                warn(p.path == "/params" ? p.path : p.path + "/type", p.type, p.cpp, false);
    for (const auto* list : {&r.calls, &r.serves})
        for (const auto& c : *list) warn(c.path + "/srv", c.srv, c.srv_cpp, true);
    if (!r.plugin_params.empty() || !r.plugin_params_cpp.empty())
        warn("/params", r.plugin_params, r.plugin_params_cpp, false);
    if (!r.srv.empty()) warn("/srv", r.srv, "", true);
    return out;
}
// What else fw writes as a TODO_: a function nothing starts, an input given no role
// among several, a resource given no access, a port given no type. Each stops the build as an unknown type does, so
// fw spec check says so too: it warns when, and only when, the file it writes has a TODO_.
std::vector<std::pair<std::string, std::string>> todo_warnings(const BlockRequest& r, const std::string& text,
                                                               bool warned) {
    std::vector<std::pair<std::string, std::string>> out;
    auto has = [&](const char* todo) { return text.find(todo) != std::string::npos; };
    const bool period = has("PERIOD(TODO_period)"), role = has("TODO_trigger_or_latest"),
               access = has("TODO_read_or_write"), type = has("TODO_type");
    if (period)
        out.push_back(
            {"/period",
             "nothing starts it: no trigger or sync input, and no period; fw writes PERIOD(TODO_period), which does not build"});
    for (const auto& i : r.inputs)
        if (role && i.role.empty())
            out.push_back(
                {i.path + "/role",
                 fmt("'%s' is given no role: fw writes TODO_trigger_or_latest, which does not build", i.name.c_str())});
    for (const auto& x : r.resources)
        if (access && x.role.empty())
            out.push_back(
                {x.path + "/access",
                 fmt("'%s' is given no access: fw writes TODO_read_or_write, which does not build", x.name.c_str())});
    for (const auto* list : {&r.inputs, &r.outputs, &r.resources, &r.inouts, &r.emergencies})
        for (const auto& p : *list)
            if (type && p.type.empty() && p.cpp.empty() && p.path != "/params")
                out.push_back({p.path + "/type", fmt("'%s' is given no type: fw writes TODO_type, which does not build",
                                                     p.name.c_str())});
    if (out.empty() && !warned && has("TODO_"))
        out.push_back({"", "fw writes a TODO_, which does not build until it is replaced"});
    return out;
}
}  // namespace

void print_warnings(const SpecResult& out, bool from_spec) {
    for (const auto& [path, message] : out.warnings)
        if (from_spec && !path.empty())
            std::fprintf(stderr, "fw scaffold: %s: warning: %s\n", path.c_str(), message.c_str());
        else std::fprintf(stderr, "fw scaffold: warning: %s\n", message.c_str());
}

bool unlisted_message(const std::string& id, const std::set<std::string>& listed, const std::string& root) {
    const auto first = id.find('/'), last = id.rfind('/');
    if (first == std::string::npos || last == first || id.substr(first + 1, last - first - 1) != "msg" ||
        listed.count(id))
        return false;
    std::error_code ec;
    return !(id.substr(0, first) == package_name(root) &&
             fs::exists(fs::path(root) / "msg" / (id.substr(last + 1) + ".msg"), ec));
}

int scaffold_block(BlockRequest& r, bool write, SpecResult& out) {
    auto fail = [&](const std::string& path, const std::string& flag, const std::string& message) {
        if (!r.from_spec) {
            std::fprintf(stderr, "fw scaffold: %s\n", flag.c_str());
            return 1;
        }
        out.path = path;
        out.problem = message.empty() ? flag : message;
        if (write)
            std::fprintf(stderr, "fw scaffold: %s: %s\n", path.empty() ? "/" : path.c_str(), out.problem.c_str());
        return 1;
    };
    const std::string& name = r.name;
    const std::string& kind = r.kind;
    auto& inputs = r.inputs;
    auto& outputs = r.outputs;
    auto& resources = r.resources;
    auto& inouts = r.inouts;
    auto& emergencies = r.emergencies;
    bool& as_class = r.as_class;
    const bool bt = kind == "bt_action" || kind == "bt_stateful" || kind == "bt_condition";
    const bool device = kind == "device";
    // An algorithm that writes a device (an actuator): one of its outputs is :device; or, in a spec, one with a
    // safe_stop handler, which may write no device: its SAFE_STOP sends nothing (test_device's Lamp; the difference
    // test found the spec could not say it)
    const auto device_out = std::find_if(outputs.begin(), outputs.end(),
                                         [](const ScaffoldPort& p) { return p.role == "device"; });
    const bool stops = r.from_spec && kind == "algorithm" &&
                       std::any_of(r.handlers.begin(), r.handlers.end(),
                                   [](const ViewHandler& h) { return h.kind == "safe_stop"; });
    const bool actuator = device_out != outputs.end() || stops;
    out.actuator = actuator;
    // A spec with handlers is a class: a function has none; nor does one call or serve
    const bool services = !r.calls.empty() || !r.serves.empty();
    if (r.from_spec && (!r.handlers.empty() || services) &&
        (kind == "algorithm" || kind == "bt_action" || kind == "bt_condition")) {
        if (r.form == "function")
            return fail(!r.handlers.empty() ? "/handlers"
                        : !r.calls.empty()  ? "/calls"
                                            : "/serves",
                        "",
                        !r.handlers.empty() ? "a function has no handlers: give the form class"
                                            : "a function neither calls nor serves: CALLS and SERVES are a class's");
        if (!as_class) {
            as_class = true;
            out.forced_by = !r.handlers.empty() ? "it has handlers"
                                                : "it calls or serves: CALLS and SERVES are a class's";
        }
    }
    // The types a spec spells itself, as fw spec show gives them: an ID wherever fw knows one, the
    // spelling only where it is not fw's (this project's types come in when its root is known, below)
    canonical_types(r, ScaffoldTypes{});
    // A service is a .srv, or a struct of the project's own with Request and Response given by
    // its C++
    for (const auto* list : {&r.calls, &r.serves})
        for (const auto& c : *list)
            if (!c.srv.empty() && ScaffoldTypes{}.srv(c.srv).empty())
                return fail(
                    c.path + "/srv/id", "",
                    fmt("%s is not a .srv type, <package>/srv/<Name>: a service of the project's own (a struct with Request "
                        "and Response) is given by its C++, {\"cpp\": ...}",
                        c.srv.c_str()));
    if (actuator && kind != "algorithm")
        return fail(device_out->path, ":device is an algorithm's output, one that writes a device",
                    "device: true is an algorithm's output, one that writes a device");
    if (!is_identifier(name))
        return fail(
            "/name",
            fmt("'%s' cannot be a block's name: it is a C++ name (letters, digits and _, not starting with a digit)",
                name.c_str()),
            "");
    // The ROS boundary and mcap drivers: ports and types; a ROS service's .srv
    const bool boundary = kind == "mcap_driver" || kind == "ros_input" || kind == "ros_output" || kind == "tf_output" ||
                          kind == "ros_service_in" || kind == "ros_service_out";
    if (boundary) {
        const bool service = kind == "ros_service_in" || kind == "ros_service_out";
        if (service && r.srv.empty()) return fail("/srv", "", "a ROS service names its .srv (srv)");
        if (service && ScaffoldTypes{}.srv(r.srv).empty())
            return fail(
                r.srv_path, "",
                fmt("%s is not a .srv type, <package>/srv/<Name>: a ROS service carries a .srv", r.srv.c_str()));
        if (!service && inputs.empty() && outputs.empty())
            return fail(inputs.empty() && (kind == "ros_output" || kind == "tf_output") ? "/inputs" : "/outputs", "",
                        "it has the ports of its topics: give one or more");
        for (auto& i : inputs) {
            if (!i.role.empty() && i.role != "trigger")
                return fail(
                    i.path + "/role", "",
                    fmt("'%s' is %s: a ROS output publishes every message it receives, so its inputs are trigger",
                        i.name.c_str(), i.role.c_str()));
            i.role = "trigger";
            if (!i.queue_depth.empty() || !i.max_wait.empty() || !i.init.empty() || i.optional)
                return fail(
                    i.path, "",
                    "a ROS output's port options are not written by this fw yet; its QoS is the graph's (topics:)");
            if (kind == "tf_output" && i.type != "geometry_msgs/msg/TransformStamped" &&
                i.type != "tf2_msgs/msg/TFMessage")
                return fail(i.path + "/type", "",
                            "a TF output's ports are geometry_msgs/msg/TransformStamped or tf2_msgs/msg/TFMessage");
        }
    }
    // A filesystem plugin: its PREFIX, its write ports (each with a QUEUE), its PARAMS
    const bool plugin = kind == "fs_plugin";
    if (plugin) {
        if (r.prefix.empty())
            return fail("/prefix", "", "a filesystem plugin has its PREFIX: its URIs' prefix and its folder");
        const bool folder = r.prefix[0] >= 'a' && r.prefix[0] <= 'z' &&
                            std::all_of(r.prefix.begin(), r.prefix.end(), [](char c) {
                                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
                            });
        if (!folder)
            return fail(
                r.prefix_path, "",
                fmt("PREFIX(\"%s\") is not a folder name: lowercase letters, digits and _, starting with a letter",
                    r.prefix.c_str()));
        if (r.prefix == "bags") return fail(r.prefix_path, "", "bags:// is built in (mcap files)");
        if (inputs.empty() && outputs.empty() && r.serves.empty())
            return fail("/outputs", "", "a filesystem plugin has an output, a write port (an input) or a serve port");
        for (auto& i : inputs) {
            if (!i.role.empty() && i.role != "trigger")
                return fail(
                    i.path + "/role", "",
                    fmt("'%s' is %s: a plugin's inputs are its write ports, trigger", i.name.c_str(), i.role.c_str()));
            i.role = "trigger";
            if (i.queue_depth.empty())
                return fail(i.path, "",
                            fmt("the write port '%s' declares its QUEUE: dropped data is missing from the file",
                                i.name.c_str()));
            if (i.name == "params" && (!r.plugin_params.empty() || !r.plugin_params_cpp.empty()))
                return fail(i.path + "/name", "", "'params' is the name of the plugin's PARAMS port");
        }
        if (r.plugin_params.find('/') != std::string::npos)
            return fail(
                r.plugin_params_path, "",
                fmt("PARAMS(T) needs a structure declared with FW_PARAMS, and %s is not one", r.plugin_params.c_str()));
        out.forced_by = "a filesystem plugin is a class";
    }
    for (const auto& i : inputs)
        if (i.coalesce && !plugin)
            return fail(i.path + "/coalesce", "", "COALESCE is a filesystem plugin's write port's");
    for (const auto& o : outputs)
        if (o.guaranteed && !plugin)
            return fail(o.path + "/guaranteed", "",
                        "GUARANTEED is a filesystem plugin's output's: it has a value once configure is done");
    const std::string period = !r.period_cpp.empty()  ? r.period_cpp
                               : r.period_arg.empty() ? ""
                                                      : chrono_period(r.period_arg);
    if (!r.period_arg.empty() && period.empty())
        return fail(r.period_path,
                    fmt("--period %s: a whole number above 0 and ns, us, ms or s, as 100ms", r.period_arg.c_str()), "");
    if (!actuator && (!emergencies.empty() || !r.watchdogs.empty()))
        return fail(
            !emergencies.empty() ? emergencies[0].path : r.watchdogs[0][2],
            "--emergency and --watchdog stop what writes a device: give the output it writes as --output <port>=<type>:device",
            "an emergency input and a watchdog stop what writes a device: give an output device: true, or a safe_stop handler");
    std::vector<std::pair<std::string, std::string>> watchdogs;  // port, std::chrono expression
    if (actuator) {
        // A spec's actuator is a class by its form; the flags take no --class
        if (!period.empty() || (as_class && !r.from_spec))
            return fail(r.period_path,
                        fmt("%s: an algorithm that writes a device is always a class, run by its commands",
                            !period.empty() ? "--period" : "--class"),
                        "an algorithm that writes a device is run by its commands, not by a period");
        if (r.form == "function") return fail("/form", "", "an algorithm that writes a device is a class");
        if (emergencies.size() > 1)
            return fail(emergencies[1].path,
                        fmt("one --emergency port ('%s' is a second)", emergencies[1].name.c_str()),
                        fmt("one emergency handler ('%s' is a second)", emergencies[1].name.c_str()));
        if (const auto w = std::find_if(inputs.begin(), inputs.end(),
                                        [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end())
            return fail(
                w->path,
                fmt("%s:sync: an algorithm that writes a device has trigger or latest inputs", w->name.c_str()),
                fmt("'%s' is sync: an algorithm that writes a device has trigger or latest inputs", w->name.c_str()));
        if (std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role != "latest"; }))
            return fail("/inputs", "an algorithm that writes a device needs a command: an --input that is not :latest",
                        "an algorithm that writes a device needs a command: an input that is not latest");
        for (const auto& [port, d, path] : r.watchdogs) {
            const auto c = std::find_if(inputs.begin(), inputs.end(),
                                        [&](const ScaffoldPort& p) { return p.name == port; });
            if (c == inputs.end() || c->role == "latest")
                return fail(path, fmt("--watchdog %s: watches a command, an --input that is not :latest", port.c_str()),
                            fmt("a watchdog watches a command, and '%s' is latest", port.c_str()));
            const std::string chrono = r.from_spec ? d : chrono_period(d);
            if (chrono.empty())
                return fail(path,
                            fmt("--watchdog %s=%s: a whole number above 0 and ns, us, ms or s, as 200ms", port.c_str(),
                                d.c_str()),
                            "");
            if (std::any_of(watchdogs.begin(), watchdogs.end(), [&](const auto& w) { return w.first == port; }))
                return fail(path, fmt("--watchdog %s is given twice", port.c_str()), "");
            watchdogs.push_back({port, chrono});
        }
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each command has its handler
        for (auto& e : emergencies)
            if (!e.role.empty())
                return fail(e.path, fmt("--emergency %s: it is a trigger port; give no role", e.name.c_str()), "");
        out.forced_by = device_out != outputs.end() ? "it writes a device" : "it has a safe_stop handler";
    }
    if (device) {
        if (as_class) return fail("/form", "--class: a device is always a class", "");
        if (!resources.empty())
            return fail(
                resources[0].path,
                fmt("a device has no resources ('%s'): it holds its connection itself", resources[0].name.c_str()), "");
        if (const auto w = std::find_if(inputs.begin(), inputs.end(),
                                        [](const ScaffoldPort& p) { return p.role == "sync"; });
            w != inputs.end())
            return fail(
                w->path,
                fmt("%s:sync: what a device writes is a trigger input; its parameters are latest", w->name.c_str()),
                fmt("'%s' is sync: what a device writes is a trigger input; its parameters are latest",
                    w->name.c_str()));
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each is something it writes
        if (outputs.empty() &&
            std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "trigger"; }))
            return fail("/outputs", "a device reads (--output), writes (an --input that is not :latest), or both",
                        "a device reads (an output), writes (an input that is not latest), or both");
        if (!period.empty() && outputs.empty())
            return fail(r.period_path, "--period is how often a device reads; it needs an --output",
                        "period is how often a device reads; it needs an output");
        // device.hpp refuses it when the library is loaded
        if (r.period_catchup)
            return fail("/period/catchup", "",
                        "a device's period has no catchup: a reading is taken now, a missed one is gone");
        out.forced_by = "a device is a class";
    }
    if (!bt && !inouts.empty())
        return fail(inouts[0].path, "--inout is a BT leaf's port (fw::InOut); --kind bt_action or bt_stateful",
                    "inout is a BT leaf's port (fw::InOut)");
    if (kind == "bt_condition" && (!outputs.empty() || !inouts.empty())) {
        const ScaffoldPort& w = (!outputs.empty() ? outputs : inouts)[0];
        return fail(w.path, fmt("a condition writes nothing ('%s'); a leaf that writes is a bt_action", w.name.c_str()),
                    "");
    }
    if (bt) {
        if (const auto w = std::find_if(inputs.begin(), inputs.end(),
                                        [](const ScaffoldPort& p) { return !p.role.empty() && p.role != "latest"; });
            w != inputs.end())
            return fail(w->path,
                        fmt("%s:%s: a BT leaf's inputs are latest; its tree ticks it, not its data", w->name.c_str(),
                            w->role.c_str()),
                        fmt("'%s' is %s: a BT leaf's inputs are latest; its tree ticks it, not its data",
                            w->name.c_str(), w->role.c_str()));
        if (!period.empty()) return fail(r.period_path, "--period: a BT leaf is ticked by its tree", "");
        if (const auto w = std::find_if(resources.begin(), resources.end(),
                                        [](const ScaffoldPort& p) { return p.role == "write"; });
            kind == "bt_condition" && w != resources.end())
            return fail(w->path,
                        fmt("a condition writes nothing ('%s'); a leaf that writes is a bt_action", w->name.c_str()),
                        "");
        if (kind == "bt_stateful") out.forced_by = "a stateful action is a class";
    }
    for (const char* reserved : {"name", "child", "children"})
        for (const auto* list : {&inputs, &outputs, &inouts})
            if (const auto w = std::find_if(list->begin(), list->end(),
                                            [&](const ScaffoldPort& p) { return p.name == reserved; });
                bt && w != list->end())
                return fail(w->path,
                            fmt("'%s' is a reserved word of tree files and cannot be a BT leaf's port", reserved), "");
    const bool driver = kind == "driver";
    if (driver && as_class) return fail("/form", "a driver is a function; --class is for an algorithm", "");
    if (driver && !resources.empty())
        return fail(resources[0].path, fmt("a driver has no resources ('%s')", resources[0].name.c_str()), "");
    if (driver && (inputs.size() > 1 || (inputs.size() == 1 && inputs[0].name != "params"))) {
        const auto wrong = std::find_if(inputs.begin(), inputs.end(),
                                        [](const ScaffoldPort& p) { return p.name != "params"; });
        return fail(wrong->path, fmt("a driver's only input is 'params', not '%s'", wrong->name.c_str()), "");
    }
    if (driver && !inputs.empty() && !inputs[0].role.empty())
        return fail(inputs[0].path, "a driver's params are not trigger, latest or sync: it reads them when it wants",
                    "");
    if (kind == "algorithm" && !actuator) {  // one that writes a device was checked above: a class run by its commands
        // What starts it: the registration's rules, said before a file is written
        auto count = [&](const char* role) {
            return std::count_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.role == role; });
        };
        const auto syncs = count("sync"), unset = count("");
        if (syncs == 1) {
            const auto w = std::find_if(inputs.begin(), inputs.end(),
                                        [](const ScaffoldPort& p) { return p.role == "sync"; });
            return fail(w->path,
                        "a sync input is paired with another by time stamp: give two or more, or make it trigger", "");
        }
        // A spec that leaves its form out is a class when more than one thing starts it
        if (r.from_spec && r.form.empty() && !as_class) {
            const auto alone = count("trigger") + (inputs.size() == 1 ? unset : 0) + (syncs > 0 ? 1 : 0) +
                               (period.empty() ? 0 : 1);
            if (alone > 1) {
                as_class = true;
                out.forced_by = fmt("%ld things start it", static_cast<long>(alone));
            }
        }
        // Not given: the only input triggers it; in a class each input does
        const auto triggers = count("trigger") + (as_class || inputs.size() == 1 ? unset : 0);
        const auto sources = triggers + (syncs > 0 ? 1 : 0) + (period.empty() ? 0 : 1) +
                             static_cast<long>(r.calls.size() + r.serves.size());
        if (as_class && sources == 0)
            return fail(
                "/form",
                "--class gives each --input a handler, and there is none to start it: a trigger or sync input, or --period",
                "a class gives each trigger input a handler, and there is none to start it: a trigger or sync input, or a period");
        if (!as_class && sources > 1)
            return fail(
                "/form",
                fmt("%ld things start it (trigger inputs, a sync group, --period): a function has one; --class gives each a handler",
                    static_cast<long>(sources)),
                fmt("%ld things start it (trigger inputs, a sync group, a period): a function has one; the form class gives each a handler",
                    static_cast<long>(sources)));
        if (!as_class && !period.empty() && unset > 0)
            return fail(r.period_path, "--period starts an algorithm that no input starts: give its inputs :latest",
                        "period starts an algorithm that no input starts: give its inputs the role latest");
        if (as_class) {
            for (const auto& [fn, taken] :
                 {std::pair<const char*, bool>{"synced", syncs > 0}, {"period", !period.empty()}})
                if (const auto w = std::find_if(
                        inputs.begin(), inputs.end(),
                        [&](const ScaffoldPort& p) { return p.name == fn && (p.role.empty() || p.role == "trigger"); });
                    taken && w != inputs.end())
                    return fail(w->path,
                                fmt("the handler on_%s is the %s's; the input '%s' needs another name", fn,
                                    syncs > 0 && std::string(fn) == "synced" ? "sync group" : "timer", w->name.c_str()),
                                "");
        }
    }
    // A port's options: each where the registration takes it (register.hpp, ports.md)
    if (r.from_spec) {
        for (const auto* list : {&inputs, &emergencies})
            for (const auto& i : *list) {
                const std::string role = !i.role.empty()                    ? i.role
                                         : list == &emergencies             ? "trigger"
                                         : bt                               ? "latest"
                                         : (as_class || inputs.size() == 1) ? "trigger"
                                                                            : "";
                if (!i.queue_depth.empty() && kind == "device")
                    return fail(
                        i.path + "/queue", "",
                        "QUEUE on a device's input is not written by this fw yet: what a device is sent is written at once");
                if (!i.queue_depth.empty() && role != "trigger" && role != "sync")
                    return fail(i.path + "/queue", "",
                                fmt("QUEUE is a trigger or sync input's; '%s' is %s", i.name.c_str(),
                                    role.empty() ? "given no role" : role.c_str()));
                if (!i.max_wait.empty() && (role != "trigger" || kind == "device"))
                    return fail(i.path + "/max_wait", "", "MAX_WAIT on a port is an algorithm's trigger input's");
                if (!i.init.empty() && role != "latest")
                    return fail(
                        i.path + "/init", "",
                        "INIT applies to latest ports: it is the value a handler reads before the first message");
            }
        for (const auto& i : inouts)
            if (!i.queue_depth.empty() || !i.max_wait.empty() || !i.init.empty())
                return fail(i.path, "", "an inout port's options are not written by this fw yet");
        // A driver's PARAMS(T) is a FW_PARAMS structure, whose ID is its C++ name (a type ID has a '/')
        if (kind == "driver" && !inputs.empty() && inputs[0].type.find('/') != std::string::npos)
            return fail(
                inputs[0].path, "",
                fmt("PARAMS(T) needs a structure declared with FW_PARAMS, and %s is not one", inputs[0].type.c_str()));
        for (const auto& x : resources) {
            const bool file = x.type == "fw/File";
            if (x.nonblocking && file)
                return fail(x.path + "/nonblocking", "", "NONBLOCKING does not apply to fw::File: it takes no lock");
            if (x.nonblocking && x.role != "read")
                return fail(x.path + "/nonblocking", "",
                            "NONBLOCKING applies to read resources: a writer always waits for its turn");
            if (x.role == "read_write" && !file)
                return fail(x.path + "/access", "", "read_write is for fw::File; a shared resource is read or write");
            if (file && x.role == "write") return fail(x.path + "/access", "", "a fw::File is read or read_write");
        }
    }
    // The handlers fw writes: a spec's as given, and fw's own for each start source none of them takes;
    // the flags give none
    if (r.from_spec) {
        std::string at, why;
        if (!resolve_handlers(r, actuator, period, at, why)) return fail(at, "", why);
        // An input's optional: a latest input of the one handler of a function or of operator()
        const bool single = (kind == "algorithm" && (!as_class || r.call_operator)) ||
                            ((kind == "bt_action" || kind == "bt_condition") && !as_class);
        for (const auto& i : inputs) {
            if (!i.optional) continue;
            if (!single)
                return fail(i.path + "/optional", "",
                            "an input's optional is the one handler's of a function or of operator(); a class with "
                            "handlers says it in a handler's uses (uses[].optional)");
            const std::string role = !i.role.empty()                    ? i.role
                                     : bt                               ? "latest"
                                     : (as_class || inputs.size() == 1) ? "trigger"
                                                                        : "";
            if (role != "latest")
                return fail(i.path + "/optional", "",
                            fmt("optional is a latest input's (fw::Optional<const T&>), and '%s' is %s", i.name.c_str(),
                                role.empty() ? "given no role" : role.c_str()));
        }
        // OPTIONS (register.hpp, validate.cpp)
        const SpecOptions& o = r.options;
        const std::string& at_o = r.options_path;
        if (bt) {
            for (const auto& [key, set] : {std::pair<const char*, bool>{"reentrant", o.reentrant},
                                           {"restart_process", o.restart_process},
                                           {"sync_exact", o.sync_exact},
                                           {"sync_slop", !o.sync_slop.empty()},
                                           {"max_wait", !o.max_wait.empty()}})
                if (set)
                    return fail(at_o + "/" + key, "",
                                "a BT leaf's OPTIONS hold only THREADS(n): the tree runs its leaves one at a time");
        }
        if (o.sync_exact && !o.sync_slop.empty())
            return fail(at_o + "/sync_slop", "", "SYNC_SLOP applies to approximate matching; SYNC_EXACT has no slop");
        if ((o.sync_exact || !o.sync_slop.empty()) &&
            std::none_of(inputs.begin(), inputs.end(), [](const ScaffoldPort& p) { return p.role == "sync"; }))
            return fail(at_o + (o.sync_exact ? "/sync_exact" : "/sync_slop"), "",
                        "SYNC_EXACT and SYNC_SLOP pair a block's sync inputs, and it has none");
        if (o.reentrant && !(kind == "algorithm" && (!as_class || r.call_operator)))
            return fail(at_o + "/reentrant", "",
                        "FW_REENTRANT is a block's with one data handler, a function or operator(); split a class "
                        "into blocks, or share its state through a resource");
    } else {
        r.handlers = derived_handlers(r, actuator, period);
    }
    const std::string root = r.root.empty() ? project_root_from(fs::current_path()) : project_root_from(r.root);
    if (root.empty())
        return fail("", "no package.xml in this folder or above; run it in the project or give --root", "");
    // This project's own types (fw types): the header that declares one is included. What could not be read leaves
    // those types unknown, which does not compile, so it is not an error here.
    ScaffoldTypes types;
    std::vector<std::string> unread;
    std::set<std::string> in_process;  // the types with no .msg form (fw types: in-process)
    std::set<std::string> listed;      // every ID fw types lists
    for (const auto& t : collect_types(root, unread, r.unsaved_files)) {
        listed.insert(t.id);
        if (t.source == "package" && !t.header.empty() && !t.cpp.empty()) {
            types.own[t.id] = {t.cpp, t.header};
            if (!t.cmake_package.empty()) types.own_pkg[t.id] = {t.cmake_package, t.cmake_target};
        }
        if (t.wire.empty()) in_process.insert(t.id);
    }
    canonical_types(r, types);
    // A ROS topic carries a .msg: a type with no .msg form cannot cross it (register.hpp's all_wire)
    if (boundary)
        for (const auto* list : {&inputs, &outputs})
            for (const auto& p : *list)
                if (in_process.count(p.type) || p.type == "fw/File")
                    return fail(
                        p.path + "/type", "",
                        fmt("%s has no .msg form (fw types: in-process); a ROS topic carries a .msg, or a type registered with one",
                            p.type.c_str()));
    const fs::path rel = r.edit_mode && !r.edit_file.empty()
                             ? fs::path(r.edit_file)
                             : (plugin ? fs::path("filesystem") / "plugins"
                                       : fs::path(driver || kind == "mcap_driver" ? "drivers"
                                                  : device                        ? "devices"
                                                                                  : "algorithms")) /
                                   name / (name + ".cpp");
    const fs::path file = fs::path(root) / rel;
    out.file = rel.generic_string();
    if (!r.edit_mode) {
        if (!r.file.empty() && r.file != out.file)
            return fail("/file", "",
                        fmt("fw writes it at %s; another place is not written by this fw yet", out.file.c_str()));
        std::error_code ec;
        if (fs::exists(file, ec))
            return fail("/name", fmt("%s exists; nothing was written", file.string().c_str()),
                        fmt("%s exists: the project has a block %s already", out.file.c_str(), name.c_str()));
    }
    std::string text = plugin     ? plugin_scaffold_text(r, types, out)
                       : boundary ? boundary_scaffold_text(r, types, out)
                       : bt       ? bt_scaffold_text(r, types, out)
                       : actuator ? actuator_scaffold_text(r, watchdogs, types, out)
                       : device   ? device_scaffold_text(r, period, types, out)
                                  : scaffold_text(r, driver, period, types, out);
    out.packages = types.ros_packages;
    // What does not build is said with flags as with a spec: a TODO_ found only by reading the file is easy to miss
    out.warnings = type_warnings(r, types, listed, root);
    for (auto& w : todo_warnings(r, text, !out.warnings.empty())) out.warnings.push_back(std::move(w));
    // The packages its types come from: added to the build's two files (dry-run when !write so preview matches);
    // the file says what it needs only when they could not be
    out.ros_build = types.ros;
    out.image_build = types.image;
    BuildNeeds needs;
    if (!types.ros_packages.empty() || !types.fw_packages.empty() || types.ros) {
        if (write) {
            needs = add_build_needs(root, types, true);
        } else {
            std::vector<BuildFileChange> ignored;
            needs = plan_build_needs(root, types, r.unsaved_files, ignored);
        }
        if (needs.left.empty()) {
            const std::string said = ros_needs(types);
            if (const auto at = text.find(said); at != std::string::npos) text.erase(at, said.size());
        }
    }
    out.files.push_back({out.file, text});
    if (!write) return 0;
    std::error_code ec;
    print_warnings(out, r.from_spec);
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary);
    f << text;
    if (!f.flush()) {
        std::fprintf(stderr, "fw scaffold: cannot write %s\n", file.string().c_str());
        return 1;
    }
    out.wrote.push_back(out.file);
    out.added = needs.added;
    out.left = needs.left;
    if (!r.json_out) {
        std::printf("fw scaffold: wrote %s\n", file.string().c_str());
        if (device && !outputs.empty() && period.empty())
            std::printf(
                "fw scaffold: it has no PERIOD: the graph says how often it reads (period:), or it runs in a group\n");
        for (const auto& a : needs.added) std::printf("fw scaffold: %s\n", a.c_str());
        for (const auto& l : needs.left) std::printf("fw scaffold: %s\n", l.c_str());
    }
    return 0;
}
}  // namespace fw_cli
