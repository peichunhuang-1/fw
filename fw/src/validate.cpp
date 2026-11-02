#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>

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

bool is_data_handler(const HandlerDesc& h) { return h.kind == HandlerKind::data || h.kind == HandlerKind::period; }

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
        m.desc.push_back(d);
    }
    if (!report.ok()) return m;

    m.targets.resize(m.desc.size());
    m.queue.resize(m.desc.size());
    m.max_wait.resize(m.desc.size());
    for (std::size_t b = 0; b < m.desc.size(); ++b) {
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
        auto out = find_output(*fd, fp);
        auto in = find_input(*td, tp);
        if (!out) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': block '" + fb + "' has no output '" + fp + "'");
            continue;
        }
        if (!in) {
            report.errors.push_back("edge '" + e.from + " -> " + e.to + "': block '" + tb + "' has no input '" + tp +
                                    (td->kind == BlockKind::driver ? "' (drivers have outputs only)" : "'"));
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

void check(const GraphSpec& g, const Model& m, LoadReport& report) {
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

}  // namespace fw::internal
