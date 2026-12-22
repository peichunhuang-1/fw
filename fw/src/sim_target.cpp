// The run's target (sim-protocol.md): blocks outside it are removed; under the sim target
// the blocks bound to the world are replaced by bridges with their ports (sim_bridge.hpp).

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "fw/driver.hpp"
#include "fw/registry.hpp"
#include "model.hpp"
#include "sim_bridge.hpp"

namespace fw::internal {

void SimDeviceInstance::invoke(std::size_t handler, Invocation& inv) {
    const bool reads = !inv.block->outputs.empty();
    if (reads && handler == 0) {
        std::lock_guard<std::mutex> l(state->mu);
        for (std::size_t j = 0; j < state->latest.size() && j < inv.outputs.size(); ++j) {
            if (!state->latest[j]) continue;
            inv.outputs[j] = std::move(*state->latest[j]);
            state->latest[j].reset();
        }
        return;
    }
    const std::size_t i = reads ? handler - 1 : handler;
    if (i < inv.inputs.size() && inv.inputs[i] && state->publish) state->publish(i, *inv.inputs[i]);
}

// A source bridge's loop: it sends nothing itself (each world message is sent as its subscription receives it), so it
// waits until the box deactivates, as a driver that never ends
void run_source(DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::seconds(1))) {}
}

namespace {

std::string block_of(const std::string& end) {
    if (end.find("://") != std::string::npos) return {};
    return end.substr(0, end.find('.'));
}

bool in_target(const GraphSpec::Block& b, Target t) {
    return b.targets.empty() || std::find(b.targets.begin(), b.targets.end(), t) != b.targets.end();
}

// scaffold: the type has no .msg form yet, so fw scaffold --kind adapter can write its TypeAdapter (one with another
// .msg form is changed by hand: a type has one)
std::string adapter_hint(const std::string& cpp, const std::string& type, const std::string& world,
                         bool scaffold = false) {
    if (cpp.empty() || type.rfind("fw/", 0) == 0) return "";  // fw's own types are not registered again
    return "; to bind it, register " + cpp + " with that message (FW_REGISTER_TYPE(" + cpp + ", \"" + type + "\", " +
           [&] {
               std::string m = world;
               for (std::size_t p; (p = m.find('/')) != std::string::npos;) m.replace(p, 1, "::");
               return m;
           }() +
           ") and a rclcpp::TypeAdapter" +
           (scaffold ? "; fw scaffold " + type + " --kind adapter --to " + world + " writes it)" : std::string(")"));
}

class Expander {
public:
    Expander(GraphSpec& g, LoadReport& r) : g_(g), report_(r) {}

    void run() {
        remove_other_targets();
        if (g_.target != Target::sim) return;
        if (!g_.sim) {
            for (const auto& b : g_.blocks)
                if (!b.sim.empty()) return;  // the graph file reported it
            report_.error({},
                          "the graph has no sim target: sim:, or a block bound to the world, with its robot in "
                          "robots: <name>: { kind, path } (the editor's Add robot…)");
            return;
        }
        if (!g_.sim_robot()) {  // a graph file says so when it is read; a graph made in code may not have one
            report_.error({}, "the sim target needs the robot it drives: robots: <name>: { kind, path }");
            return;
        }
        if (!robot().described) {
            // The robot is named only: what it has, and so a block only in the world, is known once a box connects.
            // Until then (fw check) the other bindings are checked against the block's own ports only.
            std::set<std::string> later;
            for (const auto& b : g_.blocks)
                if (b.kind.empty() && b.type.empty() && !b.sim.empty()) later.insert(b.name);
            remove(later);
        }
        for (auto& b : g_.blocks) {
            if (b.sim.empty()) {
                const auto* d = descriptor_of(b);
                if (d && d->kind == BlockKind::device)
                    report_.error(at_block(b.name),
                                  "device '" + b.name +
                                      "' would open its hardware under the sim target; "
                                      "bind its ports to the world (sim: { <port>: <resource> }), or give it "
                                      "targets: [real]");
                else if (d && d->kind == BlockKind::driver && !d->mcap_player)
                    report_.warning(at_block(b.name),
                                    "driver '" + b.name +
                                        "' runs as it is under the sim target; if it "
                                        "reads hardware, bind its outputs to the world (sim:) or give it "
                                        "targets: [real]");
                continue;
            }
            bridge(b);
        }
        drop_edges(unused_inputs_);
    }

private:
    GraphSpec& g_;
    LoadReport& report_;
    std::set<std::string> unused_inputs_;  // block.input: inputs of a replaced block its bridge does not have

    void remove_other_targets() {
        std::set<std::string> gone;
        for (const auto& b : g_.blocks)
            if (!in_target(b, g_.target)) gone.insert(b.name);
        remove(gone);
    }

    // These blocks and their connections, groups' places and taps
    void remove(const std::set<std::string>& gone) {
        if (gone.empty()) return;
        g_.blocks.erase(std::remove_if(g_.blocks.begin(), g_.blocks.end(),
                                       [&](const GraphSpec::Block& b) { return gone.count(b.name) > 0; }),
                        g_.blocks.end());
        g_.edges.erase(std::remove_if(g_.edges.begin(), g_.edges.end(),
                                      [&](const GraphSpec::Edge& e) {
                                          return gone.count(block_of(e.from)) > 0 || gone.count(block_of(e.to)) > 0;
                                      }),
                       g_.edges.end());
        for (auto& gr : g_.groups)
            gr.blocks.erase(std::remove_if(gr.blocks.begin(), gr.blocks.end(),
                                           [&](const std::string& n) { return gone.count(n) > 0; }),
                            gr.blocks.end());
        g_.taps.erase(
            std::remove_if(g_.taps.begin(), g_.taps.end(),
                           [&](const TapSpec& t) { return !t.output.empty() && gone.count(block_of(t.output)) > 0; }),
            g_.taps.end());
    }

    void drop_edges(const std::set<std::string>& to) {
        if (to.empty()) return;
        g_.edges.erase(std::remove_if(g_.edges.begin(), g_.edges.end(),
                                      [&](const GraphSpec::Edge& e) { return to.count(e.to) > 0; }),
                       g_.edges.end());
    }

    // The robot the sim target drives (run: there is one)
    const GraphSpec::Robot& robot() const { return *g_.sim_robot(); }

    const RobotDescription::Resource* resource(const GraphSpec::Block& b, const std::string& port, bool actuator) {
        const auto& name = b.sim.at(port);
        auto it = robot().resources.find(name);
        if (it == robot().resources.end()) return nullptr;  // the graph file reported it
        if (it->second.actuator != actuator) {
            report_.error(
                at_block(b.name),
                "block '" + b.name + "' sim '" + port + "': '" + name + "' is " +
                    (it->second.actuator ? "an actuator, which the world is written"
                                         : "a sensor, which the world sends") +
                    "; " + (actuator ? "an input written to the world binds an actuator" : "an output binds a sensor"));
            return nullptr;
        }
        return &it->second;
    }

    // The port's .msg form must be the resource's message type
    template <class P>
    bool same_type(const GraphSpec::Block& b, const P& p, const RobotDescription::Resource& r) {
        const std::string ref = "'" + b.name + "." + p.name + "'";
        if (p.wire.empty()) {
            report_.error(at_block(b.name),
                          ref + " has the in-process type '" + std::string(p.type) +
                              "' (no .msg form), so it "
                              "cannot be bound to the world's '" +
                              b.sim.at(p.name) + "' (" + r.type + ")" +
                              adapter_hint(std::string(p.type_cpp), std::string(p.type), r.type, true));
            return false;
        }
        if (std::string(p.wire) != r.type) {
            report_.error(at_block(b.name),
                          ref + " has the type '" + std::string(p.type) + "' (.msg form " + std::string(p.wire) +
                              ") and the world's '" + b.sim.at(p.name) + "' is " + r.type +
                              (std::string(p.type) == std::string(p.wire)
                                   ? std::string()
                                   : adapter_hint(std::string(p.type_cpp), std::string(p.type), r.type)));
            return false;
        }
        if (!p.codec) {
            report_.error(at_block(b.name), ref + ": block type '" + b.type +
                                                "' was built without ROS 2, so its port cannot be "
                                                "serialized");
            return false;
        }
        return true;
    }

    void bridge(GraphSpec::Block& b) {
        const BlockDescriptor* orig = b.kind.empty() && b.type.empty() ? nullptr : descriptor_of(b);
        if (!orig && !(b.kind.empty() && b.type.empty())) return;  // an unknown type: resolve reports it
        if (!orig) return sim_only(b);
        if (orig->kind == BlockKind::device) return device(b, *orig);
        if (orig->kind == BlockKind::driver) return source(b, *orig);
        report_.error(at_block(b.name), "block '" + b.name +
                                            "' has sim:, which replaces a block that touches hardware (a "
                                            "device or a driver); an algorithm runs as it is in both targets");
    }

    // Every port of the swapped block the world serves is bound, and every binding names such a port
    bool bound(const GraphSpec::Block& b, const BlockDescriptor& d, bool writes) {
        bool ok = true;
        std::set<std::string> ports;
        for (const auto& o : d.outputs) ports.insert(o.name);
        if (writes)
            for (const auto& in : d.inputs)
                if (in.trigger == Trigger::trigger) ports.insert(in.name);
        for (const auto& [port, res] : b.sim)
            if (!ports.count(port)) {
                ok = false;
                report_.error(at_block(b.name), "block '" + b.name + "' sim '" + port + "': '" + b.type + "' has no " +
                                                    (writes ? "output or written input" : "output") + " '" + port +
                                                    "'");
            }
        std::string missing;
        for (const auto& p : ports)
            if (!b.sim.count(p)) missing += (missing.empty() ? "" : ", ") + p;
        if (!missing.empty()) {
            ok = false;
            report_.error(at_block(b.name), "block '" + b.name + "': under the sim target every port it " +
                                                (writes ? "reads or writes" : "sends") + " is bound to the world; " +
                                                missing + (missing.find(',') == std::string::npos ? " is" : " are") +
                                                " not (sim: { " + missing.substr(0, missing.find(',')) +
                                                ": <resource> })");
        }
        return ok;
    }

    void retire_inputs(const GraphSpec::Block& b, const BlockDescriptor& d, bool keep_triggers) {
        for (const auto& in : d.inputs)
            if (!keep_triggers || in.trigger != Trigger::trigger) unused_inputs_.insert(b.name + "." + in.name);
    }

    // Settings of the swapped block that a bridge does not have
    static void clear_settings(GraphSpec::Block& b) {
        b.threads.reset();
        b.queue.clear();
        b.max_wait.clear();
        b.input_timeout.clear();
        b.files.clear();
        b.ros.clear();
        if (b.on_error == OnError::restart) b.on_error = OnError::report;
        b.restart_backoff.reset();
        b.max_restarts.reset();
        b.restart_window.reset();
    }

    void source(GraphSpec::Block& b, const BlockDescriptor& orig) {
        if (!bound(b, orig, false)) return;
        auto d = std::make_shared<BlockDescriptor>();
        d->name = kSimSource;
        d->kind = BlockKind::driver;  // as the block it stands for; its data comes in by its ROS subscriptions
        d->builtin = true;
        d->run = &run_source;
        bool ok = true;
        for (const auto& o : orig.outputs) {
            const auto* r = resource(b, o.name, false);
            if (!r || !same_type(b, o, *r)) {
                ok = false;
                continue;
            }
            d->outputs.push_back(o);
        }
        if (!ok) return;
        retire_inputs(b, orig, false);
        clear_settings(b);
        for (const auto& o : d->outputs) {
            RosPort rp;
            rp.topic = robot().resources.at(b.sim.at(o.name)).topic;
            if (o.stamped) rp.stamp = RosStamp::world;
            b.ros[o.name] = rp;
        }
        b.kind.clear();
        b.type = kSimSource;
        b.bridge = std::move(d);
    }

    // A port of a block only in the world takes the type of the inputs it feeds when that type's .msg form is the
    // world's message (fw/Image for sensor_msgs/msg/Image): the bridge decodes into it through its TypeAdapter, as a
    // driver's bridge does. With no such input, or inputs of different types, it keeps the world's type.
    void take_consumers_type(const GraphSpec::Block& b, const std::string& port, const std::string& world,
                             OutputPortDesc& o) {
        const std::string from = b.name + "." + port;
        const InputPortDesc* taken = nullptr;
        for (const auto& e : g_.edges) {
            if (e.from != from) continue;
            const auto dot = e.to.find('.');
            if (dot == std::string::npos || e.to.find("://") != std::string::npos) continue;
            const std::string to_block = e.to.substr(0, dot), to_port = e.to.substr(dot + 1);
            const GraphSpec::Block* cb = nullptr;
            for (const auto& x : g_.blocks)
                if (x.name == to_block) cb = &x;
            const BlockDescriptor* cd = cb ? descriptor_of(*cb) : nullptr;
            if (!cd) continue;
            for (const auto& in : cd->inputs) {
                if (in.name != to_port || in.generic || std::string(in.type) == world) continue;
                if (std::string(in.wire) != world || !in.codec) continue;
                if (taken && std::string(taken->type) != std::string(in.type)) return;  // they differ: the world's type
                taken = &in;
            }
        }
        if (!taken) return;
        o.type = taken->type;
        o.wire = taken->wire;
        o.stamped = taken->stamped;
        o.codec = taken->codec;
        o.type_cpp = taken->type_cpp;
        o.type_file = taken->type_file;
    }

    void sim_only(GraphSpec::Block& b) {
        auto d = std::make_shared<BlockDescriptor>();
        d->name = kSimSource;
        d->kind = BlockKind::driver;  // as the block it stands for; its data comes in by its ROS subscriptions
        d->builtin = true;
        d->run = &run_source;
        bool ok = true;
        for (const auto& [port, name] : b.sim) {
            const auto* r = resource(b, port, false);
            if (!r) {
                ok = false;
                continue;
            }
            const auto* t = fw::world_type(r->type);
            if (!t) {
                ok = false;
                report_.error(at_block(b.name), "block '" + b.name + "' sim '" + port + "': this fw has no " + r->type +
                                                    " for a block only in the world (" +
                                                    (fw::world_type("nav_msgs/msg/Odometry")
                                                         ? "a custom type needs a driver of its own with sim:"
                                                         : "it was built without ROS 2") +
                                                    ")");
                continue;
            }
            OutputPortDesc o = *t;
            o.name = port;
            take_consumers_type(b, port, r->type, o);
            d->outputs.push_back(std::move(o));
        }
        if (!ok) return;
        for (const auto& o : d->outputs) {
            RosPort rp;
            rp.topic = robot().resources.at(b.sim.at(o.name)).topic;
            if (o.stamped) rp.stamp = RosStamp::world;
            b.ros[o.name] = rp;
        }
        b.type = kSimSource;
        b.bridge = std::move(d);
    }

    void device(GraphSpec::Block& b, const BlockDescriptor& orig) {
        if (!bound(b, orig, true)) return;
        auto d = std::make_shared<BlockDescriptor>();
        d->name = kSimDevice;
        d->kind = BlockKind::device;
        d->builtin = true;
        bool ok = true;
        for (const auto& o : orig.outputs) {
            const auto* r = resource(b, o.name, false);
            if (!r || !same_type(b, o, *r)) ok = false;
            else d->outputs.push_back(o);
        }
        for (const auto& in : orig.inputs) {
            if (in.trigger != Trigger::trigger) continue;  // its parameters: the bridge has none
            const auto* r = resource(b, in.name, true);
            if (!r || !same_type(b, in, *r)) ok = false;
            else d->inputs.push_back(in);
        }
        if (!ok) return;
        if (!d->outputs.empty()) {  // handler 0 reads (BlockDescriptor::device_reads), at the swapped device's PERIOD
            HandlerDesc h;
            h.name = "read";
            h.kind = HandlerKind::period;
            if (orig.device_reads()) h.period = orig.handlers[0].period;
            for (std::size_t j = 0; j < d->outputs.size(); ++j) h.emits.push_back(j);
            d->handlers.push_back(std::move(h));
        }
        for (std::size_t i = 0; i < d->inputs.size(); ++i) {
            HandlerDesc h;
            h.name = "write_" + d->inputs[i].name;
            h.kind = HandlerKind::data;
            h.trigger_ports = {i};
            d->handlers.push_back(std::move(h));
        }
        auto state = std::make_shared<SimDeviceState>();
        state->latest.resize(d->outputs.size());
        d->create = [state] { return std::unique_ptr<BlockInstance>(new SimDeviceInstance(state)); };
        retire_inputs(b, orig, true);
        const auto actuate = b.actuate;
        const auto period = b.period;
        clear_settings(b);
        b.actuate = actuate, b.period = period;
        for (const auto& o : d->outputs) {
            RosPort rp;
            rp.topic = robot().resources.at(b.sim.at(o.name)).topic;
            if (o.stamped) rp.stamp = RosStamp::world;
            b.ros[o.name] = rp;
        }
        for (const auto& in : d->inputs) {
            RosPort rp;
            rp.topic = robot().resources.at(b.sim.at(in.name)).topic;
            b.ros[in.name] = rp;
        }
        b.kind.clear();
        b.type = kSimDevice;
        b.bridge = std::move(d);
    }
};

}  // namespace

void expand_target(GraphSpec& g, LoadReport& report) { Expander(g, report).run(); }

}  // namespace fw::internal

namespace fw {
namespace {
std::mutex world_types_mu;
std::map<std::string, std::unique_ptr<OutputPortDesc>>& world_types() {
    static std::map<std::string, std::unique_ptr<OutputPortDesc>> m;
    return m;
}
}  // namespace

void add_world_type(OutputPortDesc port) {
    std::lock_guard<std::mutex> l(world_types_mu);
    port.name = "out";
    const std::string t(port.wire);
    world_types()[t] = std::make_unique<OutputPortDesc>(std::move(port));
}

const OutputPortDesc* world_type(const std::string& type) {
    std::lock_guard<std::mutex> l(world_types_mu);
    auto it = world_types().find(type);
    return it == world_types().end() ? nullptr : it->second.get();
}

}  // namespace fw
