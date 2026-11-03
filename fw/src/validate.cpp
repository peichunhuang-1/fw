#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#include "fw/registry.hpp"
#include "model.hpp"

namespace fw::internal {
namespace {

bool split_ref(const std::string& ref, std::string& block, std::string& port) {
    const auto dot = ref.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == ref.size()) return false;
    block = ref.substr(0, dot);
    port = ref.substr(dot + 1);
    return true;
}

std::optional<std::size_t> find_input(const BlockDescriptor& d, const std::string& name) {
    for (std::size_t i = 0; i < d.inputs.size(); ++i)
        if (d.inputs[i].name == name) return i;
    return std::nullopt;
}

std::optional<std::size_t> find_output(const BlockDescriptor& d, const std::string& name) {
    for (std::size_t i = 0; i < d.outputs.size(); ++i)
        if (d.outputs[i].name == name) return i;
    return std::nullopt;
}

std::optional<std::size_t> find_call(const BlockDescriptor& d, const std::string& name) {
    for (std::size_t i = 0; i < d.calls.size(); ++i)
        if (d.calls[i].name == name) return i;
    return std::nullopt;
}

std::optional<std::size_t> find_serve(const BlockDescriptor& d, const std::string& name) {
    for (std::size_t i = 0; i < d.serves.size(); ++i)
        if (d.serves[i].name == name) return i;
    return std::nullopt;
}

bool is_data_handler(const HandlerDesc& h) {
    return h.kind == HandlerKind::data || h.kind == HandlerKind::period || h.kind == HandlerKind::reply ||
           h.kind == HandlerKind::serve;
}

// A name usable as one segment of a ROS name (topics /fw/<box>/<block>/<port>, §4.3)
bool ros_segment(const std::string& n) {
    if (n.empty() || !std::isalpha(static_cast<unsigned char>(n[0]))) return false;
    for (char ch : n)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') return false;
    return true;
}

// QoS of one cross-box connection (§4.3): upstream STREAM(n) -> reliable, depth n; into a latest input ->
// reliable, transient_local, depth 1 (a box that starts later still gets the last value); otherwise best_effort
// with the receiving queue's depth; then the graph's override
RemoteEndpoint connection_qos(const Model& m, std::size_t e) {
    const auto& edge = m.edges[e];
    const auto& out = m.desc[edge.from.block]->outputs[edge.from.port];
    const auto& in = m.desc[edge.to.block]->inputs[edge.to.port];
    RemoteEndpoint q;
    if (in.trigger == Trigger::latest) {
        q.reliability = Reliability::reliable;
        q.depth = 1;
        q.durability = Durability::transient_local;
        q.latest = true;
    } else if (out.stream) {
        q.reliability = Reliability::reliable;
        q.depth = *out.stream;
    } else {
        q.depth = m.queue[edge.to.block][edge.to.port].depth;
    }
    if (const auto& o = m.edge_qos[e]) {
        if (o->reliability) q.reliability = *o->reliability;
        if (o->depth) q.depth = *o->depth;
    }
    return q;
}

// A ROS boundary port with its graph binding and defaults applied (§4.7 §4.12)
RosEndpoint ros_endpoint(const GraphSpec& g, const Model& m, std::size_t b, std::size_t port) {
    const auto& d = *m.desc[b];
    const bool in = d.kind == BlockKind::ros_input;  // a ROS input block's ports are its outputs
    RosEndpoint r;
    r.block = m.names[b];
    if (in) {
        const auto& p = d.outputs[port];
        r.port = p.name, r.wire = p.wire, r.type = p.type, r.codec = p.codec;
        r.stamp = p.stamped ? RosStamp::header : RosStamp::receive;
    } else {
        const auto& p = d.inputs[port];
        r.port = p.name, r.wire = p.wire, r.type = p.type, r.codec = p.codec;
        r.stamp = p.stamped ? RosStamp::envelope : RosStamp::message;
    }
    // The block type's defaults (built-in blocks), then the graph
    bool is_static = false;
    for (const auto* ros : {&d.ros_defaults, &g.blocks[b].ros}) {
        auto it = ros->find(r.port);
        if (it == ros->end()) continue;
        const auto& rp = it->second;
        if (!rp.topic.empty()) r.topic = rp.topic;
        if (rp.stamp) r.stamp = *rp.stamp;
        if (rp.qos.reliability) r.reliability = *rp.qos.reliability;
        if (rp.qos.depth) r.depth = *rp.qos.depth;
        if (rp.qos.durability) r.durability = *rp.qos.durability;
        is_static = is_static || rp.static_;
    }
    if (d.tf_output) {  // as tf2_ros: /tf reliable depth 100; /tf_static latched, the full set in one message
        r.tf = true;
        r.topic = is_static ? "/tf_static" : "/tf";
        r.reliability = Reliability::reliable;
        r.depth = is_static ? 1 : 100;
        r.durability = is_static ? Durability::transient_local : Durability::volatile_;
    }
    return r;
}

std::string ms(Duration d) { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(d).count()) + " ms"; }

// A node of the handler graph: one data handler of a block; drivers are a single node emitting every output.
struct Node {
    std::size_t block;
    std::size_t handler;  // index into desc.handlers; 0 for drivers
};

struct HandlerGraph {
    std::vector<Node> nodes;
    std::vector<std::vector<std::size_t>> trigger_out;  // trigger edges (R1)
    std::vector<std::vector<std::size_t>> any_out;      // trigger and latest edges
    struct LatestEdge {
        std::size_t from;  // node emitting
        std::size_t to;    // node using the latest port
        PortRef port;
        bool optional;
    };
    std::vector<LatestEdge> latest;
    struct TriggerEdge {
        std::size_t from, to;
        PortRef port;
    };
    std::vector<TriggerEdge> triggers;
};

std::string node_name(const GraphSpec& g, const Model& m, const HandlerGraph& hg, std::size_t n) {
    const auto& node = hg.nodes[n];
    const auto* d = m.desc[node.block];
    if (d->kind == BlockKind::driver) return g.blocks[node.block].name;
    return g.blocks[node.block].name + "." + d->handlers[node.handler].name;
}

HandlerGraph build_handler_graph(const Model& m) {
    HandlerGraph hg;
    std::vector<std::vector<std::size_t>> node_of(m.desc.size());
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto* d = m.desc[b];
        if (d->kind == BlockKind::driver) {
            node_of[b].push_back(hg.nodes.size());
            hg.nodes.push_back({b, 0});
            continue;
        }
        node_of[b].assign(d->handlers.size(), static_cast<std::size_t>(-1));
        for (std::size_t h = 0; h < d->handlers.size(); ++h) {
            if (!is_data_handler(d->handlers[h])) continue;
            node_of[b][h] = hg.nodes.size();
            hg.nodes.push_back({b, h});
        }
    }
    hg.trigger_out.resize(hg.nodes.size());
    hg.any_out.resize(hg.nodes.size());

    for (const auto& e : m.edges) {
        const auto* src = m.desc[e.from.block];
        const auto* dst = m.desc[e.to.block];
        // emitting nodes of the source block
        std::vector<std::size_t> emitters;
        if (src->kind == BlockKind::driver) {
            emitters.push_back(node_of[e.from.block][0]);
        } else {
            for (std::size_t h = 0; h < src->handlers.size(); ++h) {
                const auto& hd = src->handlers[h];
                if (!is_data_handler(hd)) continue;
                if (std::find(hd.emits.begin(), hd.emits.end(), e.from.port) != hd.emits.end())
                    emitters.push_back(node_of[e.from.block][h]);
            }
        }
        for (std::size_t h = 0; h < dst->handlers.size(); ++h) {
            const auto& hd = dst->handlers[h];
            if (!is_data_handler(hd)) continue;
            const std::size_t to = node_of[e.to.block][h];
            const bool trig = std::find(hd.trigger_ports.begin(), hd.trigger_ports.end(), e.to.port) != hd.trigger_ports.end();
            const UseDesc* use = nullptr;
            for (const auto& u : hd.uses)
                if (u.input == e.to.port) use = &u;
            for (std::size_t from : emitters) {
                if (trig) {
                    hg.trigger_out[from].push_back(to);
                    hg.any_out[from].push_back(to);
                    hg.triggers.push_back({from, to, e.to});
                } else if (use) {
                    hg.any_out[from].push_back(to);
                    hg.latest.push_back({from, to, e.to, use->optional});
                }
            }
        }
    }
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto* d = m.desc[b];
        if (d->kind == BlockKind::driver) continue;
        for (std::size_t h = 0; h < d->handlers.size(); ++h) {
            if (!is_data_handler(d->handlers[h])) continue;
            for (std::size_t k : d->handlers[h].calls) {
                const auto& tgt = m.call_target[b][k];
                if (!tgt) continue;
                const auto* pd = m.desc[tgt->block];
                for (std::size_t g = 0; g < pd->handlers.size(); ++g) {
                    if (pd->handlers[g].kind != HandlerKind::serve || pd->handlers[g].serve_port != tgt->port) continue;
                    const std::size_t from = node_of[b][h], to = node_of[tgt->block][g];
                    hg.trigger_out[from].push_back(to);
                    hg.any_out[from].push_back(to);
                }
            }
        }
    }
    return hg;
}

// Finds a cycle in the trigger edges; returns it as a node path, or empty
std::vector<std::size_t> find_trigger_cycle(const HandlerGraph& hg) {
    const std::size_t n = hg.nodes.size();
    std::vector<int> color(n, 0);
    std::vector<std::size_t> parent(n, static_cast<std::size_t>(-1));
    std::vector<std::size_t> cycle;
    std::function<bool(std::size_t)> dfs = [&](std::size_t u) {
        color[u] = 1;
        for (std::size_t v : hg.trigger_out[u]) {
            if (color[v] == 1) {
                cycle.push_back(v);
                for (std::size_t x = u; x != v; x = parent[x]) cycle.push_back(x);
                std::reverse(cycle.begin(), cycle.end());
                return true;
            }
            if (color[v] == 0) {
                parent[v] = u;
                if (dfs(v)) return true;
            }
        }
        color[u] = 2;
        return false;
    };
    for (std::size_t u = 0; u < n; ++u)
        if (color[u] == 0 && dfs(u)) return cycle;
    return {};
}

bool reaches(const HandlerGraph& hg, std::size_t from, std::size_t to) {
    std::vector<bool> seen(hg.nodes.size(), false);
    std::vector<std::size_t> stack{from};
    while (!stack.empty()) {
        const std::size_t u = stack.back();
        stack.pop_back();
        if (u == to) return true;
        if (seen[u]) continue;
        seen[u] = true;
        for (std::size_t v : hg.any_out[u]) stack.push_back(v);
    }
    return false;
}

}  // namespace

Model resolve(const GraphSpec& g, LoadReport& report) {
    Model m;
    std::map<std::string, std::size_t> index;
    for (std::size_t b = 0; b < g.blocks.size(); ++b) {
        const auto& blk = g.blocks[b];
        if (!index.emplace(blk.name, b).second) report.errors.push_back("duplicate block instance name '" + blk.name + "'");
        const auto* d = Registry::instance().find(blk.type);
        if (!d) report.errors.push_back("block '" + blk.name + "': no registered block type '" + blk.type + "'");
        if (d && d->kind == BlockKind::ros_service_in && d->calls.size() == 1 &&
            (blk.service.timeout || blk.service.max_inflight)) {  // the graph sets the call's TIMEOUT / MAX_INFLIGHT
            auto own = std::make_shared<BlockDescriptor>(*d);
            if (blk.service.timeout) own->calls[0].timeout = *blk.service.timeout;
            if (blk.service.max_inflight) own->calls[0].max_inflight = *blk.service.max_inflight;
            m.owned.push_back(own);
            d = own.get();
        }
        m.desc.push_back(d);
        m.threads.push_back(blk.threads ? *blk.threads : d ? d->options.threads : 1);
        m.names.push_back(blk.name);
        m.box.push_back(box_of(blk));
    }
    if (!report.ok()) return m;

    m.targets.resize(m.desc.size());
    m.queue.resize(m.desc.size());
    m.max_wait.resize(m.desc.size());
    m.call_target.resize(m.desc.size());
    m.serve_depth.resize(m.desc.size());
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        m.call_target[b].resize(m.desc[b]->calls.size());
        m.serve_depth[b].assign(m.desc[b]->serves.size(), 0);
        m.targets[b].resize(m.desc[b]->outputs.size());
        m.queue[b].resize(m.desc[b]->inputs.size());
        m.max_wait[b].resize(m.desc[b]->inputs.size());
    }

    std::vector<std::vector<int>> fan_in(m.desc.size());
    for (std::size_t b = 0; b < m.desc.size(); ++b) fan_in[b].assign(m.desc[b]->inputs.size(), 0);

    for (const auto& e : g.edges) {
        std::string fb, fp, tb, tp;
        if (!split_ref(e.from, fb, fp) || !split_ref(e.to, tb, tp)) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': endpoints are written block.port");
            continue;
        }
        auto fi = index.find(fb), ti = index.find(tb);
        if (fi == index.end() || ti == index.end()) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': unknown block '" + (fi == index.end() ? fb : tb) + "'");
            continue;
        }
        const auto* fd = m.desc[fi->second];
        const auto* td = m.desc[ti->second];
        const std::string what = "edge '" + e.from + " -> " + e.to + "': ";
        if (auto call = find_call(*fd, fp)) {  // call connection (§4.3)
            auto serve = find_serve(*td, tp);
            if (!serve) {
                report.errors.push_back(what + "'" + fp + "' is a CALLS port; it connects to a SERVES port, and '" + tb +
                                        "' has no SERVES port '" + tp + "'");
                continue;
            }
            const auto& c = fd->calls[*call];
            const auto& sv = td->serves[*serve];
            if (fi->second == ti->second) {
                report.errors.push_back(what + "a block cannot call itself (§4.3)");
                continue;
            }
            if (c.request != sv.request || c.response != sv.response) {
                report.errors.push_back(what + "service types differ (request " + std::string(c.request) + " vs " +
                                        std::string(sv.request) + ")");
                continue;
            }
            if (m.call_target[fi->second][*call]) {
                report.errors.push_back(what + "CALLS port '" + e.from + "' already has a provider; a CALLS port connects to one provider (§4.3)");
                continue;
            }
            m.call_target[fi->second][*call] = PortRef{ti->second, *serve};
            m.serve_depth[ti->second][*serve] += c.max_inflight;
            continue;
        }
        if (find_serve(*td, tp)) {
            report.errors.push_back(what + "'" + tp + "' is a SERVES port; only a CALLS port connects to it");
            continue;
        }
        auto out = find_output(*fd, fp);
        auto in = find_input(*td, tp);
        if (!out) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': block '" + fb + "' has no output '" + fp + "'");
            continue;
        }
        if (!in) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': block '" + tb + "' has no input '" + tp +
                                    (td->kind == BlockKind::driver      ? "' (drivers have outputs only)"
                                     : td->kind == BlockKind::ros_input ? "' (ROS inputs have outputs only)"
                                                                        : "'"));
            continue;
        }
        if (fd->outputs[*out].type != td->inputs[*in].type) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': type " + std::string(fd->outputs[*out].type) +
                                    " does not match input type " + std::string(td->inputs[*in].type));
            continue;
        }
        if (++fan_in[ti->second][*in] == 2) {
            report.errors.push_back("input '" + e.to + "' has more than one upstream connection; fan-in is not supported, "
                                    "add another input port or merge with Select (§4.3)");
        }
        m.edges.push_back({{fi->second, *out}, {ti->second, *in}});
        m.edge_qos.push_back(e.qos);
        if (e.qos && m.box[fi->second] == m.box[ti->second])
            report.warnings.push_back(what + "a QoS override applies to cross-box connections only; this one is inside box '" +
                                      m.box[fi->second] + "'");
        m.targets[fi->second][*out].push_back({ti->second, *in});
    }

    // Effective queues: graph override > registration > upstream STREAM(n) > default (§4.3)
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        for (const auto& [port, spec] : blk.queue) {
            auto in = find_input(d, port);
            if (!in || d.inputs[*in].trigger == Trigger::latest) {
                report.errors.push_back("block '" + blk.name + "': queue override for '" + port + "', which is not a trigger or sync input");
            }
        }
        for (const auto& [port, mw] : blk.max_wait) {
            if (!find_input(d, port)) report.errors.push_back("block '" + blk.name + "': MAX_WAIT override for unknown input '" + port + "'");
        }
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            const auto& in = d.inputs[i];
            std::optional<std::size_t> stream;
            for (const auto& e : m.edges)
                if (e.to.block == b && e.to.port == i) stream = m.desc[e.from.block]->outputs[e.from.port].stream;
            std::optional<QueueSpec> explicit_q;
            if (auto it = blk.queue.find(in.name); it != blk.queue.end()) explicit_q = it->second;
            else if (in.queue) explicit_q = in.queue;

            if (explicit_q) {
                m.queue[b][i] = *explicit_q;
                if (stream && explicit_q->depth < *stream) {
                    report.warnings.push_back("input '" + blk.name + "." + in.name + "' has queue depth " +
                                              std::to_string(explicit_q->depth) + " but its upstream declares STREAM(" +
                                              std::to_string(*stream) + "); data that must not be dropped may be dropped (§4.3)");
                }
            } else if (stream) {
                m.queue[b][i] = {*stream, QueuePolicy::drop_oldest};
            } else {
                m.queue[b][i] = {in.trigger == Trigger::sync ? std::size_t{10} : std::size_t{1}, QueuePolicy::drop_oldest};
            }

            if (auto it = blk.max_wait.find(in.name); it != blk.max_wait.end()) m.max_wait[b][i] = it->second;
            else if (in.max_wait) m.max_wait[b][i] = in.max_wait;
            else if (d.options.max_wait) m.max_wait[b][i] = d.options.max_wait;
        }
    }
    return m;
}

bool split_port_ref(const std::string& ref, std::string& block, std::string& port) { return split_ref(ref, block, port); }

std::string tap_problem(const BlockDescriptor& d, const std::string& block, const std::string& port, bool record,
                        const std::string& box, const std::string& tap_dir) {
    const std::string ref = "output '" + block + "." + port + "'";
    auto out = find_output(d, port);
    if (!out) return ref + " does not exist (block type '" + d.name + "' has no output '" + port + "')";
    const auto& p = d.outputs[*out];
    if (p.wire.empty() && p.view.empty())
        return ref + " carries the in-process type '" + std::string(p.type) + "' (no .msg form); to tap it, declare a "
               "view: FW_REGISTER_TYPE(<the type>, \"" + std::string(p.type) + "\", VIEW(SomeMsg, &to_msg))";
    if (!(p.wire.empty() ? p.view_codec : p.codec))
        return ref + ": block type '" + d.name + "' was built without ROS 2, so the output cannot be serialized for a tap";
    if (record && tap_dir.empty()) return ref + ": recording needs a tap_dir, and box '" + box + "' has none";
    return {};
}

std::string box_of(const GraphSpec::Block& b) { return b.box.empty() ? std::string(kDefaultBox) : b.box; }

std::string choose_box(const GraphSpec& g, const std::string& requested, LoadReport& report) {
    if (requested.empty()) {
        if (g.boxes.empty()) return kDefaultBox;
        if (g.boxes.size() == 1) return g.boxes.begin()->first;
        report.errors.push_back("the graph has " + std::to_string(g.boxes.size()) +
                                " boxes; choose the one this container runs (Container::Options::box)");
        return {};
    }
    if (g.boxes.count(requested) || (g.boxes.empty() && requested == kDefaultBox)) return requested;
    report.errors.push_back("box '" + requested + "' is not declared in the graph");
    return {};
}

void check(const GraphSpec& g, const Model& m, LoadReport& report) {
    // Boxes and names (§4.3): names are segments of /fw/<box>/<block>/<port>
    for (const auto& [name, spec] : g.boxes)
        if (!ros_segment(name))
            report.errors.push_back("box name '" + name + "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
    std::set<std::string> port_names_checked;
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& blk = g.blocks[b];
        if (!ros_segment(blk.name))
            report.errors.push_back("block name '" + blk.name + "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        if (!g.boxes.empty() && !g.boxes.count(m.box[b])) {
            report.errors.push_back("block '" + blk.name + "' is in box '" + m.box[b] + "', which is not declared" +
                                    (blk.box.empty() ? " (a block without a box is in the default box 'box')" : ""));
        }
        const auto& d = *m.desc[b];
        if (!port_names_checked.insert(d.name).second) continue;
        auto check_port = [&](const std::string& port) {
            if (!ros_segment(port))
                report.errors.push_back("block type '" + d.name + "': port name '" + port +
                                        "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        };
        for (const auto& p : d.inputs) check_port(p.name);
        for (const auto& p : d.outputs) check_port(p.name);
        for (const auto& p : d.calls) check_port(p.name);
        for (const auto& p : d.serves) check_port(p.name);
    }

    // Cross-box connections (§4.3 §4.5)
    for (std::size_t e = 0; e < m.edges.size(); ++e) {
        const auto& edge = m.edges[e];
        if (m.box[edge.from.block] == m.box[edge.to.block]) continue;
        const auto& out = m.desc[edge.from.block]->outputs[edge.from.port];
        const auto& in = m.desc[edge.to.block]->inputs[edge.to.port];
        const std::string ref = "connection '" + m.names[edge.from.block] + "." + out.name + " -> " +
                                m.names[edge.to.block] + "." + in.name + "' (box '" + m.box[edge.from.block] +
                                "' -> '" + m.box[edge.to.block] + "')";
        if (out.wire.empty()) {
            report.errors.push_back(ref + " carries the in-process type '" + std::string(out.type) +
                                    "' (no .msg form), which cannot cross boxes; place both blocks in one box, or have "
                                    "the block output a .msg version (§4.5)");
            continue;
        }
        if (!out.codec || !in.codec) {
            const auto& who = !out.codec ? m.desc[edge.from.block]->name : m.desc[edge.to.block]->name;
            report.errors.push_back(ref + ": block type '" + who +
                                    "' was built without ROS 2, so its port cannot be serialized for a cross-box connection");
            continue;
        }
        if (in.trigger == Trigger::latest) {
            const auto q = connection_qos(m, e);
            if (q.reliability == Reliability::best_effort)
                report.warnings.push_back(ref + ": a best_effort override on a connection into a latest input: DDS "
                                          "may not hand the last value to a box that starts later, which then has none (§4.3)");
        }
        if (out.stream && in.trigger != Trigger::latest) {  // a latest input keeps only the last value (no queue)
            const auto q = connection_qos(m, e);
            if (q.reliability != Reliability::reliable || q.depth < *out.stream)
                report.errors.push_back(ref + ": the QoS override weakens the output's STREAM(" + std::to_string(*out.stream) +
                                        ") (every item must arrive): it needs reliable with depth >= " +
                                        std::to_string(*out.stream) + "; to weaken it, change STREAM in the block's code (§4.3)");
        }
    }
    for (std::size_t b = 0; b < m.desc.size(); ++b)
        for (std::size_t k = 0; k < m.call_target[b].size(); ++k)
            if (const auto& t = m.call_target[b][k]; t && m.box[t->block] != m.box[b])
                report.errors.push_back("call connection '" + m.names[b] + "." + m.desc[b]->calls[k].name + " -> " +
                                        m.names[t->block] + "." + m.desc[t->block]->serves[t->port].name +
                                        "' crosses boxes ('" + m.box[b] + "' -> '" + m.box[t->block] +
                                        "'); call connections stay within a box, use ros_service_in / ros_service_out "
                                        "across boxes (§4.3)");

    // ROS boundary blocks (§4.7 §4.12)
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        if (!is_boundary(d)) {
            if (!blk.ros.empty())
                report.errors.push_back("block '" + blk.name + "': topic bindings (ros) apply to ROS input / output blocks only");
            continue;
        }
        for (const auto& [port, rp] : blk.ros) {
            if (d.tf_output && !rp.topic.empty())
                report.errors.push_back("TF output '" + blk.name + "." + port +
                                        "': tf_out ports publish on /tf, or /tf_static with static_; they take no topic (§4.12)");
            if (d.tf_output && (rp.qos.reliability || rp.qos.depth || rp.qos.durability))
                report.errors.push_back("TF output '" + blk.name + "." + port + "': the QoS of /tf and /tf_static is fixed (as tf2_ros)");
            if (!d.tf_output && rp.static_)
                report.errors.push_back("port '" + blk.name + "." + port + "': static_ applies to tf_out ports only");
        }
        if (d.tf_output)
            for (const auto& p : d.inputs)
                if (p.wire != TypeId("geometry_msgs/msg/TransformStamped") && p.wire != TypeId("tf2_msgs/msg/TFMessage"))
                    report.errors.push_back("TF output type '" + d.name + "': port '" + p.name + "' has type " +
                                            std::string(p.type) + "; tf_out ports take geometry_msgs/msg/TransformStamped "
                                            "or tf2_msgs/msg/TFMessage (§4.12)");
        const bool in = d.kind == BlockKind::ros_input;
        const char* kind = in ? "ROS input" : "ROS output";
        const std::size_t n = in ? d.outputs.size() : d.inputs.size();
        auto has_port = [&](const std::string& p) {
            for (std::size_t i = 0; i < n; ++i)
                if ((in ? d.outputs[i].name : d.inputs[i].name) == p) return true;
            return false;
        };
        for (const auto& [port, rp] : blk.ros)
            if (!has_port(port)) report.errors.push_back(std::string(kind) + " '" + blk.name + "': topic binding for unknown port '" + port + "'");
        if (!in)
            for (const auto& p : d.inputs)
                if (p.queue || p.max_wait)
                    report.errors.push_back("ROS output type '" + d.name + "': port '" + p.name +
                                            "' declares QUEUE / MAX_WAIT, which do not apply to a ROS output (§4.12)");
        if (!in && (!blk.queue.empty() || !blk.max_wait.empty()))
            report.errors.push_back("ROS output '" + blk.name + "': queue and MAX_WAIT settings do not apply; a ROS output "
                                    "publishes where the message is delivered and has no queue (§4.12)");
        for (std::size_t i = 0; i < n; ++i) {
            const auto r = ros_endpoint(g, m, b, i);
            const std::string ref = std::string(kind) + " port '" + blk.name + "." + r.port + "'";
            const bool stamped = in ? d.outputs[i].stamped : d.inputs[i].stamped;
            if (r.topic.empty()) {
                report.errors.push_back(ref + " is not bound to a topic (ros[\"" + r.port + "\"].topic)");
            } else if (r.topic.find_first_of(" \t") != std::string::npos) {
                report.errors.push_back(ref + ": '" + r.topic + "' is not a valid topic name");
            }
            if (r.wire.empty()) {
                report.errors.push_back(ref + " has the in-process type '" + std::string(r.type) +
                                        "' (no .msg form); ROS topics carry .msg types (§4.5)");
                continue;
            }
            if (!r.codec) {
                report.errors.push_back(ref + ": block type '" + d.name + "' was built without ROS 2, so its port cannot be serialized");
                continue;
            }
            if (r.depth == 0) report.errors.push_back(ref + ": QoS depth must be at least 1");
            if (in) {
                if (r.stamp == RosStamp::envelope || r.stamp == RosStamp::message)
                    report.errors.push_back(ref + ": stamp '" + to_string(r.stamp) +
                                            "' is for ROS outputs; a ROS input takes header, header_or_receive or receive (§4.3)");
                else if (!stamped && r.stamp != RosStamp::receive)
                    report.errors.push_back(ref + ": " + std::string(r.wire) + " has no top-level header, so stamp '" +
                                            to_string(r.stamp) + "' is impossible; the only choice is receive (§4.3)");
            } else {
                if (r.stamp != RosStamp::envelope && r.stamp != RosStamp::message)
                    report.errors.push_back(ref + ": stamp '" + to_string(r.stamp) +
                                            "' is for ROS inputs; a ROS output takes envelope or message (§4.3)");
                else if (!stamped && r.stamp == RosStamp::envelope)
                    report.errors.push_back(ref + ": " + std::string(r.wire) +
                                            " has no top-level header to write the envelope stamp to; use stamp "
                                            "'message' (§4.3)");
            }
        }
    }

    // Threads (§4.3): workers + the extra threads blocks declare, per box and for all boxes (one machine for now)
    {
        const std::size_t hw = std::thread::hardware_concurrency();
        const std::size_t cores = g.cores ? *g.cores : hw;
        const std::string where = g.cores ? "the target machine" : "this machine (GraphSpec::cores unset)";
        std::map<std::string, std::size_t> per_box;
        for (std::size_t b = 0; b < m.desc.size(); ++b) {
            if (g.blocks[b].threads && *g.blocks[b].threads == 0)
                report.errors.push_back("block '" + m.names[b] + "': threads must be at least 1 (it counts the worker that runs the block)");
            per_box[m.box[b]] += m.threads[b] > 1 ? m.threads[b] - 1 : 0;
        }
        std::size_t total = 0;
        for (auto& [box, extra] : per_box) {
            auto it = g.boxes.find(box);
            const std::size_t workers = it == g.boxes.end() ? BoxSpec{}.workers : it->second.workers;
            extra += workers;
            total += extra;
            if (cores && extra > cores)
                report.warnings.push_back("box '" + box + "' needs " + std::to_string(extra) + " threads (workers + THREADS - 1 "
                                          "of its blocks), more than the " + std::to_string(cores) + " cores of " + where);
        }
        if (cores && per_box.size() > 1 && total > cores)
            report.warnings.push_back("the boxes need " + std::to_string(total) + " threads together, more than the " +
                                      std::to_string(cores) + " cores of " + where);
    }

    // Taps (§4.10) and the reserved box name
    if (g.boxes.count("tap"))
        report.errors.push_back("box name 'tap' is reserved: tap topics are /fw/tap/<box>/<block>/<port> (§4.10)");
    for (const auto& t : g.taps) {
        std::string blk, port;
        if (!split_port_ref(t.output, blk, port)) {
            report.errors.push_back("tap '" + t.output + "': outputs are written block.port");
            continue;
        }
        std::optional<std::size_t> b;
        for (std::size_t k = 0; k < m.names.size(); ++k)
            if (m.names[k] == blk) b = k;
        if (!b) {
            report.errors.push_back("tap '" + t.output + "': unknown block '" + blk + "'");
            continue;
        }
        auto it = g.boxes.find(m.box[*b]);
        const std::string dir = it == g.boxes.end() ? std::string() : it->second.tap_dir;
        if (auto why = tap_problem(*m.desc[*b], blk, port, t.record, m.box[*b], dir); !why.empty())
            report.errors.push_back("tap: " + why);
    }

    // ROS service blocks (§4.7)
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        const auto& sv = blk.service;
        const bool set = !sv.name.empty() || sv.timeout || sv.max_inflight;
        if (!is_service(d)) {
            if (set) report.errors.push_back("block '" + blk.name + "': a service binding applies to ros_service_in / ros_service_out only");
            continue;
        }
        const bool in = d.kind == BlockKind::ros_service_in;
        const std::string ref = std::string(in ? "ros_service_in" : "ros_service_out") + " '" + blk.name + "'";
        if (sv.name.empty() || sv.name.find_first_of(" \t") != std::string::npos)
            report.errors.push_back(ref + " is not bound to a valid service name (service.name)");
        if (!d.ros_service)
            report.errors.push_back(ref + ": block type '" + d.name + "' was built without ROS 2, so it cannot serve or call ROS services");
        if (in) {
            if (!sv.timeout)
                report.errors.push_back(ref + " needs a timeout (service.timeout): external ROS clients have no default "
                                        "to follow, so the framework does not choose one (§4.7)");
            if (!d.service_error_reply)
                report.warnings.push_back(ref + " (" + sv.name + ") has no on_error: when a call fails, the external "
                                          "client gets no response (§4.7)");
        } else if (sv.timeout || sv.max_inflight) {
            report.errors.push_back(ref + ": timeout and max_inflight belong to the caller (ros_service_in or a CALLS "
                                    "port), not to ros_service_out");
        }
    }

    // M1 scope and lifecycle USES
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& name = g.blocks[b].name;
        for (const auto& in : d.inputs) {
            if (in.trigger == Trigger::sync)
                report.errors.push_back("block '" + name + "': sync input '" + in.name + "' is not supported until M5");
        }
        for (const auto& h : d.handlers) {
            const bool lifecycle = h.kind == HandlerKind::configure || h.kind == HandlerKind::activate ||
                                   h.kind == HandlerKind::deactivate || h.kind == HandlerKind::cleanup;
            if (!lifecycle) continue;
            for (const auto& u : h.uses) {
                report.errors.push_back("block '" + name + "': lifecycle callback '" + h.name + "' USES latest port '" +
                                        d.inputs[u.input].name +
                                        "', which must be fed by a filesystem source that guarantees an initial value "
                                        "(§4.8); such sources arrive with M4");
            }
        }
    }

    // Unconnected inputs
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
                report.warnings.push_back("ROS output '" + ref + "' is not connected; nothing is published");
                continue;
            }
            if (in.trigger != Trigger::latest) {
                report.warnings.push_back("input '" + ref + "' is not connected; its handler is never triggered by it");
                continue;
            }
            if (in.init) continue;
            for (const auto& h : d.handlers)
                for (const auto& u : h.uses)
                    if (u.input == i && !u.optional)
                        report.warnings.push_back("latest input '" + ref + "' is not connected and has no INIT; handler '" +
                                                  h.name + "' will never run");
        }
    }

    // Call connections (§4.3)
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        for (std::size_t k = 0; k < d.calls.size(); ++k) {
            if (!m.call_target[b][k]) {
                report.warnings.push_back("CALLS port '" + g.blocks[b].name + "." + d.calls[k].name +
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
                        report.warnings.push_back("call timeout chain: '" + g.blocks[b].name + "." + d.calls[k].name + "' (" +
                                                  ms(d.calls[k].timeout) + ") is not longer than the nested call '" +
                                                  g.blocks[tgt.block].name + "." + pd.calls[j].name + "' (" +
                                                  ms(pd.calls[j].timeout) + "); the outer call times out first (§4.3)");
                    }
                }
            }
        }
    }

    // Cycles (§4.3 R1 / R2 / R5), analysed per handler
    const HandlerGraph hg = build_handler_graph(m);
    const auto cycle = find_trigger_cycle(hg);
    if (!cycle.empty()) {
        std::ostringstream os;
        os << "R1: cycle without a latest connection (would trigger forever): ";
        for (std::size_t k = 0; k < cycle.size(); ++k) os << node_name(g, m, hg, cycle[k]) << " -> ";
        os << node_name(g, m, hg, cycle.front()) << "; make one connection on the cycle latest";
        report.errors.push_back(os.str());
    }
    std::set<std::string> r2_reported;
    for (const auto& le : hg.latest) {
        if (!reaches(hg, le.to, le.from)) continue;  // not on a cycle
        const auto& d = *m.desc[le.port.block];
        const auto& in = d.inputs[le.port.port];
        if (in.init || le.optional) continue;
        const std::string ref = g.blocks[le.port.block].name + "." + in.name;
        const std::string key = ref + "/" + node_name(g, m, hg, le.to);
        if (!r2_reported.insert(key).second) continue;
        report.errors.push_back("R2: latest input '" + ref + "' is on a cycle and handler '" + node_name(g, m, hg, le.to) +
                                "' needs a value to run, so start-up would deadlock; add INIT(value) to the port in '" +
                                d.name + "' or declare the parameter as fw::Optional<const T&> / fw::Optional<Msg<T>>");
    }
    std::set<std::string> r5_reported;
    for (const auto& te : hg.triggers) {
        if (!reaches(hg, te.to, te.from)) continue;
        const auto& q = m.queue[te.port.block][te.port.port];
        if (q.depth > 1) continue;
        const std::string ref = g.blocks[te.port.block].name + "." + m.desc[te.port.block]->inputs[te.port.port].name;
        if (r5_reported.insert(ref).second) {
            report.warnings.push_back("R5: trigger input '" + ref +
                                      "' is on a cycle with queue depth 1; feedback events may be dropped");
        }
    }
}

Model restrict(const GraphSpec& g, const Model& w, const std::string& box) {
    Model m;
    std::vector<std::optional<std::size_t>> local(w.desc.size());
    for (std::size_t b = 0; b < w.desc.size(); ++b) {
        if (w.box[b] != box) continue;
        local[b] = m.desc.size();
        m.desc.push_back(w.desc[b]);
        m.names.push_back(w.names[b]);
        m.threads.push_back(w.threads[b]);
        m.box.push_back(box);
        m.queue.push_back(w.queue[b]);
        m.max_wait.push_back(w.max_wait[b]);
        m.serve_depth.push_back(w.serve_depth[b]);
        m.targets.emplace_back(w.desc[b]->outputs.size());
        m.remote_of.emplace_back(w.desc[b]->outputs.size());
        m.call_target.emplace_back(w.call_target[b].size());
        m.ros_in_of.emplace_back(w.desc[b]->outputs.size());
        m.ros_out_of.emplace_back(w.desc[b]->inputs.size());
        m.srv_of.emplace_back();
    }
    m.owned = w.owned;
    // Call connections stay within a box (checked); remap once all local indices are known
    for (std::size_t b = 0, lb = 0; b < w.desc.size(); ++b) {
        if (!local[b]) continue;
        for (std::size_t k = 0; k < w.call_target[b].size(); ++k)
            if (const auto& t = w.call_target[b][k]; t && local[t->block]) m.call_target[lb][k] = PortRef{*local[t->block], t->port};
        ++lb;
    }

    // (source block, output, into latest inputs) -> remote_in: latest inputs get their own subscription (§4.3)
    std::map<std::tuple<std::size_t, std::size_t, bool>, std::size_t> in_of;
    for (std::size_t e = 0; e < w.edges.size(); ++e) {
        const auto& edge = w.edges[e];
        const auto from = local[edge.from.block], to = local[edge.to.block];
        if (!from && !to) continue;
        const auto& out = w.desc[edge.from.block]->outputs[edge.from.port];
        const std::string topic = "/fw/" + w.box[edge.from.block] + "/" + w.names[edge.from.block] + "/" + out.name;
        const auto q = connection_qos(w, e);
        if (from && to) {
            m.edges.push_back({{*from, edge.from.port}, {*to, edge.to.port}});
            m.edge_qos.push_back(w.edge_qos[e]);
            m.targets[*from][edge.from.port].push_back({*to, edge.to.port});
        } else if (from) {
            // One publisher per output: reliable if any connection needs it, depth the largest (§4.3)
            auto& slot = m.remote_of[*from][edge.from.port];
            if (!slot) {
                slot = m.remote_out.size();
                RemoteEndpoint r;
                r.topic = topic;
                r.wire = out.wire;
                r.type = out.type;
                r.codec = out.codec;
                r.reliability = q.reliability;
                r.depth = q.depth;
                r.durability = q.durability;
                m.remote_out.push_back(r);
            } else {
                auto& r = m.remote_out[*slot];
                if (q.reliability == Reliability::reliable) r.reliability = Reliability::reliable;
                if (q.durability == Durability::transient_local) r.durability = Durability::transient_local;
                r.depth = std::max(r.depth, q.depth);
            }
        } else {
            const auto& in = w.desc[edge.to.block]->inputs[edge.to.port];
            auto [it, fresh] = in_of.emplace(std::make_tuple(edge.from.block, edge.from.port, q.latest), m.remote_in.size());
            if (fresh) {
                RemoteEndpoint r;
                r.topic = topic;
                r.wire = out.wire;
                r.type = in.type;
                r.codec = in.codec;  // the receiving block's own codec
                r.reliability = q.reliability;
                r.depth = q.depth;
                r.durability = q.durability;
                r.latest = q.latest;
                m.remote_in.push_back(r);
                m.remote_in_targets.emplace_back();
            } else {
                auto& r = m.remote_in[it->second];
                if (q.reliability == Reliability::reliable) r.reliability = Reliability::reliable;
                r.depth = std::max(r.depth, q.depth);
            }
            m.remote_in_targets[it->second].push_back({*to, edge.to.port});
        }
    }
    // ROS boundary ports (§4.7 §4.12)
    for (std::size_t b = 0; b < w.desc.size(); ++b) {
        if (!local[b]) continue;
        const auto& d = *w.desc[b];
        if (is_service(d)) {
            RosServiceEndpoint ep;
            ep.block = w.names[b];
            ep.service = g.blocks[b].service.name;
            const bool in = d.kind == BlockKind::ros_service_in;
            ep.request = in ? d.calls[0].request : d.serves[0].request;
            ep.response = in ? d.calls[0].response : d.serves[0].response;
            ep.ops = d.ros_service;
            auto& list = in ? m.srv_in : m.srv_out;
            m.srv_of[*local[b]] = list.size();
            list.push_back(ep);
            (in ? m.srv_in_block : m.srv_out_block).push_back(*local[b]);
            continue;
        }
        if (d.kind == BlockKind::ros_input) {
            for (std::size_t j = 0; j < d.outputs.size(); ++j) {
                m.ros_in_of[*local[b]][j] = m.ros_in.size();
                m.ros_in.push_back(ros_endpoint(g, w, b, j));
                m.ros_in_ref.push_back({*local[b], j});
            }
        } else if (d.kind == BlockKind::ros_output) {
            for (std::size_t i = 0; i < d.inputs.size(); ++i) {
                m.ros_out_of[*local[b]][i] = m.ros_out.size();
                m.ros_out.push_back(ros_endpoint(g, w, b, i));
                m.ros_out_ref.push_back({*local[b], i});
            }
        }
    }
    return m;
}

}  // namespace fw::internal
