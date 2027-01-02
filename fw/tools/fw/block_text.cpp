// The C++ file fw scaffold writes for a block: a function for each family of kinds, one copy of each template here as
// fw new's is. What is not known is written as a TODO_ name, which does not compile.
#include "block_text.hpp"

namespace fw_cli {

const ScaffoldPort* find_port(const std::vector<ScaffoldPort>& list, const std::string& name) {
    for (const auto& p : list)
        if (p.name == name) return &p;
    return nullptr;
}
const CallPort* find_call(const std::vector<CallPort>& list, const std::string& name) {
    for (const auto& c : list)
        if (c.name == name) return &c;
    return nullptr;
}

bool is_lifecycle(const std::string& kind) {
    return kind == "configure" || kind == "activate" || kind == "deactivate" || kind == "cleanup";
}

std::string ros_needs(const ScaffoldTypes& types) {
    if (!types.links_anything()) return {};
    if (types.ros_packages.empty() && types.fw_packages.empty()) {
        std::string libs = types.ros ? " fw::ros" : "";
        for (const auto& l : types.fw_libraries) libs += " " + l;
        return "// CMakeLists.txt needs fw_add_blocks(LIBRARIES" + libs + ").\n";
    }
    std::vector<std::string> all_pkgs = types.ros_packages;
    for (const auto& [p, _] : types.fw_packages)
        if (std::find(all_pkgs.begin(), all_pkgs.end(), p) == all_pkgs.end()) all_pkgs.push_back(p);
    std::string vars;
    if (types.ros || !types.ros_packages.empty()) vars += " fw::ros";
    for (const auto& l : types.fw_libraries) vars += " " + l;
    for (const auto& p : types.ros_packages) vars += " ${" + p + "_TARGETS}";
    for (const auto& [_, target] : types.fw_packages) vars += " " + target;
    return "// CMakeLists.txt needs find_package() of " + joined(all_pkgs, ", ") + " and fw_add_blocks(LIBRARIES" +
           vars + ");\n// package.xml needs its <depend>.\n";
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
        return chrono_in(h.period) || chrono_in(h.timeout) || chrono_in(h.max_wait) || chrono_in(h.sync_slop);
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

    // A handler that uses a call port calls it: fw::Context& comes first
    bool calls(const ViewHandler& h) const {
        return std::any_of(h.uses.begin(), h.uses.end(),
                           [&](const ViewUse& u) { return find_call(r.calls, u.port) != nullptr; });
    }
    const ScaffoldPort& input(const std::string& name) const {  // a trigger, sync or emergency input
        const ScaffoldPort* p = find_port(r.inputs, name);
        return p ? *p : *find_port(r.emergencies, name);
    }
    std::string input_param(const ScaffoldPort& i, bool optional) {
        const std::string t = types.spelled(i.type, i.cpp);
        return optional ? "fw::Optional<const " + t + "&> " + i.name : "const " + t + "& " + i.name;
    }
    std::vector<std::string> uses(const ViewHandler& h) {
        std::vector<std::string> out;
        for (const auto& u : h.uses) {
            if (find_call(r.calls, u.port)) continue;  // a call port is a permission, not a parameter
            if (const auto* x = find_port(r.resources, u.port))
                out.push_back(resource_param(*x, types.spelled(x->type, x->cpp)));
            else if (const auto* io = find_port(r.inouts, u.port))
                out.push_back("fw::InOut<" + types.spelled(io->type, io->cpp) + ">& " + io->name);
            else if (const auto* in = find_port(r.inputs, u.port)) out.push_back(input_param(*in, u.optional));
        }
        return out;
    }
    std::vector<std::string> emits(const std::vector<std::string>& names, bool plain) {
        std::vector<std::string> out;
        for (const auto& n : names) {
            const std::string t = types.spelled(find_port(r.outputs, n)->type, find_port(r.outputs, n)->cpp);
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
    // After the method: catchup, USES, EMITS, MAX_WAIT, SYNC_EXACT or SYNC_SLOP
    static std::string options(const ViewHandler& h, const std::vector<std::string>& sent) {
        std::string s;
        if (h.catchup) s += ", catchup";
        std::vector<std::string> u, e;
        for (const auto& x : h.uses) u.push_back("\"" + x.port + "\"");
        for (const auto& x : sent) e.push_back("\"" + x + "\"");
        if (!u.empty()) s += ", USES(" + joined(u, ", ") + ")";
        if (!e.empty()) s += ", EMITS(" + joined(e, ", ") + ")";
        if (!h.max_wait.empty()) s += ", MAX_WAIT(" + h.max_wait + ")";
        if (h.sync_exact) s += ", SYNC_EXACT";
        if (!h.sync_slop.empty()) s += ", SYNC_SLOP(" + h.sync_slop + ")";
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
        // Every trigger input has its own handler, each sync group one, the period one (or the spec's handlers). Which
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
std::string actuator_scaffold_text(const BlockRequest& r, const Watchdogs& watchdogs, ScaffoldTypes& types,
                                   SpecResult& result) {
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
        } else if (h.kind == "period") {
            body += "    " + ports.signature("void", h.method, ports.params({}, h, h.emits, false)) +
                    " {\n        // TODO: the handler's work\n    }\n";
            clauses.push_back("ON_PERIOD(" + h.period + ", " + fn + Ports::options(h, h.emits) + ")");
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
        "    // handlers run one at a time, each with the file's fw::PluginContext: ctx.path(), ctx.emit(), ctx.output(),\n"
        "    // ctx.params<T>().\n";
    for (const auto& h : r.handlers) {
        const std::string fn = "&" + name + "::" + h.method;
        std::vector<std::string> params{"fw::PluginContext& ctx"};
        std::string todo, voided = "        (void)ctx;\n";
        if (h.kind == "data") {
            const ScaffoldPort& w = ports.input(h.triggers[0]);
            const std::string t = types.spelled(w.type, w.cpp);
            params.push_back("const " + t + "& " + w.name);
            todo =
                "write it: ctx.output() << ...; the file gets its name once it is complete, until then the old one is there";
            voided += "        (void)" + w.name + ";\n";
            clauses.push_back("ON((\"" + w.name + "\", " + t + ", trigger" + port_options(w) + "), " + fn +
                              Ports::options(h, {}) + ")");
        } else if (h.kind == "serve") {
            const CallPort& c = *find_call(r.serves, h.serve);
            const std::string srv = types.srv_spelled(c.srv, c.srv_cpp);
            params.push_back("const " + srv + "::Request& request");
            params.push_back("fw::Responder<" + srv + "> responder");
            todo = "answer with responder.reply(...) or responder.fail(\"why\"), now or later (keep responder)";
            voided += "        (void)request;\n        (void)responder;\n";
            clauses.push_back("SERVES((\"" + c.name + "\", " + srv + "), " + fn + Ports::options(h, {}) + ")");
        } else {
            todo = h.kind == "configure"
                       ? (r.outputs.empty() ? "what the writes need; ctx.output() opens the file at the first one"
                                            : "read the file (ctx.path()) and send what it holds: ctx.emit(\"" +
                                                  r.outputs[0].name + "\", value)")
                   : h.kind == "file_changed" ? "the file changed: read it again and send it"
                   : h.kind == "eos"          ? "the end of the data: write what comes last, ctx.output() << ..."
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

}  // namespace

std::string block_text(const BlockRequest& r, const std::string& period, const Watchdogs& watchdogs,
                       ScaffoldTypes& types, SpecResult& result) {
    if (r.kind == "fs_plugin") return plugin_scaffold_text(r, types, result);
    if (is_boundary_kind(r.kind)) return boundary_scaffold_text(r, types, result);
    if (is_bt_kind(r.kind)) return bt_scaffold_text(r, types, result);
    if (r.kind == "device") return device_scaffold_text(r, period, types, result);
    if (result.actuator) return actuator_scaffold_text(r, watchdogs, types, result);
    return scaffold_text(r, r.kind == "driver", period, types, result);
}

}  // namespace fw_cli
