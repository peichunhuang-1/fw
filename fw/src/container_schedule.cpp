// Container::Core: claiming a handler to run, taking and releasing its resources, SAFE_STOP and device writes, and
// executing it. Its methods in the sections "scheduling" and "shared resources", which container_core.hpp
// declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- scheduling ----

bool Container::Core::ready(const BlockRt& b, std::size_t h) {
    for (const auto& u : b.h[h].d->uses)
        if (!u.optional && !b.in[u.input].latest) return false;
    return true;
}

std::vector<std::int64_t> Container::Core::busy_now(const BlockRt& b, SteadyTime now) {
    std::vector<std::int64_t> v = b.busy_ns;
    if (b.running > 0 && b.running_h >= 0) v[static_cast<std::size_t>(b.running_h)] += ns(now - b.run_start);
    return v;
}

void Container::Core::mark_runnable(BlockRt& b, std::size_t h, SteadyTime now) {
    for (std::size_t p : b.h[h].d->trigger_ports) {
        if (b.in[p].trigger == Trigger::sync) continue;  // their items are not data to run; the groups are
        for (auto& it : b.in[p].items)
            if (!it.runnable_since) {
                it.runnable_since = now;
                if (b.in[p].track) it.busy_snapshot = busy_now(b, now);
            }
    }
    if (b.sync) {
        const bool track = b.in[b.sync->ports[0]].track;
        auto mark = [&](std::deque<SyncGroup>& q) {
            for (auto& g : q)
                if (!g.it.runnable_since) {
                    g.it.runnable_since = now;
                    if (track) g.it.busy_snapshot = busy_now(b, now);
                }
        };
        if (h == b.sync->handler) mark(b.sync->ready);
        else if (b.sync->timeout_handler == h) mark(b.sync->timed);
    }
    if (b.h[h].tick_pending && !b.h[h].tick_runnable) b.h[h].tick_runnable = now;
}

// Removes queued requests whose call already ended (the caller timed out): the provider never sees them,
// and they do not take room from live requests. Caller holds b.mu.
void Container::Core::purge_expired(InputRt& in) {
    if (in.kind != InputRt::Kind::request) return;
    const auto n = in.items.size();
    in.items.erase(
        std::remove_if(in.items.begin(), in.items.end(),
                       [](const Item& it) {
                           return static_cast<const detail::RequestAny*>(it.msg.data.get())->record->state.load() ==
                                  detail::CallRecord::State::done;
                       }),
        in.items.end());
    in.expired.add(n - in.items.size());
}

std::optional<Work> Container::Core::claim(BlockRt& b) {
    std::optional<Work> w;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        w = claim_inner(b);
    }
    drain_wakes();  // resources whose waiters may go on now
    return w;
}

// b.mu held: an actuator has data on an emergency port. In a group it is not kept for the next cycle: claim takes it
// first, wherever it is claimed
bool Container::Core::emergency_queued(const BlockRt& b) {
    for (std::size_t i = 0; i < b.n_in; ++i)
        if (!b.in[i].items.empty() && b.in[i].handler >= 0 &&
            b.h[static_cast<std::size_t>(b.in[i].handler)].d->emergency)
            return true;
    return false;
}

// The group whose thread this is, null elsewhere
GroupRt*& Container::Core::current_group() {
    static thread_local GroupRt* g = nullptr;
    return g;
}

// b.mu held
std::optional<Work> Container::Core::claim_inner(BlockRt& b) {
    // A group's member runs on its group's thread only, in the cycle's order; it keeps its place in a resource's
    // queue (the group waits there). Its pending SAFE_STOP and its emergency data run wherever claimed
    if (b.group && current_group() != b.group && !(b.actuator && (b.actuator->pending || emergency_queued(b))))
        return std::nullopt;
    // restart before has_handlers: a restart changes the instance without mu, while restart says so. An
    // actuator's SAFE_STOP does not wait for a restart's backoff: the old instance stops its hardware
    const bool stop_in_backoff = b.actuator && b.actuator->pending && b.restart == BlockRt::Restart::backoff;
    if (!dispatch || (b.restart != BlockRt::Restart::none && !stop_in_backoff) || !b.has_handlers() || b.finishing ||
        b.ended || (b.bt && b.bt->ending)) {
        leave_queue(b);  // it cannot run now: it gives up its place, so no one waits behind it
        return std::nullopt;
    }
    if (!b.reentrant && b.running > 0) return std::nullopt;
    for (;;) {
        b.lock_wait = false;
        if (auto w = claim_locked(b)) return w;
        if (!b.retry_claim) {
            if (!b.lock_wait) leave_queue(b);  // nothing to run: no reason to wait for a resource
            return std::nullopt;
        }
    }
}

// ---- shared resources ----

void Container::Core::wake_later(ResourceRt* r) {
    std::lock_guard<std::mutex> lk(wake_mu);
    if (std::find(to_wake.begin(), to_wake.end(), r) == to_wake.end()) to_wake.push_back(r);
}

// Without block locks: the waiters of each resource to wake try again, in queue order
void Container::Core::drain_wakes() {
    static thread_local bool draining = false;  // claims made here add to the list; this loop takes them
    if (draining) return;
    draining = true;
    for (;;) {
        ResourceRt* r = nullptr;
        {
            std::lock_guard<std::mutex> lk(wake_mu);
            if (to_wake.empty()) break;
            r = to_wake.front();
            to_wake.erase(to_wake.begin());
        }
        std::vector<BlockRt*> waiters;
        {
            std::lock_guard<std::mutex> lk(r->mu);
            for (const auto& q : r->queue) waiters.push_back(q.b);
        }
        for (BlockRt* wb : waiters) {  // null: a resource tap's sample, which polls (resource_read)
            if (!wb) continue;
            if (wb->group) {  // its group's thread waits for it, and claims it itself
                wb->group->wake();
                continue;
            }
            if (auto w = claim(*wb)) post(std::move(*w));
        }
    }
    draining = false;
}

// b.mu held: b no longer waits for a resource
void Container::Core::leave_queue(BlockRt& b) {
    ResourceRt* r = b.waiting_on;
    if (!r) return;
    b.waiting_on = nullptr;
    {
        std::lock_guard<std::mutex> lk(r->mu);
        r->queue.erase(std::remove_if(r->queue.begin(), r->queue.end(), [&](const auto& q) { return q.b == &b; }),
                       r->queue.end());
    }
    wake_later(r);  // who waited behind it may go on
}

// b.mu held. Takes every resource handler h uses, or none: their locks are looked at together, in a fixed
// order, so no one ever sees a lock held for a moment and given back. A block takes a lock only when no one
// waits ahead of it (a reader: when only readers do), so the wait list is FIFO. False: b waits in the queue of
// the first one it could not take.
bool Container::Core::take_resources(BlockRt& b, std::size_t h, Work& w) {
    const auto& ports = b.h[h].d->resources;
    w.res.assign(b.res.size(), nullptr);
    if (ports.empty()) return true;
    std::vector<ResourceRt*> rs;
    for (auto k : ports)
        if (b.res[k] && !b.res[k]->file && std::find(rs.begin(), rs.end(), b.res[k]) == rs.end())
            rs.push_back(b.res[k]);
    std::sort(rs.begin(), rs.end());
    std::vector<std::unique_lock<std::mutex>> held;
    for (auto* r : rs) held.emplace_back(r->mu);
    auto ahead_ok = [&](ResourceRt* r, bool write) {
        for (const auto& q : r->queue) {
            if (q.b == &b) return true;
            if (write || q.write) return false;
        }
        return true;
    };
    auto erase_me = [&](ResourceRt* r) {
        r->queue.erase(std::remove_if(r->queue.begin(), r->queue.end(), [&](const auto& q) { return q.b == &b; }),
                       r->queue.end());
    };
    ResourceRt* busy = nullptr;
    bool busy_write = false;
    for (auto k : ports) {
        ResourceRt* r = b.res[k];
        const auto& pd = b.desc->resources[k];
        if (!r || pd.nonblocking || r->file) continue;  // NONBLOCKING never waits (below); a fw::File takes no lock
        if (r->versioned && !pd.write) continue;        // nor does a versioned read: it takes the published version
        const bool free = pd.write ? (!r->writer && r->readers == 0) : !r->writer;
        if (!free || !ahead_ok(r, pd.write)) {
            busy = r;
            busy_write = pd.write;
            break;
        }
    }
    ResourceRt* old = b.waiting_on;
    const bool old_held = std::find(rs.begin(), rs.end(), old) != rs.end();
    if (busy) {
        if (old && old != busy && old_held) erase_me(old);
        if (std::none_of(busy->queue.begin(), busy->queue.end(), [&](const auto& q) { return q.b == &b; })) {
            busy->queue.push_back({&b, busy_write});
            b.wait_since = Steady::now();
        }
        b.waiting_on = busy;
        held.clear();
        if (old && old != busy) {
            if (!old_held) {
                std::lock_guard<std::mutex> lk(old->mu);
                erase_me(old);
            }
            wake_later(old);
        }
        return false;
    }
    const SteadyTime now = Steady::now();
    for (auto k : ports) {
        ResourceRt* r = b.res[k];
        if (!r) continue;
        if (r->file) {  // no lock: one read_write user is a load-time check
            w.res[k] = r->value.get();
            continue;
        }
        const auto& pd = b.desc->resources[k];
        if (r->versioned && !pd.write) {  // pins the published version for the whole call
            r->reads.add();
            w.locks.push_back({r, false, r->value});
            w.res[k] = r->value.get();
            continue;
        }
        if (pd.nonblocking) {
            if (r->writer || !ahead_ok(r, false)) continue;  // a writer has it or waits: the handler gets none
            ++r->readers;
            r->reads.add();
            w.locks.push_back({r, false, nullptr});
        } else {
            std::shared_ptr<void> copy;
            // A behavior block's versioned write: the writer's place for the whole tick; each leaf writing
            // takes its own copy and publishes it when it returns
            const bool per_leaf = pd.write && r->versioned && b.bt;
            if (pd.write) {
                r->writer = true;
                r->writes.add();
                if (r->versioned && !per_leaf) copy = r->cow->copy(r->value.get());  // O(1): its tiles are shared
            } else {
                ++r->readers;
                r->reads.add();
            }
            w.locks.push_back({r, pd.write, std::move(copy), per_leaf});
            if (old == r) r->wait.record(ns(now - b.wait_since));
            erase_me(r);
        }
        w.res[k] = w.locks.back().obj ? w.locks.back().obj.get() : r->value.get();
    }
    w.locked_at = now;
    b.waiting_on = nullptr;
    held.clear();
    if (old && !old_held) {  // it waited for another one (an earlier choice of handler)
        {
            std::lock_guard<std::mutex> lk(old->mu);
            erase_me(old);
        }
        wake_later(old);
    }
    return true;
}

// The handler returned: its locks go (before its outputs leave), each write sends the resource's version
// (`versions`: not for lifecycle callbacks, nor for work taken for nothing). A COW type's TileRefs end here; a
// versioned writer's copy is published when the handler succeeded (w.ok), otherwise it is dropped.
void Container::Core::release_resources(Work& w, bool versions) {
    if (w.locks.empty()) return;
    const SteadyTime now = Steady::now();
    std::vector<std::pair<ResourceRt*, std::uint64_t>> written;
    for (auto& l : w.locks) {
        ResourceRt* r = l.r;
        bool publish = false;
        if (l.write && r->cow && !l.per_leaf) {
            r->cow->freeze(l.obj ? l.obj.get() : r->value.get());
            if (l.obj && w.ok) {
                r->cow->bind(l.obj.get(), r->account);  // tiles assigned in from elsewhere count here now
                publish = true;
            }
        }
        std::shared_ptr<void> old;  // the version it replaces goes outside the lock
        {
            std::lock_guard<std::mutex> lk(r->mu);
            if (l.write) {
                r->writer = false;
                if (publish) {
                    old = std::move(r->value);
                    r->value = std::move(l.obj);
                }
                if (publish || !r->versioned) {
                    ++r->changes;
                    r->change_stamp = versions ? w.stamp : Time{0};
                }
                if (versions && (publish || !r->versioned)) written.push_back({r, ++r->version});
            } else if (!r->versioned) {
                --r->readers;
            }
            if (!r->queue.empty()) wake_later(r);
        }
        r->hold.record(ns(now - w.locked_at));
    }
    w.locks.clear();
    for (auto& [r, v] : written)
        if (r->node && dispatch)
            emit_source(*r->node, 0,
                        AnyMsg{type_id<ResourceVersion>(), w.stamp, nullptr,
                               std::make_shared<ResourceVersion>(ResourceVersion{v})});
    drain_wakes();
}

// ON_EOS and a restart's lifecycle callbacks (outside the claim): wait for the resources in turn. A claim holds
// its resources from the moment it is made, while its work may still wait for a worker: a worker that sleeps
// here has a stand-in, or with every worker here (always, with one) that work would never run.
void Container::Core::take_resources_waiting(BlockRt& b, std::size_t h, Work& w) {
    if (b.h[h].d->resources.empty()) {
        w.res.assign(b.res.size(), nullptr);
        return;
    }
    std::shared_ptr<WorkerPool::StandIn> stand_in;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (take_resources(b, h, w)) return;
        }
        drain_wakes();
        if (!stand_in) stand_in = WorkerPool::stand_in();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

std::optional<Work> Container::Core::claim_locked(BlockRt& b) {
    b.retry_claim = false;
    for (auto& in : b.in) purge_expired(in);
    if (b.actuator && b.actuator->pending) return claim_safe_stop(b);  // before any command
    constexpr std::uint64_t none = ~std::uint64_t{0};
    std::uint64_t best = none;
    std::optional<std::size_t> best_port;
    constexpr std::size_t none_tick = ~std::size_t{0};
    std::size_t best_tick = none_tick;  // a plain index: GCC 11 cannot follow an optional through the branches below
    bool best_emergency = false;        // an actuator's emergency ports go before its commands
    // A group's member claimed outside its group's thread: its emergency data only (claim_inner)
    const bool emergency_only = b.group && current_group() != b.group;
    for (std::size_t i = 0; i < b.in.size(); ++i) {
        auto& in = b.in[i];
        if (in.trigger == Trigger::latest || in.trigger == Trigger::sync || in.items.empty()) continue;
        if (!ready(b, static_cast<std::size_t>(in.handler))) continue;
        const bool emergency = b.actuator && b.h[static_cast<std::size_t>(in.handler)].d->emergency;
        if (emergency_only && !emergency) continue;
        if (best_emergency && !emergency) continue;
        if ((emergency && !best_emergency) || in.items.front().seq < best) {
            best = in.items.front().seq;
            best_port = i;
            best_tick = none_tick;
            best_emergency = emergency;
        }
    }
    for (std::size_t k = 0; k < b.h.size(); ++k) {
        const auto& hr = b.h[k];
        if (!hr.tick_pending || !ready(b, k)) continue;
        if (b.bt && k == b.bt->fw_h && !sources_on) continue;  // no framework tick once the sources stop
        if (hr.tick_seq < best) {
            best = hr.tick_seq;
            best_tick = k;
            best_port.reset();
        }
    }
    std::deque<SyncGroup>* best_group = nullptr;
    std::size_t group_h = 0;
    if (b.sync) {
        auto consider = [&](std::deque<SyncGroup>& q, std::size_t h) {
            if (q.empty() || !ready(b, h) || q.front().it.seq >= best) return;
            best = q.front().it.seq;
            best_group = &q;
            group_h = h;
            best_port.reset();
            best_tick = none_tick;
        };
        consider(b.sync->ready, b.sync->handler);
        if (b.sync->timeout_handler) consider(b.sync->timed, *b.sync->timeout_handler);
    }
    if (best == none) return std::nullopt;

    const SteadyTime now = Steady::now();
    Work w;
    w.b = &b;
    // Its resources first: when one is busy, the work stays where it is and the block waits in that
    // resource's queue (the worker does other work)
    if (!take_resources(b,
                        best_group  ? group_h
                        : best_port ? static_cast<std::size_t>(b.in[*best_port].handler)
                                    : best_tick,
                        w)) {
        b.lock_wait = true;
        return std::nullopt;
    }
    if (best_group) {
        SyncGroup g = std::move(best_group->front());
        best_group->pop_front();
        w.h = group_h;
        w.stamp = g.stamp;
        w.group = std::move(g.msgs);
        auto& in = b.in[b.sync->ports[0]];  // a group's waits are kept on its first port
        if (g.it.runnable_since) {
            in.wait.record(ns(now - *g.it.runnable_since));
            if (*g.it.runnable_since > g.it.arrived) in.blocked.record(ns(*g.it.runnable_since - g.it.arrived));
        }
        if (in.track && g.it.runnable_since) {
            Sample s{now, ns(now - *g.it.runnable_since), busy_now(b, now)};
            for (std::size_t k = 0; k < s.busy_ns.size(); ++k)
                s.busy_ns[k] = k == w.h ? 0
                                        : s.busy_ns[k] - (k < g.it.busy_snapshot.size() ? g.it.busy_snapshot[k] : 0);
            in.samples.push_back(std::move(s));
            in.records = in.samples.size();
        }
    } else if (best_port) {
        auto& in = b.in[*best_port];
        Item it = std::move(in.items.front());
        in.items.pop_front();
        w.h = static_cast<std::size_t>(in.handler);
        w.port = best_port;
        w.stamp = it.msg.stamp;
        w.trig = std::move(it.msg);
        if (in.kind == InputRt::Kind::request) {
            // The provider takes the request: from now until it answers, the call is in progress and keeps
            // the box from being quiescent. A request still blocked in the queue is blocked data.
            auto& rec = static_cast<const detail::RequestAny*>(w.trig.data.get())->record;
            detail::CallRecord::State expected = detail::CallRecord::State::queued;
            if (!rec->state.compare_exchange_strong(expected, detail::CallRecord::State::held)) {
                // The call timed out after the purge above: skip it and pick again
                in.expired.add();
                b.retry_claim = true;
                w.ok = false;
                release_resources(w, false);  // taken for nothing
                return std::nullopt;
            }
            ++b.held[*best_port - b.n_in - b.calls.size()];  // the provider's EOS waits for it
            outstanding.fetch_add(1);
        }
        if (it.runnable_since) {
            in.wait.record(ns(now - *it.runnable_since));
            if (*it.runnable_since > it.arrived) in.blocked.record(ns(*it.runnable_since - it.arrived));
        }
        if (in.track && it.runnable_since) {
            Sample s{now, ns(now - *it.runnable_since), busy_now(b, now)};
            for (std::size_t k = 0; k < s.busy_ns.size(); ++k)
                s.busy_ns[k] = k == w.h ? 0 : s.busy_ns[k] - (k < it.busy_snapshot.size() ? it.busy_snapshot[k] : 0);
            in.samples.push_back(std::move(s));
            in.records = in.samples.size();
        }
    } else {
        const std::size_t k = best_tick;  // best != none: neither a group nor a port, so a tick
        auto& hr = b.h[k];
        hr.tick_pending = false;
        hr.tick_runnable.reset();
        w.h = k;
        w.stamp = hr.tick_stamp;
    }
    if (b.bt) {  // any tick meets a pending framework tick
        auto& f = b.h[b.bt->fw_h];
        f.tick_pending = false;
        f.tick_runnable.reset();
    }
    w.latest.resize(b.in.size());
    for (const auto& u : b.h[w.h].d->uses)
        if (b.in[u.input].latest) w.latest[u.input] = b.in[u.input].latest;
    ++b.running;
    ++b.h_running[w.h];
    b.running_h = static_cast<int>(w.h);
    b.run_start = now;
    outstanding.fetch_add(1);
    return w;
}

// b.mu held: an actuator's pending SAFE_STOP, with the resources it USES
std::optional<Work> Container::Core::claim_safe_stop(BlockRt& b) {
    Work w;
    w.b = &b;
    const std::size_t k = b.actuator->safe_stop;
    if (!take_resources(b, k, w)) {
        b.lock_wait = true;
        return std::nullopt;
    }
    w.h = k;
    w.stop = *b.actuator->pending;
    b.actuator->pending.reset();
    w.stamp = stop_stamp(b, clock->now());
    w.latest.resize(b.in.size());
    for (const auto& u : b.h[k].d->uses)
        if (b.in[u.input].latest) w.latest[u.input] = b.in[u.input].latest;
    ++b.running;
    ++b.h_running[k];
    b.running_h = static_cast<int>(k);
    b.run_start = Steady::now();
    outstanding.fetch_add(1);
    return w;
}

// b.mu held: an actuator stops. SAFE_STOP is called once each time it goes from driving to stopped; an
// emergency stop is called unless it is latched already, and latches. False: nothing new to run.
bool Container::Core::want_safe_stop(BlockRt& b, StopReason why) {
    auto& e = *b.actuator;
    if (why == StopReason::emergency) {
        if (e.latched) return false;
        e.latched = true;
    } else if (e.stopped) {
        return false;
    }
    e.stopped = true;
    if (!e.pending || why == StopReason::emergency) e.pending = why;
    return true;
}

// b.mu held: the stamp of an actuator's SAFE_STOP: the ROS time, but not before the last command
// it handled since activate
Time Container::Core::stop_stamp(const BlockRt& b, Time now) { return Time{std::max(now.ns, b.actuator->last_ns)}; }

// b.mu not held, b not claimed by the caller: its SAFE_STOP runs as soon as the block is free
void Container::Core::post_safe_stop(BlockRt& b, StopReason why) {
    {
        std::lock_guard<std::mutex> lk(b.mu);
        if (!want_safe_stop(b, why)) return;
    }
    if (auto w = claim(b)) post(std::move(*w));
}

// A handler called on this thread, outside the scheduler, by who holds the block: a transition's, a restart's,
// SAFE_STOP. It has the latest ports it USES as they are now (guaranteed sources and DEFAULTs have a value; others are
// fw::Optional), and its resources, locked as usual, so that a versioned write is published and TileRefs end. The
// replies it makes are sent; inv.outputs are the caller's to send. versions: whether what it published is sent too
bool Container::Core::call_held(BlockRt& b, std::size_t k, Invocation& inv, bool versions, std::string& error) {
    inv.block = b.desc;
    inv.inputs.assign(b.desc->inputs.size(), nullptr);
    inv.outputs.resize(b.desc->outputs.size());
    std::vector<AnyMsg> used(b.desc->inputs.size());
    {
        std::lock_guard<std::mutex> lk(b.mu);
        for (const auto& u : b.h[k].d->uses)
            if (u.input < b.in.size() && b.in[u.input].latest) {
                used[u.input] = *b.in[u.input].latest;
                inv.inputs[u.input] = &used[u.input];
            }
    }
    Work locks;
    locks.b = &b;
    locks.stamp = inv.stamp;
    take_resources_waiting(b, k, locks);
    inv.resources = locks.res;
    inv.resources.resize(b.desc->resources.size(), nullptr);
    InvCtx ctx(*this, b, k, inv.stamp);
    locks.ok = call(b, k, inv, ctx, &error);
    release_resources(locks, versions);
    for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
    b.h[k].calls.add();
    inv.inputs.clear();  // they pointed to `used`
    return locks.ok;
}

// An actuator's SAFE_STOP now, on this thread, outside the scheduler: deactivate and a restart, which hold the
// block. A pending one runs with its own reason. Nothing when it stopped already. The stop values it emits
// are written to its devices before this returns.
void Container::Core::safe_stop_now(BlockRt& b, StopReason why) {
    std::optional<StopReason> r;
    Time stamp;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        auto& e = *b.actuator;
        if (!e.stopped || e.pending) r = e.pending ? *e.pending : why;
        e.stopped = true;
        e.pending.reset();
        stamp = stop_stamp(b, clock->now());
    }
    if (!r || !b.inst) return;
    Invocation inv;
    inv.stamp = stamp;
    inv.stop_reason = *r;
    std::string error;
    const bool done = call_held(b, b.actuator->safe_stop, inv, false, error);
    safe_stop_done(b, *r, done, error);
    if (!done) return;
    for (std::size_t j = 0; j < inv.outputs.size(); ++j) {  // no data flows now, except to its devices
        if (!inv.outputs[j]) continue;
        record_output(b, j, *inv.outputs[j]);
        for (const auto& ref : b.targets[j])
            if (blocks[ref.block]->dev) deliver(ref, *inv.outputs[j]);
    }
}

// A device's write: its ON handler for this input, on the sender's thread, when the device is free (its calls
// never overlap). Not while it is not opened (a replay or job): counted. A write that throws stops its actuators
// (SAFE_STOP(error)); one that throws while they are stopped means the hardware may not have stopped.
void Container::Core::device_write(BlockRt& t, std::size_t port, const AnyMsg& msg) {
    DeviceRt& dv = *t.dev;
    t.in[port].received.add();
    if (!dv.drive) {
        dv.suppressed.add();
        return;
    }
    const int h = t.in[port].handler;
    if (h < 0) return;
    const std::size_t k = static_cast<std::size_t>(h);
    Invocation inv;
    inv.block = t.desc;
    inv.stamp = msg.stamp;
    inv.inputs.assign(t.desc->inputs.size(), nullptr);
    inv.outputs.resize(t.desc->outputs.size());
    AnyMsg value = msg;
    std::vector<AnyMsg> used(t.desc->inputs.size());
    {
        std::unique_lock<std::mutex> lk(t.mu);
        while (t.running > 0) {  // its read, or another write
            lk.unlock();
            std::this_thread::sleep_for(std::chrono::microseconds(50));
            lk.lock();
        }
        if (!t.inst || t.restart != BlockRt::Restart::none) {  // no instance: its restart failed, or it restarts
            dv.write_errors.add();
            return;
        }
        ++t.running;
        t.running_h = h;
        t.run_start = Steady::now();
        for (const auto& u : t.h[k].d->uses)
            if (u.input < t.in.size() && t.in[u.input].latest) {
                used[u.input] = *t.in[u.input].latest;
                inv.inputs[u.input] = &used[u.input];
            }
    }
    inv.inputs[port] = &value;
    InvCtx ctx(*this, t, k, inv.stamp);
    std::string err;
    const SteadyTime t0 = Steady::now();
    const bool ok = call(t, k, inv, ctx, &err);
    const SteadyTime t1 = Steady::now();
    bool read_due = false;
    {
        std::lock_guard<std::mutex> lk(t.mu);
        --t.running;
        if (t.running == 0) t.running_h = -1;
        auto& hr = t.h[k];
        hr.calls.add();
        hr.exec_total_ns.add(static_cast<std::uint64_t>(ns(t1 - t0)));
        hr.exec_max_ns.update(ns(t1 - t0));
        read_due = t.group && !t.h.empty() && t.h[0].tick_pending;  // its group waits for it (run_cycle)
    }
    (ok ? dv.writes : dv.write_errors).add();
    if (read_due) wake_group_of(t);
    if (ok) return;
    note_exception(t, k, err);
    for (BlockRt* a : dv.writers[port]) {
        if (!a->actuator) continue;
        bool stopped;
        {
            std::lock_guard<std::mutex> lk(a->mu);
            stopped = a->actuator->stopped && !a->actuator->pending;
        }
        if (stopped)
            set_health(*a, HealthSource::actuator, Health::error,
                       "device '" + t.name + "' could not write its stop value ('" + t.in[port].name +
                           "' threw: " + err + "); the hardware may not have stopped");
        else post_safe_stop(*a, StopReason::error);
    }
}

void Container::Core::wake_group_of(BlockRt& t) {
    if (!t.group) return;
    {
        std::lock_guard<std::mutex> lk(t.group->mu);
        ++t.group->wakes;
    }
    t.group->cv.notify_all();
}

void Container::Core::safe_stop_done(BlockRt& b, StopReason why, bool ok, const std::string& error) {
    b.actuator->safe_stops[static_cast<std::size_t>(why)].add();
    if (!ok)  // a stop that failed is never quiet
        set_health(
            b, HealthSource::actuator, Health::error,
            std::string("SAFE_STOP (") + to_string(why) + ") threw: " + error + "; the hardware may not have stopped");
}

// Without idle_mu: a waiter that misses this notify sees the count on its next short wait (wait_counter_zero)
void Container::Core::finished_one() {
    if (outstanding.fetch_sub(1) == 1) {
        idle_cv.notify_all();
        changed();  // settled (wait_for_change)
        if (eos_check) eos_check_now("the box turned idle", nullptr, 0);
        // Nothing is expected to be due here: every change is followed by its own evaluation. Should one ever be
        // missed, the end comes late instead of never (FW_EOS_CHECK aborts on it above)
        if (eos_any && !eos_complete) eos_eval();
        if (eos_quiescence) post_eos_quiescent();  // a block's EOS waits for this
    }
}

// Single call point for every handler: exceptions are caught here.
bool Container::Core::call(BlockRt& b, std::size_t h, Invocation& inv, InvCtx& ctx, std::string* error) {
    struct Current {
        explicit Current(InvCtx* c) { current = c; }
        ~Current() { current = nullptr; }
    } scope(&ctx);
    inv.ctx = &ctx;
    std::string what;
    try {
        if (b.plugin) {  // a write handler: on its writer thread, never during the plugin's other callbacks
            PluginCtx pctx(shared_from_this(), &b);
            inv.plugin_ctx = &pctx;
            std::lock_guard<std::mutex> pl(b.plugin_mu);
            b.plugin->invoke(h, inv);
        } else {
            b.inst->invoke(h, inv);
        }
        return true;
    } catch (const std::exception& e) { what = e.what(); } catch (...) {
        what = "a non-standard exception";
    }
    emit(Severity::error, "block '" + b.name + "' handler '" + b.h[h].d->name + "' threw: " + what);
    b.h[h].exceptions.add();
    if (error) *error = what;
    return false;
}

std::vector<std::optional<AnyMsg>> Container::Core::execute(Work& w) {
    BlockRt& b = *w.b;
    if (b.bt && w.snapshot_tree) {  // the statistics asked while the tree was idle
        tree_taps(b, clock->now(), false);
        if (b.bt->want_snapshot.exchange(false)) tree_snapshot(b);
        std::lock_guard<std::mutex> lk(b.mu);
        if (b.running == 1) b.running_h = -1;
        return {};
    }
    if (b.bt) {  // a tick of a behavior block's tree: its outputs left as its leaves returned
        const SteadyTime t0 = Steady::now();
        tree_run(w);
        const SteadyTime t1 = Steady::now();
        std::lock_guard<std::mutex> lk(b.mu);
        auto& hr = b.h[w.h];
        hr.calls.add();
        hr.exec_total_ns.add(static_cast<std::uint64_t>(ns(t1 - t0)));
        hr.exec_max_ns.update(ns(t1 - t0));
        b.busy_ns[w.h] += ns(t1 - b.run_start);
        if (b.running == 1) b.running_h = -1;
        return {};
    }
    Invocation inv;
    inv.block = b.desc;
    inv.stamp = w.stamp;
    inv.inputs.assign(b.desc->inputs.size(), nullptr);
    inv.outputs.resize(b.desc->outputs.size());
    for (std::size_t k = 0; k < w.group.size(); ++k)
        if (w.group[k]) inv.inputs[b.sync->ports[k]] = &w.group[k];
    if (w.port && *w.port < b.n_in) inv.inputs[*w.port] = &w.trig;
    else if (w.port) inv.trigger = &w.trig;  // a reply or a request
    for (std::size_t i = 0; i < b.n_in; ++i)
        if (w.latest[i]) inv.inputs[i] = &*w.latest[i];
    inv.resources = w.res;
    inv.resources.resize(b.desc->resources.size(), nullptr);
    const bool emergency = b.h[w.h].d->emergency;
    if (b.actuator && w.stop) {
        inv.stop_reason = *w.stop;
    } else if (b.actuator && b.h[w.h].d->kind == HandlerKind::data) {  // a command, or an emergency port
        bool skip = false, resumed = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.actuator->latched) {
                skip = true;
                if (!emergency) b.actuator->latched_commands.add();
                if (b.running == 1) b.running_h = -1;
            } else if (!emergency && b.actuator->stopped && !b.actuator->pending) {
                b.actuator->stopped = false;  // a command after a stop: it drives again
                resumed = true;
            }
            if (!skip) b.actuator->last_ns = std::max(b.actuator->last_ns, w.stamp.ns);
        }
        if (skip) return {};  // not handed to the handler: nothing to send either way
        if (resumed) {
            set_health(b, HealthSource::actuator, Health::ok, {});
            kick_timer();  // its watchdog counts again
        }
    }

    InvCtx ctx(*this, b, w.h, w.stamp);
    const SteadyTime t0 = Steady::now();
    std::string error;
    const bool ok = call(b, w.h, inv, ctx, &error);
    const SteadyTime t1 = Steady::now();
    if (!ok) note_exception(b, w.h, error);  // degraded; not an error by itself
    w.ok = ok;
    if (!ok) w.error = error;
    w.sample_eos = inv.eos && b.desc->kind == BlockKind::device;  // its outputs of this call are sent first
    if (b.dev && w.h == 0 && b.desc->device_reads()) (ok ? b.dev->reads : b.dev->read_errors).add();
    if (b.actuator && w.stop) {
        safe_stop_done(b, *w.stop, ok, error);
    } else if (b.actuator && b.h[w.h].d->kind == HandlerKind::data) {
        // The block is still claimed: what is wanted here runs right after it (claim takes it first)
        std::lock_guard<std::mutex> lk(b.mu);
        if (!ok) want_safe_stop(b, StopReason::error);
        else if (emergency && inv.stop) want_safe_stop(b, StopReason::emergency);
    }
    if (b.actuator && emergency && ok && inv.stop)
        set_health(b, HealthSource::actuator, Health::error,
                   "emergency stop on '" + b.in[b.h[w.h].d->trigger_ports[0]].name +
                       "': commands are not handled until the box is activated again");
    {
        std::lock_guard<std::mutex> lk(b.mu);
        auto& hr = b.h[w.h];
        hr.calls.add();
        hr.exec_total_ns.add(static_cast<std::uint64_t>(ns(t1 - t0)));
        hr.exec_max_ns.update(ns(t1 - t0));
        if (b.writer) b.write_time.record(ns(t1 - t0));
        // The block stays claimed (running) until its outputs are sent, see run(); only the busy time ends here
        if (!b.reentrant) b.busy_ns[w.h] += ns(t1 - b.run_start);
        if (b.running == 1) b.running_h = -1;
    }
    // Calls and replies leave after the handler returned. Calls of a failed execution are not sent
    // (like its outputs); replies are, since every call must get exactly one.
    if (ok)
        for (auto& pc : ctx.calls) send_call(b, pc.port, std::move(pc.request));
    for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
    if (!ok) return {};  // the execution is skipped: nothing is sent
    return std::move(inv.outputs);
}

}  // namespace fw
