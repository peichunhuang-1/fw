// Container::Core: sync groups, delivering a message to a block, and running a claimed handler. Its methods in the
// section "sync groups (§4.3)", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- sync groups (§4.3) ----

// Each of these holds b.mu.
void Container::Core::push_group(BlockRt& b, std::deque<SyncGroup>& q, std::size_t h, std::vector<AnyMsg> msgs, Time stamp, SteadyTime now) {
    auto& s = *b.sync;
    if (q.size() >= s.depth) {
        q.pop_front();
        s.ready_dropped.add();
    }
    SyncGroup g;
    g.it = Item{{}, seq++, now, std::nullopt, {}};
    if (ready(b, h)) {
        g.it.runnable_since = now;
        if (b.in[s.ports[0]].track) g.it.busy_snapshot = busy_now(b, now);
    }
    g.msgs = std::move(msgs);
    g.stamp = stamp;
    q.push_back(std::move(g));
}

// The heads of every port are a group for ON_SYNC
void Container::Core::emit_sync_group(BlockRt& b, SteadyTime now) {
    auto& s = *b.sync;
    std::vector<AnyMsg> msgs;
    msgs.reserve(s.ports.size());
    std::int64_t lo = 0, hi = 0;
    for (std::size_t k = 0; k < s.ports.size(); ++k) {
        auto& in = b.in[s.ports[k]];
        const auto t = in.items.front().msg.stamp.ns;
        lo = k == 0 ? t : std::min(lo, t);
        hi = k == 0 ? t : std::max(hi, t);
        msgs.push_back(std::move(in.items.front().msg));
        in.items.pop_front();
    }
    s.formed = true;
    s.groups.add();
    s.span.record(hi - lo);
    auto& first = b.in[s.ports[0]];
    if (first.track) {
        if (first.arrivals++ == 0) first.first_arrival = now;
        first.last_arrival = now;
    }
    const Time stamp = msgs[0].stamp;  // the first declared port's (§4.3)
    push_group(b, s.ready, s.handler, std::move(msgs), stamp, now);
}

// Forms what the queues allow. `arrived`: the stamp just taken in. `final`: no port gets more data.
void Container::Core::sync_match(BlockRt& b, std::optional<std::int64_t> arrived, bool final) {
    auto& s = *b.sync;
    auto count = [&](std::size_t p) { return b.in[s.ports[p]].items.size(); };
    auto stamp = [&](std::size_t p, std::size_t i) { return b.in[s.ports[p]].items[i].msg.stamp.ns; };
    const SteadyTime now = Steady::now();
    if (s.exact) {
        if (!arrived || !internal::exact_complete(s.ports.size(), *arrived, count, stamp)) return;
        for (auto p : s.ports) {
            auto& in = b.in[p];
            while (in.items.front().msg.stamp.ns < *arrived) {
                in.items.pop_front();
                in.sync_unmatched.add();
                s.lost_unformed = s.lost_unformed || !s.formed;
            }
        }
        emit_sync_group(b, now);
        return;
    }
    auto ended = [&](std::size_t p) { return final || b.in[s.ports[p]].upstream_ended.load(); };
    for (;;) {
        const auto step = internal::approximate_step(s.ports.size(), s.slop_ns, count, stamp, ended);
        if (step.kind == internal::SyncStep::Kind::wait) return;
        if (step.kind == internal::SyncStep::Kind::emit) {
            emit_sync_group(b, now);
            continue;
        }
        auto& in = b.in[s.ports[step.port]];
        in.items.pop_front();
        in.sync_unmatched.add();
        s.lost_unformed = s.lost_unformed || !s.formed;
    }
}

// Takes the group of the item that has waited longest (§4.3): SYNC_TIMEOUT's, or ON_SYNC's when complete
void Container::Core::take_anchor_group(BlockRt& b, SteadyTime now) {
    auto& s = *b.sync;
    const Item* anchor = nullptr;
    for (auto p : s.ports)
        if (!b.in[p].items.empty() && (!anchor || b.in[p].items.front().seq < anchor->seq)) anchor = &b.in[p].items.front();
    const std::int64_t at = anchor->msg.stamp.ns;
    auto count = [&](std::size_t p) { return b.in[s.ports[p]].items.size(); };
    auto stamp = [&](std::size_t p, std::size_t i) { return b.in[s.ports[p]].items[i].msg.stamp.ns; };
    std::vector<AnyMsg> msgs(s.ports.size());
    bool complete = true;
    std::optional<Time> first_stamp;
    std::int64_t lo = at, hi = at;
    for (std::size_t k = 0; k < s.ports.size(); ++k) {
        auto& items = b.in[s.ports[k]].items;
        std::size_t i = items.size();
        if (s.exact) {
            const auto pos = internal::stamp_position(k, at, count, stamp);
            if (pos < items.size() && items[pos].msg.stamp.ns == at) i = pos;
        } else if (!items.empty()) {
            const auto t = items.front().msg.stamp.ns;
            if (!s.slop_ns || std::abs(t - at) <= *s.slop_ns) i = 0;
        }
        if (i == items.size()) {
            complete = false;
            continue;
        }
        msgs[k] = std::move(items[i].msg);
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
        lo = std::min(lo, msgs[k].stamp.ns);
        hi = std::max(hi, msgs[k].stamp.ns);
        if (!first_stamp || msgs[k].stamp.ns < first_stamp->ns) first_stamp = msgs[k].stamp;
    }
    if (complete) {
        s.groups.add();
        s.span.record(hi - lo);
        const Time stamp0 = msgs[0].stamp;
        push_group(b, s.ready, s.handler, std::move(msgs), stamp0, now);
        return;
    }
    s.timeouts.add();
    push_group(b, s.timed, *s.timeout_handler, std::move(msgs), *first_stamp, now);
}

bool Container::Core::sync_has_items(const BlockRt& b) {
    for (auto p : b.sync->ports)
        if (!b.in[p].items.empty()) return true;
    return false;
}

bool Container::Core::sync_runnable(const BlockRt& b) {
    const auto& s = *b.sync;
    return (!s.ready.empty() && s.ready.front().it.runnable_since) ||
           (!s.timed.empty() && s.timed.front().it.runnable_since);
}

// No port gets more data (deactivate's drain, or every port ended): complete groups for ON_SYNC first, the rest
// for SYNC_TIMEOUT when it can run; what stays is step c's. Whether any group can run now.
bool Container::Core::sync_flush(BlockRt& b) {
    auto& s = *b.sync;
    sync_match(b, std::nullopt, true);
    if (s.timeout_handler && ready(b, *s.timeout_handler))
        while (sync_has_items(b)) take_anchor_group(b, Steady::now());
    return sync_runnable(b);
}

// EOS reached some of the sync ports: an ended port has no next item, which settles groups early (§4.3)
bool Container::Core::sync_after_eos(BlockRt& b) {
    bool any = false, all = true;
    for (auto p : b.sync->ports) {
        if (b.in[p].upstream_ended.load()) any = true;
        else all = false;
    }
    if (!any) return false;
    if (all) return sync_flush(b);
    sync_match(b, std::nullopt, false);
    return sync_runnable(b);
}

// The ROS clock went back, or a new round: stamps start over (§4.3)
void Container::Core::sync_reset(BlockRt& b) {
    for (auto p : b.sync->ports) {
        auto& in = b.in[p];
        in.sync_unmatched.add(in.items.size());
        in.items.clear();
        in.sync_last.reset();
    }
}

BlockRt* Container::Core::deliver_sync(BlockRt& t, std::size_t port, const AnyMsg& msg, SteadyTime now, std::unique_lock<std::mutex>& lk) {
    auto& in = t.in[port];
    auto& s = *t.sync;
    const std::int64_t stamp = msg.stamp.ns;
    if (in.sync_last && stamp <= *in.sync_last) {
        in.sync_out_of_order.add();
        const bool warn = !in.sync_warned;
        in.sync_warned = true;
        const std::string why = "sync input '" + t.name + "." + in.name + "': a stamp did not increase (" +
                                std::to_string(stamp) + " after " + std::to_string(*in.sync_last) +
                                "); such items are dropped (warned once)";
        lk.unlock();
        if (warn) emit(Severity::warning, why);
        return nullptr;
    }
    // Skipped items are normal once groups form (different rates). Items lost before any group formed mean the
    // ports may never pair, which nothing else would show. SYNC_TIMEOUT takes the unpaired itself. No group formed,
    // so there is nothing to dispatch.
    const auto finish = [&]() -> BlockRt* {
        if (s.timeout_ns || s.formed || !s.lost_unformed || s.no_group_warned) return &t;
        s.no_group_warned = true;
        const std::string why = "sync block '" + t.name + "': items are being dropped and no group has formed yet; "
                                "check that the stamps of its ports line up (warned once)";
        lk.unlock();
        emit(Severity::warning, why);
        return nullptr;
    };
    if (in.items.size() >= in.queue.depth) {
        in.dropped.add();
        s.lost_unformed = s.lost_unformed || !s.formed;
        if (in.queue.policy == QueuePolicy::drop_newest) return finish();
        in.items.pop_front();
    }
    in.sync_last = stamp;
    const bool was_empty = !sync_has_items(t);
    Item it{msg, seq++, now, std::nullopt, {}};
    if (s.timeout_ns) it.arrived_ros = clock->now().ns;
    in.items.push_back(std::move(it));
    sync_match(t, stamp, false);
    if (s.timeout_ns && was_empty) kick_timer();
    return finish();
}

// SYNC_TIMEOUT (§4.3): on the ROS clock, from each item's arrival. Timer thread only.
std::optional<SteadyTime> Container::Core::check_sync_timeouts() {
    if (!sources_on) return std::nullopt;  // the drain hands over what is left
    const std::int64_t now_ros = clock->now().ns;
    if (now_ros <= 0) return std::nullopt;  // simulated time before the first /clock
    const SteadyTime now = Steady::now();
    std::optional<SteadyTime> next;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (!b.sync || !b.sync->timeout_ns) continue;
        bool took = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.ended || b.finishing) continue;
            for (;;) {
                const Item* anchor = nullptr;
                for (auto p : b.sync->ports)
                    if (!b.in[p].items.empty() && (!anchor || b.in[p].items.front().seq < anchor->seq))
                        anchor = &b.in[p].items.front();
                if (!anchor) break;
                const std::int64_t left = anchor->arrived_ros + *b.sync->timeout_ns - now_ros;
                if (left > 0) {  // the ROS clock may run at another rate: look again then, at least 1 ms later
                    const SteadyTime t = now + std::max(std::chrono::nanoseconds(left), std::chrono::nanoseconds(1000000));
                    if (!next || t < *next) next = t;
                    break;
                }
                take_anchor_group(b, now);
                took = true;
            }
        }
        if (took)
            if (auto w = claim(b)) post(std::move(*w));
    }
    return next;
}

// Delivers to one input; returns the block to try next (none for a ROS output, which publishes right here)
BlockRt* Container::Core::deliver(const internal::PortRef& ref, const AnyMsg& msg) {
    BlockRt& t = *blocks[ref.block];
    if (t.is_ros_output()) {
        send_ros(t, ref.port, msg);
        return nullptr;
    }
    if (t.dev && ref.port < t.n_in && t.in[ref.port].trigger != Trigger::latest) {  // written at once (§4.7)
        device_write(t, ref.port, msg);
        return nullptr;
    }
    std::unique_lock<std::mutex> lk(t.mu);
    auto& in = t.in[ref.port];
    in.received.add();
    const SteadyTime now = Steady::now();
    if (in.timeout_ns) {  // input_timeout (§5): the timer clears the health
        in.last_seen_ns = clock->now().ns;
        if (in.timed_out) kick_timer();
    }
    if (in.watchdog_ns) {  // an actuator's WATCHDOG (§4.7): counts from its first command
        const std::int64_t now_ros = clock->now().ns;
        // A gap the timer did not see in time (this command came first after the whole process was paused, or
        // the timer's thread was held up) trips it here, as if the timer had: SAFE_STOP first, then this command
        const bool tripped = in.wd_armed && !in.upstream_ended && t.actuator && !t.actuator->stopped &&
                             now_ros - in.wd_last_ns > *in.watchdog_ns && want_safe_stop(t, StopReason::watchdog);
        in.wd_last_ns = now_ros;
        if (!in.wd_armed) {
            in.wd_armed = true;
            kick_timer();
        }
        if (tripped) {
            t.actuator->watchdog_trips.add();
            const std::string why = "no command on '" + in.name + "' for more than " +
                                    ms_text(static_cast<double>(*in.watchdog_ns)) + ": SAFE_STOP (watchdog)";
            lk.unlock();
            set_health(t, HealthSource::actuator, Health::degraded, why);
            lk.lock();
        }
    }
    if (in.trigger == Trigger::latest) {
        const bool had = in.latest.has_value();
        in.latest = msg;
        if (t.bt) ++t.bt->arrived[ref.port];  // written to its key at the next tick (§4.13)
        if (!had) {
            for (std::size_t k = 0; k < t.h.size(); ++k)
                for (const auto& u : t.h[k].d->uses)
                    if (u.input == ref.port && ready(t, k)) mark_runnable(t, k, now);
        }
        return &t;
    }
    if (in.trigger == Trigger::sync) return deliver_sync(t, ref.port, msg, now, lk);
    if (in.track) {
        if (in.arrivals++ == 0) in.first_arrival = now;
        in.last_arrival = now;
    }
    purge_expired(in);
    bool write_drop = false;  // a plugin's write port: data missing from the file (§4.8)
    if (in.items.size() >= in.queue.depth) {
        if (in.coalesce) {  // superseded by this one: not lost (§4.8)
            in.coalesced.add();
        } else {
            in.dropped.add();
            write_drop = t.writer != nullptr;
            if (t.bt && !t.bt->overflow_warned.exchange(true)) {  // once per activation (§4.13)
                const std::string why = "the tree does not keep up with its ticks: input '" + in.name +
                                        "' dropped data (its queue of " + std::to_string(in.queue.depth) +
                                        " was full); if only the latest value matters, make it a latest input "
                                        "and give the tree tick: { period: ... }";
                lk.unlock();
                set_health(t, HealthSource::ticks, Health::degraded, why);
                lk.lock();
            }
        }
        if (in.queue.policy == QueuePolicy::drop_newest) {
            if (write_drop) write_dropped(t, ref.port, lk);
            return &t;
        }
        in.items.pop_front();
    }
    Item it{msg, seq++, now, std::nullopt, {}};
    if (ready(t, static_cast<std::size_t>(in.handler))) {
        it.runnable_since = now;
        if (in.track) it.busy_snapshot = busy_now(t, now);
    }
    in.items.push_back(std::move(it));
    if (t.writer) {
        std::size_t queued = 0;
        for (std::size_t i = 0; i < t.n_in; ++i) queued += t.in[i].items.size();
        t.max_queued = std::max(t.max_queued, queued);
    }
    if (write_drop) write_dropped(t, ref.port, lk);
    return &t;
}

// Any drop at a plugin's write port makes it degraded (§4.8); the count is in its input statistics
void Container::Core::write_dropped(BlockRt& t, std::size_t port, std::unique_lock<std::mutex>& lk) {
    const std::string why = "write port '" + t.in[port].name + "' dropped data (its queue of " +
                            std::to_string(t.in[port].queue.depth) + " was full); the file misses it";
    lk.unlock();
    set_health(t, HealthSource::input, Health::degraded, why);
}

void Container::Core::post(Work w) {
    auto self = shared_from_this();
    WorkerPool& on = w.b->writer ? *w.b->writer : pool;  // a plugin's writes run on its writer thread (§4.8)
    on.post([self, w = std::move(w)]() mutable { self->run(std::move(w)); });
}

// Runs a work item, then continues inline with the first runnable downstream block (§4.3); the rest go to
// the pool. Outputs are sent only after the handler returned (R4).
void Container::Core::run(Work w) {
    // A block whose every execution leaves it something to run (a tree asking for its next tick, an input that
    // fills as fast as it empties) would keep this worker for good, and what waits in the pool would never run
    constexpr int max_self_runs = 16;
    int self_runs = 0;
    for (;;) {
        BlockRt& b = *w.b;
        // ON_EOS and a tree's halt come from EOS / deactivate, not a claim (§4.4)
        if (w.eos_finish || w.halt_tree || w.tree_eos_halt) take_resources_waiting(b, w.h, w);
        auto outs = execute(w);
        release_resources(w);  // before the outputs leave (§4.4)
        std::vector<BlockRt*> affected;
        for (std::size_t j = 0; j < outs.size(); ++j) {
            if (!outs[j]) continue;
            check_not_ended(b, j);
            record_output(b, j, *outs[j]);
            send_remote(b, j, *outs[j]);
            for (const auto& ref : b.targets[j]) {
                BlockRt* t = deliver(ref, *outs[j]);
                if (t && std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
            }
        }
        if (w.sample_eos) driver_ended(b);  // a device's data ended, after its last outputs (§4.7)
        // Release the block only now: a non-reentrant block's next execution cannot overtake these outputs,
        // so downstream (and the cross-box sequence) sees them in execution order
        bool restart_now = false, ask_again = false;
        EosFlux flux(*this);
        {
            std::lock_guard<std::mutex> lk(b.mu);
            --b.running;
            if (!w.eos_finish && !w.halt_tree && !w.tree_eos_halt && !w.snapshot_tree && b.h_running[w.h] > 0)
                --b.h_running[w.h];
            if (b.running == 0) b.running_h = -1;
            if (b.running == 0 && b.restart == BlockRt::Restart::idle) {  // a restart waited for this (§5)
                b.restart = BlockRt::Restart::running;
                ++b.running;
                restart_now = true;
            }
            // Asked while this tick was past its end (ask_tree found it running): the tree is idle now
            // (Held for the activate's while the clock has no time: process_ticks asks once it has one)
            ask_again = !restart_now && b.bt && b.running == 0 &&
                        (b.bt->want_tap_on || b.bt->want_keys || b.bt->want_activate) &&
                        (!b.bt->want_activate || clock->now().ns > 0);
        }
        if (restart_now) post_restart(b);
        if (ask_again) ask_tree(b);
        std::vector<Work> next;
        for (BlockRt* t : affected)
            if (auto nw = claim(*t)) next.push_back(std::move(*nw));
        if (auto nw = claim(b)) next.push_back(std::move(*nw));
        if (!w.eos_finish && b.h[w.h].d->kind == HandlerKind::period && b.h[w.h].d->period &&
            b.h[w.h].d->period->catchup)
            kick_timer();  // catchup (§4.3): the next missed tick, if any, now that this one ran
        if (w.eos_finish) eos_block_done(b, w.ok, w.error);
        else if (w.tree_eos_halt) tree_halt_done(b);
        else if (eos_may_move(b)) eos_eval_at({&b});  // a handler may be done now (§4.3); before finished_one, like the claims
        if (eos_check && !w.eos_finish) eos_check_now("a handler finished", &b, 1);
        flux.end();
        finished_one();  // after the follow-up claims, so the box never looks quiescent in between
        if (next.empty()) return;
        for (std::size_t k = 1; k < next.size(); ++k) post(std::move(next[k]));
        if (next.front().b->writer.get() != b.writer.get()) {  // another thread runs it (a plugin's writer, §4.8)
            post(std::move(next.front()));
            return;
        }
        self_runs = next.front().b == &b ? self_runs + 1 : 0;
        if (self_runs >= max_self_runs && (b.writer ? *b.writer : pool).waiting()) {  // the others' turn
            post(std::move(next.front()));
            return;
        }
        w = std::move(next.front());
    }
}

// Hands a cross-box output to the ROS boundary (§4.3), on this worker, after the handler returned (R4)
void Container::Core::send_remote(const BlockRt& b, std::size_t j, const AnyMsg& msg) {
    const auto& r = b.remote[j];
    if (!r || !egress) return;
    auto& ro = rout[*r];
    const SteadyTime t0 = Steady::now();
    try {
        const std::size_t n = egress(*r, msg);
        ro.sent.add();
        ro.bytes.add(n);
        ro.max_bytes.update(static_cast<std::int64_t>(n));
    } catch (const std::exception& e) {
        ro.failed.add();
        if (!ro.logged.exchange(true))
            emit(Severity::error, "cross-box output '" + b.name + "." + b.desc->outputs[j].name + "' (" +
                                      model.remote_out[*r].topic + ") failed: " + e.what() +
                                      " (further failures are counted, not logged)");
    }
    ro.serialize.record(ns(Steady::now() - t0));
    changed();  // flow_counts (wait_for_change)
}

// Publishes to a ROS output (§4.12) on the delivering thread
void Container::Core::send_ros(const BlockRt& b, std::size_t i, const AnyMsg& msg) {
    const auto& r = b.ros_out[i];
    if (!r || !ros_egress) return;
    auto& ro = (*rosout)[*r];
    const SteadyTime t0 = Steady::now();
    try {
        ros_egress(*r, msg);
        ro.sent.add();
    } catch (const std::exception& e) {
        ro.failed.add();
        if (!ro.logged.exchange(true))
            emit(Severity::error, "ROS output '" + b.name + "." + b.desc->inputs[i].name + "' (" +
                                      model.ros_out[*r].topic + ") failed: " + e.what() +
                                      " (further failures are counted, not logged)");
    }
    ro.serialize.record(ns(Steady::now() - t0));
    changed();  // flow_counts (wait_for_change)
}

// A source's output (driver, ROS input): to other boxes and to this box's inputs
void Container::Core::emit_source(BlockRt& b, std::size_t j, const AnyMsg& msg) {
    record_output(b, j, msg);
    send_remote(b, j, msg);
    deliver_and_post(b.targets[j], msg);
}

void Container::Core::record_output(BlockRt& b, std::size_t j, const AnyMsg& msg) {
    auto& o = b.out[j];
    o.sent.add();
    if (TapRt* t = o.tap.load(std::memory_order_acquire)) tap(*t, msg);
    if (replay_lossless) return;  // §5: data age means nothing while a lossless replay waits for the box
    if (b.desc->kind == BlockKind::fs_plugin) return;  // a parameter or a file is not sensor data: no age (§4.8)
    const std::int64_t age = clock->now().ns - msg.stamp.ns;
    if (age < 0) o.stamp_in_future.add();
    else o.age.record(age);
}

// The box priority on the calling thread (§5); configure checked that it applies, so a failure here is reported
void Container::Core::apply_box_priority(const std::string& thread) {
    if (!box.priority.set()) return;
    if (auto why = apply_priority(box.priority); !why.empty())
        emit(Severity::error, "box '" + box_name + "': " + thread + " thread: " + why);
}

}  // namespace fw
