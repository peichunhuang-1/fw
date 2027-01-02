// A block's checks and its file, from fw scaffold's flags or from a spec: the same checks in the same order. Each says
// what it always said to the flags, and to a spec where in it and in its own words (empty: the same words). write false
// only checks, for fw spec check: nothing is written, and what fw derives goes to out.
#include "block_text.hpp"

namespace fw_cli {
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

// The handlers fw writes for a spec, into r.handlers: each one the spec gives, as given (a
// method it does not name is fw's), and fw's own for each start source none of them takes; a device's open and close
// only when the spec gives no handlers. A class the spec says is a class, with one start source and no handler for
// it, is operator(). In fw's order: what starts it, then the end of the data and the lifecycle.
class HandlerRules {
public:
    HandlerRules(BlockRequest& request, bool writes_device, const std::string& period_)
        : r(request),
          kind(r.kind),
          period(period_),
          device(kind == "device"),
          stateful(kind == "bt_stateful"),
          bt(is_bt_kind(kind)),
          plugin(kind == "fs_plugin"),
          actuator(writes_device) {
        for (const auto& i : r.inputs)
            if (i.role == "sync") syncs.push_back(i.name);
    }

    // Where in the spec, and why, when a handler cannot be written
    std::string at, why;

    bool resolve() {
        for (const auto& h : r.handlers)
            if (!known(h)) return false;
        if (!sync_groups()) return false;
        for (std::size_t n = 0; n < r.handlers.size(); ++n) {
            ViewHandler& h = r.handlers[n];
            if (!given_once(n) || !triggers(h)) return false;
            if (!h.has_method) h.method = handler_method(kind, h, groups.size() < 2);
            if (!uses(h) || !emits(h) || !max_wait(h)) return false;
        }
        choose_call_operator();
        std::vector<ViewHandler> all = with_fws_own();
        in_order(all);
        if (!own_methods(all)) return false;
        // Kept on r even if a later check fails: fw spec check still gives the rows of the handler matrix, where the
        // editor ticks the missing cell
        r.handlers = std::move(all);
        r.handlers_resolved = true;
        return lone_why.empty() ? every_port_used() : no(lone_at, lone_why);
    }

private:
    bool no(const std::string& path, const std::string& message) {
        at = path;
        why = message;
        return false;
    }

    // An input's role as fw writes it: one not given triggers a class; a BT leaf's is latest
    std::string role(const ScaffoldPort& p) const { return !p.role.empty() ? p.role : bt ? "latest" : "trigger"; }

    // It is a handler of this kind of block; a reply handler names a call port, a serve handler a serve port
    bool known(const ViewHandler& h) {
        const std::vector<std::string> has = handler_kinds(kind, actuator);
        const std::string what = plugin     ? "a filesystem plugin"
                                 : device   ? "a device"
                                 : stateful ? "a stateful action"
                                 : bt       ? "a BT leaf"
                                 : actuator ? "an algorithm that writes a device"
                                            : "an algorithm";
        if (actuator && h.kind == "eos")
            return no(
                h.path + "/kind",
                "an algorithm that writes a device ends with SAFE_STOP(eos), called in place of ON_EOS: it has no eos handler");
        if (std::find(has.begin(), has.end(), h.kind) == has.end())
            return no(h.path + "/kind", fmt("%s has no %s handler; its handlers are %s", what.c_str(), h.kind.c_str(),
                                            joined(has, ", ").c_str()));
        // A plugin's handlers take fw::PluginContext& and send with ctx.emit; its ON_EOS ends its writes
        if (plugin && (!h.uses.empty() || !h.emits.empty()))
            return no(h.path + (h.uses.empty() ? "/emits" : "/uses"),
                      "a filesystem plugin's handlers have no uses or emits: they take fw::PluginContext& and "
                      "send with ctx.emit");
        if (plugin && h.kind == "eos" && r.inputs.empty() && r.serves.empty())
            return no(h.path + "/kind", "a plugin's ON_EOS goes with its write ports (inputs) or its serve ports");
        // A reply handler's call port, a serve handler's serve port
        if (h.kind == "reply" && !find_call(r.calls, h.call))
            return no(h.path + "/call", fmt("'%s' is not a call port", h.call.c_str()));
        if (h.kind == "serve" && !find_call(r.serves, h.serve))
            return no(h.path + "/serve", fmt("'%s' is not a serve port", h.serve.c_str()));
        return true;
    }

    bool given_once(std::size_t n) {
        const ViewHandler& h = r.handlers[n];
        for (std::size_t m = 0; m < n; ++m) {
            const ViewHandler& o = r.handlers[m];
            if (!same_source(o, h)) continue;
            if (h.kind == "data")
                return no(h.path + "/triggers/0", fmt("'%s' has a data handler already", h.triggers[0].c_str()));
            if (h.kind == "reply" || h.kind == "serve")
                return no(h.path + "/" + (h.kind == "reply" ? "call" : "serve"),
                          fmt("'%s' has a %s handler already", (h.call + h.serve).c_str(), h.kind.c_str()));
            if (h.kind == "sync_timeout")
                return no(h.path,
                          fmt("the group of %s has a sync_timeout handler already", joined(h.triggers, ", ").c_str()));
            return no(h.path, fmt("a block has one %s handler", h.kind.c_str()));
        }
        return true;
    }

    // Which sync inputs each sync handler pairs, and whose group each sync_timeout handler waits for
    bool sync_groups() {
        ViewHandler* rest = nullptr;  // the one that names no inputs: it pairs those that no other names
        for (auto& h : r.handlers) {
            if (h.kind != "sync" && h.kind != "sync_timeout") continue;
            if (syncs.empty())
                return no(h.path, fmt("a %s handler is a sync group's, and there is no sync input", h.kind.c_str()));
            if (h.kind == "sync_timeout") continue;
            if (!h.sync_slop.empty() && h.sync_exact)
                return no(h.path + "/sync_slop", "SYNC_SLOP applies to approximate matching; SYNC_EXACT has no slop");
            if (!h.has_triggers) {
                if (rest) return no(h.path, "two sync handlers name no triggers: give the sync inputs each one pairs");
                rest = &h;
                continue;
            }
            if (!group_inputs(h)) return false;
            groups.push_back(h.triggers);
        }
        std::vector<std::string> left = unpaired_syncs(r);
        if (rest) {
            if (left.empty()) return no(rest->path, "the other sync handlers pair every sync input: this one has none");
            if (left.size() < 2) lone(rest->path, left[0]);
            rest->triggers = left;
        } else if (left.size() == 1 && !groups.empty()) {
            lone(find_port(r.inputs, left[0])->path, left[0]);
        }
        if (!left.empty()) groups.push_back(std::move(left));  // rest's, or fw's own handler's
        std::vector<std::string> named;
        for (const auto& g : groups) named.push_back(joined(g, ", "));
        for (auto& h : r.handlers) {
            if (h.kind != "sync_timeout") continue;
            if (!h.has_triggers && groups.size() > 1)
                return no(h.path,
                          fmt("a sync_timeout handler of a block with several sync groups names its group: give "
                              "it the triggers %s",
                              joined(named, "; or ").c_str()));
            if (!h.has_triggers) h.triggers = groups[0];
            if (std::find(groups.begin(), groups.end(), h.triggers) == groups.end())
                return no(
                    h.path + "/triggers",
                    fmt("a sync_timeout handler's triggers are those of the sync handler whose group it waits for, "
                        "in their order: %s",
                        joined(named, "; or ").c_str()));
        }
        return true;
    }
    // The sync inputs that a sync handler names: two or more, each in one group, in the order of the inputs
    bool group_inputs(const ViewHandler& h) {
        std::size_t last = 0;
        for (std::size_t k = 0; k < h.triggers.size(); ++k) {
            const std::string& t = h.triggers[k];
            const std::string trigger_at = h.path + "/triggers/" + std::to_string(k);
            const ScaffoldPort* in = find_port(r.inputs, t);
            if (!in) return no(trigger_at, fmt("'%s' is not an input", t.c_str()));
            if (role(*in) != "sync")
                return no(trigger_at,
                          fmt("'%s' is %s: a sync handler's triggers are sync inputs", t.c_str(), role(*in).c_str()));
            for (const auto& g : groups)
                if (std::find(g.begin(), g.end(), t) != g.end())
                    return no(trigger_at,
                              fmt("'%s' is in the group of another sync handler: an input is in one", t.c_str()));
            const auto place = static_cast<std::size_t>(std::find(syncs.begin(), syncs.end(), t) - syncs.begin()) + 1;
            if (place <= last)
                return no(h.path + "/triggers",
                          "a sync handler's triggers are in the order of the inputs, each of them once");
            last = place;
        }
        if (h.triggers.empty()) return no(h.path + "/triggers", "a sync handler pairs two sync inputs or more");
        if (h.triggers.size() < 2) lone(h.path + "/triggers", h.triggers[0]);
        return true;
    }
    // An input alone in its group is said once the handlers are known, so that the editor has the rows of a group its
    // user is still making
    void lone(const std::string& path, const std::string& input) {
        if (!lone_why.empty()) return;
        lone_at = path;
        lone_why = fmt("'%s' is alone in its sync group: a group pairs two sync inputs or more by time stamp",
                       input.c_str());
    }

    // A data handler's trigger input
    bool triggers(const ViewHandler& h) {
        if (h.kind == "data") {
            if (h.triggers.size() != 1) return no(h.path + "/triggers", "a data handler has one trigger input");
            const std::string& t = h.triggers[0];
            const ScaffoldPort* in = find_port(r.inputs, t);
            if (!in)
                return no(h.path + "/triggers/0", find_port(r.emergencies, t)
                                                      ? fmt("'%s' is the emergency's input", t.c_str())
                                                      : fmt("'%s' is not an input", t.c_str()));
            if (role(*in) != "trigger")
                return no(h.path + "/triggers/0",
                          fmt("'%s' is %s: a data handler's trigger is a trigger input", t.c_str(), role(*in).c_str()));
        } else if (h.kind != "sync" && h.kind != "sync_timeout" && h.kind != "emergency" && h.has_triggers) {
            return no(h.path + "/triggers", "only a data, sync, sync_timeout or emergency handler has triggers");
        }
        return true;
    }

    // Latest inputs, a BT leaf's inout ports, resources, call ports
    bool uses(ViewHandler& h) {
        for (std::size_t k = 0; k < h.uses.size(); ++k) {
            ViewUse& u = h.uses[k];
            const std::string port_at = u.path + "/port";
            for (std::size_t j = 0; j < k; ++j)
                if (h.uses[j].port == u.port) return no(port_at, fmt("'%s' is used twice", u.port.c_str()));
            if (find_call(r.calls, u.port)) {
                if (!may_call(h.kind))
                    return no(port_at, "the end of the data, the lifecycle and SAFE_STOP cannot use a call port");
                if (u.optional)
                    return no(u.path + "/optional",
                              "optional is a latest input's: a call port is a permission to call");
                continue;
            }
            if (find_call(r.serves, u.port))
                return no(port_at,
                          fmt("'%s' is a serve port: its requests are its serve handler's, not something to use",
                              u.port.c_str()));
            const ScaffoldPort* in = find_port(r.inputs, u.port);
            const bool latest = in && role(*in) == "latest", inout = find_port(r.inouts, u.port) != nullptr,
                       resource = find_port(r.resources, u.port) != nullptr;
            if (in && !latest)
                return no(
                    port_at,
                    fmt("'%s' is %s: a handler uses latest inputs and resources, and a trigger is its own handler's",
                        u.port.c_str(), role(*in).c_str()));
            if (find_port(r.emergencies, u.port))
                return no(port_at, fmt("'%s' is the emergency's input: a handler uses latest inputs and resources",
                                       u.port.c_str()));
            if (!latest && !inout && !resource)
                return no(port_at, find_port(r.outputs, u.port)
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
        return true;
    }

    // Outputs, from a handler that sends
    bool emits(const ViewHandler& h) {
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
            if (!find_port(r.outputs, h.emits[k])) return no(emit_at, fmt("'%s' is not an output", h.emits[k].c_str()));
            for (std::size_t j = 0; j < k; ++j)
                if (h.emits[j] == h.emits[k]) return no(emit_at, fmt("'%s' is emitted twice", h.emits[k].c_str()));
        }
        return true;
    }

    // An algorithm's data or sync handler's, or its trigger port's, not both
    bool max_wait(const ViewHandler& h) {
        if (!h.max_wait.empty()) {
            if (device)
                return no(h.path + "/max_wait", "MAX_WAIT is an algorithm's data, sync, reply or serve handler's");
            for (const auto& t : h.triggers)
                if (const ScaffoldPort* in = find_port(r.inputs, t); in && !in->max_wait.empty())
                    return no(h.path + "/max_wait",
                              fmt("max_wait is given twice: on the input '%s' and on its handler", t.c_str()));
        }
        return true;
    }

    // operator(): a class the spec says is a class, whose one start source no given handler takes
    void choose_call_operator() {
        std::size_t sources = syncs.empty() ? 0 : 1;
        sources += period.empty() ? 0 : 1;
        for (const auto& i : r.inputs) sources += role(i) == "trigger" ? 1 : 0;
        const bool source_given = std::any_of(r.handlers.begin(), r.handlers.end(), [](const ViewHandler& h) {
            return h.kind == "data" || h.kind == "sync" || h.kind == "sync_timeout" || h.kind == "period" ||
                   h.kind == "emergency";
        });
        r.call_operator = kind == "algorithm" && r.form == "class" && sources == 1 && !source_given &&
                          r.calls.empty() && r.serves.empty();
    }

    // fw's own for each start source none of the given ones takes
    std::vector<ViewHandler> with_fws_own() const {
        std::vector<ViewHandler> all = r.handlers;
        for (auto& d : derived_handlers(r, actuator, period)) {
            const bool taken = std::any_of(r.handlers.begin(), r.handlers.end(),
                                           [&](const ViewHandler& h) { return same_source(h, d); }) ||
                               ((device || plugin) && r.handlers_given && is_lifecycle(d.kind));
            if (!taken) all.push_back(std::move(d));
        }
        return all;
    }

    // What starts it, then the end of the data and the lifecycle; handlers of one kind in the order of their ports. A
    // SYNC_TIMEOUT comes right after the ON_SYNC whose group it waits for
    void in_order(std::vector<ViewHandler>& all) const {
        const std::vector<std::string> order =
            plugin   ? std::vector<std::string>{"data",     "serve",      "eos",     "configure",
                                                "activate", "deactivate", "cleanup", "file_changed"}
            : device ? std::vector<std::string>{"read", "data", "configure", "activate", "deactivate", "cleanup"}
            : bt     ? std::vector<std::string>{"tick",      "start",    "running",    "halted",
                                                "configure", "activate", "deactivate", "cleanup"}
                     : std::vector<std::string>{"data",      "sync", "period",    "reply",    "serve",      "emergency",
                                                "safe_stop", "eos",  "configure", "activate", "deactivate", "cleanup"};
        auto place = [&](const ViewHandler& h) {
            const bool waits = h.kind == "sync_timeout";
            const auto rank = std::find(order.begin(), order.end(), waits ? "sync" : h.kind) - order.begin();
            long input = 0;  // a data handler's trigger, a group's first, a reply's call port, a serve handler's port
            if (h.kind == "data" || h.kind == "sync" || waits)
                for (std::size_t i = 0; i < r.inputs.size(); ++i)
                    if (r.inputs[i].name == h.triggers[0]) input = static_cast<long>(i);
            for (const auto* list : {&r.calls, &r.serves})
                for (std::size_t i = 0; i < list->size(); ++i)
                    if ((*list)[i].name == (h.kind == "reply" ? h.call : h.kind == "serve" ? h.serve : std::string()))
                        input = static_cast<long>(i);
            return std::make_tuple(static_cast<long>(rank), input, waits);
        };
        std::stable_sort(all.begin(), all.end(),
                         [&](const ViewHandler& a, const ViewHandler& b) { return place(a) < place(b); });
    }

    // Each handler is a member function of its own
    bool own_methods(const std::vector<ViewHandler>& all) {
        for (std::size_t n = 0; n < all.size(); ++n)
            for (std::size_t m = 0; m < n; ++m)
                if (all[n].method == all[m].method) {
                    const ViewHandler& given = all[n].path.empty() ? all[m] : all[n];
                    return no(given.path + (given.has_method ? "/method" : ""),
                              fmt("'%s' is the method of another handler: each handler is a member function of its own",
                                  given.method.c_str()));
                }
        return true;
    }

    // Each latest input, inout port and resource is used, and each output sent, by a handler (register.hpp:
    // all_latest_used, all_resources_used, all_outputs_emitted); operator() and a function take them all
    bool every_port_used() {
        const std::vector<ViewHandler>& all = r.handlers;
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
                    if ((list != &r.inputs || role(p) == "latest") && (list != &r.resources || !device) &&
                        !used(p.name))
                        return no(p.path, fmt("'%s' is used by no handler: add it to a handler's uses, or remove it",
                                              p.name.c_str()));
            if (!device)
                for (const auto& o : r.outputs)
                    if (!sent(o))
                        return no(o.path, fmt("'%s' is sent by no handler: add it to a handler's emits, or remove it",
                                              o.name.c_str()));
            for (const auto& c : r.calls) {
                if (used(c.name)) continue;
                const bool callable = std::any_of(all.begin(), all.end(), [&](const ViewHandler& h) {
                    return may_call(h.kind) && !(h.kind == "reply" && h.call == c.name);
                });
                return no(c.path,
                          callable
                              ? fmt("'%s' is used by no handler: add it to the uses of the handler that calls it",
                                    c.name.c_str())
                              : fmt("nothing calls '%s': give the block a trigger input, a period or a serve port, "
                                    "whose handler calls it",
                                    c.name.c_str()));
            }
        }
        return true;
    }

    BlockRequest& r;
    const std::string& kind;
    const std::string& period;
    const bool device, stateful, bt, plugin, actuator;
    std::vector<std::string> syncs;                // the sync inputs
    std::vector<std::vector<std::string>> groups;  // those that each sync handler pairs, fw's own among them
    std::string lone_at, lone_why;                 // the first group with one input
};

// The checks, a method for each part of the request, in the order their messages were always given in; then the file.
// What a spec leaves out is filled in on the way (a port's role, the form).
class BlockScaffold {
public:
    BlockScaffold(BlockRequest& request, bool write_it, SpecResult& result)
        : r(request), write(write_it), out(result) {}

    int run() {
        out.actuator = actuator;
        const bool ok = class_by_its_handlers() && services_known() && named() && boundary_ports() && plugin_ports() &&
                        period_given() && actuator_ports() && device_ports() && leaf_ports() && driver_ports() &&
                        started() && port_options() && handlers_and_options() && project() && place();
        return ok ? write_file() : 1;
    }

private:
    bool fail(const std::string& path, const std::string& flag, const std::string& message) {
        return refuse(r.from_spec, write, out, path, flag, message);
    }

    static const ScaffoldPort* with_role(const std::vector<ScaffoldPort>& ports, const char* role) {
        const auto p = std::find_if(ports.begin(), ports.end(), [&](const ScaffoldPort& x) { return x.role == role; });
        return p == ports.end() ? nullptr : &*p;
    }

    // The role an input will have; empty when fw cannot tell
    std::string role_of(const ScaffoldPort& input) const {
        return !input.role.empty() ? input.role : bt ? "latest" : as_class || inputs.size() == 1 ? "trigger" : "";
    }

    // A spec with handlers is a class: a function has none; nor does one call or serve
    bool class_by_its_handlers() {
        const bool services = !r.calls.empty() || !r.serves.empty();
        if (r.from_spec && (!r.handlers.empty() || services) &&
            (kind == "algorithm" || kind == "bt_action" || kind == "bt_condition")) {
            if (r.form == "function")
                return fail(!r.handlers.empty() ? "/handlers"
                            : !r.calls.empty()  ? "/calls"
                                                : "/serves",
                            "",
                            !r.handlers.empty()
                                ? "a function has no handlers: give the form class"
                                : "a function neither calls nor serves: CALLS and SERVES are a class's");
            if (services) out.forced_by = "it calls or serves: CALLS and SERVES are a class's";
            else if (!as_class) out.forced_by = "it has handlers";
            as_class = true;
        }
        return true;
    }

    bool services_known() {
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
        return true;
    }

    bool named() {
        if (actuator && kind != "algorithm")
            return fail(device_out->path, ":device is an algorithm's output, one that writes a device",
                        "device: true is an algorithm's output, one that writes a device");
        if (!is_identifier(name))
            return fail(
                "/name",
                fmt("'%s' cannot be a block's name: it is a C++ name (letters, digits and _, not starting with a digit)",
                    name.c_str()),
                "");
        return true;
    }

    // The ROS boundary and mcap drivers: ports and types; a ROS service's .srv
    bool boundary_ports() {
        if (!boundary) return true;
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
        }
        return true;
    }

    // A filesystem plugin: its PREFIX, its write ports (each with a QUEUE), its PARAMS
    bool plugin_ports() {
        for (const auto& i : inputs)
            if (i.coalesce && !plugin)
                return fail(i.path + "/coalesce", "", "COALESCE is a filesystem plugin's write port's");
        for (const auto& o : outputs)
            if (o.guaranteed && !plugin)
                return fail(o.path + "/guaranteed", "",
                            "GUARANTEED is a filesystem plugin's output's: it has a value once configure is done");
        if (!plugin) return true;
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
        return true;
    }

    bool period_given() {
        period = !r.period_cpp.empty() ? r.period_cpp : r.period_arg.empty() ? "" : chrono_period(r.period_arg);
        if (!r.period_arg.empty() && period.empty())
            return fail(r.period_path,
                        fmt("--period %s: a whole number above 0 and ns, us, ms or s, as 100ms", r.period_arg.c_str()),
                        "");
        return true;
    }

    // An algorithm that writes a device: its commands, their watchdogs, its emergency
    bool actuator_ports() {
        if (!actuator && (!emergencies.empty() || !r.watchdogs.empty()))
            return fail(
                !emergencies.empty() ? emergencies[0].path : r.watchdogs[0][2],
                "--emergency and --watchdog stop what writes a device: give the output it writes as --output <port>=<type>:device",
                "an emergency input and a watchdog stop what writes a device: give an output device: true, or a safe_stop handler");
        if (!actuator) return true;
        // The flags say what its commands are; work of its own every period takes a spec
        if (!r.from_spec && (!period.empty() || as_class))
            return fail(r.period_path,
                        fmt("%s: an algorithm that writes a device is always a class, run by its commands",
                            !period.empty() ? "--period" : "--class"),
                        "");
        if (r.form == "function") return fail("/form", "", "an algorithm that writes a device is a class");
        if (emergencies.size() > 1)
            return fail(emergencies[1].path,
                        fmt("one --emergency port ('%s' is a second)", emergencies[1].name.c_str()),
                        fmt("one emergency handler ('%s' is a second)", emergencies[1].name.c_str()));
        if (const auto* w = with_role(inputs, "sync"))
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
        out.forced_by = device_out ? "it writes a device" : "it has a safe_stop handler";
        return true;
    }

    bool device_ports() {
        if (!device) return true;
        if (as_class) return fail("/form", "--class: a device is always a class", "");
        if (!resources.empty())
            return fail(
                resources[0].path,
                fmt("a device has no resources ('%s'): it holds its connection itself", resources[0].name.c_str()), "");
        if (const auto* w = with_role(inputs, "sync"))
            return fail(
                w->path,
                fmt("%s:sync: what a device writes is a trigger input; its parameters are latest", w->name.c_str()),
                fmt("'%s' is sync: what a device writes is a trigger input; its parameters are latest",
                    w->name.c_str()));
        for (auto& i : inputs)
            if (i.role.empty()) i.role = "trigger";  // each is something it writes
        if (outputs.empty() && !with_role(inputs, "trigger"))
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
        return true;
    }

    // A BT leaf's
    bool leaf_ports() {
        if (!bt && !inouts.empty())
            return fail(inouts[0].path, "--inout is a BT leaf's port (fw::InOut); --kind bt_action or bt_stateful",
                        "inout is a BT leaf's port (fw::InOut)");
        if (kind == "bt_condition" && (!outputs.empty() || !inouts.empty())) {
            const ScaffoldPort& w = (!outputs.empty() ? outputs : inouts)[0];
            return fail(w.path,
                        fmt("a condition writes nothing ('%s'); a leaf that writes is a bt_action", w.name.c_str()),
                        "");
        }
        if (bt) {
            if (const auto w = std::find_if(
                    inputs.begin(), inputs.end(),
                    [](const ScaffoldPort& p) { return !p.role.empty() && p.role != "latest"; });
                w != inputs.end())
                return fail(w->path,
                            fmt("%s:%s: a BT leaf's inputs are latest; its tree ticks it, not its data",
                                w->name.c_str(), w->role.c_str()),
                            fmt("'%s' is %s: a BT leaf's inputs are latest; its tree ticks it, not its data",
                                w->name.c_str(), w->role.c_str()));
            if (!period.empty()) return fail(r.period_path, "--period: a BT leaf is ticked by its tree", "");
            const auto w = std::find_if(resources.begin(), resources.end(), [](const ScaffoldPort& p) {
                return p.role == "write" || p.role == "read_write";
            });
            if (kind == "bt_condition" && w != resources.end())
                return fail(
                    w->path,
                    fmt("a condition writes nothing ('%s'); a leaf that writes is a bt_action", w->name.c_str()), "");
            if (kind == "bt_stateful") out.forced_by = "a stateful action is a class";
        }
        for (const char* reserved : {"name", "child", "children"})
            for (const auto* list : {&inputs, &outputs, &inouts})
                if (const auto w = std::find_if(list->begin(), list->end(),
                                                [&](const ScaffoldPort& p) { return p.name == reserved; });
                    bt && w != list->end())
                    return fail(w->path,
                                fmt("'%s' is a reserved word of tree files and cannot be a BT leaf's port", reserved),
                                "");
        return true;
    }

    bool driver_ports() {
        if (driver && as_class) return fail("/form", "a driver is a function; --class is for an algorithm", "");
        if (driver && !resources.empty())
            return fail(resources[0].path, fmt("a driver has no resources ('%s')", resources[0].name.c_str()), "");
        if (driver && (inputs.size() > 1 || (inputs.size() == 1 && inputs[0].name != "params"))) {
            const auto wrong = std::find_if(inputs.begin(), inputs.end(),
                                            [](const ScaffoldPort& p) { return p.name != "params"; });
            return fail(wrong->path, fmt("a driver's only input is 'params', not '%s'", wrong->name.c_str()), "");
        }
        if (driver && !inputs.empty() && !inputs[0].role.empty())
            return fail(inputs[0].path,
                        "a driver's params are not trigger, latest or sync: it reads them when it wants", "");
        return true;
    }

    // What starts an algorithm: the registration's rules, said before a file is written. One that writes a device was
    // checked above: a class run by its commands
    bool started() {
        if (kind != "algorithm" || actuator) return true;
        auto count = [&](const char* role) {
            return std::count_if(inputs.begin(), inputs.end(), [&](const ScaffoldPort& p) { return p.role == role; });
        };
        const auto syncs = count("sync"), unset = count("");
        if (syncs == 1) {
            const auto* w = with_role(inputs, "sync");
            return fail(w->path,
                        "a sync input is paired with another by time stamp: give two or more, or make it trigger", "");
        }
        // A spec that leaves its form out is a class when more than one thing starts it; one that says class is told
        // why it cannot be a function
        if (r.from_spec && (r.form.empty() || as_class)) {
            const auto alone = count("trigger") + (as_class || inputs.size() == 1 ? unset : 0) + (syncs > 0 ? 1 : 0) +
                               (period.empty() ? 0 : 1);
            if (alone > 1) {
                as_class = true;
                if (r.calls.empty() && r.serves.empty())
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
        return true;
    }

    // A port's options: each where the registration takes it (register.hpp, ports.md)
    bool port_options() {
        if (!r.from_spec) return true;
        for (const auto* list : {&inputs, &emergencies})
            for (const auto& i : *list) {
                const std::string role = list == &emergencies ? "trigger" : role_of(i);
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
        return true;
    }

    // The handlers fw writes: a spec's as given, and fw's own for each start source none of them takes; the flags give
    // none
    bool handlers_and_options() {
        if (!r.from_spec) {
            r.handlers = derived_handlers(r, actuator, period);
            return true;
        }
        HandlerRules rules(r, actuator, period);
        if (!rules.resolve()) return fail(rules.at, "", rules.why);
        return optional_inputs() && block_options();
    }

    // An input's optional: a latest input of the one handler of a function or of operator()
    bool optional_inputs() {
        const bool single = (kind == "algorithm" && (!as_class || r.call_operator)) ||
                            ((kind == "bt_action" || kind == "bt_condition") && !as_class);
        for (const auto& i : inputs) {
            if (!i.optional) continue;
            if (!single)
                return fail(i.path + "/optional", "",
                            "an input's optional is the one handler's of a function or of operator(); a class with "
                            "handlers says it in a handler's uses (uses[].optional)");
            const std::string role = role_of(i);
            if (role != "latest")
                return fail(i.path + "/optional", "",
                            fmt("optional is a latest input's (fw::Optional<const T&>), and '%s' is %s", i.name.c_str(),
                                role.empty() ? "given no role" : role.c_str()));
        }
        return true;
    }

    // OPTIONS (register.hpp, validate.cpp)
    bool block_options() {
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
        if ((o.sync_exact || !o.sync_slop.empty()) && !with_role(inputs, "sync"))
            return fail(at_o + (o.sync_exact ? "/sync_exact" : "/sync_slop"), "",
                        "SYNC_EXACT and SYNC_SLOP pair a block's sync inputs, and it has none");
        if (o.reentrant && !(kind == "algorithm" && (!as_class || r.call_operator)))
            return fail(at_o + "/reentrant", "",
                        "FW_REENTRANT is a block's with one data handler, a function or operator(); split a class "
                        "into blocks, or share its state through a resource");
        return true;
    }

    // The project and its types
    bool project() {
        root = r.root.empty() ? project_root_from(fs::current_path()) : project_root_from(r.root);
        if (root.empty())
            return fail("", "no package.xml in this folder or above; run it in the project or give --root", "");
        // This project's own types (fw types): the header that declares one is included. What could not be read leaves
        // those types unknown, which does not compile, so it is not an error here.
        std::vector<std::string> unread;
        std::map<std::string, std::string> wires{{"fw/File", ""}};  // the .msg each type crosses as; empty: none
        for (const auto& t : collect_types(root, unread, r.unsaved_files)) {
            listed.insert(t.id);
            types.know(t);
            wires.emplace(t.id, t.wire);
        }
        canonical_types(r, types);
        if (!boundary) return true;
        // A ROS topic carries a .msg: a type with no .msg form cannot cross it (register.hpp's all_wire), and /tf has
        // messages of its own (src/validate.cpp)
        for (const auto* list : {&inputs, &outputs})
            for (const auto& p : *list) {
                const auto known = wires.find(p.type);
                const std::string& wire = known == wires.end() ? p.type : known->second;
                if (known != wires.end() && wire.empty())
                    return fail(
                        p.path + "/type", "",
                        fmt("%s has no .msg form (fw types: in-process); a ROS topic carries a .msg, or a type registered with one",
                            p.type.c_str()));
                if (kind == "tf_output" && wire != "geometry_msgs/msg/TransformStamped" &&
                    wire != "tf2_msgs/msg/TFMessage")
                    return fail(p.path + "/type", "",
                                "a TF output's ports are geometry_msgs/msg/TransformStamped or tf2_msgs/msg/TFMessage, "
                                "or a type registered with one of them (fw/TransformStamped)");
            }
        return true;
    }

    // Where the file goes
    bool place() {
        const fs::path rel = r.edit_mode && !r.edit_file.empty()
                                 ? fs::path(r.edit_file)
                                 : (plugin ? fs::path("filesystem") / "plugins"
                                           : fs::path(driver || kind == "mcap_driver" ? "drivers"
                                                      : device                        ? "devices"
                                                                                      : "algorithms")) /
                                       name / (name + ".cpp");
        file = fs::path(root) / rel;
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
        return true;
    }

    int write_file() {
        std::string text = block_text(r, period, watchdogs, types, out);
        out.packages = types.ros_packages;
        out.fw_packages = types.fw_packages;
        // What does not build is said with flags as with a spec: a TODO_ found only by reading the file is easy to miss
        out.warnings = type_warnings(r, types, listed, root);
        for (auto& w : todo_warnings(r, text, !out.warnings.empty())) out.warnings.push_back(std::move(w));
        // The packages its types come from: added to the build's two files (dry-run when !write so preview matches);
        // the file says what it needs only when they could not be
        out.ros_build = types.ros;
        out.fw_libraries = types.fw_libraries;
        BuildNeeds needs;
        if (types.links_anything()) {
            if (write) {
                needs = add_build_needs(root, types);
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
        print_warnings(out, r.from_spec);
        if (!write_new_file(root, out.file, text, r.json_out)) return 1;
        out.wrote.push_back(out.file);
        out.added = needs.added;
        out.left = needs.left;
        if (!r.json_out) {
            if (device && !outputs.empty() && period.empty())
                std::printf(
                    "fw scaffold: it has no PERIOD: the graph says how often it reads (period:), or it runs in a group\n");
            print_needs(needs);
        }
        return 0;
    }

    BlockRequest& r;
    const bool write;
    SpecResult& out;

    const std::string& name = r.name;
    const std::string& kind = r.kind;
    std::vector<ScaffoldPort>& inputs = r.inputs;
    std::vector<ScaffoldPort>& outputs = r.outputs;
    std::vector<ScaffoldPort>& resources = r.resources;
    std::vector<ScaffoldPort>& inouts = r.inouts;
    std::vector<ScaffoldPort>& emergencies = r.emergencies;
    bool& as_class = r.as_class;
    const bool bt = is_bt_kind(kind);
    const bool device = kind == "device";
    const bool driver = kind == "driver";
    const bool plugin = kind == "fs_plugin";
    const bool boundary = is_boundary_kind(kind);
    // An algorithm that writes a device (an actuator): one of its outputs is :device; or, in a spec, one with a
    // safe_stop handler, which may write no device: its SAFE_STOP sends nothing
    const ScaffoldPort* const device_out = with_role(outputs, "device");
    const bool actuator = device_out || (r.from_spec && kind == "algorithm" &&
                                         std::any_of(r.handlers.begin(), r.handlers.end(),
                                                     [](const ViewHandler& h) { return h.kind == "safe_stop"; }));

    std::string period;  // a std::chrono expression; empty: none
    Watchdogs watchdogs;
    std::string root;
    ScaffoldTypes types;           // with this project's own (fw types)
    std::set<std::string> listed;  // every ID fw types lists
    fs::path file;
};

}  // namespace

int scaffold_block(BlockRequest& r, bool write, SpecResult& out) { return BlockScaffold(r, write, out).run(); }

}  // namespace fw_cli
