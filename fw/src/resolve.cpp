// The graph's names made indices (resolve): its blocks, ports, connections, types and boxes; and the part of it that
// one box runs (restrict).
#include <algorithm>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <tuple>

#include "fw/params.hpp"
#include "fw/registry.hpp"
#include "fw/tree_file.hpp"
#include "bt_plan.hpp"
#include "handler_graph.hpp"
#include "model.hpp"
#include "ros_names.hpp"
#include "text.hpp"

namespace fw::internal {
namespace {

bool split_ref(const std::string& ref, std::string& block, std::string& port) {
    const auto dot = ref.rfind('.');  // the last one: a plugin instance is named by its URI (config://cam.yaml)
    if (dot == std::string::npos || dot == 0 || dot + 1 == ref.size()) return false;
    block = ref.substr(0, dot);
    port = ref.substr(dot + 1);
    return true;
}

}  // namespace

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

RemoteEndpoint connection_qos(const Model& m, std::size_t e, Mode mode) {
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

RosEndpoint ros_endpoint(const GraphSpec& g, const Model& m, std::size_t b, std::size_t port,
                         std::optional<bool> subscribed) {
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

namespace {
// The names of a graph made indices, step by step into the model
class Resolver {
public:
    Resolver(const GraphSpec& g, LoadReport& report) : g_(g), report_(report) {}

    Model run() {
        for (const auto& b : g_.blocks) block(b);
        if (!report_.ok()) return std::move(m_);
        adjusted_.resize(m_.desc.size(), nullptr);
        const auto types = resolve_type_vars(g_, m_.desc, &report_);
        for (std::size_t b = 0; b < m_.desc.size(); ++b)
            if (m_.desc[b]->builtin || !g_.blocks[b].init.empty() || !g_.blocks[b].op.empty()) adjust(b, types[b]);
        make_room();
        for (const auto& e : g_.edges) connection(e);
        streams_through_built_ins();
        for (std::size_t b = 0; b < m_.desc.size(); ++b) queues(b);
        return std::move(m_);
    }

private:
    using Edge = GraphSpec::Edge;

    void error(const GraphSpec::Block& b, const std::string& why) {
        report_.error(at_block(b.name), "block '" + b.name + "': " + why);
    }
    void error(const Edge& e, const std::string& why) {
        report_.error(at_edge(e.from, e.to), "edge '" + e.from + " -> " + e.to + "': " + why);
    }

    // A block's type, its box and its threads
    void block(const GraphSpec::Block& b) {
        if (!index_.emplace(b.name, m_.desc.size()).second)
            report_.error(at_block(b.name), "duplicate block instance name '" + b.name + "'");
        const auto* d = descriptor_of(b);
        if (!d && b.kind == "tree" && !b.tree)  // a graph built in code names the tree with add_tree
            error(b, "tree '" + b.type + "' was not parsed");
        else if (!d && !b.tree) error(b, "no registered block type '" + b.type + "'");
        else if (!d)  // its tree has errors, reported by expand_trees
            report_.errors.push_back("block '" + b.name + "': " + b.type + " has errors");
        if (d && d->bt_kind != BtKind::none)  // tree leaves and graph blocks do not mix
            error(b, "'" + b.type +
                         "' is a BT algorithm; it goes in a tree file (graphs/trees/*.tree.yaml), not in the graph");
        if (d && !b.kind.empty() && d->kind != BlockKind::behavior) check_kind(b, *d);
        if (d && d->kind == BlockKind::ros_service_in && d->calls.size() == 1 &&
            (b.service.timeout || b.service.max_inflight)) {  // the graph sets the call's TIMEOUT / MAX_INFLIGHT
            auto own = std::make_shared<BlockDescriptor>(*d);
            if (b.service.timeout) own->calls[0].timeout = *b.service.timeout;
            if (b.service.max_inflight) own->calls[0].max_inflight = *b.service.max_inflight;
            m_.owned.push_back(own);
            d = own.get();
        }
        m_.desc.push_back(d);
        m_.threads.push_back(b.threads ? *b.threads : d ? d->options.threads : 1);
        m_.names.push_back(b.name);
        m_.box.push_back(box_of(b));
    }

    // The graph file's kind key (algorithm: ..., driver: ...) names what the type is
    void check_kind(const GraphSpec::Block& b, const BlockDescriptor& d) {
        const std::string actual = d.kind == BlockKind::algorithm ? "algorithm"
                                   : d.kind == BlockKind::driver  ? "driver"
                                   : d.kind == BlockKind::device  ? "device"
                                                                  : "ros";
        if (b.kind == actual) return;
        error(b, "'" + b.type + "' is " + (d.kind == BlockKind::algorithm ? "an " : "a ") +
                     (actual == "ros" ? "ROS boundary block" : actual) + "; write '" + actual + ": " + b.type + "'");
    }

    // A built-in block: its T, init: and op: go into the instance's own descriptor, so cross-box connections, taps and
    // the checks below see ordinary ports
    void adjust(std::size_t b, const std::optional<ResolvedType>& type) {
        const auto& blk = g_.blocks[b];
        auto own = std::make_shared<BlockDescriptor>(*m_.desc[b]);
        if (type) {
            for (auto& p : own->inputs)
                if (p.generic) take_type(p, *type);
            for (auto& p : own->outputs)
                if (p.generic) take_type(p, *type);
        }
        for (const auto& [port, value] : blk.init) {
            const auto in = find_input(*own, port);
            if (in && own->inputs[*in].graph_init)
                own->inputs[*in].init = AnyMsg{type_id<bool>(), Time{0}, nullptr, std::make_shared<bool>(value)};
            else
                error(blk, "init: applies to the 'when' port of fw/Gate and fw/Switch, not to '" + port +
                               "' (a block's own initial value is INIT in its code)");
        }
        if (!blk.op.empty() && !own->graph_op) error(blk, "op: applies to fw/Compare, not to " + own->name);
        if (own->specialize && (type || !own->has_generic_ports()))
            if (const auto why = own->specialize(*own, blk.op); !why.empty())
                report_.error(at_block(blk.name), "block '" + blk.name + "' (" + own->name + "): " + why);
        adjusted_[b] = own.get();
        m_.desc[b] = own.get();
        m_.owned.push_back(std::move(own));
    }

    // The tables per port, and the resources' bindings, which expand_resources made: a resource is a block of the graph
    void make_room() {
        const std::size_t n = m_.desc.size();
        m_.targets.resize(n);
        m_.queue.resize(n);
        m_.max_wait.resize(n);
        m_.call_target.resize(n);
        m_.serve_depth.resize(n);
        m_.resource_of.resize(n);
        fan_in_.resize(n);
        for (std::size_t b = 0; b < n; ++b) {
            const auto& d = *m_.desc[b];
            m_.targets[b].resize(d.outputs.size());
            m_.queue[b].resize(d.inputs.size());
            m_.max_wait[b].resize(d.inputs.size());
            m_.call_target[b].resize(d.calls.size());
            m_.serve_depth[b].assign(d.serves.size(), 0);
            m_.resource_of[b].resize(d.resources.size());
            fan_in_[b].assign(d.inputs.size(), 0);
            if (d.kind == BlockKind::resource) continue;
            for (const auto& [port, r] : g_.blocks[b].resources)
                for (std::size_t k = 0; k < d.resources.size(); ++k)
                    if (const auto it = index_.find(r); d.resources[k].name == port && it != index_.end())
                        m_.resource_of[b][k] = it->second;
        }
    }

    // One connection: both ends are blocks of the graph by now (URIs and resources were expanded)
    void connection(const Edge& e) {
        std::string from, out, to, in;
        if (!split_ref(e.from, from, out) || !split_ref(e.to, to, in))
            return error(e, "endpoints are written block.port");
        const auto f = index_.find(from), t = index_.find(to);
        if (f == index_.end() || t == index_.end())
            return error(e, "unknown block '" + (f == index_.end() ? from : to) + "'");
        const auto& fd = *m_.desc[f->second];
        const auto& td = *m_.desc[t->second];
        if (const auto call = find_call(fd, out)) {
            const auto serve = find_serve(td, in);
            if (!serve)
                return error(e, "'" + out + "' is a CALLS port; it connects to a SERVES port, and '" + to +
                                    "' has no SERVES port '" + in + "'");
            return call_connection(e, {f->second, *call}, {t->second, *serve});
        }
        if (find_serve(td, in)) return error(e, "'" + in + "' is a SERVES port; only a CALLS port connects to it");
        const auto o = find_output(fd, out);
        const auto i = find_input(td, in);
        if (!o) return error(e, "block '" + from + "' has no output '" + out + "'");
        if (!i)
            return error(e, "block '" + to + "' has no input '" + in +
                                (td.kind == BlockKind::driver      ? "' (drivers have outputs only)"
                                 : td.kind == BlockKind::ros_input ? "' (ROS inputs have outputs only)"
                                                                   : "'"));
        data_connection(e, {f->second, *o}, {t->second, *i});
    }

    void call_connection(const Edge& e, const PortRef& from, const PortRef& to) {
        const auto& c = m_.desc[from.block]->calls[from.port];
        const auto& s = m_.desc[to.block]->serves[to.port];
        if (from.block == to.block) return error(e, "a block cannot call itself");
        if (c.request != s.request || c.response != s.response)
            return error(
                e, "service types differ (request " + std::string(c.request) + " vs " + std::string(s.request) + ")");
        auto& target = m_.call_target[from.block][from.port];
        if (target)
            return error(e,
                         "CALLS port '" + e.from + "' already has a provider; a CALLS port connects to one provider");
        target = to;
        m_.serve_depth[to.block][to.port] += c.max_inflight;
        if (e.link) error(e, "link applies to connections between boxes; a call connection stays within one box");
    }

    void data_connection(const Edge& e, const PortRef& from, const PortRef& to) {
        const auto& out = m_.desc[from.block]->outputs[from.port];
        const auto& in = m_.desc[to.block]->inputs[to.port];
        if (out.type != in.type) {
            if (!out.generic && !in.generic)  // otherwise: the conflict of its T, reported above
                report_.error(at_edge(e.from, e.to).code("type_mismatch"),
                              "edge '" + e.from + " -> " + e.to + "': type " + std::string(out.type) +
                                  " does not match input type " + std::string(in.type));
            return;
        }
        if (++fan_in_[to.block][to.port] == 2)
            report_.error(at_edge(e.from, e.to).code("fan_in"),
                          "input '" + e.to +
                              "' has more than one upstream connection; fan-in is not supported, add another input "
                              "port or merge with fw/Merge");
        m_.edges.push_back({from, to});
        m_.edge_qos.push_back(e.qos);
        m_.edge_link.push_back(e.link);
        m_.targets[from.block][from.port].push_back(to);
        const std::string& box = m_.box[from.block];
        if (box != m_.box[to.block]) return;
        if (e.link) error(e, "link applies to connections between boxes; this one is inside box '" + box + "'");
        if (e.qos)
            report_.warning(at_edge(e.from, e.to),
                            "edge '" + e.from + " -> " + e.to +
                                "': a QoS override applies to cross-box connections only; this one is inside box '" +
                                box + "'");
    }

    bool triggers_built_in(const PortRef& input) const {
        return adjusted_[input.block] && m_.desc[input.block]->inputs[input.port].trigger != Trigger::latest;
    }

    // STREAM(n) through built-in blocks, or the input after one falls back to depth 1 and silently drops data.
    // Each message on a trigger input can make one output message, so the outputs carry the sum over the trigger
    // inputs, a trigger input without STREAM counting as its default depth 1. Upstream first; a built-in block on a
    // trigger cycle is never reached, and R1 rejects that graph.
    void streams_through_built_ins() {
        std::vector<std::vector<const EdgeRef*>> into(m_.desc.size());
        std::vector<std::size_t> pending(m_.desc.size(), 0), ready;
        for (const auto& e : m_.edges)
            if (triggers_built_in(e.to)) {
                into[e.to.block].push_back(&e);
                if (adjusted_[e.from.block]) ++pending[e.to.block];
            }
        for (std::size_t b = 0; b < m_.desc.size(); ++b)
            if (adjusted_[b] && pending[b] == 0) ready.push_back(b);
        while (!ready.empty()) {
            const auto b = ready.back();
            ready.pop_back();
            std::size_t sum = 0;
            bool any = false;
            for (const auto* e : into[b]) {
                const auto& s = m_.desc[e->from.block]->outputs[e->from.port].stream;
                sum += s ? *s : 1;
                any = any || s;
            }
            for (std::size_t j = 0; j < adjusted_[b]->outputs.size(); ++j) {
                if (any) adjusted_[b]->outputs[j].stream = sum;
                for (const auto& t : m_.targets[b][j])
                    if (triggers_built_in(t) && --pending[t.block] == 0) ready.push_back(t.block);
            }
        }
    }

    // The STREAM(n) an input's upstream declares
    std::optional<std::size_t> stream_into(const PortRef& input) const {
        std::optional<std::size_t> stream;
        for (const auto& e : m_.edges)
            if (e.to.block == input.block && e.to.port == input.port)
                stream = m_.desc[e.from.block]->outputs[e.from.port].stream;
        return stream;
    }

    // A block's effective queues: graph override > registration > upstream STREAM(n) > default
    void queues(std::size_t b) {
        const auto& d = *m_.desc[b];
        const auto& blk = g_.blocks[b];
        for (const auto& [port, spec] : blk.queue)
            if (const auto in = find_input(d, port); !in || d.inputs[*in].trigger == Trigger::latest)
                error(blk, "queue override for '" + port + "', which is not a trigger or sync input");
        for (const auto& [port, wait] : blk.max_wait)
            if (!find_input(d, port)) error(blk, "MAX_WAIT override for unknown input '" + port + "'");
        for (std::size_t i = 0; i < d.inputs.size(); ++i) {
            const auto& in = d.inputs[i];
            const auto stream = stream_into({b, i});
            auto declared = in.queue;
            if (const auto it = blk.queue.find(in.name); it != blk.queue.end())
                declared = QueueSpec{it->second.depth, it->second.policy.value_or(in.queue ? in.queue->policy
                                                                                           : QueuePolicy::drop_oldest)};
            m_.queue[b][i] = declared.value_or(QueueSpec{stream                        ? *stream
                                                         : in.trigger == Trigger::sync ? std::size_t{10}
                                                                                       : std::size_t{1},
                                                         QueuePolicy::drop_oldest});
            if (declared && stream && declared->depth < *stream) {
                Where where = at_port(blk.name + "." + in.name);
                add_edge_into(where, m_, {b, i});
                report_.warning(where.code("stream_depth"),
                                "input '" + blk.name + "." + in.name + "' has queue depth " +
                                    std::to_string(declared->depth) + " but its upstream declares STREAM(" +
                                    std::to_string(*stream) + "); data that must not be dropped may be dropped");
            }
            if (const auto it = blk.max_wait.find(in.name); it != blk.max_wait.end()) m_.max_wait[b][i] = it->second;
            else m_.max_wait[b][i] = in.max_wait ? in.max_wait : d.options.max_wait;
        }
    }

    const GraphSpec& g_;
    LoadReport& report_;
    Model m_;
    std::map<std::string, std::size_t> index_;  // a block's name -> its index
    std::vector<BlockDescriptor*> adjusted_;    // per block: its own descriptor when it is a built-in one
    std::vector<std::vector<int>> fan_in_;      // per block input: the connections into it
};
}  // namespace

Model resolve(const GraphSpec& g, LoadReport& report) { return Resolver(g, report).run(); }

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
        const std::string topic = internal::cross_box_topic(w.box[edge.from.block], w.names[edge.from.block], out.name);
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
