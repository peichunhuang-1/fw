#include "fw/container.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <optional>
#include <sstream>
#include <thread>

#include "fw/driver.hpp"
#include "fw/registry.hpp"
#include "model.hpp"
#include "stats.hpp"

namespace fw {

Time SystemClock::now() const {
    using namespace std::chrono;
    return Time{duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()};
}

namespace {

using Steady = std::chrono::steady_clock;
using SteadyTime = Steady::time_point;

std::int64_t ns(Steady::duration d) { return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(); }

std::string ms_text(double nanoseconds) {
    std::ostringstream os;
    os.setf(std::ios::fixed);
    os.precision(1);
    os << nanoseconds / 1e6 << " ms";
    return os.str();
}

class WorkerPool {
public:
    void start(std::size_t n) {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        for (std::size_t i = 0; i < std::max<std::size_t>(n, 1); ++i) threads_.emplace_back([this] { loop(); });
    }
    void post(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
        threads_.clear();
    }
    void detach() {
        for (auto& t : threads_) t.detach();
        threads_.clear();
    }

private:
    void loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return stop_ || !tasks_.empty(); });
                if (tasks_.empty()) return;
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> tasks_;
    std::vector<std::thread> threads_;
    bool stop_ = false;
};

// One waiting item's contribution to cross-handler blocking detection (§4.3)
struct Sample {
    SteadyTime at;
    std::int64_t wait_ns;                 // time spent runnable before starting
    std::vector<std::int64_t> busy_ns;    // per handler: time the block ran that handler during the wait
};

struct Item {
    AnyMsg msg;
    std::uint64_t seq;
    SteadyTime arrived;
    std::optional<SteadyTime> runnable_since;  // unset while blocked (§4.3 data states)
    std::vector<std::int64_t> busy_snapshot;
};

struct InputRt {
    Trigger trigger = Trigger::trigger;
    QueueSpec queue{1, QueuePolicy::drop_oldest};
    std::optional<MaxWait> max_wait;
    int handler = -1;  // trigger ports: the handler they trigger
    std::deque<Item> items;
    std::optional<AnyMsg> latest;
    internal::Counter received;
    internal::Counter dropped;
    internal::Counter blocking_warnings;
    internal::Counter discarded;  // blocked items discarded when draining
    internal::Histogram wait;     // runnable -> start
    internal::Histogram blocked;  // arrival -> runnable, blocked items only
    std::atomic<std::size_t> records{0};  // samples held, readable without the block lock
    // Cross-handler blocking detection records only on ports where it applies: trigger ports of non-reentrant
    // blocks with two or more data handlers, unless MAX_WAIT(fw::unbounded). Bounded by one stats window.
    bool track = false;
    // Arrivals since the last judgement: count and first / last time are enough for the mean interval
    std::uint64_t arrivals = 0;
    SteadyTime first_arrival;
    SteadyTime last_arrival;
    SteadyTime samples_since;  // start of the span the held samples cover
    std::deque<Sample> samples;
};

struct HandlerRt {
    const HandlerDesc* d = nullptr;
    bool tick_pending = false;
    std::uint64_t tick_seq = 0;
    Time tick_stamp;
    std::optional<SteadyTime> tick_runnable;
    SteadyTime next_tick;
    internal::Counter calls;
    internal::Counter exceptions;
    internal::Counter coalesced;
    internal::Counter discarded_ticks;
    internal::Counter exec_total_ns;
    internal::MaxNs exec_max_ns;
};

struct OutputRt {
    internal::Counter sent;
    internal::Histogram age;
    internal::Counter stamp_in_future;
};

struct BlockRt {
    std::string name;
    const BlockDescriptor* desc = nullptr;
    std::unique_ptr<BlockInstance> inst;
    std::vector<InputRt> in;
    std::vector<HandlerRt> h;
    std::vector<OutputRt> out;
    std::vector<std::vector<internal::PortRef>> targets;
    bool reentrant = false;

    std::mutex mu;
    int running = 0;
    int running_h = -1;
    SteadyTime run_start;
    std::vector<std::int64_t> busy_ns;  // per handler, cumulative

    std::thread driver;
    bool driver_done = true;  // guarded by Core::stop_mu

    bool is_driver() const { return desc->kind == BlockKind::driver; }
};

struct Work {
    BlockRt* b = nullptr;
    std::size_t h = 0;
    std::optional<std::size_t> port;
    AnyMsg trig;
    std::vector<std::optional<AnyMsg>> latest;
    Time stamp;
};

}  // namespace

struct Container::Core : std::enable_shared_from_this<Container::Core> {
    GraphSpec g;
    std::shared_ptr<Clock> clock;
    LogSink log;

    internal::Model model;
    std::vector<std::unique_ptr<BlockRt>> blocks;
    LifecycleState state = LifecycleState::unconfigured;
    std::mutex lifecycle_mu;

    WorkerPool pool;
    std::atomic<std::uint64_t> seq{0};
    std::atomic<bool> dispatch{false};    // claiming allowed: active, and while draining
    std::atomic<bool> sources_on{false};  // drivers' ok(), timers ticking

    std::mutex idle_mu;
    std::condition_variable idle_cv;
    std::size_t outstanding = 0;  // claimed works not yet finished

    std::mutex stop_mu;
    std::condition_variable stop_cv;

    std::thread timer;
    std::mutex timer_mu;
    std::condition_variable timer_cv;
    bool timer_stop = false;

    std::atomic<std::uint64_t> discarded_blocked{0};

    // External input (push) vs lifecycle. push checks sources_on before taking it (shared) and again inside;
    // deactivate turns sources_on off first and then takes it exclusively with a deadline, so it waits only
    // for the few pushes already past the first check (a reader-preferring rwlock, as on Linux, would
    // otherwise let a steady stream of pushes keep it out). configure / cleanup take it to rebuild the blocks.
    std::shared_timed_mutex ingress_mu;
    std::map<std::string, internal::PortRef> inputs_by_name;  // "block.input"

    void emit(Severity s, const std::string& msg) const {
        if (log) {
            log(s, msg);
            return;
        }
        const char* tag = s == Severity::error ? "error" : s == Severity::warning ? "warn" : "info";
        std::cerr << "[fw:" << g.box << "] [" << tag << "] " << msg << "\n";
    }

    // ---- scheduling (§4.3) ----
    static bool ready(const BlockRt& b, std::size_t h) {
        for (const auto& u : b.h[h].d->uses)
            if (!u.optional && !b.in[u.input].latest) return false;
        return true;
    }

    static std::vector<std::int64_t> busy_now(const BlockRt& b, SteadyTime now) {
        std::vector<std::int64_t> v = b.busy_ns;
        if (b.running > 0 && b.running_h >= 0) v[static_cast<std::size_t>(b.running_h)] += ns(now - b.run_start);
        return v;
    }

    static void mark_runnable(BlockRt& b, std::size_t h, SteadyTime now) {
        for (std::size_t p : b.h[h].d->trigger_ports)
            for (auto& it : b.in[p].items)
                if (!it.runnable_since) {
                    it.runnable_since = now;
                    if (b.in[p].track) it.busy_snapshot = busy_now(b, now);
                }
        if (b.h[h].tick_pending && !b.h[h].tick_runnable) b.h[h].tick_runnable = now;
    }

    std::optional<Work> claim(BlockRt& b) {
        std::lock_guard<std::mutex> lk(b.mu);
        if (!dispatch || !b.inst) return std::nullopt;
        if (!b.reentrant && b.running > 0) return std::nullopt;

        constexpr std::uint64_t none = ~std::uint64_t{0};
        std::uint64_t best = none;
        std::optional<std::size_t> best_port;
        std::optional<std::size_t> best_tick;
        for (std::size_t i = 0; i < b.in.size(); ++i) {
            auto& in = b.in[i];
            if (in.trigger == Trigger::latest || in.items.empty()) continue;
            if (!ready(b, static_cast<std::size_t>(in.handler))) continue;
            if (in.items.front().seq < best) {
                best = in.items.front().seq;
                best_port = i;
                best_tick.reset();
            }
        }
        for (std::size_t k = 0; k < b.h.size(); ++k) {
            const auto& hr = b.h[k];
            if (!hr.tick_pending || !ready(b, k)) continue;
            if (hr.tick_seq < best) {
                best = hr.tick_seq;
                best_tick = k;
                best_port.reset();
            }
        }
        if (best == none) return std::nullopt;

        const SteadyTime now = Steady::now();
        Work w;
        w.b = &b;
        if (best_port) {
            auto& in = b.in[*best_port];
            Item it = std::move(in.items.front());
            in.items.pop_front();
            w.h = static_cast<std::size_t>(in.handler);
            w.port = best_port;
            w.stamp = it.msg.stamp;
            w.trig = std::move(it.msg);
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
            auto& hr = b.h[*best_tick];
            hr.tick_pending = false;
            hr.tick_runnable.reset();
            w.h = *best_tick;
            w.stamp = hr.tick_stamp;
        }
        w.latest.resize(b.in.size());
        for (const auto& u : b.h[w.h].d->uses)
            if (b.in[u.input].latest) w.latest[u.input] = b.in[u.input].latest;
        ++b.running;
        b.running_h = static_cast<int>(w.h);
        b.run_start = now;
        {
            std::lock_guard<std::mutex> ilk(idle_mu);
            ++outstanding;
        }
        return w;
    }

    void finished_one() {
        std::lock_guard<std::mutex> lk(idle_mu);
        if (--outstanding == 0) idle_cv.notify_all();
    }

    // Single call point for every handler (§4.3 error handling): exceptions are caught here.
    bool call(BlockRt& b, std::size_t h, Invocation& inv) {
        try {
            b.inst->invoke(h, inv);
            return true;
        } catch (const std::exception& e) {
            emit(Severity::error, "block '" + b.name + "' handler '" + b.h[h].d->name + "' threw: " + e.what());
        } catch (...) {
            emit(Severity::error, "block '" + b.name + "' handler '" + b.h[h].d->name + "' threw a non-standard exception");
        }
        b.h[h].exceptions.add();
        return false;
    }

    std::vector<std::optional<AnyMsg>> execute(Work& w) {
        BlockRt& b = *w.b;
        Invocation inv;
        inv.block = b.desc;
        inv.stamp = w.stamp;
        inv.inputs.assign(b.desc->inputs.size(), nullptr);
        inv.outputs.resize(b.desc->outputs.size());
        if (w.port) inv.inputs[*w.port] = &w.trig;
        for (std::size_t i = 0; i < w.latest.size(); ++i)
            if (w.latest[i]) inv.inputs[i] = &*w.latest[i];

        const SteadyTime t0 = Steady::now();
        const bool ok = call(b, w.h, inv);
        const SteadyTime t1 = Steady::now();
        {
            std::lock_guard<std::mutex> lk(b.mu);
            auto& hr = b.h[w.h];
            hr.calls.add();
            hr.exec_total_ns.add(static_cast<std::uint64_t>(ns(t1 - t0)));
            hr.exec_max_ns.update(ns(t1 - t0));
            --b.running;
            if (!b.reentrant) b.busy_ns[w.h] += ns(t1 - b.run_start);
            if (b.running == 0) b.running_h = -1;
        }
        if (!ok) return {};  // the execution is skipped: nothing is sent
        return std::move(inv.outputs);
    }

    // Delivers to one input; returns the block to try next
    BlockRt* deliver(const internal::PortRef& ref, const AnyMsg& msg) {
        BlockRt& t = *blocks[ref.block];
        std::lock_guard<std::mutex> lk(t.mu);
        auto& in = t.in[ref.port];
        in.received.add();
        const SteadyTime now = Steady::now();
        if (in.trigger == Trigger::latest) {
            const bool had = in.latest.has_value();
            in.latest = msg;
            if (!had) {
                for (std::size_t k = 0; k < t.h.size(); ++k)
                    for (const auto& u : t.h[k].d->uses)
                        if (u.input == ref.port && ready(t, k)) mark_runnable(t, k, now);
            }
            return &t;
        }
        if (in.track) {
            if (in.arrivals++ == 0) in.first_arrival = now;
            in.last_arrival = now;
        }
        if (in.items.size() >= in.queue.depth) {
            in.dropped.add();
            if (in.queue.policy == QueuePolicy::drop_newest) return &t;
            in.items.pop_front();
        }
        Item it{msg, seq++, now, std::nullopt, {}};
        if (ready(t, static_cast<std::size_t>(in.handler))) {
            it.runnable_since = now;
            if (in.track) it.busy_snapshot = busy_now(t, now);
        }
        in.items.push_back(std::move(it));
        return &t;
    }

    void post(Work w) {
        auto self = shared_from_this();
        pool.post([self, w = std::move(w)]() mutable { self->run(std::move(w)); });
    }

    // Runs a work item, then continues inline with the first runnable downstream block (§4.3); the rest go to
    // the pool. Outputs are sent only after the handler returned (R4).
    void run(Work w) {
        for (;;) {
            BlockRt& b = *w.b;
            auto outs = execute(w);
            std::vector<BlockRt*> affected;
            for (std::size_t j = 0; j < outs.size(); ++j) {
                if (!outs[j]) continue;
                record_output(b, j, *outs[j]);
                for (const auto& ref : b.targets[j]) {
                    BlockRt* t = deliver(ref, *outs[j]);
                    if (std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
                }
            }
            std::vector<Work> next;
            for (BlockRt* t : affected)
                if (auto nw = claim(*t)) next.push_back(std::move(*nw));
            if (auto nw = claim(b)) next.push_back(std::move(*nw));
            finished_one();  // after the follow-up claims, so the box never looks quiescent in between
            if (next.empty()) return;
            for (std::size_t k = 1; k < next.size(); ++k) post(std::move(next[k]));
            w = std::move(next.front());
        }
    }

    void record_output(BlockRt& b, std::size_t j, const AnyMsg& msg) {
        auto& o = b.out[j];
        o.sent.add();
        const std::int64_t age = clock->now().ns - msg.stamp.ns;
        if (age < 0) o.stamp_in_future.add();
        else o.age.record(age);
    }

    void deliver_and_post(const std::vector<internal::PortRef>& refs, const AnyMsg& msg) {
        std::vector<BlockRt*> affected;
        for (const auto& ref : refs) {
            BlockRt* t = deliver(ref, msg);
            if (std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
        }
        for (BlockRt* t : affected)
            if (auto w = claim(*t)) post(std::move(*w));
    }

    bool wait_quiescent_until(SteadyTime deadline) {
        std::unique_lock<std::mutex> lk(idle_mu);
        return idle_cv.wait_until(lk, deadline, [this] { return outstanding == 0; });
    }

    // ---- timers and blocking detection ----
    void timer_loop() {
        SteadyTime next_stats = Steady::now() + g.stats_window;
        std::unique_lock<std::mutex> lk(timer_mu);
        while (!timer_stop) {
            SteadyTime due = next_stats;
            for (auto& bp : blocks)
                for (auto& hr : bp->h)
                    if (hr.d->kind == HandlerKind::period) due = std::min(due, hr.next_tick);
            timer_cv.wait_until(lk, due, [this] { return timer_stop; });
            if (timer_stop) break;
            lk.unlock();
            const SteadyTime now = Steady::now();
            for (auto& bp : blocks) {
                BlockRt& b = *bp;
                bool ticked = false;
                {
                    std::lock_guard<std::mutex> blk(b.mu);
                    for (std::size_t k = 0; k < b.h.size(); ++k) {
                        auto& hr = b.h[k];
                        if (hr.d->kind != HandlerKind::period || hr.next_tick > now) continue;
                        if (hr.tick_pending) {
                            hr.coalesced.add();
                        } else {
                            hr.tick_pending = true;
                            hr.tick_seq = seq++;
                            hr.tick_stamp = clock->now();
                            if (ready(b, k)) hr.tick_runnable = now;
                            ticked = true;
                        }
                        hr.next_tick += hr.d->period->period;
                        if (hr.next_tick <= now) hr.next_tick = now + hr.d->period->period;  // skip missed ticks
                    }
                }
                if (ticked)
                    if (auto w = claim(b)) post(std::move(*w));
            }
            if (now >= next_stats) {
                detect_blocking(now);
                next_stats = now + g.stats_window;
            }
            lk.lock();
        }
    }

    // Cross-handler blocking detection (§4.3), evaluated once per stats window. With the default allowed wait
    // (mean arrival interval) a port is judged only once it has detection_min_samples samples, accumulated
    // over as many windows as needed; with an explicit MAX_WAIT the user set the threshold, so any sample counts.
    void detect_blocking(SteadyTime now) {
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
                    const std::size_t needed = explicit_wait ? 1 : std::max<std::size_t>(g.detection_min_samples, 2);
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
                                       "); consider splitting the high-rate work into its own block (§5)");
                }
            }
            for (const auto& w : warnings) emit(Severity::warning, w);
        }
    }

    void start_timer() {
        const SteadyTime now = Steady::now();
        for (auto& bp : blocks) {
            for (auto& hr : bp->h)
                if (hr.d->kind == HandlerKind::period) hr.next_tick = now + hr.d->period->period;
            for (auto& in : bp->in) in.samples_since = now;
        }
        timer_stop = false;
        timer = std::thread([this] { timer_loop(); });
    }

    void stop_timer() {
        {
            std::lock_guard<std::mutex> lk(timer_mu);
            timer_stop = true;
        }
        timer_cv.notify_all();
        if (timer.joinable()) timer.join();
    }

    // ---- lifecycle callbacks ----
    bool run_lifecycle(HandlerKind kind) {
        bool ok = true;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (b.is_driver()) continue;
            for (std::size_t k = 0; k < b.h.size(); ++k) {
                if (b.h[k].d->kind != kind) continue;
                Invocation inv;
                inv.block = b.desc;
                inv.stamp = clock->now();
                inv.inputs.assign(b.desc->inputs.size(), nullptr);
                inv.outputs.resize(b.desc->outputs.size());
                ok = call(b, k, inv) && ok;
                b.h[k].calls.add();
            }
        }
        return ok;
    }

    // ---- drivers ----
    class DriverCtx final : public DriverContext {
    public:
        DriverCtx(std::shared_ptr<Core> core, BlockRt* b) : core_(std::move(core)), b_(b) {}
        bool ok() const override { return core_->sources_on.load(); }
        bool sleep_for(Duration d) override {
            std::unique_lock<std::mutex> lk(core_->stop_mu);
            core_->stop_cv.wait_for(lk, d, [this] { return !core_->sources_on.load(); });
            return ok();
        }
        const BlockDescriptor& descriptor() const override { return *b_->desc; }

    protected:
        void emit_any(std::size_t output, AnyMsg msg) override {
            if (!core_->dispatch) return;  // the box is no longer active
            core_->record_output(*b_, output, msg);
            core_->deliver_and_post(b_->targets[output], msg);
        }

    private:
        std::shared_ptr<Core> core_;
        BlockRt* b_;
    };

    void start_drivers() {
        for (auto& bp : blocks) {
            BlockRt* b = bp.get();
            if (!b->is_driver()) continue;
            {
                std::lock_guard<std::mutex> lk(stop_mu);
                b->driver_done = false;
            }
            auto self = shared_from_this();
            b->driver = std::thread([self, b] {
                DriverCtx ctx(self, b);
                try {
                    b->desc->run(ctx);
                } catch (const std::exception& e) {
                    self->emit(Severity::error, "driver '" + b->name + "' threw: " + e.what());
                } catch (...) {
                    self->emit(Severity::error, "driver '" + b->name + "' threw a non-standard exception");
                }
                if (self->sources_on)
                    self->emit(Severity::error, "driver '" + b->name +
                                                    "' returned while the box is active; a finite driver ends with "
                                                    "ctx.eos() (M3), otherwise this is an error (§4.7)");
                {
                    std::lock_guard<std::mutex> lk(self->stop_mu);
                    b->driver_done = true;
                }
                self->stop_cv.notify_all();
            });
        }
    }

    bool join_drivers_until(SteadyTime deadline) {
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

    // ---- building the runtime ----
    void build() {
        blocks.clear();
        for (std::size_t bi = 0; bi < g.blocks.size(); ++bi) {
            auto b = std::make_unique<BlockRt>();
            b->name = g.blocks[bi].name;
            b->desc = model.desc[bi];
            b->targets = model.targets[bi];
            b->out = std::vector<OutputRt>(b->desc->outputs.size());
            if (!b->is_driver()) {
                const auto& d = *b->desc;
                b->inst = d.create();
                b->reentrant = d.options.reentrant;
                b->in = std::vector<InputRt>(d.inputs.size());
                for (std::size_t i = 0; i < d.inputs.size(); ++i) {
                    auto& in = b->in[i];
                    in.trigger = d.inputs[i].trigger;
                    in.queue = model.queue[bi][i];
                    in.max_wait = model.max_wait[bi][i];
                    if (d.inputs[i].init) in.latest = d.inputs[i].init;
                }
                b->h = std::vector<HandlerRt>(d.handlers.size());
                for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                    b->h[k].d = &d.handlers[k];
                    for (std::size_t p : d.handlers[k].trigger_ports) b->in[p].handler = static_cast<int>(k);
                }
                b->busy_ns.assign(d.handlers.size(), 0);
                const bool detect = !b->reentrant && d.data_handlers() >= 2;
                for (auto& in : b->in)
                    in.track = detect && in.trigger != Trigger::latest && !(in.max_wait && in.max_wait->unbounded);
            }
            blocks.push_back(std::move(b));
        }
        inputs_by_name.clear();
        for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
            if (blocks[bi]->is_driver()) continue;
            const auto& ins = blocks[bi]->desc->inputs;
            for (std::size_t i = 0; i < ins.size(); ++i) inputs_by_name[blocks[bi]->name + "." + ins[i].name] = {bi, i};
        }
    }
};

// ---- Container ----

Container::Container(GraphSpec graph) : Container(std::move(graph), Options{}) {}

Container::Container(GraphSpec graph, Options options) : core_(std::make_shared<Core>()) {
    core_->g = std::move(graph);
    core_->clock = options.clock ? options.clock : std::make_shared<SystemClock>();
    core_->log = std::move(options.log);
}

Container::~Container() {
    if (!core_) return;
    if (core_->state == LifecycleState::needs_restart) {
        // Threads that did not return still use the core; keep it alive until the process is restarted (§5).
        core_->pool.detach();
        for (auto& bp : core_->blocks)
            if (bp->driver.joinable()) bp->driver.detach();
        new std::shared_ptr<Core>(core_);  // intentional leak
        return;
    }
    shutdown();
}

LoadReport Container::validate() const {
    LoadReport r;
    auto m = internal::resolve(core_->g, r);
    if (r.ok()) internal::check(core_->g, m, r);
    return r;
}

LifecycleState Container::state() const {
    std::lock_guard<std::mutex> lk(core_->lifecycle_mu);
    return core_->state;
}

Result Container::configure() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::unconfigured) {
        c.emit(Severity::error, "configure: the box is not unconfigured");
        return Result::error;
    }
    LoadReport r;
    c.model = internal::resolve(c.g, r);
    if (r.ok()) internal::check(c.g, c.model, r);
    for (const auto& w : r.warnings) c.emit(Severity::warning, w);
    for (const auto& e : r.errors) c.emit(Severity::error, e);
    if (!r.ok()) return Result::error;

    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        c.build();
    }
    c.pool.start(c.g.workers);
    c.dispatch = false;
    if (!c.run_lifecycle(HandlerKind::configure)) {
        c.pool.stop();
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        c.blocks.clear();
        c.inputs_by_name.clear();
        return Result::error;
    }
    c.state = LifecycleState::inactive;
    return Result::ok;
}

Result Container::activate() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::inactive) {
        c.emit(Severity::error, "activate: the box is not inactive");
        return Result::error;
    }
    if (!c.run_lifecycle(HandlerKind::activate)) return Result::error;
    // M4: filesystem sources send their initial values here, before drivers and timers start (§5)
    c.dispatch = true;
    c.sources_on = true;
    c.start_timer();
    c.start_drivers();
    c.state = LifecycleState::active;
    return Result::ok;
}

Result Container::deactivate() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::active) {
        c.emit(Severity::error, "deactivate: the box is not active");
        return Result::error;
    }
    const SteadyTime deadline = Steady::now() + c.g.stop_timeout;

    // 1. stop the sources: external input, drivers, timers
    c.sources_on = false;  // new pushes return false without taking the lock
    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu, deadline);  // pushes already in flight
        if (!ingress.owns_lock()) {
            c.emit(Severity::error, "deactivate: external input did not stop within stop_timeout; the process must be restarted");
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
    }
    c.stop_cv.notify_all();
    c.stop_timer();
    if (!c.join_drivers_until(deadline)) {
        c.state = LifecycleState::needs_restart;
        return Result::restart_required;
    }

    // 2. drain: process everything already in the box until it is quiescent (§4.3)
    for (;;) {
        if (!c.wait_quiescent_until(deadline)) {
            c.emit(Severity::error, "deactivate: the box did not drain within stop_timeout; the process must be restarted");
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
        // Blocked data can no longer become runnable (sync groups arrive with M5; nothing here produces new data)
        std::uint64_t discarded = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            for (auto& in : bp->in) {
                discarded += in.items.size();
                in.discarded.add(in.items.size());
                in.items.clear();
            }
            for (auto& hr : bp->h) {
                if (hr.tick_pending) {
                    ++discarded;
                    hr.discarded_ticks.add();
                }
                hr.tick_pending = false;
                hr.tick_runnable.reset();
            }
        }
        if (discarded) {
            c.discarded_blocked += discarded;
            c.emit(Severity::warning, "deactivate: discarded " + std::to_string(discarded) +
                                          " blocked item(s) whose latest inputs never arrived");
        }
        break;
    }
    c.dispatch = false;

    // 3. lifecycle callback
    c.run_lifecycle(HandlerKind::deactivate);
    c.state = LifecycleState::inactive;
    return Result::ok;
}

Result Container::cleanup() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::inactive) {
        c.emit(Severity::error, "cleanup: the box is not inactive");
        return Result::error;
    }
    c.run_lifecycle(HandlerKind::cleanup);
    c.pool.stop();
    std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    c.blocks.clear();  // clean restart: instances, queues and latest values are destroyed (§5)
    c.inputs_by_name.clear();
    c.state = LifecycleState::unconfigured;
    return Result::ok;
}

Result Container::shutdown() {
    LifecycleState s = state();
    if (s == LifecycleState::needs_restart) return Result::restart_required;
    if (s == LifecycleState::active) {
        Result r = deactivate();
        if (r != Result::ok) return r;
        s = state();
    }
    if (s == LifecycleState::inactive) {
        Result r = cleanup();
        if (r != Result::ok) return r;
    }
    std::lock_guard<std::mutex> lk(core_->lifecycle_mu);
    if (core_->state == LifecycleState::unconfigured) core_->state = LifecycleState::finalized;
    return Result::ok;
}

bool Container::push_any(const std::string& port, AnyMsg msg) {
    auto& c = *core_;
    if (!c.sources_on) return false;  // only while active (§5); checked before the lock so that a stopped box
                                      // is never contended by a stream of pushes
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) return false;  // deactivate started between the check and the lock
    auto it = c.inputs_by_name.find(port);
    if (it == c.inputs_by_name.end()) return false;
    if (c.blocks[it->second.block]->desc->inputs[it->second.port].type != msg.type) return false;
    c.deliver_and_post({it->second}, msg);
    return true;
}

bool Container::wait_quiescent(Duration timeout) {
    return core_->wait_quiescent_until(Steady::now() + timeout);
}

BoxStats Container::stats() const {
    BoxStats s;
    auto& c = *core_;
    // Only guards the blocks' lifetime (configure / cleanup); no scheduler lock is taken (§4.11)
    std::shared_lock<std::shared_timed_mutex> lk(c.ingress_mu);
    for (auto& bp : c.blocks) {
        for (std::size_t j = 0; j < bp->out.size(); ++j) {
            const auto& o = bp->out[j];
            s.outputs.push_back({bp->name, bp->desc->outputs[j].name, o.sent.get(), o.age.snapshot(), o.stamp_in_future.get()});
        }
        if (bp->is_driver()) continue;
        for (std::size_t i = 0; i < bp->in.size(); ++i) {
            const auto& in = bp->in[i];
            s.ports.push_back({bp->name, bp->desc->inputs[i].name, in.received.get(), in.dropped.get(), in.discarded.get(),
                               in.track, in.records.load(std::memory_order_relaxed), in.wait.snapshot(),
                               in.blocked.snapshot()});
        }
        for (std::size_t k = 0; k < bp->h.size(); ++k) {
            const auto& hr = bp->h[k];
            std::uint64_t warnings = 0;
            for (std::size_t p : hr.d->trigger_ports) warnings += bp->in[p].blocking_warnings.get();
            s.handlers.push_back({bp->name, hr.d->name, hr.calls.get(), hr.exceptions.get(), hr.coalesced.get(),
                                  hr.discarded_ticks.get(), warnings, Duration(static_cast<std::int64_t>(hr.exec_total_ns.get())),
                                  Duration(hr.exec_max_ns.get())});
        }
    }
    s.discarded_blocked = c.discarded_blocked;
    return s;
}

}  // namespace fw
