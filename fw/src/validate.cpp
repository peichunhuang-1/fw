#include <algorithm>
#include <cctype>
#include <deque>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#include "fw/params.hpp"
#include "fw/registry.hpp"
#include "fw/tree_file.hpp"
#include "bt_plan.hpp"
#include "model.hpp"
#include "tree_eos.hpp"

namespace fw::internal {
namespace {

bool split_ref(const std::string& ref, std::string& block, std::string& port) {
    const auto dot = ref.rfind('.');  // the last one: a plugin instance is named by its URI (config://cam.yaml)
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

// A name usable as one segment of a ROS name (topics /fw/<box>/<block>/<port>)
bool ros_segment(const std::string& n) {
    if (n.empty() || !std::isalpha(static_cast<unsigned char>(n[0]))) return false;
    for (char ch : n)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') return false;
    return true;
}

// QoS of one cross-box connection: upstream STREAM(n) -> reliable, depth n; into a latest input ->
// reliable, transient_local, depth 1 (a box that starts later still gets the last value); otherwise best_effort
// with the receiving queue's depth; then the graph's override
RemoteEndpoint connection_qos(const Model& m, std::size_t e, Mode mode = Mode::service) {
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
    if (mode == Mode::job) q.reliability = Reliability::reliable;  // a job does not lose data between boxes
    return q;
}

// A ROS boundary port with its graph binding and defaults applied
// subscribed: a ROS input's port, an output (unset: the block is a ROS input; a sim device bridge has both)
RosEndpoint ros_endpoint(const GraphSpec& g, const Model& m, std::size_t b, std::size_t port,
                         std::optional<bool> subscribed = std::nullopt) {
    const auto& d = *m.desc[b];
    const bool in = subscribed ? *subscribed
                               : d.kind == BlockKind::ros_input;  // a ROS input block's ports are its outputs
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

std::string ms(Duration d) {
    return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(d).count()) + " ms";
}

// A node of the handler graph: one data handler of a block; drivers are a single node emitting every output.
struct Node {
    std::size_t block;
    std::size_t handler;  // index into desc.handlers; 0 for drivers
};

struct HandlerGraph {
    std::vector<Node> nodes;
    std::vector<std::vector<std::size_t>> trigger_out;  // trigger edges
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
        } else if (src->kind == BlockKind::resource) {  // the version port: every handler that writes it
            for (std::size_t cb = 0; cb < m.desc.size(); ++cb)
                for (std::size_t k = 0; k < m.resource_of[cb].size(); ++k) {
                    if (m.resource_of[cb][k] != e.from.block || !m.desc[cb]->resources[k].write) continue;
                    for (std::size_t h = 0; h < m.desc[cb]->handlers.size(); ++h) {
                        const auto& hd = m.desc[cb]->handlers[h];
                        if (is_data_handler(hd) &&
                            std::find(hd.resources.begin(), hd.resources.end(), k) != hd.resources.end())
                            emitters.push_back(node_of[cb][h]);
                    }
                }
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
            const bool trig = std::find(hd.trigger_ports.begin(), hd.trigger_ports.end(), e.to.port) !=
                              hd.trigger_ports.end();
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

// What the canvas marks for a rule: connections as the graph writes them
void add_edge(Where& w, std::string from, std::string to) {
    std::pair<std::string, std::string> e{std::move(from), std::move(to)};
    if (std::find(w.edges.begin(), w.edges.end(), e) == w.edges.end()) w.edges.push_back(std::move(e));
}

void add_edge_into(Where& w, const Model& m, const PortRef& port) {
    for (const auto& e : m.edges)
        if (e.to.block == port.block && e.to.port == port.port)
            add_edge(w, m.names[e.from.block] + "." + m.desc[e.from.block]->outputs[e.from.port].name,
                     m.names[e.to.block] + "." + m.desc[e.to.block]->inputs[e.to.port].name);
}

void add_call_edge(Where& w, const Model& m, std::size_t block, std::size_t call) {
    if (const auto& t = m.call_target[block][call])
        add_edge(w, m.names[block] + "." + m.desc[block]->calls[call].name,
                 m.names[t->block] + "." + m.desc[t->block]->serves[t->port].name);
}

// The connections that make handler `to` follow handler `from`: data, or a call
void add_link(Where& w, const Model& m, const HandlerGraph& hg, std::size_t from, std::size_t to) {
    for (const auto& t : hg.triggers)
        if (t.from == from && t.to == to) add_edge_into(w, m, t.port);
    for (const auto& l : hg.latest)
        if (l.from == from && l.to == to) add_edge_into(w, m, l.port);
    const auto& a = hg.nodes[from];
    const auto& b = hg.nodes[to];
    if (m.desc[a.block]->kind == BlockKind::driver || m.desc[b.block]->kind == BlockKind::driver) return;
    const auto& served = m.desc[b.block]->handlers[b.handler];
    for (std::size_t k : m.desc[a.block]->handlers[a.handler].calls) {
        const auto& t = m.call_target[a.block][k];
        if (t && t->block == b.block && served.kind == HandlerKind::serve && served.serve_port == t->port)
            add_call_edge(w, m, a.block, k);
    }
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

WaitGraph build_wait_graph(const GraphSpec& g, const Model& m) {
    WaitGraph w;
    const std::size_t none = static_cast<std::size_t>(-1);
    std::vector<std::vector<std::size_t>> handler(m.desc.size()), call(m.desc.size()), output(m.desc.size());
    std::vector<std::size_t> end(m.desc.size(), none);
    // A behavior block's halt at EOS: after its draining (its data handlers), not after what it
    // reads; the outputs a halt can send (tree_halt_outputs, as the container reads them) and its end wait for it
    std::vector<std::size_t> halts(m.desc.size(), none);
    std::vector<std::vector<char>> halt_out(m.desc.size());
    w.by_sources.assign(m.desc.size(), 0);
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const std::string& n = g.blocks[b].name;
        end[b] = w.add(n + " (ends)");
        for (const auto& o : d.outputs) output[b].push_back(w.add(n + "." + o.name));
        for (const auto& c : d.calls) call[b].push_back(w.add(n + "." + c.name + " (calls)"));
        if (d.kind == BlockKind::ros_input || d.kind == BlockKind::ros_service_in ||
            d.source_plugin()) {  // never send EOS
            w.never[end[b]] = 1;
            for (auto o : output[b]) w.never[o] = 1;
            for (auto c : call[b]) w.never[c] = 1;
        }
        handler[b].assign(d.handlers.size(), none);
        for (std::size_t h = 0; h < d.handlers.size(); ++h) {
            const auto k = d.handlers[h].kind;
            if (k == HandlerKind::data || k == HandlerKind::reply || k == HandlerKind::serve)
                handler[b][h] = w.add(n + "." + d.handlers[h].name);
        }
        const auto& blk = g.blocks[b];
        if (d.kind == BlockKind::behavior && blk.plan && !(blk.tree && blk.tree->tick_period)) {
            halts[b] = w.add(n + " (halts)");
            halt_out[b] = tree_halt_outputs(*blk.plan, d.outputs.size());
        }
    }
    auto upstream = [&](std::size_t b, std::size_t port) {  // the output feeding a trigger / sync input
        std::vector<std::size_t> r;
        for (const auto& e : m.edges)
            if (e.to.block == b && e.to.port == port) r.push_back(output[e.from.block][e.from.port]);
        return r;
    };
    auto callers_of = [&](std::size_t b, std::size_t serve) {  // the call ports calling a serve port
        std::vector<std::size_t> r;
        for (std::size_t cb = 0; cb < m.desc.size(); ++cb)
            for (std::size_t k = 0; k < m.call_target[cb].size(); ++k)
                if (m.call_target[cb][k] && m.call_target[cb][k]->block == b && m.call_target[cb][k]->port == serve)
                    r.push_back(call[cb][k]);
        return r;
    };
    // Per box, what a block without a handler that waits ends after (the sources rule): the box's trigger
    // sources (drivers and ROS inputs feeding trigger / sync inputs, in any box; ros_service_in) and the outputs
    // of other boxes feeding its trigger / sync inputs. A box without any never ends.
    std::map<std::string, std::vector<std::size_t>> box_sources;
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const std::string box = box_of(g.blocks[b]);
        bool source = d.kind == BlockKind::ros_service_in;
        if (d.kind == BlockKind::ros_input || d.kind == BlockKind::driver || d.device_reads() || d.source_plugin())
            for (const auto& e : m.edges)  // in this box or another: only into trigger / sync inputs
                if (e.from.block == b && m.desc[e.to.block]->inputs[e.to.port].trigger != Trigger::latest)
                    source = true;
        if (source) box_sources[box].push_back(end[b]);
    }
    for (const auto& e : m.edges)
        if (box_of(g.blocks[e.from.block]) != box_of(g.blocks[e.to.block]) &&
            m.desc[e.to.block]->inputs[e.to.port].trigger != Trigger::latest)
            box_sources[box_of(g.blocks[e.to.block])].push_back(output[e.from.block][e.from.port]);
    std::map<std::string, std::size_t> no_source;  // per box without sources: a node that is never done
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        auto& endw = w.waits[end[b]];
        switch (d.kind) {
            case BlockKind::driver:
            case BlockKind::ros_input:
            case BlockKind::ros_service_in: continue;  // sources: a driver ends with ctx.eos(), the others never
            case BlockKind::device:
                if (d.device_reads()) continue;  // a source: its ON_READ ends with ctx.eos()
                break;                           // one that only writes ends like an algorithm
            case BlockKind::fs_plugin:
                if (d.source_plugin()) continue;  // a source; one with write ports ends like an algorithm
                break;
            case BlockKind::resource:  // ends with its last writer; its version port with it
                for (std::size_t cb = 0; cb < m.desc.size(); ++cb)
                    for (std::size_t k = 0; k < m.resource_of[cb].size(); ++k)
                        if (m.resource_of[cb][k] == b && m.desc[cb]->resources[k].write &&
                            !m.desc[cb]->resources[k].file)
                            endw.push_back(end[cb]);
                if (!output[b].empty()) w.waits[output[b][0]].push_back(end[b]);  // a fw::File has none
                continue;
            case BlockKind::ros_output:
                for (std::size_t i = 0; i < d.inputs.size(); ++i)
                    for (auto o : upstream(b, i)) endw.push_back(o);
                continue;
            case BlockKind::ros_service_out:
                for (auto c : callers_of(b, 0)) endw.push_back(c);
                continue;
            case BlockKind::algorithm:
            case BlockKind::behavior:  // ends like an algorithm: its trigger / sync inputs (wake is latest)
                break;
        }
        // A call port is done when the handlers using it are, except its own reply handler: retrying from there
        // ends with the last reply (no call in flight, no reply queued), so it is done together with the port
        for (std::size_t k = 0; k < d.calls.size(); ++k)
            for (std::size_t h = 0; h < d.handlers.size(); ++h) {
                const auto& hd = d.handlers[h];
                if (handler[b][h] == none || (hd.kind == HandlerKind::reply && hd.call_port == k)) continue;
                if (std::find(hd.calls.begin(), hd.calls.end(), k) != hd.calls.end())
                    w.waits[call[b][k]].push_back(handler[b][h]);
            }
        for (std::size_t h = 0; h < d.handlers.size(); ++h) {
            const auto& hd = d.handlers[h];
            if (handler[b][h] == none) continue;
            auto& hw = w.waits[handler[b][h]];
            if (hd.kind == HandlerKind::data)
                for (auto p : hd.trigger_ports)
                    for (auto o : upstream(b, p)) hw.push_back(o);
            if (hd.kind == HandlerKind::reply) hw.push_back(call[b][*hd.call_port]);
            if (hd.kind == HandlerKind::serve)
                for (auto c : callers_of(b, *hd.serve_port)) hw.push_back(c);
            endw.push_back(handler[b][h]);
            if (halts[b] != none && hd.kind == HandlerKind::data) w.waits[halts[b]].push_back(handler[b][h]);
        }
        if (halts[b] != none) endw.push_back(halts[b]);
        // A reader ends after the writers of what it reads: its end waits for the resource's
        for (std::size_t k = 0; k < m.resource_of[b].size(); ++k)
            if (m.resource_of[b][k] && !d.resources[k].write && !d.resources[k].file)  // fw::File: no order
                w.waits[end[b]].push_back(end[*m.resource_of[b][k]]);
        // No handler waits for an upstream or a caller (only PERIOD, only latest inputs, nothing connected): the
        // block ends with its box's trigger sources, so its ON_EOS waits for them
        bool waits = false;
        for (const auto& hd : d.handlers) {
            if (hd.kind == HandlerKind::data)
                for (auto p : hd.trigger_ports)
                    if (std::any_of(m.edges.begin(), m.edges.end(),
                                    [&](const auto& e) { return e.to.block == b && e.to.port == p; }))
                        waits = true;
            if (hd.kind == HandlerKind::serve && !callers_of(b, *hd.serve_port).empty()) waits = true;
        }
        if (!waits) {
            const std::string box = box_of(g.blocks[b]);
            const auto& src = box_sources[box];
            if (src.empty()) {
                auto [it, fresh] = no_source.emplace(box, 0);
                if (fresh) {
                    it->second = w.add((box.empty() ? std::string("the box") : "box '" + box + "'") +
                                       " (it has no trigger source)");
                    w.never[it->second] = 1;
                }
                w.waits[end[b]].push_back(it->second);
            } else {
                for (auto x : src) w.waits[end[b]].push_back(x);
                w.by_sources[b] = 1;
            }
        }
        for (std::size_t j = 0; j < d.outputs.size(); ++j) {  // an output waits for its emitters
            for (std::size_t h = 0; h < d.handlers.size(); ++h) {
                const auto& hd = d.handlers[h];
                if (std::find(hd.emits.begin(), hd.emits.end(), j) == hd.emits.end()) continue;
                if (handler[b][h] != none) w.waits[output[b][j]].push_back(handler[b][h]);
                else w.waits[output[b][j]].push_back(end[b]);  // PERIOD / ON_PERIOD / ON_EOS: at the block's end
            }
            if (halts[b] != none && halt_out[b][j]) w.waits[output[b][j]].push_back(halts[b]);
        }
    }
    w.block_end = end;
    return w;
}

std::vector<std::size_t> find_wait_never(const WaitGraph& w, std::size_t from) {
    const std::size_t none = static_cast<std::size_t>(-1);
    std::vector<std::size_t> parent(w.waits.size(), none);
    std::deque<std::size_t> q{from};
    parent[from] = from;
    while (!q.empty()) {
        const std::size_t u = q.front();
        q.pop_front();
        if (w.never[u]) {
            std::vector<std::size_t> path;
            for (std::size_t x = u; x != from; x = parent[x]) path.push_back(x);
            path.push_back(from);
            std::reverse(path.begin(), path.end());
            return path;
        }
        for (std::size_t v : w.waits[u])
            if (parent[v] == none) {
                parent[v] = u;
                q.push_back(v);
            }
    }
    return {};
}

std::vector<std::size_t> find_wait_cycle(const WaitGraph& w) {
    std::vector<int> color(w.waits.size(), 0);
    std::vector<std::size_t> parent(w.waits.size(), 0), cycle;
    std::function<bool(std::size_t)> dfs = [&](std::size_t u) {
        color[u] = 1;
        for (std::size_t v : w.waits[u]) {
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
    for (std::size_t u = 0; u < w.waits.size(); ++u)
        if (color[u] == 0 && dfs(u)) return cycle;
    return {};
}

std::vector<std::optional<ResolvedType>> resolve_type_vars(const GraphSpec& g,
                                                           const std::vector<const BlockDescriptor*>& desc,
                                                           LoadReport* report) {
    // A block instance has one variable. A connection between two generic ports makes their variables one (union-find);
    // a connection to a concrete port gives the set a type. Nearly linear in blocks + connections.
    std::map<std::string, std::size_t> index;
    for (std::size_t b = 0; b < g.blocks.size(); ++b) index.emplace(g.blocks[b].name, b);
    std::vector<std::size_t> parent(g.blocks.size());
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    const auto root = [&](std::size_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    struct Fixed {
        std::size_t block;
        ResolvedType type;
        const GraphSpec::Edge* edge;
    };
    std::vector<Fixed> fixed;
    for (const auto& e : g.edges) {
        std::string fb, fp, tb, tp;
        if (!split_ref(e.from, fb, fp) || !split_ref(e.to, tb, tp)) continue;
        const auto fi = index.find(fb), ti = index.find(tb);
        if (fi == index.end() || ti == index.end() || !desc[fi->second] || !desc[ti->second]) continue;
        const auto out = find_output(*desc[fi->second], fp);
        const auto in = find_input(*desc[ti->second], tp);
        if (!out || !in) continue;
        const auto& op = desc[fi->second]->outputs[*out];
        const auto& ip = desc[ti->second]->inputs[*in];
        if (op.generic && ip.generic) parent[root(fi->second)] = root(ti->second);
        else if (op.generic) fixed.push_back({fi->second, {ip.type, ip.wire, ip.stamped, ip.codec, {}, nullptr}, &e});
        else if (ip.generic)
            fixed.push_back({ti->second, {op.type, op.wire, op.stamped, op.codec, op.view, op.view_codec}, &e});
    }
    std::vector<std::optional<ResolvedType>> of_root(g.blocks.size());
    std::vector<const GraphSpec::Edge*> first(g.blocks.size(), nullptr);
    for (const auto& f : fixed) {
        const auto r = root(f.block);
        auto& t = of_root[r];
        if (!t) {
            t = f.type;
            first[r] = f.edge;
        } else if (t->type != f.type.type) {
            if (report)
                report->error(at_block(g.blocks[f.block].name),
                              "block '" + g.blocks[f.block].name + "': its type T would be both " +
                                  std::string(t->type) + " ('" + first[r]->from + " -> " + first[r]->to + "') and " +
                                  std::string(f.type.type) + " ('" + f.edge->from + " -> " + f.edge->to + "')");
        } else {  // an input port does not know the view; a block built without ROS 2 does not know the codec
            if (!t->codec) t->codec = f.type.codec;
            if (t->view.empty()) t->view = f.type.view;
            if (!t->view_codec) t->view_codec = f.type.view_codec;
        }
    }
    std::vector<std::optional<ResolvedType>> result(g.blocks.size());
    for (std::size_t b = 0; b < g.blocks.size(); ++b) {
        if (!desc[b] || !desc[b]->has_generic_ports()) continue;
        result[b] = of_root[root(b)];
        if (!result[b] && report)
            report->error(at_block(g.blocks[b].name), "block '" + g.blocks[b].name + "' (" + desc[b]->name +
                                                          "): its type T cannot be resolved; "
                                                          "connect it to a port of a concrete type");
    }
    return result;
}

Model resolve(const GraphSpec& g, LoadReport& report) {
    Model m;
    std::map<std::string, std::size_t> index;
    for (std::size_t b = 0; b < g.blocks.size(); ++b) {
        const auto& blk = g.blocks[b];
        if (!index.emplace(blk.name, b).second)
            report.error(at_block(blk.name), "duplicate block instance name '" + blk.name + "'");
        const auto* d = descriptor_of(blk);
        if (!d && blk.kind == "tree" && !blk.tree)  // a graph built in code names the tree with add_tree
            report.error(at_block(blk.name), "block '" + blk.name + "': tree '" + blk.type + "' was not parsed");
        else if (!d && !blk.tree)
            report.error(at_block(blk.name), "block '" + blk.name + "': no registered block type '" + blk.type + "'");
        else if (!d)  // its tree has errors, reported by expand_trees
            report.errors.push_back("block '" + blk.name + "': " + blk.type + " has errors");
        if (d && d->bt_kind != BtKind::none)  // tree leaves and graph blocks do not mix
            report.error(at_block(blk.name),
                         "block '" + blk.name + "': '" + blk.type +
                             "' is a BT algorithm; it goes in a tree file (graphs/trees/*.tree.yaml), "
                             "not in the graph");
        if (d && !blk.kind.empty() && d->kind != BlockKind::behavior) {  // the graph file's kind key
            const char* actual = d->kind == BlockKind::algorithm ? "algorithm"
                                 : d->kind == BlockKind::driver  ? "driver"
                                 : d->kind == BlockKind::device  ? "device"
                                                                 : "ros";
            if (blk.kind != actual)
                report.error(at_block(blk.name), "block '" + blk.name + "': '" + blk.type + "' is " +
                                                     (d->kind == BlockKind::algorithm ? "an " : "a ") +
                                                     (std::string(actual) == "ros" ? "ROS boundary block" : actual) +
                                                     "; write '" + actual + ": " + blk.type + "'");
        }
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

    // Built-in blocks: their T, init: and op: go into the instance's own descriptor, so cross-box connections,
    // taps and the checks below see ordinary ports
    std::vector<BlockDescriptor*> adjusted(m.desc.size(), nullptr);
    {
        const auto types = resolve_type_vars(g, m.desc, &report);
        for (std::size_t b = 0; b < m.desc.size(); ++b) {
            if (!m.desc[b]->builtin && g.blocks[b].init.empty() && g.blocks[b].op.empty()) continue;
            auto own = std::make_shared<BlockDescriptor>(*m.desc[b]);
            if (const auto& t = types[b]) {
                for (auto& p : own->inputs)
                    if (p.generic) {
                        p.type = t->type;
                        p.wire = t->wire;
                        p.stamped = t->stamped;
                        p.codec = t->codec;
                    }
                for (auto& p : own->outputs)
                    if (p.generic) {
                        p.type = t->type;
                        p.wire = t->wire;
                        p.stamped = t->stamped;
                        p.codec = t->codec;
                        p.view = t->view;
                        p.view_codec = t->view_codec;
                    }
            }
            for (const auto& [port, value] : g.blocks[b].init) {
                const auto in = find_input(*own, port);
                if (!in || !own->inputs[*in].graph_init) {
                    report.error(at_block(g.blocks[b].name), "block '" + g.blocks[b].name +
                                                                 "': init: applies to the 'when' port of fw/Gate and "
                                                                 "fw/Switch, not to '" +
                                                                 port +
                                                                 "' (a block's own initial value is INIT in its code)");
                    continue;
                }
                own->inputs[*in].init = AnyMsg{type_id<bool>(), Time{0}, nullptr, std::make_shared<bool>(value)};
            }
            if (!g.blocks[b].op.empty() && !own->graph_op)
                report.error(at_block(g.blocks[b].name),
                             "block '" + g.blocks[b].name + "': op: applies to fw/Compare, not to " + own->name);
            if (own->specialize && (types[b] || !own->has_generic_ports()))
                if (const auto why = own->specialize(*own, g.blocks[b].op); !why.empty())
                    report.error(at_block(g.blocks[b].name),
                                 "block '" + g.blocks[b].name + "' (" + own->name + "): " + why);
            adjusted[b] = own.get();
            m.desc[b] = own.get();
            m.owned.push_back(std::move(own));
        }
    }

    m.targets.resize(m.desc.size());
    m.queue.resize(m.desc.size());
    m.max_wait.resize(m.desc.size());
    m.call_target.resize(m.desc.size());
    m.serve_depth.resize(m.desc.size());
    m.resource_of.resize(m.desc.size());
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        m.call_target[b].resize(m.desc[b]->calls.size());
        // Resource bindings: made by expand_resources, the resource node is a block of the graph
        m.resource_of[b].resize(m.desc[b]->resources.size());
        if (m.desc[b]->kind != BlockKind::resource)
            for (const auto& [port, r] : g.blocks[b].resources)
                for (std::size_t k = 0; k < m.desc[b]->resources.size(); ++k)
                    if (m.desc[b]->resources[k].name == port)
                        for (std::size_t rb = 0; rb < g.blocks.size(); ++rb)
                            if (g.blocks[rb].name == r) m.resource_of[b][k] = rb;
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
            report.error(at_edge(e.from, e.to),
                         "edge '" + e.from + " -> " + e.to + "': endpoints are written block.port");
            continue;
        }
        auto fi = index.find(fb), ti = index.find(tb);
        if (fi == index.end() || ti == index.end()) {
            report.error(at_edge(e.from, e.to), "edge '" + e.from + " -> " + e.to + "': unknown block '" +
                                                    (fi == index.end() ? fb : tb) + "'");
            continue;
        }
        const auto* fd = m.desc[fi->second];
        const auto* td = m.desc[ti->second];
        const std::string what = "edge '" + e.from + " -> " + e.to + "': ";
        if (auto call = find_call(*fd, fp)) {  // call connection
            auto serve = find_serve(*td, tp);
            if (!serve) {
                report.error(at_edge(e.from, e.to), what + "'" + fp +
                                                        "' is a CALLS port; it connects to a SERVES port, and '" + tb +
                                                        "' has no SERVES port '" + tp + "'");
                continue;
            }
            const auto& c = fd->calls[*call];
            const auto& sv = td->serves[*serve];
            if (fi->second == ti->second) {
                report.error(at_edge(e.from, e.to), what + "a block cannot call itself");
                continue;
            }
            if (c.request != sv.request || c.response != sv.response) {
                report.error(at_edge(e.from, e.to), what + "service types differ (request " + std::string(c.request) +
                                                        " vs " + std::string(sv.request) + ")");
                continue;
            }
            if (m.call_target[fi->second][*call]) {
                report.error(
                    at_edge(e.from, e.to),
                    what + "CALLS port '" + e.from + "' already has a provider; a CALLS port connects to one provider");
                continue;
            }
            m.call_target[fi->second][*call] = PortRef{ti->second, *serve};
            m.serve_depth[ti->second][*serve] += c.max_inflight;
            if (e.link)
                report.error(at_edge(e.from, e.to), what +
                                                        "link applies to connections between boxes; a call connection "
                                                        "stays within one box");
            continue;
        }
        if (find_serve(*td, tp)) {
            report.error(at_edge(e.from, e.to),
                         what + "'" + tp + "' is a SERVES port; only a CALLS port connects to it");
            continue;
        }
        auto out = find_output(*fd, fp);
        auto in = find_input(*td, tp);
        if (!out) {
            report.error(at_edge(e.from, e.to),
                         "edge '" + e.from + " -> " + e.to + "': block '" + fb + "' has no output '" + fp + "'");
            continue;
        }
        if (!in) {
            report.error(at_edge(e.from, e.to),
                         "edge '" + e.from + " -> " + e.to + "': block '" + tb + "' has no input '" + tp +
                             (td->kind == BlockKind::driver      ? "' (drivers have outputs only)"
                              : td->kind == BlockKind::ros_input ? "' (ROS inputs have outputs only)"
                                                                 : "'"));
            continue;
        }
        if (fd->outputs[*out].type != td->inputs[*in].type) {
            if (!fd->outputs[*out].generic &&
                !td->inputs[*in].generic)  // otherwise: the conflict of its T, reported above
                report.error(at_edge(e.from, e.to).code("type_mismatch"),
                             "edge '" + e.from + " -> " + e.to + "': type " + std::string(fd->outputs[*out].type) +
                                 " does not match input type " + std::string(td->inputs[*in].type));
            continue;
        }
        if (++fan_in[ti->second][*in] == 2) {
            report.error(at_edge(e.from, e.to).code("fan_in"),
                         "input '" + e.to +
                             "' has more than one upstream connection; fan-in is not supported, "
                             "add another input port or merge with fw/Merge");
        }
        m.edges.push_back({{fi->second, *out}, {ti->second, *in}});
        m.edge_qos.push_back(e.qos);
        m.edge_link.push_back(e.link);
        if (e.link && m.box[fi->second] == m.box[ti->second])
            report.error(
                at_edge(e.from, e.to),
                what + "link applies to connections between boxes; this one is inside box '" + m.box[fi->second] + "'");
        if (e.qos && m.box[fi->second] == m.box[ti->second])
            report.warning(at_edge(e.from, e.to),
                           what + "a QoS override applies to cross-box connections only; this one is inside box '" +
                               m.box[fi->second] + "'");
        m.targets[fi->second][*out].push_back({ti->second, *in});
    }

    // STREAM(n) through built-in blocks, or the input after one falls back to depth 1 and silently drops data.
    // Each message on a trigger input can make one output message, so the outputs carry the sum over the trigger
    // inputs, a trigger input without STREAM counting as its default depth 1. Upstream first; a built-in block on a
    // trigger cycle is never reached, and R1 rejects that graph.
    {
        std::vector<std::vector<const EdgeRef*>> into(m.desc.size());
        std::vector<std::size_t> pending(m.desc.size(), 0), ready;
        for (const auto& e : m.edges)
            if (adjusted[e.to.block] && m.desc[e.to.block]->inputs[e.to.port].trigger != Trigger::latest) {
                into[e.to.block].push_back(&e);
                if (adjusted[e.from.block]) ++pending[e.to.block];
            }
        for (std::size_t b = 0; b < m.desc.size(); ++b)
            if (adjusted[b] && pending[b] == 0) ready.push_back(b);
        while (!ready.empty()) {
            const auto b = ready.back();
            ready.pop_back();
            std::size_t sum = 0;
            bool any = false;
            for (const auto* e : into[b]) {
                const auto& s = m.desc[e->from.block]->outputs[e->from.port].stream;
                sum += s ? *s : 1;
                any = any || s;
            }
            for (std::size_t j = 0; j < adjusted[b]->outputs.size(); ++j) {
                if (any) adjusted[b]->outputs[j].stream = sum;
                for (const auto& t : m.targets[b][j])
                    if (adjusted[t.block] && m.desc[t.block]->inputs[t.port].trigger != Trigger::latest &&
                        --pending[t.block] == 0)
                        ready.push_back(t.block);
            }
        }
    }

    // Effective queues: graph override > registration > upstream STREAM(n) > default
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& d = *m.desc[b];
        const auto& blk = g.blocks[b];
        for (const auto& [port, spec] : blk.queue) {
            auto in = find_input(d, port);
            if (!in || d.inputs[*in].trigger == Trigger::latest) {
                report.error(at_block(blk.name), "block '" + blk.name + "': queue override for '" + port +
                                                     "', which is not a trigger or sync input");
            }
        }
        for (const auto& [port, mw] : blk.max_wait) {
            if (!find_input(d, port))
                report.error(at_block(blk.name),
                             "block '" + blk.name + "': MAX_WAIT override for unknown input '" + port + "'");
        }
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            const auto& in = d.inputs[i];
            std::optional<std::size_t> stream;
            for (const auto& e : m.edges)
                if (e.to.block == b && e.to.port == i) stream = m.desc[e.from.block]->outputs[e.from.port].stream;
            std::optional<QueueSpec> explicit_q;
            if (auto it = blk.queue.find(in.name); it != blk.queue.end()) {
                const QueuePolicy declared = in.queue ? in.queue->policy : QueuePolicy::drop_oldest;
                explicit_q = QueueSpec{it->second.depth, it->second.policy.value_or(declared)};
            } else if (in.queue) {
                explicit_q = in.queue;
            }

            if (explicit_q) {
                m.queue[b][i] = *explicit_q;
                if (stream && explicit_q->depth < *stream) {
                    Where where = at_port(blk.name + "." + in.name);
                    add_edge_into(where, m, {b, i});
                    report.warning(where.code("stream_depth"),
                                   "input '" + blk.name + "." + in.name + "' has queue depth " +
                                       std::to_string(explicit_q->depth) + " but its upstream declares STREAM(" +
                                       std::to_string(*stream) + "); data that must not be dropped may be dropped");
                }
            } else if (stream) {
                m.queue[b][i] = {*stream, QueuePolicy::drop_oldest};
            } else {
                m.queue[b][i] = {in.trigger == Trigger::sync ? std::size_t{10} : std::size_t{1},
                                 QueuePolicy::drop_oldest};
            }

            if (auto it = blk.max_wait.find(in.name); it != blk.max_wait.end()) m.max_wait[b][i] = it->second;
            else if (in.max_wait) m.max_wait[b][i] = in.max_wait;
            else if (d.options.max_wait) m.max_wait[b][i] = d.options.max_wait;
        }
    }
    return m;
}

bool split_port_ref(const std::string& ref, std::string& block, std::string& port) {
    return split_ref(ref, block, port);
}

std::string resource_tap_problem(const BlockDescriptor& d, const std::string& resource, bool record,
                                 std::optional<Duration> period, const std::string& box, bool tap_record) {
    const std::string ref = "tap on resource '" + resource + "'";
    if (d.kind != BlockKind::resource || d.resources.empty()) return ref + ": '" + resource + "' is not a resource";
    const auto& r = d.resources[0];
    if (r.file) return ref + ": it is a fw::File; a file is not tapped (its content belongs to the library using it)";
    if (!period) return ref + ": period is required (how often it is sampled; the framework does not pick one)";
    if (period->count() <= 0) return ref + ": period must be greater than 0";
    if (r.wire.empty() && r.view.empty())
        return ref + ": it is the in-process type '" + std::string(r.type) +
               "' (no .msg form); to tap it, declare a "
               "view: FW_REGISTER_TYPE(<the type>, \"" +
               std::string(r.type) + "\", VIEW(SomeMsg, &to_msg))";
    if (!(r.wire.empty() ? r.view_codec : r.codec))
        return ref + ": its type was built without ROS 2, so it cannot be serialized for a tap";
    if (record && !tap_record) return ref + ": recording needs tap_record: true, and box '" + box + "' does not set it";
    return {};
}

std::string key_tap_problem(const GraphSpec::Block& b, const std::string& key, bool record, const std::string& box,
                            bool tap_record) {
    const std::string ref = "tap on key '" + key + "'";
    if (!b.plan || !b.behavior) return ref + ": '" + b.name + "' is not a behavior block";
    const std::string name = key.substr(b.name.size() + 1);
    const auto& plan = *b.plan;
    std::size_t slot = internal::kNoSlot;
    for (std::size_t k = 0; k < plan.slots.size(); ++k)
        if (plan.slots[k].name == name) slot = k;
    for (std::size_t k = 0; k < plan.slots.size() && slot == internal::kNoSlot; ++k)  // a SubTree's remapped key
        if (std::find(plan.slots[k].aliases.begin(), plan.slots[k].aliases.end(), name) != plan.slots[k].aliases.end())
            slot = k;
    if (slot == internal::kNoSlot) {
        std::vector<std::string> names;
        for (const auto& s : plan.slots) names.push_back(s.name);
        std::string msg = ref + ": behavior block '" + b.name + "' has no key '" + name + "'";
        if (auto c = detail::closest_name(name, names); !c.empty()) msg += "; did you mean '" + c + "'?";
        return msg;
    }
    // Written out as a port using it writes it: the tree's ports, or a leaf's
    bool wire = false;
    auto port = [&](TypeId w, TypeId v, const WireCodec* c, const WireCodec* vc) {
        wire = wire || (!w.empty() && c) || (!v.empty() && vc);
    };
    const auto& d = *b.behavior;
    for (std::size_t i = 0; i < plan.input_slots.size() && i < d.inputs.size(); ++i)
        if (plan.input_slots[i] == slot) port(d.inputs[i].wire, {}, d.inputs[i].codec, nullptr);
    for (std::size_t o = 0; o < plan.output_slots.size() && o < d.outputs.size(); ++o)
        if (plan.output_slots[o] == slot)
            port(d.outputs[o].wire, d.outputs[o].view, d.outputs[o].codec, d.outputs[o].view_codec);
    for (const auto& n : plan.nodes) {
        if (!n.desc) continue;
        for (std::size_t i = 0; i < n.in_slots.size() && i < n.desc->inputs.size(); ++i)
            if (n.in_slots[i] == slot) port(n.desc->inputs[i].wire, {}, n.desc->inputs[i].codec, nullptr);
        for (std::size_t o = 0; o < n.out_slots.size() && o < n.desc->outputs.size(); ++o)
            if (n.out_slots[o] == slot)
                port(n.desc->outputs[o].wire, n.desc->outputs[o].view, n.desc->outputs[o].codec,
                     n.desc->outputs[o].view_codec);
    }
    if (!wire)
        return ref + ": it holds '" + std::string(plan.slots[slot].type) +
               "', which has no .msg form or view (or was "
               "built without ROS 2), so it cannot be serialized for a tap";
    if (record && !tap_record) return ref + ": recording needs tap_record: true, and box '" + box + "' does not set it";
    return {};
}

std::string tap_problem(const BlockDescriptor& d, const std::string& block, const std::string& port, bool record,
                        const std::string& box, bool tap_record) {
    const std::string ref = "output '" + block + "." + port + "'";
    auto out = find_output(d, port);
    if (!out) return ref + " does not exist (block type '" + d.name + "' has no output '" + port + "')";
    const auto& p = d.outputs[*out];
    if (p.wire.empty() && p.view.empty())
        return ref + " carries the in-process type '" + std::string(p.type) +
               "' (no .msg form); to tap it, declare a "
               "view: FW_REGISTER_TYPE(<the type>, \"" +
               std::string(p.type) + "\", VIEW(SomeMsg, &to_msg))";
    if (!(p.wire.empty() ? p.view_codec : p.codec))
        return ref + ": block type '" + d.name +
               "' was built without ROS 2, so the output cannot be serialized for a tap";
    if (record && !tap_record) return ref + ": recording needs tap_record: true, and box '" + box + "' does not set it";
    return {};
}

std::string box_of(const GraphSpec::Block& b) { return b.box.empty() ? std::string(kDefaultBox) : b.box; }

std::string choose_box(const GraphSpec& g, const std::string& requested, LoadReport& report) {
    if (requested.empty()) {
        if (g.boxes.empty()) return kDefaultBox;
        if (g.boxes.size() == 1) return g.boxes.begin()->first;
        report.error(Where{}, "the graph has " + std::to_string(g.boxes.size()) +
                                  " boxes; choose the one this container runs (Container::Options::box)");
        return {};
    }
    if (g.boxes.count(requested) || (g.boxes.empty() && requested == kDefaultBox)) return requested;
    report.error(at_box(requested), "box '" + requested + "' is not declared in the graph");
    return {};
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
        if (!ros_segment(gr.name))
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
void check_devices(const GraphSpec& /*g: the same arguments as the other checks*/, const Model& m, LoadReport& report) {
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

void check(const GraphSpec& g, const Model& m, LoadReport& report) {
    // Boxes and names: names are segments of /fw/<box>/<block>/<port>
    for (const auto& [name, spec] : g.boxes) {
        if (!ros_segment(name))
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
    check_groups(g, m, report);
    check_devices(g, m, report);
    check_lockstep_order(g, m, report);
    std::set<std::string> port_names_checked;
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
        const auto& blk = g.blocks[b];
        if (blk.uri.empty() && !ros_segment(blk.name))  // plugin instances are named by their URI and stay in their box
            report.error(at_block(blk.name),
                         "block name '" + blk.name +
                             "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        if (!blk.uri.empty() &&
            m.desc[b]->check_source) {  // a plugin's own check of its file (config:// decodes the YAML)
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
        if (!g.boxes.empty() && !g.boxes.count(m.box[b])) {
            report.error(at_block(blk.name),
                         "block '" + blk.name + "' is in box '" + m.box[b] + "', which is not declared" +
                             (blk.box.empty() ? " (a block without a box is in the default box 'box')" : ""));
        }
        const auto& d = *m.desc[b];
        // mcap drivers: sim time, every port bound, files; file / topics only on them
        if (d.mcap_player) {
            if (!g.use_sim_time)
                report.error(at_block(blk.name),
                             "block '" + blk.name +
                                 "': an mcap driver needs use_sim_time: true (its stamps "
                                 "are the bag's, so the ROS clock must be the bag's too; it publishes /clock)");
            if (blk.files.empty())
                report.error(at_block(blk.name), "block '" + blk.name + "': an mcap driver needs a file (bags://...)");
            for (const auto& o : d.outputs)
                if (!blk.ros.count(o.name) || blk.ros.at(o.name).topic.empty())
                    report.error(at_block(blk.name),
                                 "block '" + blk.name + "': port '" + o.name + "' is not bound to a topic");
            for (const auto& [port, rp] : blk.ros)
                if (!find_output(d, port))
                    report.error(at_block(blk.name), "block '" + blk.name + "': topics binds '" + port +
                                                         "', which is not a port of '" + d.name + "'");
        } else if (d.kind == BlockKind::driver && !blk.bridge && (!blk.files.empty() || !blk.ros.empty())) {
            report.error(at_block(blk.name), "block '" + blk.name + "': file and topics apply to mcap drivers");
        }
        // on_error and input_timeout
        if (blk.on_error == OnError::restart) {
            if (!blk.restart_backoff)
                report.error(at_block(blk.name), "block '" + blk.name +
                                                     "': on_error: restart needs restart_backoff (how long to "
                                                     "wait before each restart)");
            if (d.options.restart_process)
                report.error(
                    at_block(blk.name),
                    "block '" + blk.name +
                        "': on_error: restart cannot rebuild a block that declares "
                        "RESTART_PROCESS in its process; use stop_box or report (a cleanup of its box restarts "
                        "the process)");
            if (!runs_handlers(d.kind) && d.kind != BlockKind::driver && d.kind != BlockKind::behavior)
                report.error(at_block(blk.name),
                             "block '" + blk.name +
                                 "': on_error: restart applies to algorithms and drivers; "
                                 "a ROS boundary block has nothing to rebuild (use stop_box or report)");
        } else if (blk.restart_backoff || blk.max_restarts || blk.restart_window) {
            report.error(at_block(blk.name), "block '" + blk.name +
                                                 "': restart_backoff, max_restarts and restart_window apply "
                                                 "with on_error: restart");
        }
        for (const auto& [port, t] : blk.input_timeout) {
            const auto in = find_input(d, port);
            if (!in || d.inputs[*in].trigger == Trigger::latest)
                report.error(at_block(blk.name), "block '" + blk.name + "': input_timeout on '" + port +
                                                     "', which is not a "
                                                     "trigger or sync input");
            if (t <= Duration::zero())
                report.error(at_block(blk.name),
                             "block '" + blk.name + "': input_timeout on '" + port + "' must be positive");
        }
        // Devices: how often one outside a group reads, actuate, and whether it is opened in this graph
        const GraphSpec::Group* grp = nullptr;
        for (const auto& gr : g.groups)
            if (std::find(gr.blocks.begin(), gr.blocks.end(), blk.name) != gr.blocks.end()) grp = &gr;
        if (!d.device_reads()) {
            if (blk.period)
                report.error(at_block(blk.name), "block '" + blk.name +
                                                     "': period applies to devices that read (a block's "
                                                     "timer is its PERIOD / ON_PERIOD in its source)");
        } else {
            const auto& hp = d.handlers.at(0).period;
            if (blk.period && *blk.period <= Duration::zero())
                report.error(at_block(blk.name), "block '" + blk.name + "': period must be greater than 0");
            if (grp && blk.period)
                report.error(at_block(blk.name), "block '" + blk.name + "' runs in group '" + grp->name +
                                                     "', at its period; its own period does not apply");
            if (!grp && !blk.period && !hp)
                report.error(at_block(blk.name),
                             "device '" + blk.name + "' (" + d.name +
                                 ") has no period: its source "
                                 "declares no PERIOD; write period: (e.g. period: 10ms) or put it in a group");
        }
        if (d.kind != BlockKind::device) {
            if (blk.actuate) report.error(at_block(blk.name), "block '" + blk.name + "': actuate applies to devices");
        } else if (!blk.actuate.value_or(false)) {
            std::string why = g.mode == Mode::job ? "the graph is a job" : "";
            for (std::size_t r = 0; r < m.desc.size() && why.empty(); ++r)
                if (m.desc[r]->mcap_player) why = "the graph replays (mcap driver '" + g.blocks[r].name + "')";
            if (!why.empty()) {
                Diagnostic note;
                note.severity = Severity::info;
                note.message = "device '" + blk.name + "' is not opened: " + why +
                               "; what is sent to it is counted, not written. actuate: true opens it";
                note.where = at_block(blk.name);
                report.add(std::move(note));
            }
        }
        // Actuators: watchdog overrides of their command ports
        if (!d.safe_stop_handler()) {
            if (!blk.watchdog.empty())
                report.error(at_block(blk.name), "block '" + blk.name +
                                                     "': watchdog applies to actuators (blocks with "
                                                     "SAFE_STOP)");
        } else {
            for (const auto& [port, t] : blk.watchdog) {
                const auto in = find_input(d, port);
                bool command = in && d.inputs[*in].trigger == Trigger::trigger;
                for (const auto& h : d.handlers)
                    if (in && h.emergency && !h.trigger_ports.empty() && h.trigger_ports[0] == *in) command = false;
                if (!command)
                    report.error(at_block(blk.name), "block '" + blk.name + "': watchdog on '" + port +
                                                         "', which is not a "
                                                         "command port of '" +
                                                         d.name + "' (a trigger input other than ON_EMERGENCY's)");
                if (t < Duration::zero())
                    report.error(at_block(blk.name),
                                 "block '" + blk.name + "': watchdog on '" + port + "' is negative (0: no watchdog)");
            }
        }
        if (!port_names_checked.insert(d.name).second) continue;
        auto check_port = [&](const std::string& port) {
            if (!ros_segment(port))
                report.error(at_block(blk.name),
                             "block type '" + d.name + "': port name '" + port +
                                 "' is not a valid ROS name segment (letters, digits and _, starting with a letter)");
        };
        for (const auto& p : d.inputs) check_port(p.name);
        for (const auto& p : d.outputs) check_port(p.name);
        for (const auto& p : d.calls) check_port(p.name);
        for (const auto& p : d.serves) check_port(p.name);
    }

    // Cross-box connections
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

    // ROS boundary blocks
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

    // Threads: workers + the extra threads blocks declare, per box and for all boxes (they run on one machine)
    {
        const std::size_t hw = std::thread::hardware_concurrency();
        const std::size_t cores = g.cores ? *g.cores : hw;
        const std::string where = g.cores ? "the target machine" : "this machine (GraphSpec::cores unset)";
        std::map<std::string, std::size_t> per_box;
        ThreadBudget budget;
        budget.cores = cores;
        budget.cores_declared = g.cores.has_value();
        for (std::size_t b = 0; b < m.desc.size(); ++b) {
            if (g.blocks[b].threads && *g.blocks[b].threads == 0)
                report.error(at_block(m.names[b]),
                             "block '" + m.names[b] +
                                 "': threads must be at least 1 (it counts the worker that runs the block)");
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

    // ROS service blocks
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

    // Sync options without sync ports; a sync port without upstream never aligns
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

    // Hardware: a FW_HARDWARE port takes its values from the robot only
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

    // Lifecycle callbacks: data has not flowed at configure / activate, and need not have reached every port
    // by deactivate / cleanup; a latest port they use has a value only from a guaranteed source (or its DEFAULTs,
    // INIT), else the parameter is fw::Optional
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

    // Resource ports: each is connected to a resource of its box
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

    // Call connections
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

    // Cycles, analysed per handler
    const HandlerGraph hg = build_handler_graph(m);
    const auto cycle = find_trigger_cycle(hg);
    if (!cycle.empty()) {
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
    {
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
    // R6: the wait graph must have no cycle. Data handlers' cycles are R1's; what is left are outputs of
    // ON_EOS / PERIOD, which end only with their block.
    if (cycle.empty()) {
        const auto wg = build_wait_graph(g, m);
        const auto wc = find_wait_cycle(wg);
        if (!wc.empty()) {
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
        std::set<std::size_t> reported_ends;
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t b = 0; b < m.desc.size() && wc.empty(); ++b) {
                const bool writer = m.desc[b]->kind == BlockKind::fs_plugin;
                if (writer != (pass == 1)) continue;
                const auto& hs = m.desc[b]->handlers;
                if (std::none_of(hs.begin(), hs.end(), [](const HandlerDesc& h) { return h.kind == HandlerKind::eos; }))
                    continue;
                const auto path = find_wait_never(wg, wg.block_end[b]);
                if (path.empty()) continue;
                if (writer && std::any_of(path.begin() + 1, path.end(),
                                          [&](std::size_t n) { return reported_ends.count(n) > 0; }))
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
        // A tree whose loop asks for its next tick again and again keeps the box from being quiescent, and a block
        // that ends by the sources rule waits for exactly that. Behind such a block the tree's input never ends,
        // so the loop is never stopped: neither ends, nor does the box. Whether the loop stops by itself
        // (its child fails, or succeeds) is not known here, so this is a warning; a loop that waits (a stateful
        // leaf, Sleep, Delay, WaitValueUpdate) leaves the box quiescent meanwhile and is not reported.
        std::vector<std::size_t> ender(wg.waits.size(), static_cast<std::size_t>(-1));  // end node -> its block
        for (std::size_t b = 0; b < m.desc.size(); ++b)
            if (wg.by_sources[b] && find_wait_never(wg, wg.block_end[b]).empty()) ender[wg.block_end[b]] = b;
        for (std::size_t b = 0; b < m.desc.size() && wc.empty(); ++b) {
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
    // One mcap driver per graph: several files go to the same one
    {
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
    if (g.mode == Mode::job) {
        for (std::size_t b = 0; b < m.desc.size(); ++b) {
            const auto& d = *m.desc[b];
            bool feeds = d.kind == BlockKind::ros_service_in;
            if (d.kind == BlockKind::ros_input)
                for (const auto& e : m.edges)
                    if (e.from.block == b && m.desc[e.to.block]->inputs[e.to.port].trigger != Trigger::latest)
                        feeds = true;
            if (feeds)
                report.warning(at_block(g.blocks[b].name), "mode: job, but '" + g.blocks[b].name + "' (" + d.name +
                                                               ") never sends EOS and "
                                                               "triggers blocks: the job does not end by itself");
        }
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
        Where where = at_port(ref);
        add_edge_into(where, m, le.port);
        report.error(where.code("R2"),
                     "R2: latest input '" + ref + "' is on a cycle and handler '" + node_name(g, m, hg, le.to) +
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
            Where where = at_port(ref);
            add_edge_into(where, m, te.port);
            report.warning(where.code("R5"), "R5: trigger input '" + ref +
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
        m.resource_of.emplace_back(w.resource_of[b].size());
        m.ros_in_of.emplace_back(w.desc[b]->outputs.size());
        m.ros_out_of.emplace_back(w.desc[b]->inputs.size());
        m.srv_of.emplace_back();
    }
    m.owned = w.owned;
    // Call connections stay within a box (checked); remap once all local indices are known
    for (std::size_t b = 0, lb = 0; b < w.desc.size(); ++b) {
        if (!local[b]) continue;
        for (std::size_t k = 0; k < w.call_target[b].size(); ++k)
            if (const auto& t = w.call_target[b][k]; t && local[t->block])
                m.call_target[lb][k] = PortRef{*local[t->block], t->port};
        for (std::size_t k = 0; k < w.resource_of[b].size(); ++k)  // resources stay within their box (checked)
            if (const auto& r = w.resource_of[b][k]; r && local[*r]) m.resource_of[lb][k] = *local[*r];
        ++lb;
    }

    // (source block, output, into latest inputs) -> remote_in: latest inputs get their own subscription
    std::map<std::tuple<std::size_t, std::size_t, bool>, std::size_t> in_of;
    for (std::size_t e = 0; e < w.edges.size(); ++e) {
        const auto& edge = w.edges[e];
        const auto from = local[edge.from.block], to = local[edge.to.block];
        if (!from && !to) continue;
        const auto& out = w.desc[edge.from.block]->outputs[edge.from.port];
        const std::string topic = "/fw/" + w.box[edge.from.block] + "/" + w.names[edge.from.block] + "/" + out.name;
        auto q = connection_qos(w, e, g.mode);
        // Lockstep (sim-protocol.md): a step waits until everything sent across has arrived, so nothing may be lost
        if (g.target == Target::sim && g.sim && g.sim->mode == SimSpec::Mode::lockstep) {
            q.reliability = Reliability::reliable;
            q.depth = std::max<std::size_t>(q.depth, 100);
        }
        // The graph's link, else the run's profile
        const Link link = w.edge_link[e] ? *w.edge_link[e] : g.profile == Profile::prod ? Link::shm : Link::ros;
        if (from && to) {
            m.edges.push_back({{*from, edge.from.port}, {*to, edge.to.port}});
            m.edge_qos.push_back(w.edge_qos[e]);
            m.edge_link.push_back(w.edge_link[e]);
            m.targets[*from][edge.from.port].push_back({*to, edge.to.port});
        } else if (from) {
            // One publisher per output: reliable if any connection needs it, depth the largest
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
                r.feeds_trigger = !q.latest;
                m.remote_out.push_back(r);
            } else {
                auto& r = m.remote_out[*slot];
                if (!q.latest) r.feeds_trigger = true;
                if (q.reliability == Reliability::reliable) r.reliability = Reliability::reliable;
                if (q.durability == Durability::transient_local) r.durability = Durability::transient_local;
                r.depth = std::max(r.depth, q.depth);
            }
            auto& r = m.remote_out[*slot];
            if (!q.latest &&
                std::find(r.receivers.begin(), r.receivers.end(), w.box[edge.to.block]) == r.receivers.end())
                r.receivers.push_back(w.box[edge.to.block]);
            if (std::find(r.to_boxes.begin(), r.to_boxes.end(), w.box[edge.to.block]) == r.to_boxes.end())
                r.to_boxes.push_back(w.box[edge.to.block]);
            if (link == Link::ros) {
                r.over_ros = true;
            } else {  // one reader per subscription the receiving box would have
                const std::string reader = w.box[edge.to.block] + (q.latest ? "#latest" : "#stream");
                if (std::find(r.shm_readers.begin(), r.shm_readers.end(), reader) == r.shm_readers.end())
                    r.shm_readers.push_back(reader);
            }
        } else {
            const auto& in = w.desc[edge.to.block]->inputs[edge.to.port];
            auto [it, fresh] = in_of.emplace(std::make_tuple(edge.from.block, edge.from.port, q.latest),
                                             m.remote_in.size());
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
                r.link = link;  // the same on every connection of this subscription (checked)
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
    // ROS boundary ports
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
        } else if ((d.kind == BlockKind::device || d.kind == BlockKind::driver) && g.blocks[b].bridge) {
            // A sim bridge (sim_bridge.hpp): the world's data on its outputs; what a device is written, to the world
            for (std::size_t j = 0; j < d.outputs.size(); ++j) {
                m.ros_in_of[*local[b]][j] = m.ros_in.size();
                m.ros_in.push_back(ros_endpoint(g, w, b, j, true));
                m.ros_in_ref.push_back({*local[b], j});
            }
            for (std::size_t i = 0; i < d.inputs.size(); ++i) {
                m.ros_out_of[*local[b]][i] = m.ros_out.size();
                m.ros_out.push_back(ros_endpoint(g, w, b, i, false));
                m.ros_out_ref.push_back({*local[b], i});
            }
        }
    }
    return m;
}

}  // namespace fw::internal
