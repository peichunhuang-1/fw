#include "handler_graph.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>

#include "fw/tree_file.hpp"
#include "tree_eos.hpp"

namespace fw::internal {
namespace {

bool is_data_handler(const HandlerDesc& h) {
    return h.kind == HandlerKind::data || h.kind == HandlerKind::period || h.kind == HandlerKind::reply ||
           h.kind == HandlerKind::serve;
}

void add_edge(Where& w, std::string from, std::string to) {
    std::pair<std::string, std::string> e{std::move(from), std::move(to)};
    if (std::find(w.edges.begin(), w.edges.end(), e) == w.edges.end()) w.edges.push_back(std::move(e));
}

}  // namespace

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

}  // namespace fw::internal
