// Container::Core: behavior blocks: running a tree, its snapshots, checkpoints and taps, and its lifecycle. Its methods
// in the section "behavior blocks (§4.13 S4)", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- behavior blocks (§4.13 S4) ----

// A leaf threw (§4.13 R5): the block's exceptions health, as a handler's
void Container::Core::note_failure(BlockRt& b, const std::string& what) {
    b.exceptions_in_window.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(b.health_write_mu);
        b.last_exception = what;
    }
    const auto snap = b.read_health();
    if (snap.level[static_cast<std::size_t>(HealthSource::exceptions)] == Health::ok)
        set_health(b, HealthSource::exceptions, Health::degraded, what);
}

// b.mu held: a framework tick is pending (§4.13 L3); the caller claims the block
void Container::Core::request_framework(BlockRt& b) {
    auto& hr = b.h[b.bt->fw_h];
    if (hr.tick_pending) return;
    hr.tick_pending = true;
    hr.tick_seq = seq++;
    hr.tick_runnable = Steady::now();
}

// One tick of the tree, or its halt (EOS, the box stopping); on a worker, holding the block and its resources
void Container::Core::tree_run(Work& w) {
    BlockRt& b = *w.b;
    auto& bt = *b.bt;
    auto& host = static_cast<TreeHostImpl&>(*bt.host);
    std::vector<std::pair<std::size_t, AnyMsg>> latest;  // latest inputs that changed since the last tick
    bool back = false;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        for (std::size_t i = 0; i < bt.arrived.size(); ++i)
            if (bt.arrived[i] != bt.applied[i] && b.in[i].latest) {
                latest.push_back({i, *b.in[i].latest});
                bt.applied[i] = bt.arrived[i];
            }
        back = std::exchange(bt.clock_back, false);
    }
    const bool halt = w.eos_finish || w.halt_tree || w.tree_eos_halt;
    // Data ticks: the data's stamp; period: its tick time; the framework's ticks and halts: now (§4.13)
    const Time stamp = halt || w.h == bt.fw_h ? clock->now() : w.stamp;
    InvCtx ctx(*this, b, w.h, stamp);
    host.begin(w, ctx, stamp, false);
    try {
        for (auto& [i, m] : latest) bt.exec->set_input(i, std::move(m));
        if (halt) {
            bt.exec->halt(stamp);
        } else {
            if (w.port && *w.port < b.n_in) bt.exec->set_input(*w.port, w.trig);
            for (std::size_t k = 0; k < w.group.size(); ++k)
                if (w.group[k]) bt.exec->set_input(b.sync->ports[k], w.group[k]);
            if (back) bt.exec->clock_reset(clock->now());
            bt.exec->tick(stamp);
        }
    } catch (const std::exception& e) {  // the executor's own checks; leaves' exceptions are caught inside
        w.ok = false;
        w.error = e.what();
        emit(Severity::error, "block '" + b.name + "': the tree failed: " + w.error);
        note_failure(b, w.error);
    }
    host.end();
    auto changes = bt.exec->take_trace();
    auto ticked = bt.exec->take_ticked();
    if (TapRt* t = bt.trace.load(std::memory_order_acquire); t && t->on()) {
        auto m = std::make_shared<BtTrace>();
        m->tick_seq = bt.exec->tick_seq();
        m->stamp = stamp;
        for (const auto& [n, s] : changes) {
            m->node.push_back(n);
            m->status.push_back(s);
        }
        m->ticked = std::move(ticked);
        tap(*t, AnyMsg{type_id<BtTrace>(), stamp, nullptr, std::move(m)});
    }
    tree_taps(b, stamp, !halt);
    if (bt.want_snapshot.exchange(false)) tree_snapshot(b);
    const auto next = bt.exec->next_deadline();
    bool kick = false;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        const std::int64_t d = next ? std::max<std::int64_t>(next->ns, 1) : 0;
        kick = d != 0 && d != bt.deadline_ns;
        bt.deadline_ns = d;
        if (!halt && bt.exec->wants_tick() && sources_on && !bt.ending) request_framework(b);  // run() claims it
    }
    if (kick) kick_timer();
}

// The statistics ask for a tree's snapshot (§4.13 T2). A tree that is running or held makes it at the end of its
// tick; an idle one gets a work item that only makes it, holding the block as a tick does, so a tree that stopped
// ticking (EOS, its inputs stopped) is not left with an old one. Counted before sources_on is read: deactivate
// turns that off and then waits for nothing to be outstanding, so the item never runs into its lifecycle.
void Container::Core::ask_snapshot(BlockRt& b) {
    b.bt->want_snapshot = true;
    ask_tree(b);
}

// The tree's thread is asked for something (a snapshot, a checkpoint, key values): a running tree does it at the
// end of its tick, an idle one gets a work item that only does that (as ask_snapshot, §4.13 T2)
void Container::Core::ask_tree(BlockRt& b) {
    auto& bt = *b.bt;
    outstanding.fetch_add(1);
    bool idle = false;
    if (sources_on) {
        std::lock_guard<std::mutex> lk(b.mu);
        // Not while its EOS halt is posted or running (finishing until it ended); exec read under mu (set_exec)
        if (b.running == 0 && b.restart == BlockRt::Restart::none && (!b.finishing || b.ended) && bt.exec) {
            ++b.running;
            b.running_h = -1;
            b.run_start = Steady::now();
            idle = true;
        }
    }
    if (!idle) return finished_one();
    Work x;
    x.b = &b;
    x.h = bt.fw_h;
    x.snapshot_tree = true;
    post(std::move(x));
}

// The statistics' snapshot (§4.13 T2), by the thread running the tree
void Container::Core::tree_snapshot(BlockRt& b) {
    auto& bt = *b.bt;
    if (!bt.exec) return;
    const auto& plan = *bt.plan;
    auto s = std::make_shared<BehaviorRt::Snapshot>();
    auto& t = s->stats;
    t.tick_seq = bt.exec->tick_seq();
    t.snapshot_tick = t.tick_seq;
    t.root = bt.exec->node_status(0);
    s->since = bt.exec->root_running_since();
    for (std::size_t n = 0; n < plan.nodes.size(); ++n) {
        const auto& p = plan.nodes[n];
        const auto& st = bt.exec->stats(n);
        TreeNodeStats ns;
        ns.path = p.path;
        ns.kind = p.type;
        ns.status = bt.exec->node_status(n);
        ns.last_result = static_cast<bt::Status>(st.last_result.load(std::memory_order_relaxed));
        ns.last_tick = st.last_tick.load(std::memory_order_relaxed);
        ns.ticks = st.ticks.get();
        ns.success = st.success.get();
        ns.failure = st.failure.get();
        ns.running = st.running.get();
        ns.skipped = st.skipped.get();
        ns.missing_input = st.missing_input.get();
        ns.bad_status = st.bad_status.get();
        ns.exceptions = st.exceptions.get();
        ns.exec_total = Duration(static_cast<std::int64_t>(st.exec_total_ns.get()));
        ns.exec_max = Duration(st.exec_max_ns.get());
        t.nodes.push_back(std::move(ns));
    }
    for (std::size_t k = 0; k < plan.slots.size(); ++k) {
        const auto& sl = plan.slots[k];
        const auto& key = bt.exec->key(k);
        TreeKeyStats ks;
        ks.name = sl.name;
        ks.aliases = sl.aliases;
        ks.type = std::string(sl.type);
        ks.writes = key.seq;
        ks.has_value = static_cast<bool>(key.value);
        if (key.value) {
            ks.stamp = key.value.stamp;
            const auto& sp = bt.slot_port[k];
            try {
                if (literal_form(sl.type, sp.params).literal) {
                    ks.value = literal_text(sl.type, sp.params, key.value.data.get());
                } else if (sp.codec && sp.codec->to_yaml) {
                    ks.value = sp.codec->to_yaml(key.value.data.get());
                    if (ks.value.size() > 256) ks.value = ks.value.substr(0, 256) + "...";
                }
            } catch (const std::exception&) {
                ks.value.clear();
            }
        }
        t.keys.push_back(std::move(ks));
    }
    std::lock_guard<std::mutex> lk(bt.snap_mu);
    bt.snapshot = std::move(s);
}

// BtTreeInfo (§4.13 G4): when the trace tap is turned on, and at every activate; on the tree's thread (S1-3)
void Container::Core::send_tree_info(BlockRt& b, Time stamp) {
    TapRt* t = b.bt->info.load(std::memory_order_acquire);
    if (!t || !t->on()) return;
    const auto& plan = *b.bt->plan;
    auto m = std::make_shared<BtTreeInfo>();
    m->block = b.name;
    m->tree = b.bt->tree ? b.bt->tree->path : std::string();
    m->sha256 = b.bt->tree ? b.bt->tree->sha256 : std::string();
    m->parent.assign(plan.nodes.size(), -1);
    for (std::size_t n = 0; n < plan.nodes.size(); ++n) {
        m->path.push_back(plan.nodes[n].path);
        m->kind.push_back(plan.nodes[n].type);
        for (auto ch : plan.nodes[n].children) m->parent[ch] = static_cast<std::int32_t>(n);
    }
    tap(*t, AnyMsg{type_id<BtTreeInfo>(), stamp, nullptr, std::move(m)});
}

bool Container::Core::tap_on(const TapRt* t) { return t && t->on(); }

// The tree's whole state after its last tick (§6 M9 C2), on the tree's thread
void Container::Core::send_checkpoint(BlockRt& b, BtCheckpoint::Reason reason, Time stamp) {
    auto& bt = *b.bt;
    TapRt* t = bt.checkpoint.load(std::memory_order_acquire);
    if (!tap_on(t) || !bt.exec) return;
    auto m = std::make_shared<BtCheckpoint>();
    m->tick_seq = bt.exec->tick_seq();
    m->stamp = stamp;
    m->reason = reason;
    const std::size_t n = bt.plan->nodes.size();
    m->status.reserve(n);
    m->result.reserve(n);
    m->last_tick.reserve(n);
    for (std::size_t k = 0; k < n; ++k) {
        const auto& st = bt.exec->stats(k);
        m->status.push_back(bt.exec->node_status(k));
        m->result.push_back(static_cast<bt::Status>(st.last_result.load(std::memory_order_relaxed)));
        m->last_tick.push_back(st.last_tick.load(std::memory_order_relaxed));
    }
    m->root_since = bt.exec->root_running_since_tick();
    bt.last_checkpoint_ns = stamp.ns;
    tap(*t, AnyMsg{type_id<BtCheckpoint>(), stamp, nullptr, std::move(m)});
}

// Key taps (§6 M9 D3, S1-7, S1-8): the keys' current values, stamped with when they are sent; all: every tapped
// key (activate), otherwise the ones that were just turned on
void Container::Core::send_keys(BlockRt& b, Time stamp, bool all) {
    auto& bt = *b.bt;
    if (!bt.exec) return;
    for (std::size_t k = 0; k < bt.key_taps.size(); ++k) {
        const bool asked = bt.key_resend[k].exchange(false);
        TapRt* t = bt.key_taps[k].load(std::memory_order_acquire);
        if (!(all || asked) || !tap_on(t)) continue;
        const auto& key = bt.exec->key(k);
        if (!key.value) continue;
        AnyMsg m = key.value;
        m.stamp = stamp;
        tap(*t, m);
    }
}

// After a tick or halt (ticked: a tick), or on an idle tree when asked: what the trace taps owe (§6 M9 C3)
void Container::Core::tree_taps(BlockRt& b, Time stamp, bool ticked) {
    auto& bt = *b.bt;
    if (!bt.exec) {  // its restart failed: nothing to send, and nothing is asked again
        bt.want_tap_on = bt.want_keys = bt.want_activate = false;
        return;
    }
    if (stamp.ns > 0 && bt.want_activate.exchange(false)) {  // the activate's, now that the clock has a time
        bt.want_tap_on = false;
        bt.resync = false;
        bt.resend_info = false;
        bt.want_keys = false;
        for (auto& r : bt.key_resend) r = false;
        bt.last_checkpoint_ns = stamp.ns;
        send_tree_info(b, stamp);
        send_checkpoint(b, BtCheckpoint::Reason::activate, stamp);
        send_keys(b, stamp, true);
        return;
    }
    if (bt.want_activate) return;  // still no time: what is asked is sent with the activate's
    const bool on = tap_on(bt.trace.load(std::memory_order_acquire));
    if (bt.want_tap_on.exchange(false) && on) {
        bt.resync = false;
        bt.resend_info = false;
        send_tree_info(b, stamp);
        send_checkpoint(b, BtCheckpoint::Reason::tap_on, stamp);
    } else if (on && bt.resync.exchange(false)) {
        if (bt.resend_info.exchange(false)) send_tree_info(b, stamp);
        send_checkpoint(b, BtCheckpoint::Reason::resync, stamp);
    } else if (on && ticked) {
        const std::int64_t p = bt.checkpoint_ns.load(std::memory_order_relaxed);
        if (stamp.ns < bt.last_checkpoint_ns) bt.last_checkpoint_ns = stamp.ns;  // the clock went back: start over
        else if (stamp.ns - bt.last_checkpoint_ns >= p) send_checkpoint(b, BtCheckpoint::Reason::period, stamp);
    }
    if (bt.want_keys.exchange(false)) send_keys(b, stamp, false);
}

// A tree's lifecycle callbacks (§4.13 R1): every leaf, in preorder, holding the tree's resources. deactivate
// halts the tree first (its leaves' ON_HALTED outputs are sent), then clears the blackboard.
bool Container::Core::tree_lifecycle(BlockRt& b, HandlerKind kind, std::string* why) {
    auto& bt = *b.bt;
    if (!bt.exec) return false;  // its restart failed (§5)
    Work locks;
    locks.b = &b;
    locks.h = bt.fw_h;
    locks.stamp = clock->now();
    take_resources_waiting(b, bt.fw_h, locks);
    InvCtx ctx(*this, b, bt.fw_h, locks.stamp);
    auto& host = static_cast<TreeHostImpl&>(*bt.host);
    host.begin(locks, ctx, locks.stamp, true);
    std::string error;
    try {
        switch (kind) {
            case HandlerKind::configure: bt.exec->configure(); break;
            case HandlerKind::activate: {
                bt.mute_keys = true;  // its key writes are sent together below (S1-7)
                bt.exec->activate();
                // Latest values the block holds (connected sources, DEFAULTs): the keys start with them, as a
                // block's latest inputs keep theirs (§4.13)
                std::vector<std::pair<std::size_t, AnyMsg>> held;
                {
                    std::lock_guard<std::mutex> lk(b.mu);
                    for (std::size_t i = 0; i < bt.arrived.size(); ++i) {
                        bt.applied[i] = bt.arrived[i];
                        if (b.in[i].trigger == Trigger::latest && b.in[i].latest &&
                            (!b.desc->inputs[i].init || bt.arrived[i] > 0))
                            held.push_back({i, *b.in[i].latest});
                    }
                }
                for (auto& [i, m] : held) bt.exec->set_input(i, std::move(m));
                break;
            }
            case HandlerKind::deactivate: bt.exec->deactivate(); break;
            case HandlerKind::cleanup: bt.exec->cleanup(); break;
            default: break;
        }
    } catch (const std::exception& e) {
        error = e.what();
    }
    host.end();
    bt.mute_keys = false;
    (void)bt.exec->take_trace();
    (void)bt.exec->take_ticked();
    locks.ok = error.empty();
    release_resources(locks, false);
    if (!error.empty()) {
        emit(Severity::error, "block '" + b.name + "': " + error);
        if (why && why->empty()) *why = error;
    }
    if (kind == HandlerKind::activate || kind == HandlerKind::deactivate) tree_snapshot(b);
    if (kind == HandlerKind::activate && error.empty()) {  // a new segment of the trace (§6 M9 C3)
        bt.want_tap_on = false;
        bt.resync = false;
        bt.resend_info = false;
        bt.last_checkpoint_ns = locks.stamp.ns;
        // Simulated time before the first /clock: sent once it has a time (process_ticks asks the tree)
        bt.want_activate = clock->simulated() && locks.stamp.ns <= 0;
        if (!bt.want_activate) {
            send_tree_info(b, locks.stamp);
            send_checkpoint(b, BtCheckpoint::Reason::activate, locks.stamp);
            send_keys(b, locks.stamp, true);
        }
    } else if (kind == HandlerKind::deactivate) {
        bt.want_activate = false;
    }
    {
        std::lock_guard<std::mutex> lk(b.mu);
        bt.deadline_ns = 0;
    }
    return error.empty();
}

// Deactivate (§4.13 R2): a tree whose root is RUNNING halts on a worker, so its outputs reach downstream
// before the box stops. True when one was posted (the box drains again).
bool Container::Core::halt_running_trees() {
    bool posted = false;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (!b.bt) continue;
        Work x;
        x.b = &b;
        x.h = b.bt->fw_h;
        x.halt_tree = true;
        {
            std::lock_guard<std::mutex> lk(b.mu);  // exec is read once nothing holds the block (set_exec)
            if (b.running > 0 || b.restart != BlockRt::Restart::none || !b.bt->exec) continue;
            if (static_cast<bt::Status>(b.bt->exec->stats(0).status.load()) != bt::Status::RUNNING) continue;
            ++b.running;
            b.running_h = -1;
            b.run_start = Steady::now();
        }
        outstanding.fetch_add(1);
        post(std::move(x));
        posted = true;
    }
    return posted;
}

}  // namespace fw
