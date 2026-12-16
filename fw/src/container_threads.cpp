// Container::Core: worker threads and parallel_for, the timer thread, and blocking detection. Its methods in the
// sections "threads (§4.3)" and "timers and blocking detection", which container_core.hpp declares in this order.
#include "container_core.hpp"

namespace fw {

// ---- threads (§4.3) ----

void Container::Core::parallel(BlockRt& b, std::size_t begin, std::size_t end, std::size_t grain,
                               const std::function<void(std::size_t, std::size_t)>& chunk) {
    const std::size_t n = b.threads;
    if (n <= 1 || in_parallel || end - begin <= 1) {
        struct Flag {
            bool was = in_parallel;
            Flag() { in_parallel = true; }
            ~Flag() { in_parallel = was; }
        } flag;
        chunk(begin, end);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(b.pool_mu);
        if (!b.pool) {
            b.pool = std::make_unique<WorkerPool>();
            b.pool->start(n - 1, {}, false, "fw:par");
            b.pool_size = n - 1;
            fw_threads += static_cast<std::int64_t>(n - 1);
        }
    }
    struct State {
        std::atomic<std::size_t> next;
        std::size_t end, grain;
        const std::function<void(std::size_t, std::size_t)>* chunk;
        std::mutex mu;
        std::condition_variable cv;
        std::size_t helpers = 0;  // posted, not yet finished
        std::exception_ptr error;
    };
    auto st = std::make_shared<State>();
    st->next = begin;
    st->end = end;
    st->grain = grain ? grain : std::max<std::size_t>(1, (end - begin) / (n * 4));
    st->chunk = &chunk;
    auto work = [](State& x) {
        const bool was = in_parallel;
        in_parallel = true;
        for (;;) {
            const std::size_t lo = x.next.fetch_add(x.grain);
            if (lo >= x.end) break;
            try {
                (*x.chunk)(lo, std::min(lo + x.grain, x.end));
            } catch (...) {
                std::lock_guard<std::mutex> lk(x.mu);
                if (!x.error) x.error = std::current_exception();
                x.next = x.end;  // the rest is not started
            }
        }
        in_parallel = was;
    };
    const std::size_t helpers = std::min(n - 1, (end - begin + st->grain - 1) / st->grain - 1);
    st->helpers = helpers;
    for (std::size_t k = 0; k < helpers; ++k)
        b.pool->post([st, work] {
            work(*st);
            std::lock_guard<std::mutex> lk(st->mu);
            if (--st->helpers == 0) st->cv.notify_all();
        });
    work(*st);  // the calling thread takes part
    std::unique_lock<std::mutex> lk(st->mu);
    st->cv.wait(lk, [&] { return st->helpers == 0; });
    if (st->error) std::rethrow_exception(st->error);
}

// Before the blocks are destroyed (cleanup): their pools go with them
void Container::Core::release_pools() {
    for (auto& bp : blocks) {
        {
            std::lock_guard<std::mutex> lk(bp->pool_mu);
            bp->pool.reset();  // joins
        }
        fw_threads -= static_cast<std::int64_t>(bp->pool_size.exchange(0));
    }
}

Container::Core::ResourceTiles Container::Core::tiles_of(ResourceRt& r) {
    std::shared_ptr<void> v;
    {
        std::lock_guard<std::mutex> lk(r.mu);
        v = r.value;
    }
    ResourceTiles t;
    r.cow->count(v.get(), t.tiles, t.bytes);
    t.retained_tiles = std::max<std::int64_t>(0, r.account->tiles.load(std::memory_order_relaxed) - t.tiles);
    t.retained_bytes = std::max<std::int64_t>(0, r.account->bytes.load(std::memory_order_relaxed) - t.bytes);
    return t;
}

// Once per stats window: versioned resources against their max_retained_tiles (§4.4); once each time it is
// crossed
void Container::Core::check_retained() {
    for (auto& bp : blocks) {
        if (!bp->resource || !bp->resource->versioned || !bp->resource->max_retained) continue;
        ResourceRt& r = *bp->resource;
        const auto t = tiles_of(r);
        const bool over = static_cast<std::uint64_t>(t.retained_tiles) > *r.max_retained;
        if (over && !r.retained_over)
            emit(Severity::warning, "resource '" + r.name + "' (box '" + box_name + "'): old versions keep " +
                                        std::to_string(t.retained_tiles) + " tile(s) alive (about " +
                                        std::to_string(t.retained_bytes) + " bytes), more than max_retained_tiles " +
                                        std::to_string(*r.max_retained) + "; the current version has " +
                                        std::to_string(t.tiles) + ". Something holds old versions: a copy kept by a "
                                        "reader, snapshots waiting in queues, or a reader that runs long");
        r.retained_over = over;
    }
}

// Once per stats window: the process's threads against the box's budget (§4.3)
void Container::Core::check_threads() {
    std::lock_guard<std::mutex> lk(thread_mu);
    if (thread_baseline < 0) return;
    if (internal::active_boxes() > 1) {
        if (!thread_check_off_logged) {
            thread_check_off_logged = true;
            emit(Severity::info, "box '" + box_name + "': several boxes run in this process, so the thread checks "
                                 "cannot tell them apart and are off");
        }
        return;
    }
    // Without the pool's stand-ins: they take the place of workers that wait for a resource, and go with the wait
    const std::int64_t now = internal::process_threads() - pool.stand_ins();
    if (now <= 0) return;
    thread_current = now;
    const std::int64_t added = now - thread_baseline;
    // Over in two checks in a row: a stand-in leaving is uncounted a moment before its thread is gone, and a check
    // in that moment sees one thread more than there is
    const bool over_now = added > thread_allowed;
    const bool over = over_now && thread_over_once;
    thread_over_once = over_now;
    if (over && !thread_over)
        emit(Severity::warning, "box '" + box_name + "' exceeds its thread budget: " + std::to_string(added) +
                                    " thread(s) more than after activate, " + std::to_string(thread_allowed) +
                                    " declared and not yet created (fw::parallel_for pools included). Common "
                                    "sources: OpenMP (a team per calling thread, use fw::parallel_for), OpenCV "
                                    "cv::parallel_for_, TBB; declare them with THREADS(n). DDS may also add threads.");
    thread_over = over;
}

void Container::Core::deliver_and_post(const std::vector<internal::PortRef>& refs, const AnyMsg& msg) {
    std::vector<BlockRt*> affected;
    for (const auto& ref : refs) {
        BlockRt* t = deliver(ref, msg);
        if (t && std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
    }
    for (BlockRt* t : affected)
        if (auto w = claim(*t)) post(std::move(*w));
}

bool Container::Core::wait_quiescent_until(SteadyTime deadline) { return wait_counter_zero(outstanding, idle_mu, idle_cv, deadline); }

// ---- timers and blocking detection ----

void Container::Core::timer_loop() {
    SteadyTime next_stats = Steady::now() + box.stats_window;
    // Restarts and input timeouts (§5): computed without timer_mu, since they take block locks and a delivery
    // holding a block lock may kick the timer
    auto health_due = [this] {
        auto a = next_restart_event();
        auto b = check_inputs();
        auto c = check_sync_timeouts();
        auto d = check_watchdogs();
        return earliest(earliest(earliest(a, b), c), d);
    };
    std::optional<SteadyTime> extra = health_due();
    std::optional<SteadyTime> tick_due = earliest(process_ticks(Steady::now()), process_resource_taps(Steady::now()));
    std::unique_lock<std::mutex> lk(timer_mu);
    while (!timer_stop) {
        SteadyTime due = next_stats;
        if (extra) due = std::min(due, *extra);
        if (tick_due) due = std::min(due, *tick_due);
        {
            std::lock_guard<std::mutex> clk(calls_mu);
            if (!pending.empty()) due = std::min(due, pending.begin()->first);
        }
        // Not waited for when already due: a wait with a deadline in the past may still take a timer tick
        if (due > Steady::now()) timer_cv.wait_until(lk, due, [this] { return timer_stop || timer_kick; });
        if (timer_stop) break;
        timer_kick = false;  // a kick (a new call, a restart, the clock moved) re-evaluates everything below
        lk.unlock();
        const SteadyTime now = Steady::now();
        expire_calls(now);
        process_restarts(now);
        tick_due = earliest(process_ticks(now), process_resource_taps(now));
        if (now >= next_stats) {
            detect_blocking(now);
            check_threads();
            check_retained();
            check_exceptions();
            next_stats = now + box.stats_window;
        }
        extra = health_due();
        check_clock(now);
        lk.lock();
    }
}

// PERIOD / ON_PERIOD on the ROS clock (§4.3). Returns when to look again on a real-time clock; a simulated one
// kicks the timer whenever it moves (clock_changed). Timer thread only.
std::optional<SteadyTime> Container::Core::process_ticks(SteadyTime now) {
    if (!sources_on) return std::nullopt;  // PERIOD stops with the sources; call timeouts go on while draining
    const std::int64_t now_ros = clock->now().ns;
    if (now_ros <= 0) {  // simulated time before the first /clock: no ticks
        ticks_seen_ns = now_ros;
        changed();  // settled (wait_for_change)
        return std::nullopt;
    }
    const bool back = last_ros_ns > 0 && now_ros < last_ros_ns;
    if (back)
        emit(Severity::info, "box '" + box_name + "': the ROS clock jumped back by " +
                                 ms_text(static_cast<double>(last_ros_ns - now_ros)) +
                                 "; PERIOD starts again from the new time");
    // The clock has a time: trees activated before it send what activate held back (a running one at its tick's end)
    for (auto& bp : blocks)
        if (bp->bt && bp->bt->want_activate) ask_tree(*bp);
    if (back)
        for (auto& bp : blocks)
            if (bp->sync) {
                std::lock_guard<std::mutex> lk(bp->mu);
                sync_reset(*bp);
            }
    last_ros_ns = now_ros;
    std::optional<std::int64_t> next_ns;
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        bool ticked = false;
        {
            std::lock_guard<std::mutex> blk(b.mu);
            if (b.ended || b.finishing) continue;  // PERIOD stops with the block's end (§4.3)
            if (b.bt && b.bt->exec && !b.bt->ending) {  // a tree's Delay / Sleep / Timeout (§4.13)
                auto& bt = *b.bt;
                if (back && bt.deadline_ns) {  // they start over from now, in the next tick
                    bt.clock_back = true;
                    bt.deadline_ns = 0;
                    request_framework(b);
                    ticked = true;
                } else if (bt.deadline_ns && now_ros >= bt.deadline_ns) {
                    bt.deadline_ns = 0;
                    request_framework(b);
                    ticked = true;
                }
                if (bt.deadline_ns && (!next_ns || bt.deadline_ns < *next_ns)) next_ns = bt.deadline_ns;
            }
            for (std::size_t k = 0; k < b.h.size(); ++k) {
                auto& hr = b.h[k];
                if (hr.d->kind != HandlerKind::period || hr.period_ns <= 0) continue;
                const std::int64_t p = hr.period_ns;
                if (hr.next_tick_ns == 0 || back) {  // the first time, or after a jump back: no catching up
                    hr.next_tick_ns = now_ros + p;
                } else if (now_ros >= hr.next_tick_ns) {
                    auto fire = [&](Time stamp) {
                        hr.tick_pending = true;
                        hr.tick_seq = seq++;
                        hr.tick_stamp = stamp;
                        if (ready(b, k)) hr.tick_runnable = now;
                        ticked = true;
                    };
                    if (hr.d->period && hr.d->period->catchup) {
                        // Every missed tick, one at a time (the next once this one ran), at its own time
                        if (!hr.tick_pending) {
                            fire(Time{hr.next_tick_ns});
                            hr.next_tick_ns += p;
                        }
                    } else {
                        if (hr.tick_pending) hr.coalesced.add();
                        else fire(Time{now_ros});
                        hr.next_tick_ns += p;
                        if (hr.next_tick_ns <= now_ros) hr.next_tick_ns = now_ros + p;  // skip missed ticks
                    }
                }
                if (!next_ns || hr.next_tick_ns < *next_ns) next_ns = hr.next_tick_ns;
            }
        }
        if (ticked)
            if (auto w = claim(b)) post(std::move(*w));
    }
    ticks_next_ns = next_ns ? *next_ns : 0;
    ticks_seen_ns = now_ros;  // every tick due by now is posted, or pending behind work that is
    changed();                // settled (wait_for_change)
    if (!next_ns || clock->simulated()) return std::nullopt;
    return now + std::chrono::nanoseconds(std::max<std::int64_t>(*next_ns - now_ros, 0));
}

// use_sim_time without /clock: PERIOD never ticks; say so once (§4.3)
void Container::Core::check_clock(SteadyTime now) {
    if (clock_warned || !sources_on || !clock->simulated() || now < activated_at + std::chrono::seconds(5)) return;
    if (clock->now().ns > 0) {
        clock_warned = true;  // it came
        return;
    }
    clock_warned = true;
    emit(Severity::warning, "box '" + box_name + "': use_sim_time is on but /clock has not been received for 5 s; "
                            "PERIOD does not tick and time-based checks do not advance until it is");
}

// Cross-handler blocking detection (§4.3), evaluated once per stats window. With the default allowed wait
// (mean arrival interval) a port is judged only once it has detection_min_samples samples, accumulated
// over as many windows as needed; with an explicit MAX_WAIT the user set the threshold, so any sample counts.
void Container::Core::detect_blocking(SteadyTime now) {
    for (auto& bp : blocks) {
        BlockRt& b = *bp;
        if (b.is_driver() || b.reentrant || b.desc->data_handlers() < 2) continue;
        std::vector<std::string> warnings;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            for (std::size_t i = 0; i < b.in.size(); ++i) {
                auto& in = b.in[i];
                if (!in.track) continue;
                const bool explicit_wait = in.max_wait.has_value();
                const std::size_t needed = explicit_wait ? 1 : std::max<std::size_t>(box.detection_min_samples, 2);
                if (in.samples.size() < needed) {
                    if (in.samples.empty()) {  // nothing to judge yet: restart the arrival span
                        in.arrivals = 0;
                        in.samples_since = now;
                    }
                    continue;  // keep accumulating
                }
                std::deque<Sample> held;
                held.swap(in.samples);
                in.records = 0;
                const SteadyTime span_from = in.samples_since;
                const std::uint64_t arrivals = in.arrivals;
                const SteadyTime first = in.first_arrival, last = in.last_arrival;
                in.arrivals = 0;
                in.samples_since = now;

                double allowed;
                if (explicit_wait) {
                    allowed = static_cast<double>(in.max_wait->value.count());
                } else {
                    if (arrivals < 2) continue;
                    allowed = static_cast<double>(ns(last - first)) / static_cast<double>(arrivals - 1);
                }
                std::vector<std::int64_t> waits;
                std::vector<std::int64_t> other(b.h.size(), 0);
                std::int64_t total_wait = 0;
                for (const auto& smp : held) {
                    waits.push_back(smp.wait_ns);
                    total_wait += smp.wait_ns;
                    for (std::size_t k = 0; k < smp.busy_ns.size(); ++k) other[k] += smp.busy_ns[k];
                }
                std::sort(waits.begin(), waits.end());
                const std::size_t idx = (waits.size() * 95 + 99) / 100 - 1;
                const double p95 = static_cast<double>(waits[std::min(idx, waits.size() - 1)]);
                if (p95 <= allowed) continue;
                std::size_t dom = 0;
                std::int64_t other_total = 0;
                for (std::size_t k = 0; k < other.size(); ++k) {
                    other_total += other[k];
                    if (other[k] > other[dom]) dom = k;
                }
                if (total_wait <= 0 || other_total * 2 < total_wait) continue;  // not mainly other handlers
                in.blocking_warnings.add();
                const auto& dh = b.h[dom];
                const std::uint64_t dcalls = dh.calls.get();
                const double mean_exec = dcalls ? static_cast<double>(dh.exec_total_ns.get()) / static_cast<double>(dcalls) : 0.0;
                std::ostringstream span;
                span.setf(std::ios::fixed);
                span.precision(1);
                span << static_cast<double>(ns(now - span_from)) / 1e9 << " s";
                warnings.push_back(b.name + ": " + b.h[static_cast<std::size_t>(in.handler)].d->name + "(" +
                                   b.desc->inputs[i].name + ") " + (explicit_wait ? "MAX_WAIT " : "allowed wait ") +
                                   ms_text(allowed) + ", p95 wait " + ms_text(p95) + " over " +
                                   std::to_string(held.size()) + " samples / " + span.str() + ", occupied by " +
                                   dh.d->name + " (mean " + ms_text(mean_exec) +
                                   "); consider splitting the high-rate work into its own block");
            }
        }
        for (const auto& w : warnings) emit(Severity::warning, w);
    }
}

void Container::Core::start_timer() {
    const SteadyTime now = Steady::now();
    for (auto& bp : blocks) {
        for (auto& hr : bp->h)
            if (hr.d->kind == HandlerKind::period) hr.next_tick_ns = 0;  // from the clock's first time (§4.3)
        for (auto& in : bp->in) in.samples_since = now;
    }
    last_ros_ns = 0;
    activated_at = now;
    clock_warned = false;
    timer_stop = false;
    timer = std::thread([this] {
        internal::set_thread_name("fw:timer");
        apply_box_priority("timer");
        timer_loop();
    });
}

void Container::Core::stop_timer() {
    {
        std::lock_guard<std::mutex> lk(timer_mu);
        timer_stop = true;
    }
    timer_cv.notify_all();
    if (timer.joinable()) timer.join();
}

}  // namespace fw
