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

// b.mu held: for how long the block has run handler h so far
std::int64_t Container::Core::busy_for(const BlockRt& b, std::size_t h, SteadyTime now) {
    return b.busy_ns[h] + (b.running > 0 && b.running_h == static_cast<int>(h) ? ns(now - b.run_start) : 0);
}

// b.mu held: from now on an item only waits for its turn
void Container::Core::start_waiting(const BlockRt& b, const InputRt& in, Item& it, SteadyTime now) {
    it.runnable_since = now;
    if (!in.track) return;
    it.busy.clear();
    for (std::size_t k = 0; k < b.h.size(); ++k) it.busy.push_back(busy_for(b, k, now));
}

// b.mu held: an item goes to handler h: how long it waited and, for blocking detection, which other handlers ran
// meanwhile
void Container::Core::note_wait(const BlockRt& b, InputRt& in, std::size_t h, const Item& it, SteadyTime now) {
    if (!it.runnable_since) return;
    // The time its last event was taken may be a moment before another thread's delivery: no time at all then
    const std::int64_t waited = std::max<std::int64_t>(ns(now - *it.runnable_since), 0);
    in.wait.record_alone(waited);
    if (*it.runnable_since > it.arrived) in.blocked.record_alone(ns(*it.runnable_since - it.arrived));
    if (!in.track) return;
    in.waits.push_back(waited);
    in.records = in.waits.size();
    in.others.resize(b.h.size());
    for (std::size_t k = 0; k < it.busy.size(); ++k)
        if (k != h) in.others[k] += std::max<std::int64_t>(busy_for(b, k, now) - it.busy[k], 0);
}

void Container::Core::mark_runnable(BlockRt& b, std::size_t h, SteadyTime now) {
    for (std::size_t p : b.h[h].d->trigger_ports) {
        if (b.in[p].trigger == Trigger::sync) continue;  // their items are not data to run; the groups are
        for (auto& it : b.in[p].items)
            if (!it.runnable_since) start_waiting(b, b.in[p], it, now);
    }
    if (auto* q = b.h[h].groups)
        for (auto& g : *q)
            if (!g.it.runnable_since) start_waiting(b, b.in[b.h[h].sync->ports[0]], g.it, now);
    if (b.h[h].tick_pending && !b.h[h].tick_runnable) b.h[h].tick_runnable = now;
}

// Removes queued requests whose call already ended (the caller timed out): the provider never sees them,
// and they do not take room from live requests. Caller holds b.mu.
void Container::Core::purge_expired(InputRt& in) {
    if (in.kind != InputRt::Kind::request || in.items.empty()) return;
    in.expired.add(in.items.remove_if([](const Item& it) {
        return static_cast<const detail::RequestAny*>(it.msg.data.get())->record->state.load() ==
               detail::CallRecord::State::done;
    }));
}

// b not locked by the caller
WorkPtr Container::Core::claim(BlockRt& b) {
    WorkPtr w;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        w = claim_inner(b, Steady::now());
        if (w) outstanding.fetch_add(1);
    }
    drain_wakes();  // resources whose waiters may go on now
    return w;
}

// b.mu held; the caller calls drain_wakes once it holds no lock
void Container::Core::claim_into(BlockRt& b, SteadyTime now, Claims& claims) {
    WorkPtr w = claim_inner(b, now);
    if (!w) return;
    if (!std::exchange(claims.place, false)) outstanding.fetch_add(1);
    claims.list.push_back({nullptr, std::move(w)});
}

// Every message of this run is delivered: the blocks that waited for that are claimed, each in its place
void Container::Core::claim_waiting(Claims& claims) {
    for (std::size_t i = 0; i < claims.list.size(); ++i) {
        auto& c = claims.list[i];
        if (!c.waits) continue;
        BlockRt& b = *std::exchange(c.waits, nullptr);
        std::lock_guard<std::mutex> lk(b.mu);
        c.w = claim_inner(b, Steady::now());
        if (c.w && !std::exchange(claims.place, false)) outstanding.fetch_add(1);
    }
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

// b.mu held: the next handler the block can run, with its data and its resources; null: none now. Not counted as
// unfinished work yet: the caller counts it before it gives the lock back
WorkPtr Container::Core::claim_inner(BlockRt& b, SteadyTime now) {
    // A group's member runs on its group's thread only, in the cycle's order; it keeps its place in a resource's
    // queue (the group waits there). Its pending SAFE_STOP and its emergency data run wherever claimed
    if (b.group && current_group() != b.group && !(b.actuator && (b.actuator->pending || emergency_queued(b))))
        return nullptr;
    // restart before has_handlers: a restart changes the instance without mu, while restart says so. An
    // actuator's SAFE_STOP does not wait for a restart's backoff: the old instance stops its hardware
    const bool stop_in_backoff = b.actuator && b.actuator->pending && b.restart == BlockRt::Restart::backoff;
    if (!dispatch || (b.restart != BlockRt::Restart::none && !stop_in_backoff) || !b.has_handlers() || b.finishing ||
        b.ended || (b.bt && b.bt->ending)) {
        leave_queue(b);  // it cannot run now: it gives up its place, so no one waits behind it
        return nullptr;
    }
    if (!b.reentrant && b.running > 0) return nullptr;
    for (;;) {
        b.lock_wait = false;
        if (auto w = claim_locked(b, now)) return w;
        if (!b.retry_claim) {
            if (!b.lock_wait) leave_queue(b);  // nothing to run: no reason to wait for a resource
            return nullptr;
        }
    }
}

// b.mu held: a work for handler h, with nothing in it yet
WorkPtr Container::Core::new_work(BlockRt& b, std::size_t h) {
    WorkPtr w;
    if (b.spare.empty()) {
        w = std::make_unique<Work>();
        w->b = &b;
    } else {
        w = std::move(b.spare.back());
        b.spare.pop_back();
    }
    w->h = h;
    return w;
}

// b.mu held: a work that holds the block without a claim: its ON_EOS, a tree's halt or snapshot. The caller counts it
WorkPtr Container::Core::hold(BlockRt& b, std::size_t h) {
    ++b.running;
    b.running_h = -1;
    b.run_start = Steady::now();
    return new_work(b, h);
}

// b.mu held: the latest values the handler USES, as they are now
void Container::Core::take_latest(const BlockRt& b, Work& w) {
    const auto& uses = b.h[w.h].d->uses;
    w.latest.resize(uses.size());
    for (std::size_t i = 0; i < uses.size(); ++i)
        if (uses[i].input < b.in.size()) w.latest[i] = b.in[uses[i].input].latest;
}

// ---- shared resources ----

void Container::Core::wake_later(ResourceRt* r) {
    std::lock_guard<std::mutex> lk(wake_mu);
    if (std::find(to_wake.begin(), to_wake.end(), r) == to_wake.end()) to_wake.push_back(r);
    any_to_wake = true;
}

// Without block locks: the waiters of each resource to wake try again, in queue order. Who called wake_later calls it
void Container::Core::drain_wakes() {
    if (!any_to_wake) return;
    static thread_local bool draining = false;  // claims made here add to the list; this loop takes them
    if (draining) return;
    draining = true;
    for (;;) {
        ResourceRt* r = nullptr;
        {
            std::lock_guard<std::mutex> lk(wake_mu);
            if (to_wake.empty()) {
                any_to_wake = false;
                break;
            }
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
            if (auto w = claim(*wb)) post(std::move(w));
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

// b.mu held. Takes every resource the work's handler uses, or none: their locks are looked at together, in a fixed
// order, so no one ever sees a lock held for a moment and given back. A block takes a lock only when no one
// waits ahead of it (a reader: when only readers do), so the wait list is FIFO. False: b waits in the queue of
// the first one it could not take.
bool Container::Core::take_resources(BlockRt& b, Work& w, SteadyTime now) {
    const auto& ports = b.h[w.h].d->resources;
    w.inv.resources.assign(b.res.size(), nullptr);
    if (ports.empty()) return true;
    struct AllLocked {
        const std::vector<ResourceRt*>& rs;
        explicit AllLocked(const std::vector<ResourceRt*>& r) : rs(r) {
            for (auto* x : rs) x->mu.lock();
        }
        ~AllLocked() {
            for (auto* x : rs) x->mu.unlock();
        }
        AllLocked(const AllLocked&) = delete;
        AllLocked& operator=(const AllLocked&) = delete;
    };
    const auto& locks = b.h[w.h].locks;
    std::optional<AllLocked> held;
    held.emplace(locks);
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
    const bool old_held = std::find(locks.begin(), locks.end(), old) != locks.end();
    if (busy) {
        if (old && old != busy && old_held) erase_me(old);
        if (std::none_of(busy->queue.begin(), busy->queue.end(), [&](const auto& q) { return q.b == &b; })) {
            busy->queue.push_back({&b, busy_write});
            b.wait_since = now;
        }
        b.waiting_on = busy;
        held.reset();
        if (old && old != busy) {
            if (!old_held) {
                std::lock_guard<std::mutex> lk(old->mu);
                erase_me(old);
            }
            wake_later(old);
        }
        return false;
    }
    for (auto k : ports) {
        ResourceRt* r = b.res[k];
        if (!r) continue;
        void*& at = w.inv.resources[k];
        if (r->file) {  // no lock: one read_write user is a load-time check
            at = r->value.get();
            continue;
        }
        const auto& pd = b.desc->resources[k];
        if (r->versioned && !pd.write) {  // pins the published version for the whole call
            r->reads.add();
            w.locks.push_back({r, false, r->value});
            at = r->value.get();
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
        at = w.locks.back().obj ? w.locks.back().obj.get() : r->value.get();
    }
    w.locked_at = now;
    b.waiting_on = nullptr;
    held.reset();
    if (old && !old_held) {  // it waited for another one (an earlier choice of handler)
        {
            std::lock_guard<std::mutex> lk(old->mu);
            erase_me(old);
        }
        wake_later(old);
    }
    return true;
}

// The work's locks go, and each write sends the resource's version (`versions`: not for lifecycle callbacks, nor for
// work taken for nothing). A COW type's TileRefs end here; a versioned writer's copy is published when the handler
// succeeded (w.ok), otherwise it is dropped. The caller calls drain_wakes once it holds no lock.
void Container::Core::give_back(Work& w, SteadyTime now, bool versions) {
    internal::Few<std::pair<ResourceRt*, std::uint64_t>, 4> written;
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
    for (std::size_t i = 0; i < written.size(); ++i) send_version(*written[i].first, written[i].second, w.stamp);
}

// The handler returned: its locks go before its outputs leave
void Container::Core::release_resources(Work& w, SteadyTime now, bool versions) {
    if (w.locks.empty()) return;
    give_back(w, now, versions);
    drain_wakes();
}

// A resource's version port. Mostly nothing is connected to it: then it only counts
void Container::Core::send_version(ResourceRt& r, std::uint64_t version, Time stamp) {
    if (!r.node || !dispatch) return;
    BlockRt& node = *r.node;
    AnyMsg m{type_id<ResourceVersion>(), stamp, nullptr, nullptr};
    if (!node.targets[0].empty() || node.remote[0] || node.out[0].tap.load(std::memory_order_acquire))
        m.data = std::make_shared<ResourceVersion>(ResourceVersion{version});
    emit_source(node, 0, std::move(m));
}

// ON_EOS and a restart's lifecycle callbacks (outside the claim): wait for the resources in turn. A claim holds
// its resources from the moment it is made, while its work may still wait for a worker: a worker that sleeps
// here has a stand-in, or with every worker here (always, with one) that work would never run.
void Container::Core::take_resources_waiting(BlockRt& b, Work& w) {
    if (b.h[w.h].d->resources.empty()) {
        w.inv.resources.assign(b.res.size(), nullptr);
        return;
    }
    std::shared_ptr<WorkerPool::StandIn> stand_in;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (take_resources(b, w, Steady::now())) return;
        }
        drain_wakes();
        if (!stand_in) stand_in = WorkerPool::stand_in();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// b.mu held: what came first of what the block can run: an item of a port, a tick, or a sync group
WorkPtr Container::Core::claim_locked(BlockRt& b, SteadyTime now) {
    b.retry_claim = false;
    for (auto& in : b.in) purge_expired(in);
    if (b.actuator && b.actuator->pending) return claim_safe_stop(b, now);  // before any command
    constexpr std::uint64_t none = ~std::uint64_t{0};
    constexpr std::size_t no_port = ~std::size_t{0};
    struct {
        std::uint64_t seq = none;
        std::size_t h = 0;
        std::size_t port = no_port;                  // an item of this port, or
        internal::Fifo<SyncGroup>* group = nullptr;  // a group; neither: a tick
        bool emergency = false;                      // an actuator's emergency ports go before its commands
    } best;
    // A group's member claimed outside its group's thread: its emergency data only (claim_inner)
    const bool emergency_only = b.group && current_group() != b.group;
    for (std::size_t i = 0; i < b.in.size(); ++i) {
        const auto& in = b.in[i];
        if (in.items.empty() || in.trigger == Trigger::latest || in.trigger == Trigger::sync) continue;
        const auto h = static_cast<std::size_t>(in.handler);
        if (!ready(b, h)) continue;
        const bool emergency = b.actuator && b.h[h].d->emergency;
        if ((emergency_only || best.emergency) && !emergency) continue;
        const std::uint64_t seq = in.items.front().seq;
        if ((emergency && !best.emergency) || seq < best.seq) best = {seq, h, i, nullptr, emergency};
    }
    for (std::size_t k = 0; k < b.h.size() && !emergency_only; ++k) {
        const auto& hr = b.h[k];
        if (!hr.tick_pending || hr.tick_seq >= best.seq || !ready(b, k)) continue;
        if (b.bt && k == b.bt->fw_h && !sources_on) continue;  // no framework tick once the sources stop
        best = {hr.tick_seq, k, no_port, nullptr, false};
    }
    if (!emergency_only)
        for (auto& s : b.syncs) {
            auto consider = [&](internal::Fifo<SyncGroup>& q, std::size_t h) {
                if (!q.empty() && q.front().it.seq < best.seq && ready(b, h))
                    best = {q.front().it.seq, h, no_port, &q, false};
            };
            consider(s->ready, s->handler);
            if (s->timeout_handler) consider(s->timed, *s->timeout_handler);
        }
    if (best.seq == none) return nullptr;

    WorkPtr w = new_work(b, best.h);
    // Its resources first: when one is busy, the work stays where it is and the block waits in that
    // resource's queue (the worker does other work)
    if (!take_resources(b, *w, now)) {
        b.lock_wait = true;
        b.spare.push_back(std::move(w));
        return nullptr;
    }
    if (best.group) {
        SyncGroup g = best.group->pop_front();
        w->stamp = g.stamp;
        w->group = std::move(g.msgs);
        note_wait(b, b.in[b.h[best.h].sync->ports[0]], best.h, g.it,
                  now);  // a group's waits are kept on its first port
    } else if (best.port != no_port) {
        auto& in = b.in[best.port];
        Item it = in.items.pop_front();
        w->port = best.port;
        w->stamp = it.msg.stamp;
        if (in.kind == InputRt::Kind::request) {
            // The provider takes the request: from now until it answers, the call is in progress and keeps
            // the box from being quiescent. A request still blocked in the queue is blocked data.
            auto& rec = static_cast<const detail::RequestAny*>(it.msg.data.get())->record;
            detail::CallRecord::State expected = detail::CallRecord::State::queued;
            if (!rec->state.compare_exchange_strong(expected, detail::CallRecord::State::held)) {
                // The call timed out after the purge above: skip it and pick again
                in.expired.add();
                b.retry_claim = true;
                w->ok = false;
                give_back(*w, now, false);  // taken for nothing
                w->clear();
                b.spare.push_back(std::move(w));
                return nullptr;
            }
            ++b.held[best.port - b.n_in - b.calls.size()];  // the provider's EOS waits for it
            outstanding.fetch_add(1);
        }
        note_wait(b, in, best.h, it, now);
        w->trig = std::move(it.msg);
    } else {
        auto& hr = b.h[best.h];
        hr.tick_pending = false;
        hr.tick_runnable.reset();
        w->stamp = hr.tick_stamp;
    }
    if (b.bt) {  // any tick meets a pending framework tick
        auto& f = b.h[b.bt->fw_h];
        f.tick_pending = false;
        f.tick_runnable.reset();
    }
    take_latest(b, *w);
    ++b.running;
    ++b.h_running[w->h];
    b.running_h = static_cast<int>(w->h);
    b.run_start = now;
    return w;
}

// b.mu held: an actuator's pending SAFE_STOP, with the resources it USES
WorkPtr Container::Core::claim_safe_stop(BlockRt& b, SteadyTime now) {
    WorkPtr w = new_work(b, b.actuator->safe_stop);
    if (!take_resources(b, *w, now)) {
        b.lock_wait = true;
        b.spare.push_back(std::move(w));
        return nullptr;
    }
    w->stop = *b.actuator->pending;
    b.actuator->pending.reset();
    w->stamp = stop_stamp(b, clock->now());
    take_latest(b, *w);
    ++b.running;
    ++b.h_running[w->h];
    b.running_h = static_cast<int>(w->h);
    b.run_start = now;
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
    if (auto w = claim(b)) post(std::move(w));
}

// A handler called on this thread, outside the scheduler, by who holds the block: a transition's, a restart's,
// SAFE_STOP. It has the latest ports it USES as they are now (guaranteed sources and DEFAULTs have a value; others are
// fw::Optional), and its resources, locked as usual, so that a versioned write is published and TileRefs end. The
// replies it makes are sent; w.inv.outputs are the caller's to send. versions: whether what it published is sent too.
// False: it threw (w.error)
bool Container::Core::call_held(BlockRt& b, Work& w, bool versions) {
    w.b = &b;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        take_latest(b, w);
    }
    take_resources_waiting(b, w);
    fill_invocation(w);
    InvCtx ctx(*this, b, w.h, w.stamp);
    w.ok = call(w, ctx);
    release_resources(w, Steady::now(), versions);
    for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
    b.h[w.h].calls.add_alone();
    return w.ok;
}

// An actuator's SAFE_STOP now, on this thread, outside the scheduler: deactivate and a restart, which hold the
// block. A pending one runs with its own reason. Nothing when it stopped already. The stop values it emits
// are written to its devices before this returns.
void Container::Core::safe_stop_now(BlockRt& b, StopReason why) {
    Work w;
    w.h = b.actuator->safe_stop;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        auto& e = *b.actuator;
        if (!e.stopped || e.pending) w.stop = e.pending ? *e.pending : why;
        e.stopped = true;
        e.pending.reset();
        w.stamp = stop_stamp(b, clock->now());
    }
    if (!w.stop || !b.inst) return;
    const bool done = call_held(b, w, false);
    safe_stop_done(b, *w.stop, done, w.error);
    if (!done) return;
    for (std::size_t j = 0; j < w.inv.outputs.size(); ++j) {  // no data flows now, except to its devices
        if (!w.inv.outputs[j]) continue;
        record_output(b, j, *w.inv.outputs[j]);
        for (const auto& to : b.targets[j]) {
            if (!to.b->dev) continue;
            if (to.here) {
                device_write(*to.b, to.port, *w.inv.outputs[j]);
            } else {
                std::unique_lock<std::mutex> lk(to.b->mu);
                take_in(*to.b, to.port, *w.inv.outputs[j], Steady::now(), lk);
            }
        }
    }
}

// A device's write: its ON handler for this input, on the sender's thread, when the device is free (its calls
// never overlap). Not while it is not opened (a replay or job): counted. A write that throws stops its actuators
// (SAFE_STOP(error)); one that throws while they are stopped means the hardware may not have stopped.
void Container::Core::device_write(BlockRt& t, std::size_t port, AnyMsg msg) {
    DeviceRt& dv = *t.dev;
    t.in[port].received.add();
    if (!dv.drive) {
        dv.suppressed.add();
        return;
    }
    if (t.in[port].handler < 0) return;
    const auto k = static_cast<std::size_t>(t.in[port].handler);
    WorkPtr w;
    {
        std::unique_lock<std::mutex> lk(t.mu);
        while (t.running > 0) dv.free.wait_for(lk, std::chrono::milliseconds(1));  // its read, or another write
        if (!t.inst || t.restart != BlockRt::Restart::none) {  // no instance: its restart failed, or it restarts
            dv.write_errors.add();
            return;
        }
        w = new_work(t, k);
        take_latest(t, *w);
        ++t.running;
        t.running_h = static_cast<int>(k);
        t.run_start = Steady::now();
    }
    w->stamp = msg.stamp;
    w->port = port;
    w->trig = std::move(msg);
    fill_invocation(*w);
    InvCtx ctx(*this, t, k, w->stamp);
    const SteadyTime t0 = Steady::now();
    const bool ok = call(*w, ctx);
    const SteadyTime t1 = Steady::now();
    const std::string err = std::move(w->error);
    w->clear();
    bool read_due = false;
    {
        std::lock_guard<std::mutex> lk(t.mu);
        --t.running;
        if (t.running == 0) t.running_h = -1;
        count_run(t, k, ns(t1 - t0));
        if (t.spare.size() < BlockRt::kSpareWorks) t.spare.push_back(std::move(w));
        read_due = t.group && !t.h.empty() && t.h[0].tick_pending;  // its group waits for it (run_cycle)
    }
    dv.free.notify_one();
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

// What the handler gets: pointers to what the work holds
void Container::Core::fill_invocation(Work& w) {
    const BlockRt& b = *w.b;
    Invocation& inv = w.inv;
    inv.block = b.desc;
    inv.stamp = w.stamp;
    inv.inputs.assign(b.desc->inputs.size(), nullptr);
    inv.outputs.resize(b.desc->outputs.size());
    for (std::size_t k = 0; k < w.group.size(); ++k)
        if (w.group[k]) inv.inputs[b.h[w.h].sync->ports[k]] = &w.group[k];
    if (w.port && *w.port < b.n_in) inv.inputs[*w.port] = &w.trig;
    else if (w.port) inv.trigger = &w.trig;  // a reply or a request
    const auto& uses = b.h[w.h].d->uses;
    for (std::size_t i = 0; i < w.latest.size(); ++i)
        if (w.latest[i]) inv.inputs[uses[i].input] = &*w.latest[i];
    if (w.stop) inv.stop_reason = *w.stop;
}

// Single call point for every handler: exceptions are caught here. False: it threw (w.error)
bool Container::Core::call(Work& w, InvCtx& ctx) {
    struct Current {
        explicit Current(InvCtx* c) { current = c; }
        ~Current() { current = nullptr; }
    } scope(&ctx);
    BlockRt& b = *w.b;
    w.inv.ctx = &ctx;
    try {
        if (b.plugin) {  // a write handler: on its writer thread, never during the plugin's other callbacks
            PluginCtx pctx(shared_from_this(), &b);
            w.inv.plugin_ctx = &pctx;
            std::lock_guard<std::mutex> pl(b.plugin_mu);
            b.plugin->invoke(w.h, w.inv);
            output_written(b);
        } else {
            b.inst->invoke(w.h, w.inv);
        }
        return true;
    } catch (const std::exception& e) { w.error = e.what(); } catch (...) {
        w.error = "a non-standard exception";
    }
    emit(Severity::error, "block '" + b.name + "' handler '" + b.h[w.h].d->name + "' threw: " + w.error);
    b.h[w.h].exceptions.add();
    return false;
}

// b.mu held, or by who holds the block: a handler's statistics have one writer at a time
void Container::Core::count_run(BlockRt& b, std::size_t h, std::int64_t took_ns) {
    auto& hr = b.h[h];
    hr.calls.add_alone();
    hr.exec_total_ns.add_alone(static_cast<std::uint64_t>(took_ns));
    hr.exec_max_ns.update(took_ns);
}

// An actuator's command, or its emergency data, is about to run. False: it is latched, and the handler does not get it
bool Container::Core::command_due(Work& w) {
    BlockRt& b = *w.b;
    const bool emergency = b.h[w.h].d->emergency;
    bool resumed = false;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        auto& a = *b.actuator;
        if (a.latched) {
            if (!emergency) a.latched_commands.add();
            if (b.running == 1) b.running_h = -1;
            return false;
        }
        if (!emergency && a.stopped && !a.pending) {
            a.stopped = false;  // a command after a stop: it drives again
            resumed = true;
        }
        a.last_ns = std::max(a.last_ns, w.stamp.ns);
    }
    if (resumed) {
        set_health(b, HealthSource::actuator, Health::ok, {});
        kick_timer();  // its watchdog counts again
    }
    return true;
}

// A behavior block's tick or halt, whose outputs left as its leaves returned; or only what was asked of an idle tree
void Container::Core::execute_tree(Work& w) {
    BlockRt& b = *w.b;
    const SteadyTime t0 = Steady::now();
    if (w.snapshot_tree) {
        tree_taps(b, clock->now(), false);
        if (b.bt->want_snapshot.exchange(false)) tree_snapshot(b);
    } else {
        tree_run(w);
    }
    w.done_at = Steady::now();
    std::lock_guard<std::mutex> lk(b.mu);
    if (!w.snapshot_tree) {
        count_run(b, w.h, ns(w.done_at - t0));
        b.busy_ns[w.h] += ns(w.done_at - b.run_start);
    }
    if (b.running == 1) b.running_h = -1;
}

// Runs a claimed handler; what it sends is left in w.inv.outputs (nothing when it threw)
void Container::Core::execute(Work& w) {
    BlockRt& b = *w.b;
    if (b.bt) return execute_tree(w);
    if (w.only_output) {
        end_output(b, true);
        w.done_at = Steady::now();
        std::lock_guard<std::mutex> lk(b.mu);
        if (b.running == 1) b.running_h = -1;
        return;
    }
    const HandlerDesc& d = *b.h[w.h].d;
    fill_invocation(w);
    const bool command = b.actuator && !w.stop && d.kind == HandlerKind::data;  // or an emergency port
    if (command && !command_due(w)) {
        w.done_at = Steady::now();
        return;
    }
    InvCtx ctx(*this, b, w.h, w.stamp);
    const SteadyTime t0 = Steady::now();
    w.ok = call(w, ctx);
    w.done_at = Steady::now();
    if (!w.ok) note_exception(b, w.h, w.error);                     // degraded; not an error by itself
    if (b.plugin && w.eos_finish) end_output(b, w.ok);              // the block ends after it
    w.sample_eos = w.inv.eos && b.desc->kind == BlockKind::device;  // its outputs of this call are sent first
    if (b.dev && w.h == 0 && b.desc->device_reads()) (w.ok ? b.dev->reads : b.dev->read_errors).add();
    if (b.actuator && w.stop) {
        safe_stop_done(b, *w.stop, w.ok, w.error);
    } else if (command) {
        // The block is still claimed: what is wanted here runs right after it (claim takes it first)
        std::lock_guard<std::mutex> lk(b.mu);
        if (!w.ok) want_safe_stop(b, StopReason::error);
        else if (d.emergency && w.inv.stop) want_safe_stop(b, StopReason::emergency);
    }
    if (b.actuator && d.emergency && w.ok && w.inv.stop)
        set_health(b, HealthSource::actuator, Health::error,
                   "emergency stop on '" + b.in[d.trigger_ports[0]].name +
                       "': commands are not handled until the box is activated again");
    const std::int64_t took = ns(w.done_at - t0);
    if (b.reentrant || b.detect || b.writer) {
        std::lock_guard<std::mutex> lk(b.mu);
        count_run(b, w.h, took);
        if (b.writer) b.write_time.record(took);
        // The block stays claimed (running) until its outputs are sent, see finish(); only the busy time ends here
        if (!b.reentrant) b.busy_ns[w.h] += ns(w.done_at - b.run_start);
        if (b.running == 1) b.running_h = -1;
    } else {
        count_run(b, w.h, took);  // nobody else runs the block, and nobody asks what it is busy with
    }
    // Calls and replies leave after the handler returned. Calls of a failed execution are not sent
    // (like its outputs); replies are, since every call must get exactly one.
    if (w.ok)
        for (auto& pc : ctx.calls) send_call(b, pc.port, std::move(pc.request));
    for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
    if (!w.ok)
        for (auto& o : w.inv.outputs) o.reset();  // the execution is skipped: nothing is sent
}

}  // namespace fw
