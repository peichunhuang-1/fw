// Container::Core: control-loop groups, and starting and joining the drivers. Its methods in the section "control-loop
// groups", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- control-loop groups ----

// Whether this box has threads of real-time priority: all of its own, or a group's. They take the scheduler's locks as
// the others do (statistics, a driver), so in such a box a lock passes their priority on to who holds it
bool Container::Core::has_realtime() const {
    if (box.priority.realtime) return true;
    return std::any_of(g.groups.begin(), g.groups.end(), [this](const GraphSpec::Group& gr) {
        return gr.rt_priority && std::any_of(g.blocks.begin(), g.blocks.end(), [&](const GraphSpec::Block& b) {
                   return internal::box_of(b) == box_name &&
                          std::find(gr.blocks.begin(), gr.blocks.end(), b.name) != gr.blocks.end();
               });
    });
}

// This box's groups: their members, devices that read first, then in the order of the group's trigger connections.
// What a member sends a device is written at once (device_write): it does not order the cycle. A member's PERIOD
// handlers are called by the cycle, not the box's timer.
void Container::Core::build_groups() {
    for (const auto& gs : g.groups) {
        auto gr = std::make_unique<GroupRt>();
        gr->name = gs.name;
        gr->period_ns = gs.period.count();
        gr->jitter_warn = gs.jitter_warn;
        gr->priority.realtime = gs.rt_priority;
        if (gs.cpu) gr->priority.cpus = {*gs.cpu};
        std::vector<BlockRt*> members;
        for (const auto& name : gs.blocks)
            for (auto& bp : blocks)
                if (bp->name == name) members.push_back(bp.get());
        if (members.empty()) continue;  // the group is in another box
        for (BlockRt* m : members) {
            m->group = gr.get();
            if (m->desc->device_reads() && m->dev->drive) gr->devices.push_back(m);
            if (m->actuator) gr->actuators.push_back(m);
            for (auto& hr : m->h) hr.period_ns = 0;
        }
        // Kahn's order over the trigger connections inside the group (they form no cycle)
        auto in_group = [&](const BlockRt* b) { return b->group == gr.get(); };
        auto orders = [&](const TargetRt& t) {  // a trigger connection in the group, not into a device
            return in_group(t.b) && !t.b->dev && t.b->desc->inputs[t.port].trigger != Trigger::latest;
        };
        std::map<const BlockRt*, int> preds;
        for (BlockRt* m : members) preds[m] = 0;
        for (BlockRt* m : members)
            for (const auto& tl : m->targets)
                for (const auto& t : tl)
                    if (orders(t)) ++preds[t.b];
        std::deque<BlockRt*> ready;
        for (BlockRt* m : members)
            if (m->desc->device_reads()) ready.push_back(m);
        for (BlockRt* m : members)
            if (preds[m] == 0 && !m->desc->device_reads()) ready.push_back(m);
        while (!ready.empty()) {
            BlockRt* m = ready.front();
            ready.pop_front();
            gr->order.push_back(m);
            for (const auto& tl : m->targets)
                for (const auto& t : tl)
                    if (orders(t) && --preds[t.b] == 0 && !t.b->desc->device_reads()) ready.push_back(t.b);
        }
        groups.push_back(std::move(gr));
    }
    // A device that reads, outside a group: a thread of its own, at the graph's period:, else its PERIOD
    for (auto& bp : blocks) {
        if (!bp->desc->device_reads() || bp->group || !bp->dev->drive) continue;
        const GraphSpec::Block* spec = nullptr;
        for (const auto& gb : g.blocks)
            if (gb.name == bp->name) spec = &gb;
        std::optional<Duration> p = spec && spec->period ? spec->period : std::optional<Duration>{};
        if (!p && bp->desc->handlers[0].period) p = bp->desc->handlers[0].period->period;
        if (!p) continue;  // a load error (check)
        auto gr = std::make_unique<GroupRt>();
        gr->name = bp->name;
        gr->implicit = true;
        gr->period_ns = p->count();
        gr->order = gr->devices = {bp.get()};
        bp->group = gr.get();
        groups.push_back(std::move(gr));
    }
    if (!has_realtime()) return;
    for (auto& gp : groups) internal::inherit_priority(gp->mu);
    for (auto& bp : blocks) {
        internal::inherit_priority(bp->mu);
        internal::inherit_priority(bp->health_write_mu);
        if (bp->resource) internal::inherit_priority(bp->resource->mu);
    }
}

void Container::Core::start_groups() {
    for (auto& gp : groups) {
        GroupRt& gr = *gp;
        {
            std::lock_guard<std::mutex> lk(gr.mu);  // settled and next_due read them meanwhile
            gr.stop = false;
            gr.seen_ns = std::numeric_limits<std::int64_t>::min();  // a new round: nothing has run yet
            gr.next_ns = 0;
            gr.ended = false;
            gr.exited = false;
        }
        gr.thread = std::thread([this, &gr] {
            internal::set_thread_name("fw:grp-" + gr.name);
            internal::precise_timers();
            group_loop(gr);
        });
    }
}

// Stops the groups after their running cycle; what their members were given and did not run is discarded: a
// command for the next cycle is stale once there is none. Their actuators' SAFE_STOP is posted.
// False: a cycle did not finish within stop_timeout (a handler that does not return)
bool Container::Core::stop_groups_until(SteadyTime deadline) {
    for (auto& gp : groups) {
        {
            std::lock_guard<std::mutex> lk(gp->mu);
            gp->stop = true;
        }
        gp->cv.notify_all();
    }
    for (auto& gp : groups) {
        while (!gp->exited && Steady::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!gp->exited) {
            emit(Severity::error, "deactivate: group '" + gp->name +
                                      "' did not finish its cycle within stop_timeout; "
                                      "the process must be restarted");
            return false;
        }
        if (gp->thread.joinable()) gp->thread.join();
        for (BlockRt* m : gp->order) {
            std::lock_guard<std::mutex> lk(m->mu);
            for (std::size_t i = 0; i < m->n_in; ++i) {
                auto& in = m->in[i];
                if (in.trigger == Trigger::latest) continue;
                in.discarded.add(in.items.size());
                in.items.clear();
            }
        }
        for (BlockRt* e : gp->actuators) post_safe_stop(*e, StopReason::deactivate);
    }
    return true;
}

void Container::Core::group_warn(GroupRt& gr, SteadyTime& last, SteadyTime now, const std::string& what) {
    if (last != SteadyTime{} && now < last + std::chrono::seconds(1)) return;  // one a second of each kind
    last = now;
    emit(Severity::warning, "group '" + gr.name + "': " + what);
}

// The group's thread: one cycle per period on the ROS clock; missed periods are skipped (as PERIOD)
void Container::Core::group_loop(GroupRt& gr) {
    current_group() = &gr;
    apply_box_priority((gr.implicit ? "device '" : "group '") + gr.name + "'");
    gr.raise_workers = 0;
    if (gr.priority.set()) {
        const std::string why = apply_priority(gr.priority);
        if (why.empty()) gr.raise_workers = gr.priority.realtime.value_or(1) - 1;
        if (!why.empty() && !gr.priority_warned) {
            gr.priority_warned = true;
            emit(Severity::warning, "group '" + gr.name + "': " + why + "; it runs with normal scheduling");
        }
    }
    const std::int64_t p = gr.period_ns;
    // A declared group starts its cycles on time: it wakes early and waits the rest awake, for up to 5% of its period
    internal::WakeMargin margin(gr.implicit ? 0 : p / 20);
    const bool realtime = internal::scheduling().priority > 0;
    std::int64_t next = 0, last_start = 0;
    std::unique_lock<std::mutex> lk(gr.mu);
    while (!gr.stop && !gr.ended) {
        const std::int64_t now_ros = clock->now().ns;
        if (now_ros <= 0 || next == 0) {  // simulated time before the first /clock; or the first cycle
            if (now_ros > 0) next = now_ros + p;
            gr.next_ns = next;
            gr.seen_ns = now_ros;
            changed();  // settled (wait_for_change)
            gr.cv.wait_for(lk, std::chrono::milliseconds(1), [&] { return gr.stop; });
            continue;
        }
        if (now_ros < next - p) {  // the clock went back (a simulated world started over): the periods start again
            next = now_ros + p;
            last_start = 0;
            continue;
        }
        if (now_ros < next) {
            gr.next_ns = next;
            gr.seen_ns = now_ros;      // every cycle due by now has run
            changed();                 // settled (wait_for_change)
            if (clock->simulated()) {  // the clock moves when /clock says so (clock_changed wakes us)
                const auto w = gr.wakes;
                gr.cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return gr.stop || gr.wakes != w; });
            } else if (const std::int64_t left = next - now_ros; left > margin.ns()) {
                const SteadyTime until = Steady::now() + std::chrono::nanoseconds(left - margin.ns());
                gr.cv.wait_until(lk, until, [&] { return gr.stop; });
                margin.woke(ns(Steady::now() - until));
            } else {  // on the steady clock: the other one may be set back meanwhile
                lk.unlock();
                const bool kept = internal::wait_awake(Steady::now() + std::chrono::nanoseconds(left));
                if (!kept && !realtime) margin.lost_cpu();
                lk.lock();
            }
            continue;
        }
        lk.unlock();
        // A frozen or stepped clock makes timing meaningless (lossless); a lone device is not measured
        const bool timed = !clock->simulated() && !gr.implicit;
        // The clock read again once the lock is released: a pause before this point counts as late, and the
        // cycle is stamped when it starts
        const std::int64_t start = timed ? clock->now().ns : now_ros;
        const SteadyTime t0 = Steady::now();
        const std::int64_t late = start - next;
        if (timed) {
            if (last_start) gr.longest_gap.update(start - last_start);  // also a pause after the last one ran
            last_start = start;
            gr.start_delay.record(late);
            if (static_cast<double>(late) > gr.jitter_warn * static_cast<double>(p)) {
                gr.late_starts.add();
                group_warn(gr, gr.late_warned, t0,
                           "a cycle started " + ms_text(static_cast<double>(late)) + " late, more than " +
                               std::to_string(static_cast<int>(gr.jitter_warn * 100 + 0.5)) + "% of its period of " +
                               ms_text(static_cast<double>(p)));
            }
        }
        run_cycle(gr, Time{start});
        const std::int64_t took = ns(Steady::now() - t0);
        gr.cycles.add();
        if (timed) gr.cycle_time.record(took);
        if (timed && took > p) {
            gr.overruns.add();
            group_warn(gr, gr.overrun_warned, t0,
                       "a cycle took " + ms_text(static_cast<double>(took)) + ", longer than its period of " +
                           ms_text(static_cast<double>(p)));
        }
        next += p;
        const std::int64_t after = clock->now().ns;
        if (next <= after) {  // missed periods are skipped, not caught up
            const std::int64_t missed = (after - next) / p + 1;
            gr.skipped.add(static_cast<std::uint64_t>(missed));
            next += missed * p;
        }
        lk.lock();
    }
    lk.unlock();
    if (gr.ended)  // its devices' data end together: the group reads none of them again
        for (BlockRt* sp : gr.devices) driver_ended(*sp);
    current_group() = nullptr;
    gr.exited = true;
    changed();  // settled no longer waits for it (wait_for_change)
}

// One cycle: each device reads, each member's PERIOD handlers are called, and every member runs what this cycle
// gave it, in order
void Container::Core::run_cycle(GroupRt& gr, Time stamp) {
    for (BlockRt* sp : gr.order) {
        std::lock_guard<std::mutex> lk(sp->mu);
        if (sp->ended || sp->finishing || (sp->dev && !sp->dev->drive)) continue;
        for (std::size_t k = 0; k < sp->h.size(); ++k) {
            if (sp->h[k].d->kind != HandlerKind::period) continue;
            auto& hr = sp->h[k];
            if (hr.tick_pending) hr.coalesced.add();  // the last one never ran (its resource was held)
            hr.tick_pending = true;
            hr.tick_seq = sp->seq++;
            hr.tick_stamp = stamp;
            if (ready(*sp, k)) hr.tick_runnable = Steady::now();
        }
    }
    bool ended = false;
    std::optional<WorkerPool::Raised> raised;  // to the cycle's end, once it had to wait for a worker
    for (std::size_t k = 0; k < gr.order.size(); ++k) {
        BlockRt& b = *gr.order[k];
        bool looked = false;  // it has to wait, and gr.wakes was `seen` before it looked again
        std::uint64_t seen = 0;
        for (;;) {
            // Whether it waits is decided under the claim's own lock. Decided after it, a write from elsewhere that
            // ended in between would leave the device's read pending: the cycle would go on without it, its time would
            // count as seen (a lockstep step done without the reading) and the next cycle would coalesce it.
            WorkPtr w;
            bool waits = false;
            {
                std::lock_guard<std::mutex> lk(b.mu);
                w = claim_inner(b, Steady::now());
                if (w) outstanding.fetch_add(1);
                // a resource held elsewhere, or a device busy with a write from elsewhere (a block outside the group,
                // an emergency stop)
                if (!w) waits = b.waiting_on != nullptr || (b.dev && b.running > 0 && b.h[0].tick_pending);
            }
            drain_wakes();  // as claim() does: resources whose waiters may go on now
            if (!w) {
                if (!waits) break;
                // The group waits for it, which shows as this cycle's time. On a busy machine the worker that holds it
                // might not get a CPU for milliseconds, so it runs before everything but the group
                if (gr.raise_workers > 0 && !raised) raised.emplace(pool, gr.raise_workers);
                std::unique_lock<std::mutex> gl(gr.mu);
                if (looked)
                    gr.cv.wait_for(gl, std::chrono::milliseconds(1), [&] { return gr.stop || gr.wakes != seen; });
                if (gr.stop) return;
                seen = gr.wakes;  // then it looks once more: what it waits for may have been given back before this
                looked = true;
                continue;
            }
            looked = false;
            const bool stop_work = w->stop.has_value();
            const bool ok = run_in_group(std::move(w), ended);
            if (ok || stop_work) continue;
            // A member threw: the rest of this cycle does not run, and the group's actuators stop
            gr.aborted.add();
            for (std::size_t r = k + 1; r < gr.order.size(); ++r) {
                BlockRt& later = *gr.order[r];
                std::lock_guard<std::mutex> lk(later.mu);
                for (std::size_t i = 0; i < later.n_in; ++i) {
                    auto& in = later.in[i];
                    if (in.trigger == Trigger::latest) continue;
                    in.discarded.add(in.items.size());
                    in.items.clear();
                }
            }
            for (BlockRt* e : gr.actuators) {
                bool pending;
                {
                    std::lock_guard<std::mutex> lk(e->mu);
                    want_safe_stop(*e, StopReason::error);
                    pending = e->actuator->pending.has_value();
                }
                if (pending)  // claim takes it before any command
                    if (auto sw = claim(*e)) run_in_group(std::move(sw), ended);
            }
            if (ended) gr.ended = true;
            return;
        }
    }
    if (ended) gr.ended = true;
}

// One work of a member on the group's thread: what it sends to the group waits in their queues for their turn in this
// cycle; what it sends elsewhere is dispatched as usual. False: it threw.
bool Container::Core::run_in_group(WorkPtr w, bool& ended) {
    execute(*w);
    const bool ok = w->ok;
    ended = ended || w->sample_eos;  // a device's data ended: this cycle finishes, then no more
    Claims next;
    next.place = true;
    finish(std::move(w), next);
    for (std::size_t i = 0; i < next.list.size(); ++i)
        if (next.list[i].w) post(std::move(next.list[i].w));
    return ok;
}

void Container::Core::start_drivers() {
    std::lock_guard<std::mutex> rl(driver_restart_mu);  // a driver that ends at once may be restarted meanwhile
    for (auto& bp : blocks)
        if (bp->is_driver()) start_driver(*bp);
}

// driver_restart_mu held: BlockRt::driver is written here and by restart_driver
void Container::Core::start_driver(BlockRt& block) {
    BlockRt* b = &block;
    {
        std::lock_guard<std::mutex> lk(stop_mu);
        b->driver_done = false;
    }
    auto self = shared_from_this();
    b->driver = std::thread([self, b] {
        internal::set_thread_name("fw:drv-" + b->name);
        internal::precise_timers();
        self->apply_box_priority("driver '" + b->name + "'");
        DriverCtx ctx(self, b);
        std::string why;
        try {
            b->desc->run(ctx);
        } catch (const std::exception& e) { why = std::string("run() threw: ") + e.what(); } catch (...) {
            why = "run() threw a non-standard exception";
        }
        if (why.empty() && self->sources_on && !b->eos_called)
            why =
                "run() returned while the box is active without ctx.eos(); a finite driver ends with ctx.eos(), "
                "otherwise this is an error";
        {
            std::lock_guard<std::mutex> lk(self->stop_mu);
            b->driver_done = true;
        }
        self->stop_cv.notify_all();
        if (!why.empty()) {
            self->set_health(*b, HealthSource::driver, Health::error, why);  // may schedule a restart
            // Its data ended with an error: downstream gets EOS, unless it is restarted
            bool restarting;
            {
                std::lock_guard<std::mutex> lk(b->mu);
                restarting = b->restart != BlockRt::Restart::none;
            }
            if (!restarting && self->sources_on) self->driver_ended(*b);
        }
    });
}

bool Container::Core::join_drivers_until(SteadyTime deadline) {
    { std::lock_guard<std::mutex> rl(driver_restart_mu); }  // a driver restart under way has finished starting
    std::unique_lock<std::mutex> lk(stop_mu);
    const bool done = stop_cv.wait_until(lk, deadline, [this] {
        for (auto& bp : blocks)
            if (bp->is_driver() && !bp->driver_done) return false;
        return true;
    });
    if (!done) {
        for (auto& bp : blocks)
            if (bp->is_driver() && !bp->driver_done)
                emit(Severity::error, "driver '" + bp->name + "' did not return within stop_timeout");
        return false;
    }
    lk.unlock();
    for (auto& bp : blocks)
        if (bp->driver.joinable()) bp->driver.join();
    return true;
}

}  // namespace fw
