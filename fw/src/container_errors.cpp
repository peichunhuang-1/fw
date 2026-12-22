// Container::Core: a block's error and its restart (on_error), and the automatic health checks. Its methods in the
// sections "on_error" and "automatic health", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- on_error ----

// The block entered error (set_health, no lock held)
void Container::Core::on_block_error(BlockRt& b) {
    if (b.ended) return;  // an error at its end (ON_EOS) is reported, not acted on
    {
        std::lock_guard<std::mutex> lk(b.mu);
        if (b.finishing) return;
    }
    if (b.on_error == OnError::stop_box) {
        if (!sources_on) return;  // already stopping, or not running
        request_stop("block '" + b.name + "' entered error (on_error: stop_box)");
    } else if (b.on_error == OnError::restart && sources_on) {
        schedule_restart(b);
    }
}

void Container::Core::request_stop(const std::string& why) {
    if (stop_pending.exchange(true)) return;
    {
        std::lock_guard<std::mutex> lk(box_health_mu);
        box_error = "stopped: " + why;
    }
    emit(Severity::error, "box '" + box_name + "' stops: " + why);
    if (health_changed) health_changed();
    if (stop_request) {
        stop_request(why);
    } else if (self_stop) {
        std::lock_guard<std::mutex> lk(stopper_mu);
        if (closing) return;                       // shutdown deactivates: a stopper started now would outlive its join
        if (stopper.joinable()) stopper.detach();  // a previous stop has long finished
        stopper = std::thread(self_stop);
    }
}

// Restarts allowed within restart_window; b.mu held
bool Container::Core::restart_allowed(BlockRt& b, SteadyTime now) {
    if (b.restart_window)
        while (!b.restart_times.empty() && b.restart_times.front() < now - *b.restart_window)
            b.restart_times.pop_front();
    return !b.max_restarts || b.restart_times.size() < *b.max_restarts;
}

void Container::Core::schedule_restart(BlockRt& b) {
    const SteadyTime now = Steady::now();
    bool gave_up = false;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        if (b.restart != BlockRt::Restart::none || b.restart_off || !b.restart_backoff) return;
        if (!restart_allowed(b, now)) {
            b.restart_off = true;
            gave_up = true;
        } else {
            b.restart = BlockRt::Restart::backoff;
            b.restart_due = now + *b.restart_backoff;
            if (!b.is_driver()) outstanding.fetch_add(1);  // an algorithm's restart is unfinished work
        }
    }
    if (gave_up) {
        emit(Severity::error, "block '" + b.name + "': max_restarts reached; it is not restarted again");
        if (b.is_driver() && sources_on) driver_ended(b);  // its data ended with an error
        return;
    }
    kick_timer();
}

void Container::Core::kick_timer() {
    {
        std::lock_guard<std::mutex> lk(timer_mu);
        timer_kick = true;
    }
    timer_cv.notify_all();
}

// On the timer: due restarts start, a restart waiting too long for a running handler is given up
void Container::Core::process_restarts(SteadyTime now) {
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        bool start = false, start_driver = false, gave_up = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.restart == BlockRt::Restart::backoff && now >= b.restart_due) {
                if (b.is_driver()) {
                    b.restart = BlockRt::Restart::none;
                    start_driver = sources_on;
                    if (start_driver) b.restart_times.push_back(now);
                } else {
                    b.restart = BlockRt::Restart::idle;
                    b.restart_idle_since = now;
                    if (b.running == 0) {
                        b.restart = BlockRt::Restart::running;
                        ++b.running;
                        start = true;
                    }
                }
            } else if (b.restart == BlockRt::Restart::idle && now >= b.restart_idle_since + box.stop_timeout) {
                b.restart = BlockRt::Restart::none;  // the running handler may still return: it goes on
                b.restart_off = true;
                gave_up = true;
            }
        }
        if (start) post_restart(b);
        if (start_driver) restart_driver(b);
        if (gave_up) {
            emit(Severity::error, "block '" + b.name +
                                      "': restart given up: a handler did not return within "
                                      "stop_timeout; only restarting the process recovers it");
            finished_one();
        }
    }
}

// When the timer wakes for restarts (backoff ends, idle waits time out)
std::optional<SteadyTime> Container::Core::next_restart_event() {
    std::optional<SteadyTime> due;
    for (auto& bp : blocks) {
        std::lock_guard<std::mutex> lk(bp->mu);
        std::optional<SteadyTime> t;
        if (bp->restart == BlockRt::Restart::backoff) t = bp->restart_due;
        else if (bp->restart == BlockRt::Restart::idle) t = bp->restart_idle_since + box.stop_timeout;
        if (t && (!due || *t < *due)) due = t;
    }
    return due;
}

void Container::Core::post_restart(BlockRt& b) {
    auto self = shared_from_this();
    BlockRt* pb = &b;
    pool.post([self, pb] { self->restart_instance(*pb); });
}

// Runs one block's lifecycle callbacks of a kind (restart); false and why when one threw
bool Container::Core::lifecycle_one(BlockRt& b, HandlerKind kind, std::string* why) {
    bool ok = true;
    if (b.bt) return tree_lifecycle(b, kind, why);
    if (!b.inst) return false;
    for (std::size_t k = 0; k < b.h.size(); ++k) {
        if (b.h[k].d->kind != kind) continue;
        Invocation inv;
        inv.block = b.desc;
        inv.stamp = clock->now();
        inv.inputs.assign(b.desc->inputs.size(), nullptr);
        inv.outputs.resize(b.desc->outputs.size());
        std::vector<AnyMsg> used(b.desc->inputs.size());  // latest ports it USES
        {
            std::lock_guard<std::mutex> bl(b.mu);
            for (const auto& u : b.h[k].d->uses)
                if (u.input < b.in.size() && b.in[u.input].latest) {
                    used[u.input] = *b.in[u.input].latest;
                    inv.inputs[u.input] = &used[u.input];
                }
        }
        Work locks;  // a restart runs while the box is active: its resources are locked as usual
        locks.b = &b;
        locks.stamp = inv.stamp;
        take_resources_waiting(b, k, locks);
        inv.resources = locks.res;
        inv.resources.resize(b.desc->resources.size(), nullptr);
        InvCtx ctx(*this, b, k, inv.stamp);
        std::string err;
        const bool called = call(b, k, inv, ctx, &err);
        locks.ok = called;
        release_resources(locks);
        if (!called) {
            ok = false;
            if (why && why->empty()) *why = b.h[k].d->name + " threw: " + err;
        }
        for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
        b.h[k].calls.add();
    }
    return ok;
}

// A tree's executor changes only while its block is held (a restart), and under mu too: the timer, claim and the
// statistics read it without holding the block. The old one is destroyed outside the lock.
void Container::Core::set_exec(BlockRt& b, std::unique_ptr<internal::TreeExec> e) {
    std::lock_guard<std::mutex> lk(b.mu);
    std::swap(b.bt->exec, e);
}

// An algorithm's restart, on a worker, holding the block (running == 1): the old instance goes, a new one
// comes; queues and latest values stay
void Container::Core::restart_instance(BlockRt& b) {
    EosFlux flux(*this);
    const SteadyTime t0 = Steady::now();
    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.restart_times.push_back(t0);
    }
    std::string why;
    if (b.bt) {  // a behavior block: halt (outputs sent), its leaves go, new ones from configure
        if (b.bt->exec) {
            lifecycle_one(b, HandlerKind::deactivate, nullptr);
            lifecycle_one(b, HandlerKind::cleanup, nullptr);
        }
        b.inst_gen.fetch_add(1);
        set_exec(b, std::make_unique<internal::TreeExec>(b.bt->plan, *b.bt->host));
        b.bt->bad_status_warned = false;
        if (!lifecycle_one(b, HandlerKind::configure, &why) || !lifecycle_one(b, HandlerKind::activate, &why))
            set_exec(b, nullptr);
    } else {
        if (b.inst) {  // the old instance may be broken, but may hold devices or files: let it release them
            if (b.actuator) safe_stop_now(b, StopReason::error);  // an actuator stops its hardware first
            lifecycle_one(b, HandlerKind::deactivate, nullptr);
            lifecycle_one(b, HandlerKind::cleanup, nullptr);
        }
        b.inst_gen.fetch_add(1);  // replies to the old instance's calls are not delivered from now on
        b.inst.reset();           // Responders it held end as abandoned
        drop_orphaned_replies(b);
        try {
            b.inst = b.desc->create();
        } catch (const std::exception& e) { why = std::string("the constructor threw: ") + e.what(); } catch (...) {
            why = "the constructor threw a non-standard exception";
        }
        if (why.empty() && !lifecycle_one(b, HandlerKind::configure, &why)) b.inst.reset();
        if (why.empty() && !lifecycle_one(b, HandlerKind::activate, &why)) b.inst.reset();
    }
    b.restart_ns.add(static_cast<std::uint64_t>(ns(Steady::now() - t0)));
    if (!why.empty()) {  // a failed attempt: another after restart_backoff, unless max_restarts is reached
        b.inst.reset();
        if (b.bt) set_exec(b, nullptr);
        bool gave_up = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            --b.running;
            if (restart_allowed(b, Steady::now())) {
                b.restart = BlockRt::Restart::backoff;
                b.restart_due = Steady::now() + *b.restart_backoff;
            } else {
                b.restart = BlockRt::Restart::none;
                b.restart_off = true;
                gave_up = true;
            }
        }
        set_health(b, HealthSource::lifecycle, Health::error,
                   "restart failed: " + why + (gave_up ? "; max_restarts reached, not restarted again" : ""));
        if (gave_up) {
            if (eos_any) eos_eval();  // no handler may run after it: its EOS may be due now
            flux.end();
            finished_one();  // no instance: its data stays queued (discarded at its EOS, or when draining)
        } else {
            kick_timer();
        }
        return;
    }
    b.restarts.add();
    for (auto src : {HealthSource::report, HealthSource::exceptions, HealthSource::lifecycle})
        set_health(b, src, Health::ok, {});
    b.exceptions_in_window = 0;
    emit(Severity::info, "block '" + b.name + "' restarted (" + std::to_string(b.restarts.get()) + ")");
    {
        std::lock_guard<std::mutex> lk(b.mu);
        // The time spent restarting is not waiting behind another handler (blocking detection)
        const SteadyTime now = Steady::now();
        for (auto& in : b.in)
            for (auto& it : in.items)
                if (it.runnable_since) {
                    it.runnable_since = now;
                    if (in.track) it.busy_snapshot = busy_now(b, now);
                }
        if (b.sync)
            for (auto* q : {&b.sync->ready, &b.sync->timed})
                for (auto& g : *q)
                    if (g.it.runnable_since) {
                        g.it.runnable_since = now;
                        if (b.in[b.sync->ports[0]].track) g.it.busy_snapshot = busy_now(b, now);
                    }
        for (auto& hr : b.h)
            if (hr.tick_runnable) hr.tick_runnable = now;
        b.restart = BlockRt::Restart::none;
        --b.running;
    }
    if (auto w = claim(b)) post(std::move(*w));
    if (eos_any) eos_eval();  // with nothing queued no handler runs after it: its EOS may be due now
    flux.end();
    finished_one();  // after the claim, so the box never looks quiescent in between
}

// Replies queued for the old instance's calls: counted, not delivered
void Container::Core::drop_orphaned_replies(BlockRt& b) {
    std::lock_guard<std::mutex> lk(b.mu);
    const auto gen = b.inst_gen.load();
    for (std::size_t k = 0; k < b.calls.size(); ++k) {
        auto& q = b.in[b.n_in + k].items;
        for (auto it = q.begin(); it != q.end();) {
            const auto* r = static_cast<const detail::ReplyAny*>(it->msg.data.get());
            if (r->caller_gen != gen) {
                b.calls[k].orphaned.add();
                it = q.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void Container::Core::restart_driver(BlockRt& b) {
    std::lock_guard<std::mutex> rl(driver_restart_mu);  // against deactivate joining the drivers
    if (!sources_on) return;
    if (b.driver.joinable()) b.driver.join();  // it returned (that was the error)
    const SteadyTime t0 = Steady::now();
    b.restarts.add();
    emit(Severity::info, "driver '" + b.name + "' restarted (" + std::to_string(b.restarts.get()) + ")");
    set_health(b, HealthSource::driver, Health::ok, {});  // before the new run, which may end in error at once
    start_driver(b);
    b.restart_ns.add(static_cast<std::uint64_t>(ns(Steady::now() - t0)));
}

// ---- automatic health ----

void Container::Core::note_exception(BlockRt& b, std::size_t h, const std::string& what) {
    b.exceptions_in_window.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(b.health_write_mu);
        b.last_exception = b.h[h].d->name + " threw: " + what;
    }
    const auto snap = b.read_health();
    if (snap.level[static_cast<std::size_t>(HealthSource::exceptions)] == Health::ok)
        set_health(b, HealthSource::exceptions, Health::degraded, b.h[h].d->name + " threw: " + what);
}

// Once per stats window: a full window without exceptions clears the source
void Container::Core::check_exceptions() {
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        const auto n = b.exceptions_in_window.exchange(0);
        if (n == 0) {
            set_health(b, HealthSource::exceptions, Health::ok, {});
            continue;
        }
        std::string last;
        {
            std::lock_guard<std::mutex> lk(b.health_write_mu);
            last = b.last_exception;
        }
        set_health(b, HealthSource::exceptions, Health::degraded,
                   std::to_string(n) + " exception(s) in the last stats window, last: " + last);
    }
}

// input_timeout, on the ROS clock; returns when to look again (steady time), if any port has a timeout
std::optional<SteadyTime> Container::Core::check_inputs() {
    if (!sources_on) return std::nullopt;
    const std::int64_t now_ros = clock->now().ns;
    const SteadyTime now = Steady::now();
    std::optional<SteadyTime> next;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        std::string late;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            for (auto& in : b.in) {
                if (!in.timeout_ns) continue;
                if (b.ended || in.upstream_ended) {  // no more data is expected: not late
                    if (in.timed_out) {
                        in.timed_out = false;
                        changed = true;
                    }
                    continue;
                }
                // the clock went back (a simulated world started over): it counts from now
                if (in.last_seen_ns > now_ros) in.last_seen_ns = now_ros;
                const std::int64_t left = in.last_seen_ns + *in.timeout_ns - now_ros;
                const bool out = left < 0;
                if (out != in.timed_out) {
                    in.timed_out = out;
                    changed = true;
                }
                if (out) {
                    late += (late.empty() ? "" : "; ") + std::string("no data on '") + in.name + "' for more than " +
                            ms_text(static_cast<double>(*in.timeout_ns));
                } else {  // the ROS clock may run at another rate: look again then, at least 1 ms later
                    const SteadyTime t = now + std::max(std::chrono::nanoseconds(left + 1),
                                                        std::chrono::nanoseconds(1000000));
                    if (!next || t < *next) next = t;
                }
            }
        }
        if (changed) set_health(b, HealthSource::input, late.empty() ? Health::ok : Health::degraded, late);
    }
    return next;
}

// Actuators' WATCHDOG, on the ROS clock like input_timeout: a command port that had a command since
// activate and none for its time stops the actuator. Returns when to look again (steady time), if any is armed.
std::optional<SteadyTime> Container::Core::check_watchdogs() {
    if (!sources_on || !dispatch) return std::nullopt;
    const std::int64_t now_ros = clock->now().ns;
    const SteadyTime now = Steady::now();
    std::optional<SteadyTime> next;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (!b.actuator) continue;
        std::string late;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.ended || b.actuator->stopped) continue;  // a stopped one counts again after a command
            for (auto& in : b.in) {
                if (!in.watchdog_ns || !in.wd_armed || in.upstream_ended) continue;
                if (in.wd_last_ns > now_ros) in.wd_last_ns = now_ros;  // the clock went back: it counts from now
                const std::int64_t left = in.wd_last_ns + *in.watchdog_ns - now_ros;
                if (left < 0) {
                    late = "no command on '" + in.name + "' for more than " +
                           ms_text(static_cast<double>(*in.watchdog_ns)) + ": SAFE_STOP (watchdog)";
                    break;
                }
                const SteadyTime t = now +
                                     std::max(std::chrono::nanoseconds(left + 1), std::chrono::nanoseconds(1000000));
                if (!next || t < *next) next = t;
            }
        }
        if (late.empty()) continue;
        b.actuator->watchdog_trips.add();
        set_health(b, HealthSource::actuator, Health::degraded, late);
        post_safe_stop(b, StopReason::watchdog);
    }
    return next;
}

}  // namespace fw
