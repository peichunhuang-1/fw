// Container::Core: sync groups, delivering a message to a block, and running a claimed handler. Its methods in the
// section "sync groups", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- sync groups ----

// Each of these holds b.mu. `s` is one of the block's groups; each pairs by itself.

// A group for h, the group's ON_SYNC or SYNC_TIMEOUT
void Container::Core::push_group(BlockRt& b, std::size_t h, std::vector<AnyMsg> msgs, Time stamp, SteadyTime now) {
    auto& s = *b.h[h].sync;
    auto& q = *b.h[h].groups;
    if (q.size() >= s.depth) {
        q.pop_front();
        s.ready_dropped.add();
    }
    SyncGroup g;
    g.it.seq = b.seq++;
    g.it.arrived = now;
    if (ready(b, h)) start_waiting(b, b.in[s.ports[0]], g.it, now);
    g.msgs = std::move(msgs);
    g.stamp = stamp;
    q.push_back(std::move(g));
}

// The heads of every port are a group for ON_SYNC
void Container::Core::emit_sync_group(BlockRt& b, SyncRt& s, SteadyTime now) {
    std::vector<AnyMsg> msgs;
    msgs.reserve(s.ports.size());
    std::int64_t lo = 0, hi = 0;
    for (std::size_t k = 0; k < s.ports.size(); ++k) {
        auto& in = b.in[s.ports[k]];
        const auto t = in.items.front().msg.stamp.ns;
        lo = k == 0 ? t : std::min(lo, t);
        hi = k == 0 ? t : std::max(hi, t);
        msgs.push_back(in.items.pop_front().msg);
    }
    s.formed = true;
    s.groups.add();
    s.span.record(hi - lo);
    auto& first = b.in[s.ports[0]];
    if (first.track) {
        if (first.arrivals++ == 0) first.first_arrival = now;
        first.last_arrival = now;
    }
    const Time stamp = msgs[0].stamp;  // the first declared port's
    push_group(b, s.handler, std::move(msgs), stamp, now);
}

// Forms what the queues allow. `arrived`: the stamp just taken in. `final`: no port gets more data.
void Container::Core::sync_match(BlockRt& b, SyncRt& s, std::optional<std::int64_t> arrived, bool final) {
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
        emit_sync_group(b, s, now);
        return;
    }
    auto ended = [&](std::size_t p) { return final || b.in[s.ports[p]].upstream_ended.load(); };
    for (;;) {
        const auto step = internal::approximate_step(s.ports.size(), s.slop_ns, count, stamp, ended);
        if (step.kind == internal::SyncStep::Kind::wait) return;
        if (step.kind == internal::SyncStep::Kind::emit) {
            emit_sync_group(b, s, now);
            continue;
        }
        auto& in = b.in[s.ports[step.port]];
        in.items.pop_front();
        in.sync_unmatched.add();
        s.lost_unformed = s.lost_unformed || !s.formed;
    }
}

// The item that has waited longest in the group's ports; null: they are empty
const Item* Container::Core::sync_anchor(const BlockRt& b, const SyncRt& s) {
    const Item* anchor = nullptr;
    for (auto p : s.ports)
        if (!b.in[p].items.empty() && (!anchor || b.in[p].items.front().seq < anchor->seq))
            anchor = &b.in[p].items.front();
    return anchor;
}

// Takes the group of the item that has waited longest (there is one): SYNC_TIMEOUT's, or ON_SYNC's when complete
void Container::Core::take_anchor_group(BlockRt& b, SyncRt& s, SteadyTime now) {
    const std::int64_t at = sync_anchor(b, s)->msg.stamp.ns;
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
        msgs[k] = items.take(i).msg;
        lo = std::min(lo, msgs[k].stamp.ns);
        hi = std::max(hi, msgs[k].stamp.ns);
        if (!first_stamp || msgs[k].stamp.ns < first_stamp->ns) first_stamp = msgs[k].stamp;
    }
    if (complete) {
        s.groups.add();
        s.span.record(hi - lo);
        const Time stamp0 = msgs[0].stamp;
        push_group(b, s.handler, std::move(msgs), stamp0, now);
        return;
    }
    s.timeouts.add();
    push_group(b, *s.timeout_handler, std::move(msgs), *first_stamp, now);
}

bool Container::Core::sync_runnable(const SyncRt& s) {
    return (!s.ready.empty() && s.ready.front().it.runnable_since) ||
           (!s.timed.empty() && s.timed.front().it.runnable_since);
}

// No port of the group gets more data: complete groups for ON_SYNC first, the rest for SYNC_TIMEOUT when it can run
void Container::Core::sync_finish(BlockRt& b, SyncRt& s) {
    sync_match(b, s, std::nullopt, true);
    if (s.timeout_handler && ready(b, *s.timeout_handler))
        while (sync_anchor(b, s)) take_anchor_group(b, s, Steady::now());
}

// Deactivate's drain: no port gets more data; what stays is step c's. Whether any group can run now.
bool Container::Core::sync_flush(BlockRt& b) {
    bool runnable = false;
    for (auto& s : b.syncs) {
        sync_finish(b, *s);
        runnable = runnable || sync_runnable(*s);
    }
    return runnable;
}

// EOS reached some of the sync ports: an ended port has no next item, which settles groups early
bool Container::Core::sync_after_eos(BlockRt& b) {
    bool runnable = false;
    for (auto& s : b.syncs) {
        bool any = false, all = true;
        for (auto p : s->ports) {
            if (b.in[p].upstream_ended.load()) any = true;
            else all = false;
        }
        if (!any) continue;
        if (all) sync_finish(b, *s);
        else sync_match(b, *s, std::nullopt, false);
        runnable = runnable || sync_runnable(*s);
    }
    return runnable;
}

// The ROS clock went back, or a new round: stamps start over
void Container::Core::sync_reset(BlockRt& b) {
    for (auto& s : b.syncs)
        for (auto p : s->ports) {
            auto& in = b.in[p];
            in.sync_unmatched.add(in.items.size());
            in.items.clear();
            in.sync_last.reset();
        }
}

bool Container::Core::take_in_sync(BlockRt& t, std::size_t port, AnyMsg msg, SteadyTime now,
                                   std::unique_lock<std::mutex>& lk) {
    auto& in = t.in[port];
    auto& s = *in.sync;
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
        return false;
    }
    // Skipped items are normal once groups form (different rates). Items lost before any group formed mean the
    // ports may never pair, which nothing else would show. SYNC_TIMEOUT takes the unpaired itself. No group formed,
    // so there is nothing to dispatch.
    const auto finish = [&] {
        if (s.timeout_ns || s.formed || !s.lost_unformed || s.no_group_warned) return true;
        s.no_group_warned = true;
        std::string ports;
        for (auto p : s.ports) ports += (ports.empty() ? "'" : ", '") + t.in[p].name + "'";
        const std::string why = "sync block '" + t.name + "': items are being dropped and no group of " + ports +
                                " has formed yet; check that the stamps of these ports line up (warned once)";
        lk.unlock();
        emit(Severity::warning, why);
        return false;
    };
    if (in.items.size() >= in.queue.depth) {
        in.dropped.add();
        s.lost_unformed = s.lost_unformed || !s.formed;
        if (in.queue.policy == QueuePolicy::drop_newest) return finish();
        in.items.pop_front();
    }
    in.sync_last = stamp;
    const bool was_empty = !sync_anchor(t, s);
    Item it;
    it.msg = std::move(msg);
    it.seq = t.seq++;
    it.arrived = now;
    if (s.timeout_ns) it.arrived_ros = clock->now().ns;
    in.items.push_back(std::move(it));
    sync_match(t, s, stamp, false);
    if (s.timeout_ns && was_empty) kick_timer();
    return finish();
}

// SYNC_TIMEOUT: on the ROS clock, from each item's arrival. Timer thread only.
std::optional<SteadyTime> Container::Core::check_sync_timeouts() {
    if (!sources_on) return std::nullopt;  // the drain hands over what is left
    const std::int64_t now_ros = clock->now().ns;
    if (now_ros <= 0) return std::nullopt;  // simulated time before the first /clock
    const SteadyTime now = Steady::now();
    std::optional<SteadyTime> next;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (b.syncs.empty()) continue;
        bool took = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.ended || b.finishing) continue;
            for (auto& s : b.syncs) {
                if (!s->timeout_ns) continue;
                while (const Item* anchor = sync_anchor(b, *s)) {
                    const std::int64_t left = anchor->arrived_ros + *s->timeout_ns - now_ros;
                    if (left > 0) {  // the ROS clock may run at another rate: look again then, at least 1 ms later
                        const SteadyTime t = now + std::max(std::chrono::nanoseconds(left),
                                                            std::chrono::nanoseconds(1000000));
                        if (!next || t < *next) next = t;
                        break;
                    }
                    take_anchor_group(b, *s, now);
                    took = true;
                }
            }
        }
        if (took)
            if (auto w = claim(b)) post(std::move(w));
    }
    return next;
}

// An actuator's WATCHDOG counts from its first command. t.mu held; given back for a moment when it trips
void Container::Core::feed_watchdog(BlockRt& t, InputRt& in, std::unique_lock<std::mutex>& lk) {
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
    if (!tripped) return;
    t.actuator->watchdog_trips.add();
    const std::string why = "no command on '" + in.name + "' for more than " +
                            ms_text(static_cast<double>(*in.watchdog_ns)) + ": SAFE_STOP (watchdog)";
    lk.unlock();
    set_health(t, HealthSource::actuator, Health::degraded, why);
    lk.lock();
}

// Puts a message into an input. t.mu held, by lk: it may be given back meanwhile, since what there is to say about the
// input is said without it. Whether the block may have something to run now
bool Container::Core::take_in(BlockRt& t, std::size_t port, AnyMsg msg, SteadyTime now,
                              std::unique_lock<std::mutex>& lk) {
    auto& in = t.in[port];
    in.received.add_alone();
    if (in.timeout_ns) {  // input_timeout: the timer clears the health
        in.last_seen_ns = clock->now().ns;
        if (in.timed_out) kick_timer();
    }
    if (in.watchdog_ns) feed_watchdog(t, in, lk);
    if (in.trigger == Trigger::latest) {
        const bool had = in.latest.has_value();
        in.latest = std::move(msg);
        if (t.bt) ++t.bt->arrived[port];  // written to its key at the next tick
        if (!had) {
            for (std::size_t k = 0; k < t.h.size(); ++k)
                for (const auto& u : t.h[k].d->uses)
                    if (u.input == port && ready(t, k)) mark_runnable(t, k, now);
        }
        return true;
    }
    if (in.trigger == Trigger::sync) return take_in_sync(t, port, std::move(msg), now, lk);
    if (in.track) {
        if (in.arrivals++ == 0) in.first_arrival = now;
        in.last_arrival = now;
    }
    purge_expired(in);
    bool write_drop = false;  // a plugin's write port: data missing from the file
    if (in.items.size() >= in.queue.depth) {
        if (in.coalesce) {  // superseded by this one: not lost
            in.coalesced.add_alone();
        } else {
            in.dropped.add_alone();
            write_drop = t.writer != nullptr;
            if (t.bt && !t.bt->overflow_warned.exchange(true)) {  // once per activation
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
            if (write_drop) write_dropped(t, port, lk);
            return true;
        }
        if (!in.items.empty()) in.items.pop_front();
    }
    Item it;
    it.msg = std::move(msg);
    it.seq = t.seq++;
    it.arrived = now;
    if (ready(t, static_cast<std::size_t>(in.handler))) start_waiting(t, in, it, now);
    in.items.push_back(std::move(it));
    if (t.writer) {
        std::size_t queued = 0;
        for (std::size_t i = 0; i < t.n_in; ++i) queued += t.in[i].items.size();
        t.max_queued = std::max(t.max_queued, queued);
    }
    if (write_drop) write_dropped(t, port, lk);
    return true;
}

// Any drop at a plugin's write port makes it degraded; the count is in its input statistics
void Container::Core::write_dropped(BlockRt& t, std::size_t port, std::unique_lock<std::mutex>& lk) {
    const std::string why = "write port '" + t.in[port].name + "' dropped data (its queue of " +
                            std::to_string(t.in[port].queue.depth) + " was full); the file misses it";
    lk.unlock();
    set_health(t, HealthSource::input, Health::degraded, why);
}

// One message to one input, and what the block can run now claimed. now: when the message was made; moved on after what
// takes time. The caller calls claim_waiting after the last one, then drain_wakes
void Container::Core::deliver(const TargetRt& to, AnyMsg msg, SteadyTime& now, Claims& claims) {
    BlockRt& t = *to.b;
    if (to.here) {
        if (t.is_ros_output()) send_ros(t, to.port, msg);
        else device_write(t, to.port, std::move(msg));
        now = Steady::now();
        return;
    }
    std::unique_lock<std::mutex> lk(t.mu);
    if (!take_in(t, to.port, std::move(msg), now, lk)) return;
    if (t.group && t.group == current_group()) return;  // from its own group: it runs when its turn comes (run_cycle)
    if (!to.last) {
        if (!lk.owns_lock()) lk.lock();
        return claim_into(t, now, claims);
    }
    for (std::size_t i = 0; i < claims.list.size(); ++i)
        if (claims.list[i].waits == &t) return;
    claims.list.push_back({&t, nullptr});
}

void Container::Core::deliver_and_post(const std::vector<TargetRt>& to, AnyMsg msg) {
    if (to.empty()) return;
    SteadyTime now = Steady::now();
    Claims claims;
    for (std::size_t i = 0; i + 1 < to.size(); ++i) deliver(to[i], msg, now, claims);
    deliver(to.back(), std::move(msg), now, claims);
    claim_waiting(claims);
    drain_wakes();
    for (std::size_t i = 0; i < claims.list.size(); ++i)
        if (claims.list[i].w) post(std::move(claims.list[i].w));
}

void Container::Core::deliver_and_post(const TargetRt& to, AnyMsg msg) {
    SteadyTime now = Steady::now();
    Claims claims;
    deliver(to, std::move(msg), now, claims);
    drain_wakes();
    if (!claims.list.empty()) post(std::move(claims.list[0].w));
}

// The pool's threads end before the core does (Container::shutdown; a box that must be restarted leaks both)
void Container::Core::post(WorkPtr w) {
    WorkerPool& on = w->b->writer ? *w->b->writer : pool;  // a plugin's writes run on its writer thread
    on.post([this, w = std::move(w)]() mutable { run(std::move(w)); });
}

// Runs a work item, then continues inline with the first runnable downstream block; the rest go to
// the pool. Outputs are sent only after the handler returned.
void Container::Core::run(WorkPtr w) {
    // A block whose every execution leaves it something to run (a tree asking for its next tick, an input that
    // fills as fast as it empties) would keep this worker for good, and what waits in the pool would never run
    constexpr int max_self_runs = 16;
    int self_runs = 0;
    while (w) {
        const BlockRt& b = *w->b;
        // ON_EOS and a tree's halt come from EOS / deactivate, not a claim
        if (w->eos_finish || w->halt_tree || w->tree_eos_halt) take_resources_waiting(*w->b, *w);
        execute(*w);
        Claims next;
        next.place = true;
        finish(std::move(w), next);
        for (std::size_t i = 0; i < next.list.size(); ++i) {
            WorkPtr& n = next.list[i].w;
            if (n && !w) w = std::move(n);
            else if (n) post(std::move(n));
        }
        if (!w) return;
        self_runs = w->b == &b ? self_runs + 1 : 0;
        if (w->b->writer.get() != b.writer.get()) return post(std::move(w));  // another thread runs it
        if (self_runs < max_self_runs) continue;
        self_runs = 0;
        if ((b.writer ? *b.writer : pool).waiting()) return post(std::move(w));  // the others' turn
    }
}

// What a handler left leaves the block, in the order of its outputs
void Container::Core::send_outputs(Work& w, SteadyTime& now, Claims& claims) {
    BlockRt& b = *w.b;
    for (std::size_t j = 0; j < w.inv.outputs.size(); ++j) {
        if (!w.inv.outputs[j]) continue;
        AnyMsg& m = *w.inv.outputs[j];
        check_not_ended(b, j);
        record_output(b, j, m);
        if (send_remote(b, j, m)) now = Steady::now();
        const auto& to = b.targets[j];
        for (std::size_t i = 0; i + 1 < to.size(); ++i) deliver(to[i], m, now, claims);
        if (!to.empty()) deliver(to.back(), std::move(m), now, claims);
        w.inv.outputs[j].reset();
    }
}

// After execute: the resources go back, then the outputs leave, then the block is free. What can run now is claimed:
// the blocks it sent to, in order, then itself. On a group's thread the group's members are not: the cycle runs them.
void Container::Core::finish(WorkPtr w, Claims& claims) {
    BlockRt& b = *w->b;
    const std::size_t h = w->h;
    const bool in_cycle = current_group() != nullptr;
    SteadyTime now = w->done_at;
    release_resources(*w, now);
    send_outputs(*w, now, claims);
    claim_waiting(claims);
    if (w->sample_eos) driver_ended(b);  // a device's data ended, after its last outputs
    const bool claimed = w->claimed();
    if (claimed) w->clear();
    // The block is released only now: a non-reentrant block's next execution cannot overtake these outputs,
    // so downstream (and the cross-box sequence) sees them in execution order
    bool restart_now = false, ask_again = false;
    EosFlux flux(*this);
    {
        std::lock_guard<std::mutex> lk(b.mu);
        --b.running;
        if (claimed && b.h_running[h] > 0) --b.h_running[h];
        if (b.running == 0) b.running_h = -1;
        if (claimed && b.spare.size() < BlockRt::kSpareWorks) b.spare.push_back(std::move(w));
        if (b.running == 0 && b.restart == BlockRt::Restart::idle) {  // a restart waited for this
            b.restart = BlockRt::Restart::running;
            ++b.running;
            restart_now = true;
        }
        // Asked while this tick was past its end (ask_tree found it running): the tree is idle now
        // (Held for the activate's while the clock has no time: process_ticks asks once it has one)
        ask_again = b.bt && !restart_now && b.running == 0 &&
                    (b.bt->want_tap_on || b.bt->want_keys || b.bt->want_activate) &&
                    (!b.bt->want_activate || clock->now().ns > 0);
        if (!ask_again && !in_cycle) claim_into(b, now, claims);
    }
    if (b.dev) b.dev->free.notify_one();
    if (restart_now) post_restart(b);
    if (ask_again) {  // before its next run
        ask_tree(b);
        std::lock_guard<std::mutex> lk(b.mu);
        claim_into(b, Steady::now(), claims);
    }
    drain_wakes();
    const HandlerDesc& d = *b.h[h].d;
    if (claimed && !in_cycle && d.kind == HandlerKind::period && d.period && d.period->catchup)
        kick_timer();  // catchup: the next missed tick, if any, now that this one ran
    if (w && w->eos_finish) eos_block_done(b, w->ok, w->error);
    else if (w && w->tree_eos_halt) tree_halt_done(b);
    else if (eos_may_move(b)) eos_eval_at({&b});  // a handler may be done now; before finished_one, like the claims
    if (eos_check && !(w && w->eos_finish)) eos_check_now("a handler finished", &b, 1);
    flux.end();
    // After the claims, so the box never looks quiescent in between: the first of them has this one's place
    if (claims.place) finished_one();
}

// Hands a cross-box output to the ROS boundary, on this worker, after the handler returned. False: it is not one
bool Container::Core::send_remote(const BlockRt& b, std::size_t j, const AnyMsg& msg) {
    const auto& r = b.remote[j];
    if (!r || !egress) return false;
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
    return true;
}

// Publishes to a ROS output on the delivering thread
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
void Container::Core::emit_source(BlockRt& b, std::size_t j, AnyMsg msg) {
    record_output(b, j, msg);
    send_remote(b, j, msg);
    deliver_and_post(b.targets[j], std::move(msg));
}

void Container::Core::record_output(BlockRt& b, std::size_t j, const AnyMsg& msg) {
    auto& o = b.out[j];
    b.alone ? o.sent.add_alone() : o.sent.add();
    if (TapRt* t = o.tap.load(std::memory_order_acquire)) tap(*t, msg);
    if (replay_lossless) return;  // data age means nothing while a lossless replay waits for the box
    if (b.desc->kind == BlockKind::fs_plugin) return;  // a parameter or a file is not sensor data: no age
    const std::int64_t age = clock->now().ns - msg.stamp.ns;
    if (age < 0) o.stamp_in_future.add();
    else b.alone ? o.age.record_alone(age) : o.age.record(age);
}

// The box priority on the calling thread; configure checked that it applies, so a failure here is reported
void Container::Core::apply_box_priority(const std::string& thread) {
    if (!box.priority.set()) return;
    if (auto why = apply_priority(box.priority); !why.empty())
        emit(Severity::error, "box '" + box_name + "': " + thread + " thread: " + why);
}

}  // namespace fw
