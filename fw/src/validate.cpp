// The load-time checks on a resolved graph (check, in model.hpp): one function each, in the order their messages come.
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#include "fw/params.hpp"
#include "fw/tree_file.hpp"
#include "bt_plan.hpp"
#include "handler_graph.hpp"
#include "model.hpp"
#include "text.hpp"

namespace fw::internal {
namespace {

std::string ms(Duration d) {
    return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(d).count()) + " ms";
}

// Control-loop groups: members in one box, each in one group, of the kinds a cycle can call (devices and
// algorithms) and without handlers of their own timing other than PERIOD (called once a cycle); at least one member
// that runs every cycle (a device that reads, or a PERIOD handler); trigger inputs fed from the group only
void check_groups(const GraphSpec& g, const Model& m, LoadReport& report) {
    std::map<std::string, std::string> group_of;  // block -> group
    std::set<std::string> names;
    for (const auto& gr : g.groups) {
        Where w;
        w.blocks = gr.blocks;
        const std::string what = "group '" + gr.name + "'";
        if (!names.insert(gr.name).second) report.error(w, what + " is declared twice");
        if (!internal::plain_name(gr.name))
            report.error(
                w, what + ": its name is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        std::set<std::string> box;
        std::size_t cycle_starts = 0;
        for (const auto& name : gr.blocks) {
            std::size_t b = 0;
            while (b < g.blocks.size() && g.blocks[b].name != name) ++b;
            if (b == g.blocks.size()) {
                report.error(w, what + ": there is no block '" + name + "'");
                continue;
            }
            if (auto [it, fresh] = group_of.emplace(name, gr.name); !fresh) {
                report.error(at_block(name), "block '" + name + "' is in group '" + it->second + "' and in " + what +
                                                 "; a block runs in one group");
                continue;
            }
            box.insert(m.box[b]);
            const auto& d = *m.desc[b];
            if (d.kind != BlockKind::algorithm && d.kind != BlockKind::device) {
                report.error(at_block(name),
                             what + ": '" + name + "' is " +
                                 (d.kind == BlockKind::driver ? "a driver; a driver runs its own loop, so a group "
                                                                "cannot call it once per cycle: what it reads "
                                                                "belongs in a device (FW_REGISTER_DEVICE)"
                                                              : "not a device or an algorithm"));
                continue;
            }
            for (const auto& h : d.handlers) {
                if (h.kind == HandlerKind::period) ++cycle_starts;  // a device's ON_READ, or PERIOD: once a cycle
                const char* why = h.kind == HandlerKind::reply   ? "CALLS"
                                  : h.kind == HandlerKind::serve ? "SERVES"
                                  : h.sync_timeout               ? "SYNC_TIMEOUT"
                                                                 : nullptr;
                if (!why && h.kind == HandlerKind::data && !h.trigger_ports.empty() &&
                    d.inputs[h.trigger_ports[0]].trigger == Trigger::sync)
                    why = "ON_SYNC";
                if (why)
                    report.error(at_block(name),
                                 what + ": '" + name + "' (" + d.name + ") has " + why +
                                     ", which keeps its own timing; a group's members run when the cycle "
                                     "reaches them");
            }
        }
        if (box.size() > 1) report.error(w, what + " spans boxes; a group runs in one box, on one thread");
        if (cycle_starts == 0 && !gr.blocks.empty())
            report.error(
                w, what +
                       " has nothing that runs every cycle: a cycle starts with its devices' reads (ON_READ) "
                       "and its members' PERIOD handlers, and it has neither, so none of its members would ever run");
    }
    // Trigger inputs of a member come from its group: what arrives at its own time cannot keep the cycle's order (a
    // device in a group is written by its group only). An actuator's emergency input may come from anywhere: it is
    // handled when it comes, not in a cycle
    for (const auto& e : m.edges) {
        const auto to = group_of.find(m.names[e.to.block]);
        if (to == group_of.end()) continue;
        if (m.desc[e.to.block]->inputs[e.to.port].trigger == Trigger::latest)
            continue;  // any source: read when it runs
        bool emergency = false;
        for (const auto& h : m.desc[e.to.block]->handlers)
            emergency = emergency || (h.emergency && !h.trigger_ports.empty() && h.trigger_ports[0] == e.to.port);
        if (emergency) continue;
        const auto from = group_of.find(m.names[e.from.block]);
        if (from != group_of.end() && from->second == to->second) continue;
        Where w;
        w.edges.push_back({m.names[e.from.block] + "." + m.desc[e.from.block]->outputs.at(e.from.port).name,
                           m.names[e.to.block] + "." + m.desc[e.to.block]->inputs[e.to.port].name});
        report.error(w, "connection '" + w.edges[0].first + " -> " + w.edges[0].second + "': '" + m.names[e.to.block] +
                            "' runs in group '" + to->second +
                            "', and its trigger input comes from outside it; make "
                            "the input latest, or put '" +
                            m.names[e.from.block] + "' in the group");
    }
}

// Devices: only an actuator writes one, directly, from its own box, and its SAFE_STOP sends what it writes, so
// the device is sent a stop value whenever the actuator stops
void check_devices(const Model& m, LoadReport& report) {
    for (const auto& e : m.edges) {
        const auto& to = *m.desc[e.to.block];
        if (to.kind != BlockKind::device || to.inputs[e.to.port].trigger == Trigger::latest) continue;
        const auto& from = *m.desc[e.from.block];
        Where w;
        w.edges.push_back({m.names[e.from.block] + "." + from.outputs.at(e.from.port).name,
                           m.names[e.to.block] + "." + to.inputs[e.to.port].name});
        const std::string conn = "connection '" + w.edges[0].first + " -> " + w.edges[0].second + "'";
        if (m.box[e.from.block] != m.box[e.to.block]) {
            report.error(w, conn + ": device '" + m.names[e.to.block] + "' is written from box '" +
                                m.box[e.from.block] + "'; a device is written where it is, from its own box '" +
                                m.box[e.to.block] + "' (put '" + m.names[e.from.block] + "' there)");
            continue;
        }
        const auto stop = from.safe_stop_handler();
        if (!stop) {
            report.error(w,
                         conn + ": only an actuator writes a device: '" + m.names[e.from.block] + "' (" + from.name +
                             ") has no SAFE_STOP, so nothing would stop the hardware when its commands stop; declare "
                             "SAFE_STOP(&Cls::fn, EMITS(\"" +
                             from.outputs.at(e.from.port).name + "\"))");
            continue;
        }
        const auto& em = from.handlers[*stop].emits;
        if (std::find(em.begin(), em.end(), e.from.port) == em.end())
            report.error(w, conn + ": '" + from.name + "' writes device '" + m.names[e.to.block] + "' from '" +
                                from.outputs.at(e.from.port).name +
                                "', but its SAFE_STOP does not EMITS it: the device "
                                "would get no stop value");
    }
}

// Lockstep (sim-protocol.md): a step's data is all handled before time moves on, but outside a group
// a box's workers handle links in parallel, so a block that reads a latest input fed by another block may see it
// before or after that block's output of the same step. A note per box: such blocks belong in a group, or the box
// runs with workers: 1, where it must reproduce bit for bit
void check_lockstep_order(const GraphSpec& g, const Model& m, LoadReport& report) {
    if (g.target != Target::sim || !g.sim || g.sim->mode != SimSpec::Mode::lockstep) return;
    std::set<std::string> grouped;
    for (const auto& gr : g.groups) grouped.insert(gr.blocks.begin(), gr.blocks.end());
    std::map<std::string, std::vector<std::string>> by_box;  // box -> its blocks (block.input) that may race
    for (const auto& e : m.edges) {
        const auto b = e.to.block;
        if (e.from.block == b || grouped.count(m.names[b])) continue;
        const auto& in = m.desc[b]->inputs[e.to.port];
        if (in.trigger != Trigger::latest) continue;
        const auto it = g.boxes.find(m.box[b]);
        if ((it == g.boxes.end() ? BoxSpec{}.workers : it->second.workers) < 2) continue;
        auto& list = by_box[m.box[b]];
        const std::string ref = m.names[b] + "." + in.name;
        if (std::find(list.begin(), list.end(), ref) == list.end()) list.push_back(ref);
    }
    for (const auto& [box, refs] : by_box) {
        std::string names;
        Where w = at_box(box);
        for (const auto& r : refs) {
            names += (names.empty() ? "" : ", ") + r;
            w.ports.push_back(r);
        }
        report.add({Severity::info,
                    "lockstep: box '" + box + "' reads latest input" + (refs.size() > 1 ? "s " : " ") + names +
                        " outside a group with several workers, so within a step it may read the value before or after "
                        "it is written, and two runs can differ; for a bit-for-bit result put " +
                        (refs.size() > 1 ? "them" : "it") + " in a group, or give the box workers: 1",
                    std::move(w)});
    }
}

// Boxes and names: names are segments of /_fw/<box>/<block>/<port>
void check_boxes(const GraphSpec& g, LoadReport& report) {
    for (const auto& [name, spec] : g.boxes) {
        if (!internal::plain_name(name))
            report.error(at_box(name),
                         "box name '" + name +
                             "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        // Priority values; platform and permission are checked when the box configures
        const auto& p = spec.priority;
        if (p.nice && p.realtime)
            report.error(at_box(name), "box '" + name + "': priority sets both nice and realtime; choose one");
        if (p.nice && (*p.nice < -20 || *p.nice > 19))
            report.error(at_box(name), "box '" + name + "': priority nice must be -20 .. 19");
        if (p.realtime && (*p.realtime < 1 || *p.realtime > 99))
            report.error(at_box(name), "box '" + name + "': priority realtime must be 1 .. 99");
        std::set<int> cpus;
        for (int c : p.cpus)
            if (c < 0 || !cpus.insert(c).second)
                report.error(at_box(name),
                             "box '" + name + "': priority cpus must be distinct CPU numbers (0, 1, ...)");
        if (spec.restart_on_crash && !spec.restart_backoff)
            report.error(at_box(name), "box '" + name +
                                           "': on_crash: restart needs restart_backoff (how long to wait "
                                           "before each restart)");
    }
}

// ---- One block, by what is said of it in the graph ----

void check_block_name(const GraphSpec::Block& blk, LoadReport& report) {
    if (blk.uri.empty() && !plain_name(blk.name))  // plugin instances are named by their URI and stay in their box
        report.error(at_block(blk.name),
                     "block name '" + blk.name +
                         "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
}

// A plugin's own check of its file (config:// decodes the YAML)
void check_plugin_file(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    if (blk.uri.empty() || !m.desc[b]->check_source) return;
    // robot:// fills one block's port, and its errors are that block's mapping: told there
    std::vector<std::string> fed;
    if (blk.uri.rfind("robot://", 0) == 0)
        for (const auto& e : m.edges)
            if (e.from.block == b)
                fed.push_back(g.blocks[e.to.block].name + "." + m.desc[e.to.block]->inputs[e.to.port].name);
    auto errors = blk.overrides && m.desc[b]->check_overridden
                      ? m.desc[b]->check_overridden(*m.desc[b], blk.path, blk.fragment, *blk.overrides)
                      : m.desc[b]->check_source(*m.desc[b], blk.path, blk.fragment);
    for (auto& e : errors) report.error(fed.size() == 1 ? at_port(fed[0]) : at_block(blk.name), std::move(e));
}

void check_box_is_declared(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    if (g.boxes.empty() || g.boxes.count(m.box[b])) return;
    report.error(at_block(blk.name),
                 "block '" + blk.name + "' is in box '" + m.box[b] + "', which is not declared" +
                     (blk.box.empty() ? " (a block without a box is in the default box 'box')" : ""));
}

// mcap drivers: sim time, every port bound, files; file / topics only on them
void check_mcap_driver(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    const auto& d = *m.desc[b];
    if (!d.mcap_player) {
        if (d.kind == BlockKind::driver && !blk.bridge && (!blk.files.empty() || !blk.ros.empty()))
            report.error(at_block(blk.name), "block '" + blk.name + "': file and topics apply to mcap drivers");
        return;
    }
    if (!g.use_sim_time)
        report.error(at_block(blk.name), "block '" + blk.name +
                                             "': an mcap driver needs use_sim_time: true (its stamps "
                                             "are the bag's, so the ROS clock must be the bag's too; it publishes "
                                             "/clock)");
    if (blk.files.empty())
        report.error(at_block(blk.name), "block '" + blk.name + "': an mcap driver needs a file (bags://...)");
    for (const auto& o : d.outputs)
        if (!blk.ros.count(o.name) || blk.ros.at(o.name).topic.empty())
            report.error(at_block(blk.name), "block '" + blk.name + "': port '" + o.name + "' is not bound to a topic");
    for (const auto& [port, rp] : blk.ros)
        if (!find_output(d, port))
            report.error(at_block(blk.name), "block '" + blk.name + "': topics binds '" + port +
                                                 "', which is not a port of '" + d.name + "'");
}

void check_on_error(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    const auto& d = *m.desc[b];
    if (blk.on_error != OnError::restart) {
        if (blk.restart_backoff || blk.max_restarts || blk.restart_window)
            report.error(at_block(blk.name), "block '" + blk.name +
                                                 "': restart_backoff, max_restarts and restart_window apply "
                                                 "with on_error: restart");
        return;
    }
    if (!blk.restart_backoff)
        report.error(at_block(blk.name), "block '" + blk.name +
                                             "': on_error: restart needs restart_backoff (how long to "
                                             "wait before each restart)");
    if (d.options.restart_process)
        report.error(at_block(blk.name), "block '" + blk.name +
                                             "': on_error: restart cannot rebuild a block that declares "
                                             "RESTART_PROCESS in its process; use stop_box or report (a cleanup of "
                                             "its box restarts the process)");
    if (!runs_handlers(d.kind) && d.kind != BlockKind::driver && d.kind != BlockKind::behavior)
        report.error(at_block(blk.name), "block '" + blk.name +
                                             "': on_error: restart applies to algorithms and drivers; "
                                             "a ROS boundary block has nothing to rebuild (use stop_box or report)");
}

void check_input_timeout(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    const auto& d = *m.desc[b];
    for (const auto& [port, t] : blk.input_timeout) {
        const auto in = find_input(d, port);
        if (!in || d.inputs[*in].trigger == Trigger::latest)
            report.error(at_block(blk.name), "block '" + blk.name + "': input_timeout on '" + port +
                                                 "', which is not a trigger or sync input");
        if (t <= Duration::zero())
            report.error(at_block(blk.name),
                         "block '" + blk.name + "': input_timeout on '" + port + "' must be positive");
    }
}

// How often a device outside a group reads
void check_device_period(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    const auto& d = *m.desc[b];
    if (!d.device_reads()) {
        if (blk.period)
            report.error(at_block(blk.name), "block '" + blk.name +
                                                 "': period applies to devices that read (a block's "
                                                 "timer is its PERIOD / ON_PERIOD in its source)");
        return;
    }
    const GraphSpec::Group* group = nullptr;
    for (const auto& gr : g.groups)
        if (std::find(gr.blocks.begin(), gr.blocks.end(), blk.name) != gr.blocks.end()) group = &gr;
    if (blk.period && *blk.period <= Duration::zero())
        report.error(at_block(blk.name), "block '" + blk.name + "': period must be greater than 0");
    if (group && blk.period)
        report.error(at_block(blk.name), "block '" + blk.name + "' runs in group '" + group->name +
                                             "', at its period; its own period does not apply");
    if (!group && !blk.period && !d.handlers.at(0).period)
        report.error(at_block(blk.name),
                     "device '" + blk.name + "' (" + d.name +
                         ") has no period: its source declares no PERIOD; write period: (e.g. period: 10ms) or put "
                         "it in a group");
}

// actuate, and a note when the device is not opened in this graph
void check_actuate(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    if (m.desc[b]->kind != BlockKind::device) {
        if (blk.actuate) report.error(at_block(blk.name), "block '" + blk.name + "': actuate applies to devices");
        return;
    }
    if (blk.actuate.value_or(false)) return;
    std::string why = g.mode == Mode::job ? "the graph is a job" : "";
    for (std::size_t r = 0; r < m.desc.size() && why.empty(); ++r)
        if (m.desc[r]->mcap_player) why = "the graph replays (mcap driver '" + g.blocks[r].name + "')";
    if (why.empty()) return;
    Diagnostic note;
    note.severity = Severity::info;
    note.message = "device '" + blk.name + "' is not opened: " + why +
                   "; what is sent to it is counted, not written. actuate: true opens it";
    note.where = at_block(blk.name);
    report.add(std::move(note));
}

// Actuators: watchdog overrides of their command ports
void check_watchdog(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& blk = g.blocks[b];
    const auto& d = *m.desc[b];
    if (!d.safe_stop_handler()) {
        if (!blk.watchdog.empty())
            report.error(at_block(blk.name),
                         "block '" + blk.name + "': watchdog applies to actuators (blocks with SAFE_STOP)");
        return;
    }
    for (const auto& [port, t] : blk.watchdog) {
        const auto in = find_input(d, port);
        bool command = in && d.inputs[*in].trigger == Trigger::trigger;
        for (const auto& h : d.handlers)
            if (in && h.emergency && !h.trigger_ports.empty() && h.trigger_ports[0] == *in) command = false;
        if (!command)
            report.error(at_block(blk.name), "block '" + blk.name + "': watchdog on '" + port +
                                                 "', which is not a command port of '" + d.name +
                                                 "' (a trigger input other than ON_EMERGENCY's)");
        if (t < Duration::zero())
            report.error(at_block(blk.name),
                         "block '" + blk.name + "': watchdog on '" + port + "' is negative (0: no watchdog)");
    }
}

void check_port_names(const GraphSpec& g, const Model& m, std::size_t b, LoadReport& report) {
    const auto& d = *m.desc[b];
    const auto check_port = [&](const std::string& port) {
        if (!plain_name(port))
            report.error(at_block(g.blocks[b].name),
                         "block type '" + d.name + "': port name '" + port +
                             "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
    };
    for (const auto& p : d.inputs) check_port(p.name);
    for (const auto& p : d.outputs) check_port(p.name);
    for (const auto& p : d.calls) check_port(p.name);
    for (const auto& p : d.serves) check_port(p.name);
}

void check_blocks(const GraphSpec& g, const Model& m, LoadReport& report) {
    std::set<std::string> types;  // a type's port names are checked once
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        check_block_name(g.blocks[b], report);
        check_plugin_file(g, m, b, report);
        check_box_is_declared(g, m, b, report);
        check_mcap_driver(g, m, b, report);
        check_on_error(g, m, b, report);
        check_input_timeout(g, m, b, report);
        check_device_period(g, m, b, report);
        check_actuate(g, m, b, report);
        check_watchdog(g, m, b, report);
        if (types.insert(m.desc[b]->name).second) check_port_names(g, m, b, report);
    }
}

// Cross-box connections
void check_cross_box_connections(const GraphSpec& g, const Model& m, LoadReport& report) {
    // (source output, receiving box, into latest inputs) -> its first connection: those share one subscription
    std::map<std::tuple<std::size_t, std::size_t, std::string, bool>, std::size_t> one_subscription;
    for (std::size_t e = 0; e < m.edges.size(); ++e) {
        const auto& edge = m.edges[e];
        if (m.box[edge.from.block] == m.box[edge.to.block]) continue;
        const auto& out = m.desc[edge.from.block]->outputs[edge.from.port];
        const auto& in = m.desc[edge.to.block]->inputs[edge.to.port];
        const std::string ref = "connection '" + m.names[edge.from.block] + "." + out.name + " -> " +
                                m.names[edge.to.block] + "." + in.name + "' (box '" + m.box[edge.from.block] +
                                "' -> '" + m.box[edge.to.block] + "')";
        {  // its QoS, for fw check --json
            const auto q = connection_qos(m, e, g.mode);
            ConnectionQos c;
            c.from = m.names[edge.from.block] + "." + out.name;
            c.to = m.names[edge.to.block] + "." + in.name;
            c.from_box = m.box[edge.from.block];
            c.to_box = m.box[edge.to.block];
            c.link = m.edge_link[e];
            c.reliability = q.reliability;
            c.depth = q.depth;
            c.latest = q.latest;
            c.overridden = m.edge_qos[e];
            if (out.stream) c.stream = static_cast<std::size_t>(*out.stream);
            c.job = g.mode == Mode::job;
            report.connections.push_back(std::move(c));
        }
        {  // one subscription, one transport: the same link, or none, on each of them
            const auto [it, fresh] = one_subscription.emplace(
                std::make_tuple(edge.from.block, edge.from.port, m.box[edge.to.block], in.trigger == Trigger::latest),
                e);
            if (!fresh && m.edge_link[it->second] != m.edge_link[e]) {
                const auto& first = m.edges[it->second];
                const auto link = [&](std::size_t x) {
                    return m.edge_link[x] ? std::string("link: ") + to_string(*m.edge_link[x]) : std::string("no link");
                };
                report.error(at_edge(m.names[edge.from.block] + "." + out.name, m.names[edge.to.block] + "." + in.name),
                             ref + " has " + link(e) + ", but '" + m.names[first.from.block] + "." + out.name + " -> " +
                                 m.names[first.to.block] + "." + m.desc[first.to.block]->inputs[first.to.port].name +
                                 "' has " + link(it->second) + ": both come into box '" + m.box[edge.to.block] +
                                 "' through one subscription, so they travel alike; write the same link on both");
            }
        }
        if (out.wire.empty()) {
            report.error(at_edge(m.names[edge.from.block] + "." + out.name, m.names[edge.to.block] + "." + in.name),
                         ref + " carries the in-process type '" + std::string(out.type) +
                             "' (no .msg form), which cannot cross boxes; place both blocks in one box, or have "
                             "the block output a .msg version");
            continue;
        }
        if (!out.codec || !in.codec) {
            const auto& who = !out.codec ? m.desc[edge.from.block]->name : m.desc[edge.to.block]->name;
            report.error(at_edge(m.names[edge.from.block] + "." + out.name, m.names[edge.to.block] + "." + in.name),
                         ref + ": block type '" + who +
                             "' was built without ROS 2, so its port cannot be serialized for a cross-box connection");
            continue;
        }
        if (in.trigger == Trigger::latest) {
            const auto q = connection_qos(m, e);
            if (q.reliability == Reliability::best_effort)
                report.warning(
                    at_edge(m.names[edge.from.block] + "." + out.name, m.names[edge.to.block] + "." + in.name),
                    ref +
                        ": a best_effort override on a connection into a latest input: DDS "
                        "may not hand the last value to a box that starts later, which then has none");
        }
        if (out.stream && in.trigger != Trigger::latest) {  // a latest input keeps only the last value (no queue)
            const auto q = connection_qos(m, e);
            if (q.reliability != Reliability::reliable || q.depth < *out.stream)
                report.error(at_edge(m.names[edge.from.block] + "." + out.name, m.names[edge.to.block] + "." + in.name),
                             ref + ": the QoS override weakens the output's STREAM(" + std::to_string(*out.stream) +
                                 ") (every item must arrive): it needs reliable with depth >= " +
                                 std::to_string(*out.stream) + "; to weaken it, change STREAM in the block's code");
        }
    }
    for (std::size_t b = 0; b < m.desc.size(); ++b)
        for (std::size_t k = 0; k < m.call_target[b].size(); ++k)
            if (const auto& t = m.call_target[b][k]; t && m.box[t->block] != m.box[b])
                report.error(at_block(m.names[b]),
                             "call connection '" + m.names[b] + "." + m.desc[b]->calls[k].name + " -> " +
                                 m.names[t->block] + "." + m.desc[t->block]->serves[t->port].name +
                                 "' crosses boxes ('" + m.box[b] + "' -> '" + m.box[t->block] +
                                 "'); call connections stay within a box, use ros_service_in / ros_service_out "
                                 "across boxes");
}

// ROS boundary blocks
void check_ros_boundary(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        if (!is_boundary(d)) {
            // drivers: checked above; a sim device bridge's topics come from its sim: (checked by expand_target)
            if (!blk.ros.empty() && !d.mcap_player && d.kind != BlockKind::driver && !blk.bridge)
                report.error(at_block(blk.name),
                             "block '" + blk.name + "': topic bindings (ros) apply to ROS input / output blocks only");
            continue;
        }
        for (const auto& [port, rp] : blk.ros) {
            if (d.tf_output && !rp.topic.empty())
                report.error(at_block(blk.name),
                             "TF output '" + blk.name + "." + port +
                                 "': tf_out ports publish on /tf, or /tf_static with static_; they take no topic");
            if (d.tf_output && (rp.qos.reliability || rp.qos.depth || rp.qos.durability))
                report.error(at_block(blk.name), "TF output '" + blk.name + "." + port +
                                                     "': the QoS of /tf and /tf_static is fixed (as tf2_ros)");
            if (!d.tf_output && rp.static_)
                report.error(at_block(blk.name),
                             "port '" + blk.name + "." + port + "': static_ applies to tf_out ports only");
        }
        if (d.tf_output)
            for (const auto& p : d.inputs)
                if (p.wire != TypeId("geometry_msgs/msg/TransformStamped") &&
                    p.wire != TypeId("tf2_msgs/msg/TFMessage"))
                    report.error(at_block(blk.name), "TF output type '" + d.name + "': port '" + p.name +
                                                         "' has type " + std::string(p.type) +
                                                         "; tf_out ports take geometry_msgs/msg/TransformStamped "
                                                         "or tf2_msgs/msg/TFMessage");
        const bool in = d.kind == BlockKind::ros_input;
        const char* kind = in ? "ROS input" : "ROS output";
        const std::size_t n = in ? d.outputs.size() : d.inputs.size();
        auto has_port = [&](const std::string& p) {
            for (std::size_t i = 0; i < n; ++i)
                if ((in ? d.outputs[i].name : d.inputs[i].name) == p) return true;
            return false;
        };
        for (const auto& [port, rp] : blk.ros)
            if (!has_port(port))
                report.error(at_block(blk.name),
                             std::string(kind) + " '" + blk.name + "': topic binding for unknown port '" + port + "'");
        if (!in)
            for (const auto& p : d.inputs)
                if (p.queue || p.max_wait)
                    report.error(at_block(blk.name),
                                 "ROS output type '" + d.name + "': port '" + p.name +
                                     "' declares QUEUE / MAX_WAIT, which do not apply to a ROS output");
        if (!in && (!blk.queue.empty() || !blk.max_wait.empty()))
            report.error(at_block(blk.name), "ROS output '" + blk.name +
                                                 "': queue and MAX_WAIT settings do not apply; a ROS output "
                                                 "publishes where the message is delivered and has no queue");
        for (std::size_t i = 0; i < n; ++i) {
            const auto r = ros_endpoint(g, m, b, i);
            const std::string ref = std::string(kind) + " port '" + blk.name + "." + r.port + "'";
            const bool stamped = in ? d.outputs[i].stamped : d.inputs[i].stamped;
            if (r.topic.empty()) {
                report.error(at_block(blk.name), ref + " is not bound to a topic (ros[\"" + r.port + "\"].topic)");
            } else if (r.topic.find_first_of(" \t") != std::string::npos) {
                report.error(at_block(blk.name), ref + ": '" + r.topic + "' is not a valid topic name");
            }
            if (r.wire.empty()) {
                report.error(at_block(blk.name), ref + " has the in-process type '" + std::string(r.type) +
                                                     "' (no .msg form); ROS topics carry .msg types");
                continue;
            }
            if (!r.codec) {
                report.error(at_block(blk.name), ref + ": block type '" + d.name +
                                                     "' was built without ROS 2, so its port cannot be serialized");
                continue;
            }
            if (r.depth == 0) report.error(at_block(blk.name), ref + ": QoS depth must be at least 1");
            if (in) {
                if (r.stamp == RosStamp::envelope || r.stamp == RosStamp::message)
                    report.error(at_block(blk.name),
                                 ref + ": stamp '" + to_string(r.stamp) +
                                     "' is for ROS outputs; a ROS input takes header, header_or_receive or receive");
                else if (!stamped && r.stamp != RosStamp::receive)
                    report.error(at_block(blk.name), ref + ": " + std::string(r.wire) +
                                                         " has no top-level header, so stamp '" + to_string(r.stamp) +
                                                         "' is impossible; the only choice is receive");
            } else {
                if (r.stamp != RosStamp::envelope && r.stamp != RosStamp::message)
                    report.error(at_block(blk.name), ref + ": stamp '" + to_string(r.stamp) +
                                                         "' is for ROS inputs; a ROS output takes envelope or message");
                else if (!stamped && r.stamp == RosStamp::envelope)
                    report.error(at_block(blk.name),
                                 ref + ": " + std::string(r.wire) +
                                     " has no top-level header to write the envelope stamp to; use stamp "
                                     "'message'");
            }
        }
    }
}

// Threads: workers + the extra threads blocks declare, per box and for all boxes (they run on one machine)
void check_threads(const GraphSpec& g, const Model& m, LoadReport& report) {
    const std::size_t hw = std::thread::hardware_concurrency();
    const std::size_t cores = g.cores ? *g.cores : hw;
    const std::string where = g.cores ? "the target machine" : "this machine (GraphSpec::cores unset)";
    std::map<std::string, std::size_t> per_box;
    ThreadBudget budget;
    budget.cores = cores;
    budget.cores_declared = g.cores.has_value();
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        if (g.blocks[b].threads && *g.blocks[b].threads == 0)
            report.error(
                at_block(m.names[b]),
                "block '" + m.names[b] + "': threads must be at least 1 (it counts the worker that runs the block)");
        per_box[m.box[b]] += m.threads[b] > 1 ? m.threads[b] - 1 : 0;
    }
    for (const auto& gr : g.groups)  // each group's own thread, in its members' box
        for (std::size_t b = 0; b < m.desc.size(); ++b)
            if (!gr.blocks.empty() && m.names[b] == gr.blocks[0]) ++per_box[m.box[b]];
    for (std::size_t b = 0; b < m.desc.size(); ++b) {  // a device that reads, outside a group: its own thread too
        if (!m.desc[b]->device_reads()) continue;
        bool grouped = false;
        for (const auto& gr : g.groups)
            grouped = grouped || std::find(gr.blocks.begin(), gr.blocks.end(), m.names[b]) != gr.blocks.end();
        if (!grouped) ++per_box[m.box[b]];
    }
    std::size_t total = 0;
    for (auto& [box, extra] : per_box) {
        auto it = g.boxes.find(box);
        const std::size_t workers = it == g.boxes.end() ? BoxSpec{}.workers : it->second.workers;
        extra += workers;
        total += extra;
        budget.boxes.push_back({box, workers, extra});
        if (cores && extra > cores)
            report.warning(at_box(box).code("thread_budget"),
                           "box '" + box + "' needs " + std::to_string(extra) +
                               " threads (workers + THREADS - 1 "
                               "of its blocks + one per group and per reading device outside one), more than the " +
                               std::to_string(cores) + " cores of " + where);
    }
    budget.total = total;
    report.budget = std::move(budget);
    Where all_boxes;
    for (const auto& [box, extra] : per_box) all_boxes.boxes.push_back(box);
    if (cores && per_box.size() > 1 && total > cores)
        report.warning(all_boxes.code("thread_budget"), "the boxes need " + std::to_string(total) +
                                                            " threads together, more than the " +
                                                            std::to_string(cores) + " cores of " + where);
}

// Taps and the reserved box name
void check_taps(const GraphSpec& g, const Model& m, LoadReport& report) {
    if (g.boxes.count("tap"))
        report.error(at_box("tap"), "box name 'tap' is reserved: tap topics are /fw/tap/<box>/<block>/<port>");
    for (const auto& t : g.taps) {
        if (!t.trace.empty() || !t.key.empty()) {  // a behavior block's trace or key
            const std::string& ref = t.trace.empty() ? t.key : t.trace;
            const std::string blk = t.trace.empty() ? t.key.substr(0, t.key.find('/')) : t.trace;
            const std::string what = t.trace.empty() ? "tap on key '" + t.key + "'" : "trace tap on '" + t.trace + "'";
            if (t.period) {
                report.error(at_block(blk), what + ": period applies to a resource tap");
                continue;
            }
            if (t.checkpoint && t.trace.empty()) {
                report.error(at_block(blk), what + ": checkpoint applies to a trace tap");
                continue;
            }
            if (t.checkpoint && t.checkpoint->count() <= 0) {
                report.error(at_block(blk), what + ": checkpoint must be greater than 0");
                continue;
            }
            std::optional<std::size_t> b;
            for (std::size_t k = 0; k < m.names.size() && k < g.blocks.size(); ++k)
                if (m.names[k] == blk) b = k;
            if (!b) {
                report.error(at_block(blk), what + ": unknown block '" + blk + "'");
                continue;
            }
            auto it = g.boxes.find(m.box[*b]);
            const bool dir = it != g.boxes.end() && it->second.tap_record;
            if (!t.trace.empty()) {
                if (m.desc[*b]->kind != BlockKind::behavior)
                    report.error(at_block(blk), what + ": '" + blk + "' is not a behavior block");
                else if (t.record && !dir)
                    report.error(at_block(blk), what + ": recording needs tap_record: true, and box '" + m.box[*b] +
                                                    "' does not set it");
            } else if (t.key.find('/') == std::string::npos) {
                report.error(at_block(blk), what + ": keys are written block/key");
            } else if (auto why = key_tap_problem(g.blocks[*b], ref, t.record, m.box[*b], dir); !why.empty()) {
                report.error(at_block(blk), "tap: " + why);
            }
            continue;
        }
        if (t.checkpoint) {
            const std::string ref = t.resource.empty() ? "tap '" + t.output + "'"
                                                       : "tap on resource '" + t.resource + "'";
            report.error(t.resource.empty() ? at_port(t.output) : at_resource(t.resource),
                         ref + ": checkpoint applies to a trace tap");
            continue;
        }
        if (!t.resource.empty()) {  // a resource tap: its resource node
            if (!t.output.empty()) {
                report.error(at_port(t.output),
                             "tap '" + t.output + "': a tap names an output or a resource, not both");
                continue;
            }
            std::optional<std::size_t> b;
            for (std::size_t k = 0; k < m.names.size(); ++k)
                if (m.names[k] == t.resource && m.desc[k]->kind == BlockKind::resource) b = k;
            if (!b) {
                report.error(at_resource(t.resource),
                             "tap on resource '" + t.resource + "': no resource of that name is used in the graph");
                continue;
            }
            auto it = g.boxes.find(m.box[*b]);
            const bool dir = it != g.boxes.end() && it->second.tap_record;
            if (auto why = resource_tap_problem(*m.desc[*b], t.resource, t.record, t.period, m.box[*b], dir);
                !why.empty())
                report.error(at_resource(t.resource), "tap: " + why);
            continue;
        }
        if (t.period) {
            report.error(
                at_port(t.output),
                "tap '" + t.output + "': period applies to a resource tap; an output is tapped on every message");
            continue;
        }
        std::string blk, port;
        if (!split_port_ref(t.output, blk, port)) {
            report.error(at_port(t.output), "tap '" + t.output + "': outputs are written block.port");
            continue;
        }
        std::optional<std::size_t> b;
        for (std::size_t k = 0; k < m.names.size(); ++k)
            if (m.names[k] == blk) b = k;
        if (!b) {
            report.error(at_port(t.output), "tap '" + t.output + "': unknown block '" + blk + "'");
            continue;
        }
        auto it = g.boxes.find(m.box[*b]);
        const bool dir = it != g.boxes.end() && it->second.tap_record;
        if (auto why = tap_problem(*m.desc[*b], blk, port, t.record, m.box[*b], dir); !why.empty())
            report.error(at_port(t.output), "tap: " + why);
    }
}

// ROS service blocks
void check_ros_services(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        const auto& sv = blk.service;
        const bool set = !sv.name.empty() || sv.timeout || sv.max_inflight;
        if (!is_service(d)) {
            if (set)
                report.error(
                    at_block(blk.name),
                    "block '" + blk.name + "': a service binding applies to ros_service_in / ros_service_out only");
            continue;
        }
        const bool in = d.kind == BlockKind::ros_service_in;
        const std::string ref = std::string(in ? "ros_service_in" : "ros_service_out") + " '" + blk.name + "'";
        if (sv.name.empty() || sv.name.find_first_of(" \t") != std::string::npos)
            report.error(at_block(blk.name), ref + " is not bound to a valid service name (service.name)");
        if (!d.ros_service)
            report.error(at_block(blk.name), ref + ": block type '" + d.name +
                                                 "' was built without ROS 2, so it cannot serve or call ROS services");
        if (in) {
            if (!sv.timeout)
                report.error(at_block(blk.name),
                             ref +
                                 " needs a timeout (service.timeout): external ROS clients have no default "
                                 "to follow, so the framework does not choose one");
            if (!d.service_error_reply)
                report.warning(at_block(blk.name), ref + " (" + sv.name +
                                                       ") has no on_error: when a call fails, the external "
                                                       "client gets no response");
        } else if (sv.timeout || sv.max_inflight) {
            report.error(at_block(blk.name),
                         ref +
                             ": timeout and max_inflight belong to the caller (ros_service_in or a CALLS "
                             "port), not to ros_service_out");
        }
    }
}

// Sync options without sync ports; a sync port without upstream never aligns
void check_sync(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& name = g.blocks[b].name;
        bool any_sync = false;
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            if (d.inputs[i].trigger != Trigger::sync) continue;
            any_sync = true;
            bool connected = false;
            for (const auto& e : m.edges)
                if (e.to.block == b && e.to.port == i) connected = true;
            if (!connected)
                report.error(at_block(name), "block '" + name + "': sync input '" + d.inputs[i].name +
                                                 "' is not connected; its group could never align");
        }
        if (!any_sync && (d.options.sync_exact || d.options.sync_slop))
            report.error(at_block(name), "block '" + name + "': SYNC_EXACT / SYNC_SLOP need sync ports");
    }
}

// Hardware: a FW_HARDWARE port takes its values from the robot only
void check_hardware(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        if (d.kind == BlockKind::fs_plugin) continue;
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            const auto& in = d.inputs[i];
            if (!in.params || !in.params->hardware) continue;
            const std::string ref = g.blocks[b].name + "." + in.name;
            for (const auto& e : m.edges)
                if (e.to.block == b && e.to.port == i && g.blocks[e.from.block].uri.rfind("robot://", 0) != 0)
                    report.error(at_port(ref), "'" + ref + "' is hardware (FW_HARDWARE " +
                                                   std::string(in.params->type) +
                                                   "): it takes only robot://<robot>/hardware, not '" +
                                                   g.blocks[e.from.block].name + "'");
        }
        for (const auto& [field, entry] : g.blocks[b].hardware) {
            (void)entry;
            bool any = false;
            for (const auto& in : d.inputs) any = any || (in.params && in.params->hardware);
            if (!any)
                report.error(at_block(g.blocks[b].name), "block '" + g.blocks[b].name + "' has hardware: (" + field +
                                                             "), and no FW_HARDWARE input to fill");
            break;
        }
    }
}

// Unconnected inputs
void check_unconnected_inputs(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            bool connected = false;
            for (const auto& e : m.edges)
                if (e.to.block == b && e.to.port == i) connected = true;
            if (connected) continue;
            const auto& in = d.inputs[i];
            const std::string ref = g.blocks[b].name + "." + in.name;
            if (d.kind == BlockKind::ros_output) {
                report.warning(at_port(ref).code("unconnected"),
                               "ROS output '" + ref + "' is not connected; nothing is published");
                continue;
            }
            if (d.kind == BlockKind::fs_plugin && !in.params)
                continue;  // a plugin's write port: the graph writes into the ports it needs
            if (in.trigger != Trigger::latest) {
                report.warning(at_port(ref).code("unconnected"),
                               "input '" + ref + "' is not connected; its handler is never triggered by it");
                continue;
            }
            if (in.params) {  // a parameter port: its DEFAULTs, when every field has one
                std::string missing;
                for (const auto& f : in.params->fields)
                    if (!f.default_text) missing += (missing.empty() ? "" : ", ") + f.key;
                if (in.params->hardware)
                    report.error(at_port(ref).code("unconnected"), "hardware port '" + ref +
                                                                       "' is not connected; its values are the "
                                                                       "robot's: connect robot://<robot>/hardware");
                else if (!missing.empty())
                    report.error(at_port(ref).code("unconnected"),
                                 "parameter port '" + ref + "' is not connected, and " + std::string(in.params->type) +
                                     " has fields without DEFAULT (" + missing + "); connect a source (config://...)");
                continue;
            }
            if (in.init) continue;
            for (const auto& h : d.handlers)
                for (const auto& u : h.uses)
                    if (u.input == i && !u.optional)
                        report.warning(at_port(ref).code("unconnected"),
                                       "latest input '" + ref + "' is not connected and has no INIT; handler '" +
                                           h.name + "' will never run");
        }
    }
}

// Lifecycle callbacks: data has not flowed at configure / activate, and need not have reached every port
// by deactivate / cleanup; a latest port they use has a value only from a guaranteed source (or its DEFAULTs,
// INIT), else the parameter is fw::Optional
void check_lifecycle_inputs(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        for (const auto& h : d.handlers) {
            const char* when = h.kind == HandlerKind::configure    ? "ON_CONFIGURE"
                               : h.kind == HandlerKind::activate   ? "ON_ACTIVATE"
                               : h.kind == HandlerKind::deactivate ? "ON_DEACTIVATE"
                               : h.kind == HandlerKind::cleanup    ? "ON_CLEANUP"
                                                                   : nullptr;
            if (!when) continue;
            for (const auto& u : h.uses) {
                const auto& in = d.inputs[u.input];
                if (u.optional || in.init) continue;
                bool connected = false, guaranteed = false;
                for (const auto& e : m.edges)
                    if (e.to.block == b && e.to.port == u.input) {
                        connected = true;
                        const auto& src = *m.desc[e.from.block];
                        guaranteed = src.kind == BlockKind::fs_plugin && src.outputs[e.from.port].guaranteed;
                    }
                if (guaranteed || (!connected && in.params)) continue;  // an unconnected parameter port: its DEFAULTs
                report.error(
                    at_block(g.blocks[b].name),
                    "block '" + g.blocks[b].name + "': " + when + " (" + h.name + ") uses latest input '" + in.name +
                        "', which has no value then: " +
                        (h.kind == HandlerKind::configure || h.kind == HandlerKind::activate
                             ? "data does not flow yet"
                             : "data may not have reached it") +
                        "; connect it to a guaranteed source (config://... or a plugin output declared GUARANTEED), or take it "
                        "as fw::Optional");
            }
        }
    }
}

// Resource ports: each is connected to a resource of its box
void check_resource_ports(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        if (d.kind == BlockKind::resource) continue;
        for (std::size_t k = 0; k < d.resources.size(); ++k) {
            if (m.resource_of[b][k]) continue;
            std::string same;
            if (auto it = g.boxes.find(m.box[b]); it != g.boxes.end())
                for (const auto& [name, rs] : it->second.resources)
                    if (rs.type == std::string(d.resources[k].type)) same += (same.empty() ? "" : ", ") + name;
            report.error(at_block(g.blocks[b].name),
                         "resource port '" + g.blocks[b].name + "." + d.resources[k].name + "' (" +
                             std::string(d.resources[k].type) + ") is not connected to a resource of box '" + m.box[b] +
                             "'" +
                             (same.empty() ? " (it has none of this type: declare one under resources:)"
                                           : " (of this type: " + same + ")"));
        }
    }
}

// Call connections
void check_call_connections(const GraphSpec& g, const Model& m, LoadReport& report) {
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        for (std::size_t k = 0; k < d.calls.size(); ++k) {
            if (!m.call_target[b][k]) {
                report.warning(at_port(g.blocks[b].name + "." + d.calls[k].name),
                               "CALLS port '" + g.blocks[b].name + "." + d.calls[k].name +
                                   "' is not connected; its calls are answered unavailable");
                continue;
            }
            // Nested call timeouts: the provider's own calls should finish before ours times out
            const auto tgt = *m.call_target[b][k];
            const auto& pd = *m.desc[tgt.block];
            for (const auto& h : pd.handlers) {
                if (h.kind != HandlerKind::serve || h.serve_port != tgt.port) continue;
                for (std::size_t j : h.calls) {
                    if (!m.call_target[tgt.block][j]) continue;
                    if (d.calls[k].timeout <= pd.calls[j].timeout) {
                        Where where = at_block(g.blocks[b].name, g.blocks[tgt.block].name);
                        add_call_edge(where, m, b, k);
                        add_call_edge(where, m, tgt.block, j);
                        report.warning(where.code("call_chain"),
                                       "call timeout chain: '" + g.blocks[b].name + "." + d.calls[k].name + "' (" +
                                           ms(d.calls[k].timeout) + ") is not longer than the nested call '" +
                                           g.blocks[tgt.block].name + "." + pd.calls[j].name + "' (" +
                                           ms(pd.calls[j].timeout) + "); the outer call times out first");
                    }
                }
            }
        }
    }
}

// R1: a cycle of trigger connections would trigger forever
void report_trigger_cycle(const GraphSpec& g, const Model& m, const HandlerGraph& hg,
                          const std::vector<std::size_t>& cycle, LoadReport& report) {
    std::ostringstream os;
    os << "R1: cycle without a latest connection (would trigger forever): ";
    for (std::size_t k = 0; k < cycle.size(); ++k) os << node_name(g, m, hg, cycle[k]) << " -> ";
    os << node_name(g, m, hg, cycle.front()) << "; make one connection on the cycle latest";
    Where on_cycle;
    for (std::size_t k = 0; k < cycle.size(); ++k) {
        on_cycle.blocks.push_back(g.blocks[hg.nodes[cycle[k]].block].name);
        add_link(on_cycle, m, hg, cycle[k], cycle[(k + 1) % cycle.size()]);
    }
    report.error(on_cycle.code("R1"), os.str());
}

// R3: no sync port on a cycle, whatever its connections (latest and call connections count)
void check_sync_on_cycle(const GraphSpec& g, const Model& m, const HandlerGraph& hg, LoadReport& report) {
    std::vector<char> seen(hg.nodes.size());
    std::vector<std::size_t> stack, came_from(hg.nodes.size());
    for (const auto& t : hg.triggers) {
        if (m.desc[t.port.block]->inputs[t.port.port].trigger != Trigger::sync) continue;
        std::fill(seen.begin(), seen.end(), 0);
        stack.assign(1, t.to);
        seen[t.to] = 1;
        while (!stack.empty() && !seen[t.from]) {
            const auto u = stack.back();
            stack.pop_back();
            for (auto v : hg.any_out[u])
                if (!seen[v]) {
                    seen[v] = 1;
                    came_from[v] = u;
                    stack.push_back(v);
                }
        }
        if (!seen[t.from]) continue;
        Where where = at_port(g.blocks[t.port.block].name + "." + m.desc[t.port.block]->inputs[t.port.port].name);
        add_edge_into(where, m, t.port);
        for (auto x = t.from; x != t.to; x = came_from[x]) add_link(where, m, hg, came_from[x], x);
        report.error(where.code("R3"), "R3: sync input '" + g.blocks[t.port.block].name + "." +
                                           m.desc[t.port.block]->inputs[t.port.port].name + "' (from " +
                                           node_name(g, m, hg, t.from) +
                                           ") is on a cycle and could never align; use a "
                                           "latest input instead");
    }
}

// R6: the wait graph must have no cycle: what is on it could never see the end of its data
void report_wait_cycle(const Model& m, const WaitGraph& wg, const std::vector<std::size_t>& wc, LoadReport& report) {
    std::ostringstream os;
    os << "R6: EOS could never complete: ";
    for (std::size_t k = 0; k < wc.size(); ++k) os << wg.names[wc[k]] << " waits for ";
    os << wg.names[wc.front()]
       << "; make one connection on it latest, or do not emit that output from "
          "ON_EOS / PERIOD";
    // Node names start with their block; a connection is on it when its output, or its call port, is
    std::set<std::string> on_it, blocks_on_it;
    for (const auto n : wc) {
        on_it.insert(wg.names[n]);
        blocks_on_it.insert(wg.names[n].substr(0, wg.names[n].find_first_of(". ")));
    }
    Where where;
    for (const auto& n : m.names)
        if (blocks_on_it.count(n)) where.blocks.push_back(n);
    for (const auto& e : m.edges)
        if (blocks_on_it.count(m.names[e.to.block]) &&
            on_it.count(m.names[e.from.block] + "." + m.desc[e.from.block]->outputs[e.from.port].name))
            add_edge_into(where, m, e.to);
    for (std::size_t b = 0; b < m.desc.size(); ++b)
        for (std::size_t k = 0; k < m.call_target[b].size(); ++k)
            if (m.call_target[b][k] && blocks_on_it.count(m.names[m.call_target[b][k]->block]) &&
                on_it.count(m.names[b] + "." + m.desc[b]->calls[k].name + " (calls)"))
                add_call_edge(where, m, b, k);
    report.error(where.code("R6"), os.str());
}

// ON_EOS that waits, through the chain, for a ROS input or ros_service_in is never called, in any mode: the
// framework does not end them for the user. A built-in writer (out://, state://) is reported only
// when its chain passes no block already reported: behind one, it says nothing new, and it closes its file
// at cleanup anyway; alone, it is the only sign the data never ends (a job that never finishes)
void check_eos_is_called(const GraphSpec& g, const Model& m, const WaitGraph& wg, LoadReport& report) {
    std::set<std::size_t> reported_ends;
    for (int pass = 0; pass < 2; ++pass)
        for (std::size_t b = 0; b < m.desc.size(); ++b) {
            const bool writer = m.desc[b]->kind == BlockKind::fs_plugin;
            if (writer != (pass == 1)) continue;
            const auto& hs = m.desc[b]->handlers;
            if (std::none_of(hs.begin(), hs.end(), [](const HandlerDesc& h) { return h.kind == HandlerKind::eos; }))
                continue;
            const auto path = find_wait_never(wg, wg.block_end[b]);
            if (path.empty()) continue;
            if (writer &&
                std::any_of(path.begin() + 1, path.end(), [&](std::size_t n) { return reported_ends.count(n) > 0; }))
                continue;
            reported_ends.insert(wg.block_end[b]);
            std::ostringstream os;
            os << "'" << g.blocks[b].name << "' (" << m.desc[b]->name << "): ON_EOS is never called: ";
            for (std::size_t k = 0; k + 1 < path.size(); ++k) os << wg.names[path[k]] << " waits for ";
            os << wg.names[path.back()]
               << ", which never ends. To finish at the end of the data, run a graph without "
                  "it (mode: job), or do the work in ON_DEACTIVATE";
            report.warning(at_block(g.blocks[b].name), os.str());
        }
}

// A tree whose loop asks for its next tick again and again keeps the box from being quiescent, and a block
// that ends by the sources rule waits for exactly that. Behind such a block the tree's input never ends,
// so the loop is never stopped: neither ends, nor does the box. Whether the loop stops by itself
// (its child fails, or succeeds) is not known here, so this is a warning; a loop that waits (a stateful
// leaf, Sleep, Delay, WaitValueUpdate) leaves the box quiescent meanwhile and is not reported.
void check_endless_loops(const GraphSpec& g, const Model& m, const WaitGraph& wg, LoadReport& report) {
    std::vector<std::size_t> ender(wg.waits.size(), static_cast<std::size_t>(-1));  // end node -> its block
    for (std::size_t b = 0; b < m.desc.size(); ++b)
        if (wg.by_sources[b] && find_wait_never(wg, wg.block_end[b]).empty()) ender[wg.block_end[b]] = b;
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& blk = g.blocks[b];
        if (!blk.plan || (blk.tree && blk.tree->tick_period)) continue;  // tick: period never ends anyway
        const auto& nodes = blk.plan->nodes;
        std::function<bool(std::size_t)> waits = [&](std::size_t n) {
            const auto& nd = nodes[n];
            if (nd.kind == BtNode::sleep || nd.kind == BtNode::delay || nd.kind == BtNode::wait_value_update)
                return true;
            if (nd.kind == BtNode::leaf && nd.desc && nd.desc->bt_kind == BtKind::stateful) return true;
            return std::any_of(nd.children.begin(), nd.children.end(), waits);
        };
        const BtPlanNode* loop = nullptr;
        for (std::size_t n = 0; n < nodes.size() && !loop; ++n) {
            const auto& nd = nodes[n];
            const bool endless = ((nd.kind == BtNode::repeat || nd.kind == BtNode::retry) && nd.count < 0) ||
                                 nd.kind == BtNode::keep_running;
            if (endless && !waits(n)) loop = &nd;
        }
        if (!loop) continue;
        std::size_t behind = static_cast<std::size_t>(-1);  // the nearest block ending by the sources rule
        std::vector<char> seen(wg.waits.size());
        std::deque<std::size_t> q{wg.block_end[b]};
        seen[wg.block_end[b]] = 1;
        while (!q.empty() && behind == static_cast<std::size_t>(-1)) {
            const auto u = q.front();
            q.pop_front();
            if (ender[u] != static_cast<std::size_t>(-1)) behind = ender[u];
            for (auto v : wg.waits[u])
                if (!seen[v]) {
                    seen[v] = 1;
                    q.push_back(v);
                }
        }
        if (behind == static_cast<std::size_t>(-1)) continue;
        const std::string after = behind == b ? "it ends"
                                              : "it ends after '" + g.blocks[behind].name + "' (" +
                                                    m.desc[behind]->name + "), which ends";
        report.warning(
            at_block(blk.name).code("endless_loop"),
            "'" + blk.name + "': " + loop->type + " '" + loop->path +
                "' repeats without a limit and never waits, and " + after +
                " only once the box's sources ended and nothing is left to run: while the loop goes on the "
                "box never ends. Fine when the loop stops by itself (its child fails, or succeeds); otherwise "
                "give it a limit or a child that waits (Sleep, a stateful action)" +
                (behind == b ? "" : ", or give '" + g.blocks[behind].name + "' a trigger input"));
    }
}

// What waits for the end of the data: outputs of ON_EOS / PERIOD, which end only with their block, and calls
void check_end_of_data(const GraphSpec& g, const Model& m, LoadReport& report) {
    const auto wg = build_wait_graph(g, m);
    if (const auto wc = find_wait_cycle(wg); !wc.empty()) {
        report_wait_cycle(m, wg, wc, report);
        return;
    }
    check_eos_is_called(g, m, wg, report);
    check_endless_loops(g, m, wg, report);
}

// One mcap driver per graph: several files go to the same one
void check_one_mcap_driver(const GraphSpec& g, const Model& m, LoadReport& report) {
    std::vector<std::string> players;
    for (std::size_t b = 0; b < m.desc.size(); ++b)
        if (m.desc[b]->mcap_player) players.push_back(g.blocks[b].name);
    if (players.size() > 1) {
        std::string list;
        for (const auto& n : players) list += (list.empty() ? "'" : ", '") + n + "'";
        report.error(Where{}, "the graph has " + std::to_string(players.size()) + " mcap drivers (" + list +
                                  "); use one, with file: [a.mcap, b.mcap] for several files");
    }
}

// mode: job with a trigger source that never ends
void check_job_ends(const GraphSpec& g, const Model& m, LoadReport& report) {
    if (g.mode != Mode::job) return;
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        bool feeds = d.kind == BlockKind::ros_service_in;
        if (d.kind == BlockKind::ros_input)
            for (const auto& e : m.edges)
                if (e.from.block == b && m.desc[e.to.block]->inputs[e.to.port].trigger != Trigger::latest) feeds = true;
        if (feeds)
            report.warning(at_block(g.blocks[b].name), "mode: job, but '" + g.blocks[b].name + "' (" + d.name +
                                                           ") never sends EOS and "
                                                           "triggers blocks: the job does not end by itself");
    }
}

// R2: a latest input on a cycle needs a value before the first one comes round
void check_latest_on_cycle(const GraphSpec& g, const Model& m, const HandlerGraph& hg, LoadReport& report) {
    std::set<std::string> reported;
    for (const auto& le : hg.latest) {
        if (!reaches(hg, le.to, le.from)) continue;  // not on a cycle
        const auto& d = *m.desc[le.port.block];
        const auto& in = d.inputs[le.port.port];
        if (in.init || le.optional) continue;
        const std::string ref = g.blocks[le.port.block].name + "." + in.name;
        const std::string key = ref + "/" + node_name(g, m, hg, le.to);
        if (!reported.insert(key).second) continue;
        Where where = at_port(ref);
        add_edge_into(where, m, le.port);
        report.error(where.code("R2"),
                     "R2: latest input '" + ref + "' is on a cycle and handler '" + node_name(g, m, hg, le.to) +
                         "' needs a value to run, so start-up would deadlock; add INIT(value) to the port in '" +
                         d.name + "' or declare the parameter as fw::Optional<const T&> / fw::Optional<Msg<T>>");
    }
}

// R5: a queue of one on a cycle may drop what is fed back
void check_queues_on_cycle(const GraphSpec& g, const Model& m, const HandlerGraph& hg, LoadReport& report) {
    std::set<std::string> reported;
    for (const auto& te : hg.triggers) {
        if (!reaches(hg, te.to, te.from)) continue;
        const auto& q = m.queue[te.port.block][te.port.port];
        if (q.depth > 1) continue;
        const std::string ref = g.blocks[te.port.block].name + "." + m.desc[te.port.block]->inputs[te.port.port].name;
        if (reported.insert(ref).second) {
            Where where = at_port(ref);
            add_edge_into(where, m, te.port);
            report.warning(where.code("R5"), "R5: trigger input '" + ref +
                                                 "' is on a cycle with queue depth 1; feedback events may be dropped");
        }
    }
}

}  // namespace

void check(const GraphSpec& g, const Model& m, LoadReport& report) {
    check_boxes(g, report);
    check_groups(g, m, report);
    check_devices(m, report);
    check_lockstep_order(g, m, report);
    check_blocks(g, m, report);
    check_cross_box_connections(g, m, report);
    check_ros_boundary(g, m, report);
    check_threads(g, m, report);
    check_taps(g, m, report);
    check_ros_services(g, m, report);
    check_sync(g, m, report);
    check_hardware(g, m, report);
    check_unconnected_inputs(g, m, report);
    check_lifecycle_inputs(g, m, report);
    check_resource_ports(g, m, report);
    check_call_connections(g, m, report);

    const HandlerGraph hg = build_handler_graph(m);
    const auto cycle = find_trigger_cycle(hg);
    if (!cycle.empty()) report_trigger_cycle(g, m, hg, cycle, report);
    check_sync_on_cycle(g, m, hg, report);
    if (cycle.empty()) check_end_of_data(g, m, report);  // a cycle of data handlers is R1's
    check_one_mcap_driver(g, m, report);
    check_job_ends(g, m, report);
    check_latest_on_cycle(g, m, hg, report);
    check_queues_on_cycle(g, m, hg, report);
}

}  // namespace fw::internal
