// Container::Core: building the runtime from the graph at configure. Its methods in the section "building the runtime",
// which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- building the runtime ----

// A behavior block's tree: its wake inputs tick it (queued, but not waited for by EOS) and its
// framework tick, as handlers of their own; the executor and the ports that tell how each key is written out
void Container::Core::build_tree(BlockRt& b, const GraphSpec::Block& spec) {
    auto bt = std::make_unique<BehaviorRt>();
    bt->plan = spec.plan;
    bt->tree = spec.tree;
    bt->period = spec.tree && spec.tree->tick_period.has_value();
    const auto& d = *b.desc;
    HandlerDesc proto;
    proto.kind = HandlerKind::bt_tick;  // not a unit: EOS does not wait for it
    for (std::size_t i = 0; i < d.inputs.size(); ++i)
        if (d.inputs[i].trigger == Trigger::latest) proto.uses.push_back({i, true});
    for (std::size_t r = 0; r < d.resources.size(); ++r) proto.resources.push_back(r);
    if (spec.tree)
        for (std::size_t i = 0; i < spec.tree->inputs.size() && i < b.in.size(); ++i) {
            const auto& tp = spec.tree->inputs[i];
            if (tp.mode != TreeInputMode::wake) continue;
            auto& hd = bt->extra.emplace_back(proto);
            hd.name = "tick(wake:" + tp.name + ")";
            hd.trigger_ports = {i};
            auto& in = b.in[i];
            in.trigger = Trigger::trigger;
            if (tp.queue) in.queue = *tp.queue;
            in.latest.reset();
            in.track = false;
            in.handler = static_cast<int>(b.h.size() + bt->extra.size() - 1);
        }
    auto& fw = bt->extra.emplace_back(proto);
    fw.name = "tick(framework)";
    // It emits what a halt can send (halted's EMITS and InOut ports, tree_eos.hpp): the same summary the EOS cycle
    // check (R6) reads. The tree's outputs end at its EOS (eval_block), those after its halt.
    bt->halt_out = internal::tree_halt_outputs(*spec.plan, d.outputs.size());
    for (std::size_t o = 0; o < d.outputs.size(); ++o)
        if (bt->halt_out[o]) fw.emits.push_back(o);
    {  // HandlerRt holds atomics: a new vector, with what is set so far
        std::vector<HandlerRt> h(b.h.size() + bt->extra.size());
        for (std::size_t k = 0; k < b.h.size(); ++k) {
            h[k].d = b.h[k].d;
            h[k].period_ns = b.h[k].period_ns;  // tick: period:
            h[k].sync = b.h[k].sync;            // mode: sync
            h[k].groups = b.h[k].groups;
        }
        for (std::size_t k = 0; k < bt->extra.size(); ++k) h[b.h.size() + k].d = &bt->extra[k];
        b.h.swap(h);
    }
    bt->fw_h = b.h.size() - 1;
    b.busy_ns.assign(b.h.size(), 0);
    bt->arrived.assign(d.inputs.size(), 0);
    bt->applied.assign(d.inputs.size(), 0);
    const auto& plan = *bt->plan;
    bt->key_taps = std::vector<std::atomic<TapRt*>>(plan.slots.size());
    bt->key_resend = std::vector<std::atomic<bool>>(plan.slots.size());
    bt->slot_port.assign(plan.slots.size(), {});
    auto note = [&](std::size_t slot, TypeId wire, TypeId view, const WireCodec* codec, const WireCodec* vc,
                    const ParamsSchema* params) {
        if (slot == internal::kNoSlot || slot >= bt->slot_port.size()) return;
        auto& sp = bt->slot_port[slot];
        if (!sp.codec && !sp.view_codec) sp = {wire, view, codec, vc, params};
        if (!sp.params) sp.params = params;
    };
    for (std::size_t i = 0; i < d.inputs.size() && i < plan.input_slots.size(); ++i)
        note(plan.input_slots[i], d.inputs[i].wire, {}, d.inputs[i].codec, nullptr, d.inputs[i].params);
    for (std::size_t o = 0; o < plan.output_slots.size() && o < d.outputs.size(); ++o)
        note(plan.output_slots[o], d.outputs[o].wire, d.outputs[o].view, d.outputs[o].codec, d.outputs[o].view_codec,
             d.outputs[o].params);
    for (const auto& n : plan.nodes) {
        if (!n.desc) continue;
        for (std::size_t i = 0; i < n.in_slots.size() && i < n.desc->inputs.size(); ++i)
            note(n.in_slots[i], n.desc->inputs[i].wire, {}, n.desc->inputs[i].codec, nullptr, n.desc->inputs[i].params);
        for (std::size_t o = 0; o < n.out_slots.size() && o < n.desc->outputs.size(); ++o)
            note(n.out_slots[o], n.desc->outputs[o].wire, n.desc->outputs[o].view, n.desc->outputs[o].codec,
                 n.desc->outputs[o].view_codec, n.desc->outputs[o].params);
    }
    bt->host = std::make_unique<TreeHostImpl>(*this, b);
    bt->exec = std::make_unique<internal::TreeExec>(bt->plan, *bt->host);
    b.bt = std::move(bt);
}

// An actuator: its SAFE_STOP and its watchdogs (the graph's override, zero: none)
void Container::Core::build_actuator(BlockRt& b, const GraphSpec::Block* spec) {
    b.actuator = std::make_unique<ActuatorRt>();
    b.actuator->safe_stop = *b.desc->safe_stop_handler();
    for (std::size_t i = 0; i < b.desc->inputs.size(); ++i) {
        std::optional<Duration> d = b.desc->inputs[i].watchdog;
        if (spec)
            if (auto it = spec->watchdog.find(b.desc->inputs[i].name); it != spec->watchdog.end()) d = it->second;
        if (d && *d > Duration::zero()) b.in[i].watchdog_ns = d->count();
    }
}

// A device: whether it is opened: not while the graph replays (an mcap driver) or is a job, unless the graph
// says actuate: true. Its writers are known once the blocks' targets are (build_device_writers).
void Container::Core::build_device(BlockRt& b, const GraphSpec::Block* spec) {
    b.dev = std::make_unique<DeviceRt>();
    b.dev->writers.resize(b.desc->inputs.size());
    std::string replay;
    for (const auto& gb : g.blocks)
        if (const auto* d = internal::descriptor_of(gb); d && d->mcap_player) {
            replay = gb.name;
            break;
        }
    const bool job = g.mode == Mode::job;
    if ((replay.empty() && !job) || (spec && spec->actuate.value_or(false))) return;
    b.dev->drive = false;
    emit(Severity::info, "device '" + b.name + "' is not opened: the graph " +
                             (!replay.empty() ? "replays (mcap driver '" + replay + "')" : std::string("is a job")) +
                             "; what is sent to it is counted, not written. actuate: true opens it");
}

TargetRt Container::Core::target(const internal::PortRef& to) const {
    BlockRt& b = *blocks[to.block];
    const bool written = b.dev && to.port < b.n_in && b.in[to.port].trigger != Trigger::latest;
    return {&b, to.port, b.is_ros_output() || written, false};
}

// Where the outputs, and what comes from other boxes, go. Once the blocks have their ports and resources
void Container::Core::build_targets() {
    // lists: what one run may send to together
    auto fill = [this](const std::vector<internal::PortRef>* from, std::size_t n) {
        std::vector<std::vector<TargetRt>> to(n);
        std::map<const BlockRt*, int> times;
        std::size_t all = 0;
        for (std::size_t j = 0; j < n; ++j)
            for (const auto& ref : from[j]) {
                to[j].push_back(target(ref));
                ++times[to[j].back().b];
                ++all;
            }
        for (auto& tl : to)
            for (auto& t : tl) t.last = times[t.b] > 1 || (all > 1 && !t.b->res.empty());
        return to;
    };
    for (auto& bp : blocks) bp->targets = fill(model.targets[bp->index].data(), model.targets[bp->index].size());
    remote_targets.clear();
    for (const auto& refs : model.remote_in_targets) remote_targets.push_back(std::move(fill(&refs, 1)[0]));
}

void Container::Core::build_device_writers() {
    for (auto& bp : blocks)
        for (const auto& tl : bp->targets)
            for (const auto& t : tl) {
                BlockRt& to = *t.b;
                if (to.dev && t.port < to.dev->writers.size() &&
                    std::find(to.dev->writers[t.port].begin(), to.dev->writers[t.port].end(), bp.get()) ==
                        to.dev->writers[t.port].end())
                    to.dev->writers[t.port].push_back(bp.get());
            }
}

// The group a block of this box runs in, if any
const GraphSpec::Group* Container::Core::in_group(const std::string& block) const {
    for (const auto& gr : g.groups)
        if (std::find(gr.blocks.begin(), gr.blocks.end(), block) != gr.blocks.end()) return &gr;
    return nullptr;
}

void Container::Core::build() {
    groups.clear();
    blocks.clear();
    for (std::size_t bi = 0; bi < model.desc.size(); ++bi) {
        auto b = std::make_unique<BlockRt>();
        b->index = bi;
        b->name = model.names[bi];
        b->desc = model.desc[bi];
        b->remote = model.remote_of[bi];
        b->ros_out = model.ros_out_of[bi];
        b->out = std::vector<OutputRt>(b->desc->outputs.size());
        b->threads = model.threads[bi];
        const GraphSpec::Block* spec = nullptr;
        for (const auto& gb : g.blocks)
            if (gb.name == b->name) spec = &gb;
        if (spec && b->desc->mcap_player) {  // its files and topics
            b->replay.files = spec->files;
            for (const auto& [port, rp] : spec->ros) b->replay.topics[port] = rp.topic;
        }
        if (spec) {  // on_error
            b->on_error = spec->on_error;
            b->restart_backoff = spec->restart_backoff;
            b->max_restarts = spec->max_restarts;
            b->restart_window = spec->restart_window;
        }
        const bool writes = b->desc->kind == BlockKind::fs_plugin && !b->desc->handlers.empty();
        const bool behavior = b->desc->kind == BlockKind::behavior;  // built as an algorithm, plus its tree
        if (runs_handlers(b->desc->kind) || writes || behavior) {
            const auto& d = *b->desc;
            if (behavior) {
                // its leaves are made at configure (TreeExec::configure)
            } else if (!writes) {
                const std::int64_t t0 = configure_detection() ? internal::process_threads() : 0;
                b->inst = d.create();
                if (t0 > 0) b->configure_created += internal::process_threads() - t0;
                if (auto* sim = dynamic_cast<internal::SimDeviceInstance*>(b->inst.get())) {
                    BlockRt* raw = b.get();  // what it is written goes to the world as a ROS output does
                    sim->state->publish = [this, raw](std::size_t i, const AnyMsg& m) { send_ros(*raw, i, m); };
                    b->sim_state = sim->state;
                }
            } else {
                b->writer = std::make_unique<WorkerPool>();
            }
            b->reentrant = d.options.reentrant;
            b->alone = !b->reentrant && !writes;
            b->n_in = d.inputs.size();
            b->in = std::vector<InputRt>(d.inputs.size() + d.calls.size() + d.serves.size());
            b->calls = std::vector<CallRt>(d.calls.size());
            for (std::size_t k = 0; k < d.calls.size(); ++k) {  // replies: at most MAX_INFLIGHT outstanding
                auto& in = b->in[b->n_in + k];
                in.kind = InputRt::Kind::reply;
                in.name = d.calls[k].name + " (replies)";
                in.queue = {std::max<std::size_t>(d.calls[k].max_inflight, 1), QueuePolicy::drop_oldest};
                in.max_wait = d.calls[k].max_wait;
            }
            for (std::size_t m = 0; m < d.serves.size(); ++m) {  // requests: at most the callers' MAX_INFLIGHT
                auto& in = b->in[b->n_in + d.calls.size() + m];
                in.kind = InputRt::Kind::request;
                in.name = d.serves[m].name + " (requests)";
                in.queue = {std::max<std::size_t>(model.serve_depth[bi][m], 1), QueuePolicy::drop_oldest};
                in.max_wait = d.serves[m].max_wait;
            }
            for (std::size_t i = 0; i < d.inputs.size(); ++i) {
                auto& in = b->in[i];
                in.name = d.inputs[i].name;
                in.trigger = d.inputs[i].trigger;
                in.queue = model.queue[bi][i];
                in.coalesce = d.inputs[i].coalesce;
                in.max_wait = model.max_wait[bi][i];
                if (d.inputs[i].init) in.latest = d.inputs[i].init;
                if (spec)
                    if (auto it = spec->input_timeout.find(in.name); it != spec->input_timeout.end())
                        in.timeout_ns = it->second.count();
            }
            b->h = std::vector<HandlerRt>(d.handlers.size());
            for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                b->h[k].d = &d.handlers[k];
                // PERIOD / ON_PERIOD on the box's timer; a device reads on a thread of its own instead, and a group
                // calls its members' (build_groups)
                if (d.handlers[k].kind == HandlerKind::period && d.kind != BlockKind::device && d.handlers[k].period)
                    b->h[k].period_ns = d.handlers[k].period->period.count();
                if (!d.handlers[k].sync_timeout)  // SYNC_TIMEOUT shares the ports of ON_SYNC
                    for (std::size_t p : d.handlers[k].trigger_ports) b->in[p].handler = static_cast<int>(k);
                if (d.handlers[k].call_port) b->in[b->n_in + *d.handlers[k].call_port].handler = static_cast<int>(k);
                if (d.handlers[k].serve_port)
                    b->in[b->n_in + d.calls.size() + *d.handlers[k].serve_port].handler = static_cast<int>(k);
            }
            b->busy_ns.assign(d.handlers.size(), 0);
            const bool detect = !b->reentrant && d.data_handlers() >= 2;
            for (auto& in : b->in)
                in.track = detect && in.trigger != Trigger::latest && !(in.max_wait && in.max_wait->unbounded);
            // Each ON_SYNC has a group of ports of its own, and its SYNC_TIMEOUT the same one
            for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                const auto& hd = d.handlers[k];
                if (hd.kind != HandlerKind::data || hd.trigger_ports.empty() ||
                    d.inputs[hd.trigger_ports[0]].trigger != Trigger::sync)
                    continue;
                auto& first = b->in[hd.trigger_ports[0]];
                if (!first.sync) {
                    SyncRt& made = *b->syncs.emplace_back(std::make_unique<SyncRt>());
                    made.ports = hd.trigger_ports;
                    made.depth = first.queue.depth;
                    for (auto p : hd.trigger_ports) {
                        b->in[p].sync = &made;
                        made.depth = std::min(made.depth, b->in[p].queue.depth);
                        if (p != hd.trigger_ports[0]) b->in[p].track = false;  // detection is per group
                    }
                }
                SyncRt& s = *first.sync;
                b->h[k].sync = &s;
                b->h[k].groups = hd.sync_timeout ? &s.timed : &s.ready;
                if (hd.sync_timeout) {
                    s.timeout_handler = k;
                    s.timeout_ns = hd.sync_timeout->count();
                    continue;
                }
                s.handler = k;
                s.exact = hd.sync_exact;
                if (hd.sync_slop) s.slop_ns = hd.sync_slop->count();
            }
        }
        if (b->desc->safe_stop_handler()) build_actuator(*b, spec);
        if (b->desc->kind == BlockKind::device) build_device(*b, spec);
        if (behavior && spec && spec->plan) build_tree(*b, *spec);
        if (b->desc->kind == BlockKind::ros_service_in) b->calls = std::vector<CallRt>(b->desc->calls.size());
        // A driver's PARAMS port, or a plugin's without write ports: a latest input, no handler
        if (b->desc->kind == BlockKind::driver || (b->desc->kind == BlockKind::fs_plugin && !writes)) {
            b->n_in = b->desc->inputs.size();
            b->in = std::vector<InputRt>(b->n_in);
            for (std::size_t i = 0; i < b->n_in; ++i) {
                b->in[i].name = b->desc->inputs[i].name;
                b->in[i].trigger = Trigger::latest;
            }
        }
        if (b->desc->kind == BlockKind::resource) {  // the box makes its resource
            b->resource = std::make_unique<ResourceRt>();
            b->resource->name = b->name;
            b->resource->type = b->desc->resources[0].type;
            b->resource->value = b->desc->resources[0].create();
            b->resource->node = b.get();
            b->resource->cow = b->desc->resources[0].cow;
            b->resource->file = b->desc->resources[0].file;
            b->resource->port = &b->desc->resources[0];
            if (auto it = box.resources.find(b->name); it != box.resources.end()) b->resource->spec = it->second;
            if (auto it = box.resources.find(b->name);
                it != box.resources.end() && it->second.versioned && b->resource->cow) {
                b->resource->versioned = true;
                b->resource->max_retained = it->second.max_retained_tiles;
                b->resource->account = detail::new_tile_account();
                b->resource->cow->bind(b->resource->value.get(), b->resource->account);
            }
        }
        if (b->desc->kind == BlockKind::fs_plugin) {
            b->plugin = b->desc->create_plugin();
            b->plugin_sent = std::vector<std::atomic<bool>>(b->desc->outputs.size());
            if (spec) {
                b->uri = spec->uri;
                b->path = spec->path;
                b->path_pattern = spec->path;
                b->fragment = spec->fragment;
                b->overrides = spec->overrides;
            }
        }
        // An unconnected parameter port takes its DEFAULTs (check() made sure every field has one)
        for (std::size_t i = 0; i < b->desc->inputs.size() && i < b->in.size(); ++i) {
            const auto& in = b->desc->inputs[i];
            if (!in.params) continue;
            bool connected = false;
            for (const auto& e : model.edges) connected = connected || (e.to.block == bi && e.to.port == i);
            if (connected) continue;
            ParamNode empty;
            empty.kind = ParamNode::Kind::map;
            ParamDecoder dec(b->name + "." + in.name + " (DEFAULTs)");
            if (auto v = in.params->decode(empty, dec))
                b->in[i].latest = AnyMsg{in.type, Time{0}, nullptr, std::move(v)};
        }
        blocks.push_back(std::move(b));
    }
    for (std::size_t bi = 0; bi < blocks.size(); ++bi) {  // resource ports: the resources of this box
        BlockRt& b = *blocks[bi];
        b.res.assign(b.desc->resources.size(), nullptr);
        if (b.desc->kind == BlockKind::resource) continue;
        for (std::size_t k = 0; k < b.res.size(); ++k) {
            const auto& r = model.resource_of[bi][k];
            if (!r || !blocks[*r]->resource) continue;
            b.res[k] = blocks[*r]->resource.get();
            if (b.desc->resources[k].write) {
                b.res[k]->writers.push_back(&b);
                b.res[k]->data_writer = true;
            }
        }
    }
    for (auto& bp : blocks) {
        for (const auto& in : bp->in) bp->detect = bp->detect || in.track;
        for (auto& hr : bp->h) {
            for (auto k : hr.d->resources)
                if (ResourceRt* r = bp->res[k]; r && !r->file) hr.locks.push_back(r);
            std::sort(hr.locks.begin(), hr.locks.end());
            hr.locks.erase(std::unique(hr.locks.begin(), hr.locks.end()), hr.locks.end());
        }
    }
    build_targets();
    build_eos();
    build_device_writers();
    build_groups();
    rout = std::vector<RemoteOutRt>(model.remote_out.size());
    std::atomic_store(&rin, std::make_shared<std::vector<RemoteInRt>>(model.remote_in.size()));
    std::atomic_store(&rosin, std::make_shared<std::vector<RosInRt>>(model.ros_in.size()));
    std::atomic_store(&rosout, std::make_shared<std::vector<RosOutRt>>(model.ros_out.size()));
    {  // the graph's taps on this box's outputs (checked by check())
        std::lock_guard<std::mutex> lk(tap_mu);
        taps.clear();
        for (const auto& ts : g.taps) {
            if (!ts.trace.empty() || !ts.key.empty()) {  // a behavior block's trace or key
                for (auto& bp : blocks) {
                    if (!bp->bt) continue;
                    if (!ts.trace.empty() && bp->name == ts.trace) {
                        set_trace_taps(*bp, ts.record, ts.publish);
                        if (ts.checkpoint) bp->bt->checkpoint_ns = ts.checkpoint->count();
                    }
                    if (!ts.key.empty())
                        if (auto slot = key_slot(*bp, ts.key))
                            if (TapRt* t = key_tap_of(*bp, *slot)) {
                                t->record = ts.record;
                                t->publish = ts.publish;
                            }
                }
                continue;
            }
            if (!ts.resource.empty()) {  // a resource tap
                for (auto& bp : blocks)
                    if (bp->resource && bp->name == ts.resource && !bp->resource->file) {
                        TapRt& t = resource_tap_of(*bp);
                        t.record = ts.record;
                        t.publish = ts.publish;
                        t.period_ns = ts.period ? ts.period->count() : 0;
                    }
                continue;
            }
            std::string blk, port;
            if (!internal::split_port_ref(ts.output, blk, port)) continue;
            for (auto& bp : blocks) {
                if (bp->name != blk) continue;
                for (std::size_t j = 0; j < bp->desc->outputs.size(); ++j) {
                    if (bp->desc->outputs[j].name != port) continue;
                    TapRt& t = tap_of(*bp, j);
                    t.record = ts.record;
                    t.publish = ts.publish;
                }
            }
        }
    }
    inputs_by_name.clear();
    for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
        if (blocks[bi]->is_driver() || blocks[bi]->desc->kind == BlockKind::ros_input) continue;
        const auto& ins = blocks[bi]->desc->inputs;
        for (std::size_t i = 0; i < ins.size(); ++i)
            inputs_by_name[blocks[bi]->name + "." + ins[i].name] = target({bi, i});
    }
}

}  // namespace fw
