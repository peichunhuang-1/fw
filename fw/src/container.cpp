#include "fw/container.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

#include "fw/driver.hpp"
#include "fw/priority.hpp"
#include "fw/registry.hpp"
#include "model.hpp"
#include "stats.hpp"
#include "tap_ring.hpp"
#include "threads.hpp"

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

// Waits until an atomic counter is zero. The side that brings it to zero notifies without taking mu (it may be a
// higher-priority thread than the waiter, §5), so a notify can fall between the waiter's check and its wait: the
// short wait bounds that delay.
inline bool wait_counter_zero(const std::atomic<std::size_t>& n, std::mutex& mu, std::condition_variable& cv,
                              SteadyTime deadline) {
    std::unique_lock<std::mutex> lk(mu);
    while (n.load() != 0) {
        const SteadyTime now = Steady::now();
        if (now >= deadline) return false;
        cv.wait_until(lk, std::min(deadline, now + std::chrono::milliseconds(2)));
    }
    return true;
}

class WorkerPool {
public:
    WorkerPool() = default;
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    ~WorkerPool() {
        if (!threads_.empty()) stop();
    }
    // init runs first on each worker (the box priority, §5)
    void start(std::size_t n, std::function<void()> init = {}) {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        for (std::size_t i = 0; i < std::max<std::size_t>(n, 1); ++i)
            threads_.emplace_back([this, init] {
                if (init) init();
                loop();
            });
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

// fw::parallel_for (§4.3): set on every thread while it runs a parallel body (nested calls run sequentially)
thread_local bool in_parallel = false;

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
    enum class Kind { data, reply, request };
    Kind kind = Kind::data;  // reply / request: the internal queues of a CALLS / SERVES port (§4.3)
    std::string name;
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
    internal::Counter expired;    // request queues: requests whose call ended before the provider took them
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
    // input_timeout (§5), ROS clock, guarded by BlockRt::mu
    std::optional<std::int64_t> timeout_ns;
    std::int64_t last_seen_ns = 0;  // ROS time of the last arrival (activate counts as one)
    bool timed_out = false;
    std::atomic<bool> upstream_ended{false};  // EOS reached this port (any trigger): input_timeout stops (§5)
};

struct HandlerRt {
    const HandlerDesc* d = nullptr;
    bool tick_pending = false;
    std::uint64_t tick_seq = 0;
    Time tick_stamp;
    std::optional<SteadyTime> tick_runnable;
    std::int64_t next_tick_ns = 0;  // the next tick, ROS time (§4.3); 0 until the clock has a time
    internal::Counter calls;
    internal::Counter exceptions;
    internal::Counter coalesced;
    internal::Counter discarded_ticks;
    internal::Counter exec_total_ns;
    internal::MaxNs exec_max_ns;
};

// A tapped output (§4.10)
struct TapRt {
    std::size_t index = 0;
    TapEndpoint ep;                  // flags below are the current ones
    const WireCodec* codec = nullptr;
    std::atomic<bool> record{false}, publish{false};
    internal::Counter queued, written, dropped, failed, stamp_invalid, bytes;
    std::atomic<bool> drop_logged{false}, fail_logged{false};
};

struct OutputRt {
    internal::Counter sent;
    internal::Histogram age;
    internal::Counter stamp_in_future;
    std::atomic<TapRt*> tap{nullptr};  // set once per configure; on while record or publish
};

// Cross-box connections (§4.3)
struct RemoteOutRt {
    internal::Counter sent, failed, bytes;
    internal::MaxNs max_bytes;
    internal::Histogram serialize;
    std::atomic<bool> logged{false};  // the first failure is logged, the rest counted
};

struct RemoteInRt {
    internal::Counter received, lost, not_active, type_mismatch, malformed;
};

// ROS boundary ports (§4.7 §4.12)
struct RosInRt {
    internal::Counter received, zero_stamp, not_active, malformed, qos_incompatible;
    std::atomic<bool> zero_logged{false};
};

struct RosOutRt {
    internal::Counter sent, failed, qos_incompatible;
    internal::Histogram serialize;
    std::atomic<bool> logged{false};
};

struct CallRt {
    std::size_t inflight = 0;  // guarded by BlockRt::mu
    // Replies between the end of the call (inflight decremented) and their reply queue, guarded by BlockRt::mu:
    // EOS must not take the call port as done in between (§4.3)
    std::size_t in_transit = 0;
    internal::Counter sent, busy, unavailable, timeouts, abandoned, failed, ok, late, orphaned;
};

struct BlockRt {
    std::size_t index = 0;
    std::size_t n_in = 0;  // data inputs; reply queues follow, then request queues
    bool retry_claim = false;  // claim_locked popped an expired request; pick again
    std::string name;
    const BlockDescriptor* desc = nullptr;
    std::unique_ptr<BlockInstance> inst;
    std::vector<InputRt> in;
    std::vector<HandlerRt> h;
    std::vector<OutputRt> out;
    std::vector<std::vector<internal::PortRef>> targets;
    std::vector<std::optional<std::size_t>> remote;  // per output: its cross-box publisher (index into remote_out)
    std::vector<std::optional<std::size_t>> ros_out; // ROS output blocks, per input: index into ros_out
    bool reentrant = false;

    std::mutex mu;
    int running = 0;
    int running_h = -1;
    SteadyTime run_start;
    std::vector<std::int64_t> busy_ns;  // per handler, cumulative

    std::vector<CallRt> calls;

    // Threads (§4.3)
    std::size_t threads = 1;              // THREADS after the graph's override
    std::mutex pool_mu;
    std::unique_ptr<WorkerPool> pool;     // fw::parallel_for: THREADS - 1 threads, made on first use
    std::atomic<std::size_t> pool_size{0};
    std::int64_t configure_created = 0;   // threads added by its constructor and lifecycle callbacks at configure
    bool thread_warned = false;

    // Health (§5). Writers are the box's own threads (handlers, ROS callbacks) and take health_write_mu among
    // themselves; stats() reads without a lock (a lower-priority reader never holds up a writer, §5 priority).
    // Each change publishes a new immutable snapshot; old ones are freed by a writer once no reader is copying.
    struct HealthSnap {
        std::array<Health, kHealthSources> level{};
        std::array<std::string, kHealthSources> message;
        std::size_t worst() const {  // index of the worst source (the first of equals)
            std::size_t w = 0;
            for (std::size_t i = 1; i < kHealthSources; ++i)
                if (level[i] > level[w]) w = i;
            return w;
        }
    };
    std::mutex health_write_mu;
    std::vector<std::unique_ptr<HealthSnap>> health_snaps;  // writers only; the last one is current
    std::atomic<const HealthSnap*> health{nullptr};         // null: ok, no message
    mutable std::atomic<int> health_readers{0};

    HealthSnap read_health() const {
        health_readers.fetch_add(1);
        const HealthSnap* p = health.load();
        HealthSnap r = p ? *p : HealthSnap{};
        health_readers.fetch_sub(1);
        return r;
    }

    std::string last_exception;          // guarded by health_write_mu
    std::atomic<std::uint64_t> exceptions_in_window{0};

    // on_error (§5). The restart state is guarded by mu (claim reads it). An algorithm's restart: backoff ->
    // idle (waiting for running handlers and their outputs) -> running (rebuilding on a worker, holding the
    // block); from scheduling to the end it counts as unfinished work. A driver's: backoff, then a new thread.
    OnError on_error = OnError::report;
    std::optional<Duration> restart_backoff, restart_window;
    std::optional<std::size_t> max_restarts;
    enum class Restart { none, backoff, idle, running };
    Restart restart = Restart::none;
    SteadyTime restart_due;
    SteadyTime restart_idle_since;
    bool restart_off = false;            // gave up: max_restarts reached, or a handler never returned
    std::deque<SteadyTime> restart_times;
    std::atomic<std::uint64_t> inst_gen{1};  // the instance; calls remember it (CallRecord::caller_gen)
    internal::Counter restarts, restart_ns;

    std::thread driver;
    bool driver_done = true;  // guarded by Core::stop_mu
    std::atomic<bool> eos_called{false};  // the driver called ctx.eos() (§4.3)
    ReplayBinding replay;                 // mcap drivers (§4.7)

    // EOS (§4.3), reset at activate. Guarded by Core::eos_mu, except where noted.
    std::vector<char> in_connected;     // per data input: it has an upstream (fixed at build)
    std::vector<std::optional<internal::PortRef>> in_upstream;  // per data input: its in-box upstream output
    std::vector<char> in_ended;         // per data input: its upstream ended, or it has none
    std::vector<char> h_done;           // per handler: data / reply / serve handlers that can no longer run
    std::vector<char> call_done;        // per call port: no handler can call it any more
    std::vector<char> out_ended;        // per output
    bool eos_waits = false;             // a handler waits for an upstream or a caller; else the sources rule (fixed)
    std::atomic<bool> ended{false};     // claim reads it under mu
    bool finishing = false;             // guarded by mu: ON_EOS posted or running; claim refuses
    std::vector<int> h_running;         // guarded by mu: running executions per handler
    std::vector<std::size_t> held;      // guarded by mu: per serve port, requests taken and not answered

    bool is_driver() const { return desc->kind == BlockKind::driver; }
    bool is_ros_output() const { return desc->kind == BlockKind::ros_output; }

    // ROS service blocks (§4.7)
    internal::Counter srv_requests, srv_unanswered, srv_unavailable;
};

struct Work {
    BlockRt* b = nullptr;
    std::size_t h = 0;
    bool eos_finish = false;  // ON_EOS (§4.3): the block ends when it returns
    bool ok = true;           // set by execute
    std::string error;
    std::optional<std::size_t> port;
    AnyMsg trig;
    std::vector<std::optional<AnyMsg>> latest;
    Time stamp;
};

}  // namespace

struct PendingCall {
    std::size_t port;
    AnyMsg request;
};

struct DeferredReply {
    std::shared_ptr<detail::CallRecord> record;
    CallStatus status;
    AnyMsg response;
    std::string error;
};

const char* to_string(HealthSource s) {
    switch (s) {
        case HealthSource::report: return "report";
        case HealthSource::exceptions: return "exceptions";
        case HealthSource::driver: return "driver";
        case HealthSource::lifecycle: return "lifecycle";
        case HealthSource::input: return "input";
        case HealthSource::ros: return "ros";
    }
    return "unknown";
}

const char* to_string(Health h) {
    switch (h) {
        case Health::ok: return "ok";
        case Health::degraded: return "degraded";
        case Health::error: return "error";
    }
    return "unknown";
}

const char* to_string(CallStatus s) {
    switch (s) {
        case CallStatus::ok: return "ok";
        case CallStatus::failed: return "failed";
        case CallStatus::timeout: return "timeout";
        case CallStatus::unavailable: return "unavailable";
        case CallStatus::busy: return "busy";
        case CallStatus::abandoned: return "abandoned";
    }
    return "unknown";
}

struct Container::Core : detail::CallSink, std::enable_shared_from_this<Container::Core> {
    GraphSpec g;
    std::shared_ptr<Clock> clock;
    LogSink log;
    std::string box_name;  // the box this container runs
    LoadReport box_report; // choosing the box failed: reported by validate / configure
    BoxSpec box;           // its settings
    std::function<std::size_t(std::size_t, const AnyMsg&)> egress;
    std::function<void(std::size_t, const AnyMsg&)> ros_egress;
    std::function<std::function<void()>(std::size_t, const AnyMsg&, RosCallDone)> ros_call;
    std::function<void(std::size_t, const TapEndpoint&, const AnyMsg&, const std::uint8_t*, std::size_t)> tap_sink;

    // Taps (§4.10): entries live from configure to cleanup (pointers stay valid); one tap thread per box
    std::mutex tap_mu;
    std::vector<std::unique_ptr<TapRt>> taps;
    struct TapItem {
        TapRt* tap = nullptr;
        AnyMsg msg;
        bool record = false, publish = false;
    };
    // The tap queue is lock-free for senders (§4.10): a worker never waits for the tap thread, whatever its
    // priority. tq_mu and the condition variables are only for the tap thread and for waiting on it.
    internal::TapRing<TapItem> tq;
    std::atomic<std::size_t> tq_pending{0};      // queued or being written: unfinished work (§4.3 idle)
    std::atomic<std::uint64_t> tq_discard{0};    // items queued before this position are dropped (deactivate)
    std::mutex tq_mu;
    std::condition_variable tq_cv;    // items, stop
    std::mutex tq_idle_mu;            // waiters for tq_idle only (the tap thread never holds it)
    std::condition_variable tq_idle;  // nothing queued or being written
    bool tq_stop = false;
    std::thread tap_thread;

    internal::Model model;  // this box only (restricted), with its cross-box connections
    std::vector<RemoteOutRt> rout;  // per model.remote_out; rebuilt under blocks_mu
    // per model.remote_in. Replaced at configure; read without locks by pushes that are turned away while
    // the box is not active, so it is swapped atomically rather than guarded by ingress_mu.
    std::shared_ptr<std::vector<RemoteInRt>> rin = std::make_shared<std::vector<RemoteInRt>>();
    // per model.ros_in / ros_out; swapped atomically like rin (receives and QoS events come from ROS threads)
    std::shared_ptr<std::vector<RosInRt>> rosin = std::make_shared<std::vector<RosInRt>>();
    std::shared_ptr<std::vector<RosOutRt>> rosout = std::make_shared<std::vector<RosOutRt>>();
    std::vector<std::unique_ptr<BlockRt>> blocks;
    LifecycleState state = LifecycleState::unconfigured;
    std::mutex lifecycle_mu;

    WorkerPool pool;
    std::atomic<std::uint64_t> seq{0};
    std::atomic<bool> dispatch{false};    // claiming allowed: active, and while draining
    std::atomic<bool> sources_on{false};  // drivers' ok(), timers ticking

    // Claimed works not yet finished (§4.3 quiescent). Counted without a lock, so a worker never waits for a
    // lower-priority thread that waits for quiescence (§5 priority); idle_mu is only for the waiters.
    std::atomic<std::size_t> outstanding{0};
    std::mutex idle_mu;
    std::condition_variable idle_cv;

    std::mutex stop_mu;
    std::condition_variable stop_cv;

    std::thread timer;
    std::mutex timer_mu;
    std::condition_variable timer_cv;
    bool timer_stop = false;
    bool timer_kick = false;  // a new call deadline: re-evaluate when to wake

    std::atomic<std::uint64_t> discarded_blocked{0};

    // Health (§5): observers, and the box's own error (stopped by stop_box, a lifecycle callback threw at cleanup)
    std::function<void()> health_changed;
    std::function<void(const std::string&)> stop_request;
    std::function<void()> self_stop;   // Container::deactivate, when stop_request is unset
    std::thread stopper;               // runs self_stop; joined by shutdown
    std::mutex driver_restart_mu;
    // PERIOD on the ROS clock (§4.3), timer thread only
    std::int64_t last_ros_ns = 0;
    SteadyTime activated_at;
    bool clock_warned = false;
    std::atomic<bool> stop_pending{false};
    std::mutex box_health_mu;
    std::string box_error;

    // EOS (§4.3), per activation. eos_mu comes before any BlockRt::mu.
    std::mutex eos_mu;
    std::atomic<bool> eos_any{false};          // an EOS happened in this activation
    std::atomic<bool> eos_quiescence{false};   // a block waits for every source to end and the box to be quiescent
    std::atomic<bool> eos_task{false};         // that check is posted
    std::atomic<bool> eos_complete{false};     // every block ended
    std::vector<char> remote_ended;            // per model.remote_in
    // per block, per serve port: the (caller block, call port) pairs calling it
    std::vector<std::vector<std::vector<std::pair<std::size_t, std::size_t>>>> callers;
    std::vector<BlockRt*> trigger_sources;     // drivers, ROS inputs feeding trigger / sync inputs, ros_service_in
    std::vector<std::size_t> trigger_remotes;  // cross-box inputs feeding trigger / sync inputs
    std::function<void(std::size_t)> remote_output_ended;
    std::function<void()> eos_done_cb;

    // Replay (§4.7): the clock an mcap driver plays, lossless mode (no data age), the last replayed stamp
    std::function<void(Time)> clock_sink;
    std::atomic<bool> replay_lossless{false};
    std::atomic<std::int64_t> replay_last_ns{0};

    // Call connections (§4.3). generation changes at cleanup, so replies to calls of a previous run are ignored;
    // blocks_mu guards the blocks' lifetime for threads outside the scheduler (replies, timeouts, stats).
    std::atomic<std::uint64_t> generation{1};
    std::shared_timed_mutex blocks_mu;
    std::mutex calls_mu;
    std::multimap<SteadyTime, std::shared_ptr<detail::CallRecord>> pending;  // by deadline

    // The handler context of the invocation running on this thread; replies made inside a handler are
    // deferred until it returns (R4)
    class InvCtx;
    static thread_local InvCtx* current;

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
        std::cerr << "[fw:" << box_name << "] [" << tag << "] " << msg << "\n";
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

    // Removes queued requests whose call already ended (the caller timed out): the provider never sees them,
    // and they do not take room from live requests (§4.3). Caller holds b.mu.
    static void purge_expired(InputRt& in) {
        if (in.kind != InputRt::Kind::request) return;
        const auto n = in.items.size();
        in.items.erase(std::remove_if(in.items.begin(), in.items.end(),
                                      [](const Item& it) {
                                          return static_cast<const detail::RequestAny*>(it.msg.data.get())
                                                     ->record->state.load() == detail::CallRecord::done;
                                      }),
                       in.items.end());
        in.expired.add(n - in.items.size());
    }

    std::optional<Work> claim(BlockRt& b) {
        std::lock_guard<std::mutex> lk(b.mu);
        if (!dispatch || !b.inst || b.restart != BlockRt::Restart::none || b.finishing || b.ended) return std::nullopt;
        if (!b.reentrant && b.running > 0) return std::nullopt;
        for (;;) {
            if (auto w = claim_locked(b)) return w;
            if (!b.retry_claim) return std::nullopt;
        }
    }

    std::optional<Work> claim_locked(BlockRt& b) {
        b.retry_claim = false;
        for (auto& in : b.in) purge_expired(in);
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
            if (in.kind == InputRt::Kind::request) {
                // The provider takes the request: from now until it answers, the call is in progress and keeps
                // the box from being quiescent. A request still blocked in the queue is blocked data (§4.3).
                auto& rec = static_cast<const detail::RequestAny*>(w.trig.data.get())->record;
                int expected = detail::CallRecord::queued;
                if (!rec->state.compare_exchange_strong(expected, detail::CallRecord::held)) {
                    // The call timed out after the purge above: skip it and pick again
                    in.expired.add();
                    b.retry_claim = true;
                    return std::nullopt;
                }
                ++b.held[*best_port - b.n_in - b.calls.size()];  // the provider's EOS waits for it (§4.3)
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
        ++b.h_running[w.h];
        b.running_h = static_cast<int>(w.h);
        b.run_start = now;
        outstanding.fetch_add(1);
        return w;
    }

    // Without idle_mu: a waiter that misses this notify sees the count on its next short wait (wait_counter_zero)
    void finished_one() {
        if (outstanding.fetch_sub(1) == 1) {
            idle_cv.notify_all();
            if (eos_quiescence) post_eos_quiescent();  // a block's EOS waits for this (§4.3)
        }
    }

    class InvCtx final : public Context {
    public:
        InvCtx(Core& c, BlockRt& b, std::size_t h, Time stamp) : c_(c), b_(b), h_(h), stamp_(stamp) {}
        void report(Health h, std::string message) override {
            c_.set_health(b_, HealthSource::report, h, std::move(message));
        }
        std::size_t threads() const override { return b_.threads; }
        void parallel_chunks(std::size_t begin, std::size_t end, std::size_t grain,
                             const std::function<void(std::size_t, std::size_t)>& chunk) override {
            c_.parallel(b_, begin, end, grain, chunk);
        }

        std::vector<PendingCall> calls;
        std::vector<DeferredReply> replies;

    protected:
        void call_any(std::string_view port, TypeId type, std::shared_ptr<void> payload) override {
            if (in_parallel)
                throw std::logic_error("fw: ctx.call inside fw::parallel_for; make the call from the handler itself (§4.3)");
            const auto& cs = b_.desc->calls;
            std::size_t k = 0;
            while (k < cs.size() && cs[k].name != port) ++k;
            if (k == cs.size())
                throw std::invalid_argument("fw: block '" + b_.name + "' has no CALLS port '" + std::string(port) + "'");
            const auto& allowed = b_.h[h_].d->calls;
            if (std::find(allowed.begin(), allowed.end(), k) == allowed.end())
                throw std::logic_error("fw: handler '" + b_.h[h_].d->name + "' calls '" + std::string(port) +
                                       "' without listing it in its USES (§4.1)");
            if (type != cs[k].request)
                throw std::invalid_argument("fw: call '" + std::string(port) + "' takes " + std::string(cs[k].request) +
                                            ", got " + std::string(type));
            calls.push_back({k, AnyMsg{type, stamp_, nullptr, std::move(payload)}});  // the request inherits the stamp
        }

    private:
        Core& c_;
        BlockRt& b_;
        std::size_t h_;
        Time stamp_;
    };

    // Single call point for every handler (§4.3 error handling): exceptions are caught here.
    bool call(BlockRt& b, std::size_t h, Invocation& inv, InvCtx& ctx, std::string* error = nullptr) {
        struct Current {
            explicit Current(InvCtx* c) { current = c; }
            ~Current() { current = nullptr; }
        } scope(&ctx);
        inv.ctx = &ctx;
        std::string what;
        try {
            b.inst->invoke(h, inv);
            return true;
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
            what = "a non-standard exception";
        }
        emit(Severity::error, "block '" + b.name + "' handler '" + b.h[h].d->name + "' threw: " + what);
        b.h[h].exceptions.add();
        if (error) *error = what;
        return false;
    }

    std::vector<std::optional<AnyMsg>> execute(Work& w) {
        BlockRt& b = *w.b;
        Invocation inv;
        inv.block = b.desc;
        inv.stamp = w.stamp;
        inv.inputs.assign(b.desc->inputs.size(), nullptr);
        inv.outputs.resize(b.desc->outputs.size());
        if (w.port && *w.port < b.n_in) inv.inputs[*w.port] = &w.trig;
        else if (w.port) inv.trigger = &w.trig;  // a reply or a request
        for (std::size_t i = 0; i < b.n_in; ++i)
            if (w.latest[i]) inv.inputs[i] = &*w.latest[i];

        InvCtx ctx(*this, b, w.h, w.stamp);
        const SteadyTime t0 = Steady::now();
        std::string error;
        const bool ok = call(b, w.h, inv, ctx, &error);
        const SteadyTime t1 = Steady::now();
        if (!ok) note_exception(b, w.h, error);  // degraded (§5); not an error by itself
        w.ok = ok;
        if (!ok) w.error = error;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            auto& hr = b.h[w.h];
            hr.calls.add();
            hr.exec_total_ns.add(static_cast<std::uint64_t>(ns(t1 - t0)));
            hr.exec_max_ns.update(ns(t1 - t0));
            // The block stays claimed (running) until its outputs are sent, see run(); only the busy time ends here
            if (!b.reentrant) b.busy_ns[w.h] += ns(t1 - b.run_start);
            if (b.running == 1) b.running_h = -1;
        }
        // R4: calls and replies leave after the handler returned. Calls of a failed execution are not sent
        // (like its outputs); replies are, since every call must get exactly one (§4.3).
        if (ok)
            for (auto& pc : ctx.calls) send_call(b, pc.port, std::move(pc.request));
        for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
        if (!ok) return {};  // the execution is skipped: nothing is sent
        return std::move(inv.outputs);
    }

    // ---- call connections (§4.3) ----
    void complete(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response, std::string error) override {
        if (current) {
            current->replies.push_back({r, s, std::move(response), std::move(error)});
            return;
        }
        finish_call(r, s, std::move(response), std::move(error));
    }

    void deliver_reply(BlockRt& b, std::size_t k, detail::ReplyAny reply) {
        const Time stamp = reply.request.stamp;  // the reply inherits the request's stamp
        AnyMsg m{type_id<detail::ReplyAny>(), stamp, nullptr, std::make_shared<detail::ReplyAny>(std::move(reply))};
        deliver_and_post({{b.index, b.n_in + k}}, m);
    }

    // external: a call for an external ROS client (ros_service_in), answered through it instead of a reply queue
    void send_call(BlockRt& b, std::size_t k, AnyMsg request, RosCallDone external = {}) {
        CallRt& cr = b.calls[k];
        const auto& cd = b.desc->calls[k];
        cr.sent.add();
        auto answer_now = [&](CallStatus s, std::string error) {
            if (external) external(s, {}, std::move(error));
            else deliver_reply(b, k, {std::move(request), {}, s, std::move(error), b.inst_gen.load()});
        };
        const auto& target = model.call_target[b.index][k];
        if (!target) {
            cr.unavailable.add();
            answer_now(CallStatus::unavailable, "no provider is connected");
            return;
        }
        bool busy = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (cr.inflight >= cd.max_inflight) busy = true;
            else ++cr.inflight;
        }
        if (busy) {
            cr.busy.add();
            answer_now(CallStatus::busy, "MAX_INFLIGHT(" + std::to_string(cd.max_inflight) + ") reached");
            return;
        }
        auto r = std::make_shared<detail::CallRecord>();
        r->request = request;
        r->external = std::move(external);
        r->sink = std::weak_ptr<detail::CallSink>(shared_from_this());
        r->caller_block = b.index;
        r->caller_gen = b.inst_gen.load();
        r->call_port = k;
        r->provider_block = target->block;
        r->serve_port = target->port;
        r->generation = generation;
        r->deadline = Steady::now() + cd.timeout;  // real time: it guards against an unresponsive provider
        {
            std::lock_guard<std::mutex> lk(calls_mu);
            pending.emplace(r->deadline, r);
        }
        {
            std::lock_guard<std::mutex> lk(timer_mu);
            timer_kick = true;
        }
        timer_cv.notify_all();
        BlockRt& p = *blocks[target->block];
        if (p.desc->kind == BlockKind::ros_service_out) return forward_call(p, r);
        AnyMsg req{type_id<detail::RequestAny>(), request.stamp, nullptr,
                   std::make_shared<detail::RequestAny>(detail::RequestAny{std::move(request), r})};
        deliver_and_post({{p.index, p.n_in + p.desc->calls.size() + target->port}}, req);
    }

    // A call to a ros_service_out (§4.7): the external service holds it from now on, like a provider that took the
    // request, so the box is not quiescent until it ends
    void forward_call(BlockRt& p, const std::shared_ptr<detail::CallRecord>& r) {
        r->state = detail::CallRecord::held;
        {
            std::lock_guard<std::mutex> lk(p.mu);
            ++p.held[0];
        }
        outstanding.fetch_add(1);
        p.srv_requests.add();
        const std::size_t i = *model.srv_of[p.index];
        const std::string service = model.srv_out[i].service;
        std::weak_ptr<Core> weak = shared_from_this();
        BlockRt* pb = &p;
        const std::uint64_t gen = generation;
        RosCallDone done = [weak, r, pb, gen, service](CallStatus s, AnyMsg response, std::string error) {
            auto self = weak.lock();
            if (!self) return;
            {
                std::shared_lock<std::shared_timed_mutex> lk(self->blocks_mu);
                if (self->generation != gen) return;
                if (s == CallStatus::unavailable) {
                    pb->srv_unavailable.add();
                    self->set_health(*pb, HealthSource::ros, Health::degraded,
                                     "external service " + service + " is not available");
                } else {
                    self->set_health(*pb, HealthSource::ros, Health::ok, {});
                }
            }
            self->complete(r, s, std::move(response), std::move(error));  // deferred if inside a handler (R4)
        };
        if (!ros_call) {
            done(CallStatus::unavailable, {}, "the box does not run through the ROS boundary");
            return;
        }
        auto cancel = ros_call(i, r->request, done);
        bool ended;
        {
            // finish_call takes the cancel after marking the call done: whoever comes second calls it
            std::lock_guard<std::mutex> lk(r->cancel_mu);
            ended = r->state.load() == detail::CallRecord::done;
            if (!ended) r->cancel = std::move(cancel);
        }
        if (ended && cancel) cancel();
    }

    // Completes a call exactly once (§4.3); a second completion is a late reply.
    void finish_call(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response, std::string error) {
        if (r->generation != generation) return;  // a call of a previous run
        std::shared_lock<std::shared_timed_mutex> lk(blocks_mu);
        if (r->generation != generation) return;
        BlockRt& b = *blocks[r->caller_block];
        CallRt& cr = b.calls[r->call_port];
        const int was = r->state.exchange(detail::CallRecord::done);
        if (was == detail::CallRecord::done) {
            if (s != CallStatus::timeout) cr.late.add();
            return;
        }
        {
            std::lock_guard<std::mutex> clk(calls_mu);
            auto range = pending.equal_range(r->deadline);
            for (auto it = range.first; it != range.second; ++it)
                if (it->second == r) {
                    pending.erase(it);
                    break;
                }
        }
        switch (s) {
            case CallStatus::ok: cr.ok.add(); break;
            case CallStatus::failed: cr.failed.add(); break;
            case CallStatus::timeout: cr.timeouts.add(); break;
            case CallStatus::abandoned: cr.abandoned.add(); break;
            default: break;
        }
        {
            std::lock_guard<std::mutex> blk(b.mu);
            --cr.inflight;
            ++cr.in_transit;
        }
        if (s == CallStatus::timeout || s == CallStatus::abandoned) {  // a forwarded ROS request is no longer awaited
            std::function<void()> cancel;
            {
                std::lock_guard<std::mutex> clk(r->cancel_mu);
                cancel = std::move(r->cancel);
            }
            if (cancel) cancel();
        }
        if (r->external) r->external(s, std::move(response), std::move(error));
        else if (r->caller_gen != b.inst_gen.load()) cr.orphaned.add();  // the caller was restarted (§5)
        else deliver_reply(b, r->call_port, {r->request, std::move(response), s, std::move(error), r->caller_gen});
        {
            std::lock_guard<std::mutex> blk(b.mu);
            --cr.in_transit;
        }
        if (was == detail::CallRecord::held) {
            if (r->provider_block < blocks.size()) {
                BlockRt& p = *blocks[r->provider_block];
                std::lock_guard<std::mutex> plk(p.mu);
                if (r->serve_port < p.held.size() && p.held[r->serve_port] > 0) --p.held[r->serve_port];
            }
        }
        if (eos_any) eos_eval();  // the caller's and the provider's EOS may wait for this call (§4.3)
        if (was == detail::CallRecord::held) finished_one();  // releases the provider's hold, after the reply was claimed
    }

    void expire_calls(SteadyTime now) {
        std::vector<std::shared_ptr<detail::CallRecord>> expired;
        {
            std::lock_guard<std::mutex> lk(calls_mu);
            for (auto it = pending.begin(); it != pending.end() && it->first <= now; ++it) expired.push_back(it->second);
        }
        for (auto& r : expired) {
            const auto& cd = blocks[r->caller_block]->desc->calls[r->call_port];
            finish_call(r, CallStatus::timeout, {},
                        "no reply within " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(cd.timeout).count()) + " ms");
        }
    }

    // One source of a block's health (§5); each source is set and cleared only by itself. Not with b.mu held: a
    // block entering error may schedule its restart, which takes it.
    void set_health(BlockRt& b, HealthSource src, Health h, std::string message) {
        Health before, after;
        {
            std::lock_guard<std::mutex> lk(b.health_write_mu);
            const auto* cur = b.health.load();
            BlockRt::HealthSnap next = cur ? *cur : BlockRt::HealthSnap{};
            const auto i = static_cast<std::size_t>(src);
            if (next.level[i] == h && next.message[i] == message) return;
            before = next.level[next.worst()];
            next.level[i] = h;
            next.message[i] = std::move(message);
            after = next.level[next.worst()];
            b.health_snaps.push_back(std::make_unique<BlockRt::HealthSnap>(std::move(next)));
            b.health.store(b.health_snaps.back().get());
            // A reader that started before the store may still copy an older snapshot: free them only when none
            // is reading (a reader that starts after this check loads the new one)
            if (b.health_readers.load() == 0) b.health_snaps.erase(b.health_snaps.begin(), b.health_snaps.end() - 1);
        }
        const auto snap = b.read_health();
        const auto& msg = snap.message[static_cast<std::size_t>(src)];
        emit(h == Health::error ? Severity::error : h == Health::degraded ? Severity::warning : Severity::info,
             "block '" + b.name + "' reports " + to_string(h) +
                 (src == HealthSource::report ? std::string() : std::string(" (") + to_string(src) + ")") +
                 (msg.empty() ? "" : ": " + msg));
        if (health_changed) health_changed();
        if (after == Health::error && before != Health::error) on_block_error(b);
    }

    // ---- EOS (§4.3) ----
    // What an evaluation found, done once eos_mu is released
    struct EosNotes {
        std::vector<std::size_t> remote_outs;                       // cross-box outputs that ended
        std::vector<Work> posts;                                    // ON_EOS executions
        std::vector<std::shared_ptr<detail::CallRecord>> abandon;   // blocked requests of ending blocks
        std::vector<std::pair<BlockRt*, std::string>> errors;       // ON_EOS not called
        std::vector<std::pair<BlockRt*, std::uint64_t>> discarded;  // blocked items dropped by ending blocks
        bool done = false;                                          // every block ended
    };

    static bool is_unit(const HandlerDesc& h) {  // handlers that wait for an upstream or a caller
        return h.kind == HandlerKind::data || h.kind == HandlerKind::reply || h.kind == HandlerKind::serve;
    }

    // Nothing more comes from a block that is a source of the box's trigger data
    bool trigger_sources_ended() {
        if (trigger_sources.empty() && trigger_remotes.empty()) return false;  // no source at all: never (§4.3)
        for (auto* b : trigger_sources)
            if (!b->ended) return false;
        for (auto r : trigger_remotes)
            if (!remote_ended[r]) return false;
        return true;
    }

    // eos_mu held
    void end_output(BlockRt& b, std::size_t j, EosNotes& n) {
        if (b.out_ended[j]) return;
        b.out_ended[j] = 1;
        for (const auto& t : b.targets[j]) {
            BlockRt& tb = *blocks[t.block];
            if (t.port < tb.in_ended.size()) tb.in_ended[t.port] = 1;
            if (t.port < tb.in.size()) mark_upstream_ended(tb.in[t.port]);
        }
        if (b.remote[j]) n.remote_outs.push_back(*b.remote[j]);
    }

    // input_timeout (§5) stops on a port EOS reached; a port already late is cleared on the timer
    void mark_upstream_ended(InputRt& in) {
        if (in.upstream_ended.exchange(true) || !in.timeout_ns) return;
        kick_timer();
    }

    // eos_mu held
    void end_block(BlockRt& b, EosNotes& n) {
        if (b.ended) return;
        b.ended = true;
        for (auto& in : b.in)
            if (in.timeout_ns) kick_timer();  // its input_timeout stops with it (§5)
        for (std::size_t j = 0; j < b.out_ended.size(); ++j) end_output(b, j, n);
        std::fill(b.call_done.begin(), b.call_done.end(), 1);
        bool all = true;
        for (auto& bp : blocks)
            if (!bp->ended && !never_ends_quietly(*bp)) all = false;
        if (all && !eos_complete.exchange(true)) n.done = true;
    }

    // A source that never ends but feeds only latest inputs (or nothing) does not keep the box from ending
    bool never_ends_quietly(const BlockRt& b) const {
        if (b.desc->kind != BlockKind::ros_input && b.desc->kind != BlockKind::driver) return false;
        return std::find(trigger_sources.begin(), trigger_sources.end(), &b) == trigger_sources.end();
    }

    void eos_dispatch(EosNotes& n) {
        for (auto r : n.remote_outs)
            if (remote_output_ended) remote_output_ended(r);
        for (auto& [b, why] : n.errors) set_health(*b, HealthSource::lifecycle, Health::error, why);
        for (auto& [b, count] : n.discarded)
            emit(Severity::warning, "EOS: block '" + b->name + "' discarded " + std::to_string(count) +
                                        " blocked item(s) whose latest inputs will never arrive");
        for (auto& r : n.abandon)
            finish_call(r, CallStatus::abandoned, {}, "the request was still blocked when the provider ended (EOS)");
        for (auto& w : n.posts) post(std::move(w));
        if (n.done) {
            emit(Severity::info, "box '" + box_name + "': every block has ended (EOS)");
            if (eos_done_cb) eos_done_cb();
        }
        if (eos_quiescence && outstanding.load() == 0) post_eos_quiescent();
    }

    // Whether every blocked item of the block waits for latest values that can no longer come: the port has no
    // upstream, its in-box upstream output ended, or that upstream is a ROS input (it never ends: a value that did
    // not come by now is not waited for once the box is otherwise done). A cross-box latest is unknown: only
    // `global` (every trigger source ended, the box quiescent) gives up on it. A block still running upstream, a
    // driver feeding only latest inputs included, may still send. b.mu held.
    bool blocked_resolvable(const BlockRt& b, bool global) const {
        auto port_dead = [&](std::size_t input) {
            if (input >= b.in_upstream.size()) return false;
            if (!b.in_connected[input]) return true;
            const auto& up = b.in_upstream[input];
            if (!up) return global;  // cross-box
            const BlockRt& ub = *blocks[up->block];
            if (ub.out_ended[up->port]) return true;
            return global && ub.desc->kind == BlockKind::ros_input;
        };
        auto handler_dead = [&](std::size_t h) {
            for (const auto& u : b.h[h].d->uses)
                if (!u.optional && !b.in[u.input].latest && !port_dead(u.input)) return false;
            return true;
        };
        for (std::size_t i = 0; i < b.in.size(); ++i) {
            const auto& in = b.in[i];
            for (const auto& it : in.items) {
                if (it.runnable_since) continue;
                int h = in.handler;
                if (in.kind == InputRt::Kind::reply)
                    for (std::size_t k = 0; k < b.h.size(); ++k)
                        if (b.h[k].d->kind == HandlerKind::reply && b.h[k].d->call_port == i - b.n_in) h = static_cast<int>(k);
                if (in.kind == InputRt::Kind::request)
                    for (std::size_t k = 0; k < b.h.size(); ++k)
                        if (b.h[k].d->kind == HandlerKind::serve && b.h[k].d->serve_port == i - b.n_in - b.calls.size())
                            h = static_cast<int>(k);
                if (h >= 0 && !handler_dead(static_cast<std::size_t>(h))) return false;
            }
        }
        return true;
    }

    // The block's blocked requests, taken out to be answered abandoned (deactivate's drain step b, EOS); b.mu held
    static void take_blocked_requests(BlockRt& b, std::vector<std::shared_ptr<detail::CallRecord>>& abandon) {
        for (auto& in : b.in) {
            if (in.kind != InputRt::Kind::request) continue;
            purge_expired(in);
            in.discarded.add(in.items.size());
            for (const auto& it : in.items)
                abandon.push_back(static_cast<const detail::RequestAny*>(it.msg.data.get())->record);
            in.items.clear();
        }
    }

    // The block's other blocked data, discarded (deactivate's drain step c, EOS); b.mu held. Returns the count.
    static std::uint64_t discard_blocked(BlockRt& b) {
        std::uint64_t n = 0;
        for (auto& in : b.in) {
            n += in.items.size();
            in.discarded.add(in.items.size());
            in.items.clear();
        }
        for (auto& hr : b.h) {
            if (hr.tick_pending) {
                ++n;
                hr.discarded_ticks.add();
            }
            hr.tick_pending = false;
            hr.tick_runnable.reset();
        }
        return n;
    }

    // eos_mu held, b.mu not held: ON_EOS, or the end at once
    void begin_finish(BlockRt& b, EosNotes& n) {
        std::size_t he = b.h.size();
        for (std::size_t k = 0; k < b.h.size(); ++k)
            if (b.h[k].d->kind == HandlerKind::eos) he = k;
        std::optional<Work> w;
        std::string why;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            b.finishing = true;
            if (he < b.h.size()) {
                if (!b.inst) {
                    why = "ON_EOS not called: the block has no instance (its restart failed)";
                } else if (!ready(b, he)) {
                    for (const auto& u : b.h[he].d->uses)
                        if (!u.optional && !b.in[u.input].latest)
                            why = "ON_EOS not called: latest input '" + b.in[u.input].name + "' has no value";
                } else {
                    Work x;
                    x.b = &b;
                    x.h = he;
                    x.eos_finish = true;
                    // §4.3: the current ROS time; in a lossless replay the last replayed data's
                    x.stamp = replay_lossless ? Time{replay_last_ns.load()} : clock->now();
                    x.latest.resize(b.in.size());
                    for (const auto& u : b.h[he].d->uses)
                        if (b.in[u.input].latest) x.latest[u.input] = b.in[u.input].latest;
                    ++b.running;
                    b.running_h = -1;
                    b.run_start = Steady::now();
                    w = std::move(x);
                }
            }
        }
        if (w) {
            outstanding.fetch_add(1);
            n.posts.push_back(std::move(*w));
            return;
        }
        if (!why.empty()) n.errors.push_back({&b, why});
        end_block(b, n);
    }

    // After ON_EOS returned (run(), outputs sent): the block ends
    void eos_block_done(BlockRt& b, bool ok, const std::string& error) {
        EosNotes n;
        if (!ok) n.errors.push_back({&b, "ON_EOS threw: " + error});
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            end_block(b, n);
        }
        eos_dispatch(n);
        eos_eval();
    }

    // eos_mu held. One block: handlers that can no longer run, ended outputs, and its end. True when it changed.
    bool eval_block(BlockRt& b, bool global, EosNotes& n) {
        const auto kind = b.desc->kind;
        if (b.ended || kind == BlockKind::driver || kind == BlockKind::ros_input || kind == BlockKind::ros_service_in)
            return false;
        auto callers_done = [&](std::size_t serve) {
            for (const auto& [cb, k] : callers[b.index][serve])
                if (!blocks[cb]->call_done[k]) return false;
            return true;
        };
        if (kind == BlockKind::ros_output) {
            for (std::size_t i = 0; i < b.in_ended.size(); ++i)
                if (!b.in_ended[i]) return false;
            end_block(b, n);
            return true;
        }
        if (kind == BlockKind::ros_service_out) {
            std::size_t held = 0;
            {
                std::lock_guard<std::mutex> lk(b.mu);
                held = b.held.empty() ? 0 : b.held[0];
            }
            if (held || !callers_done(0)) return false;
            end_block(b, n);
            return true;
        }
        bool changed = false;
        std::unique_lock<std::mutex> lk(b.mu);
        if (b.finishing) return false;
        auto runnable_in = [&](std::size_t i) {
            for (const auto& it : b.in[i].items)
                if (it.runnable_since) return true;
            return false;
        };
        for (std::size_t h = 0; h < b.h.size(); ++h) {
            const auto& hd = *b.h[h].d;
            if (b.h_done[h] || !is_unit(hd)) continue;
            bool done = b.h_running[h] == 0;
            if (hd.kind == HandlerKind::data) {
                for (auto p : hd.trigger_ports)
                    if (!b.in_ended[p] || runnable_in(p)) done = false;
            } else if (hd.kind == HandlerKind::reply) {
                if (!b.call_done[*hd.call_port]) done = false;  // done with its port (below)
            } else {
                const auto m = *hd.serve_port;
                if (!callers_done(m) || b.held[m] > 0 || runnable_in(b.n_in + b.calls.size() + m)) done = false;
            }
            if (done) {
                b.h_done[h] = 1;
                changed = true;
            }
        }
        // A call port is done when no handler can call it any more: the handlers using it are done (its own reply
        // handler aside), no call is in flight, no reply is waiting and its reply handler is not running. The reply
        // handler is then done with it (retrying from there ended with the last reply).
        for (std::size_t k = 0; k < b.call_done.size(); ++k) {
            if (b.call_done[k]) continue;
            bool done = b.calls[k].inflight == 0 && b.calls[k].in_transit == 0 &&
                        !runnable_in(b.n_in + k);  // blocked replies: at the block's end
            for (std::size_t h = 0; h < b.h.size() && done; ++h) {
                const auto& hd = *b.h[h].d;
                const bool own_reply = hd.kind == HandlerKind::reply && hd.call_port == k;
                if (own_reply && b.h_running[h] > 0) done = false;
                if (!own_reply && is_unit(hd) && !b.h_done[h] && std::find(hd.calls.begin(), hd.calls.end(), k) != hd.calls.end())
                    done = false;
            }
            if (done) {
                b.call_done[k] = 1;
                changed = true;
                for (std::size_t h = 0; h < b.h.size(); ++h)
                    if (b.h[h].d->kind == HandlerKind::reply && b.h[h].d->call_port == k) b.h_done[h] = 1;
            }
        }
        bool all_units = true;
        for (std::size_t h = 0; h < b.h.size(); ++h)
            if (is_unit(*b.h[h].d) && !b.h_done[h]) all_units = false;
        for (std::size_t j = 0; j < b.out_ended.size(); ++j) {  // outputs whose emitters can no longer run
            if (b.out_ended[j]) continue;
            bool done = true;
            for (std::size_t h = 0; h < b.h.size(); ++h) {
                const auto& em = b.h[h].d->emits;
                if (std::find(em.begin(), em.end(), j) == em.end()) continue;
                if (!is_unit(*b.h[h].d) || !b.h_done[h]) done = false;  // PERIOD / ON_EOS: at the block's end
            }
            if (done) {
                end_output(b, j, n);
                changed = true;
            }
        }
        if (!all_units) return changed;
        if (!b.eos_waits && !global) {  // the sources rule: once every source ended and the box is quiescent
            if (trigger_sources_ended()) eos_quiescence = true;
            return changed;
        }
        if (b.running > 0 || b.restart != BlockRt::Restart::none) return changed;
        bool blocked = false;
        for (std::size_t h = 0; h < b.h.size(); ++h)
            if (b.h[h].tick_pending) {
                if (b.h[h].tick_runnable) return changed;  // a tick to run first
                blocked = true;
            }
        for (const auto& in : b.in)
            if (!in.items.empty()) blocked = true;  // only blocked items are left (the handlers are done)
        if (blocked) {
            if (!blocked_resolvable(b, global)) {
                if (!global && trigger_sources_ended()) eos_quiescence = true;
                return changed;
            }
            take_blocked_requests(b, n.abandon);
            const auto count = discard_blocked(b);
            if (count) n.discarded.push_back({&b, count});
        }
        lk.unlock();
        begin_finish(b, n);
        return true;
    }

    // Evaluates EOS after any change; global: every source ended and the box is quiescent (the check below)
    void eos_eval(bool global = false) {
        if (!sources_on || !eos_any) return;
        EosNotes n;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            for (bool changed = true; changed;) {
                changed = false;
                for (auto& bp : blocks) changed = eval_block(*bp, global, n) || changed;
            }
        }
        eos_dispatch(n);
    }

    // When a block waits for every source to end and the box to be quiescent: checked at the next quiescence,
    // as unfinished work itself
    void post_eos_quiescent() {
        if (!sources_on || eos_task.exchange(true)) return;
        outstanding.fetch_add(1);
        auto self = shared_from_this();
        pool.post([self] {
            self->eos_task = false;
            self->eos_quiescence = false;
            const bool global = self->outstanding.load() == 1 && self->trigger_sources_ended();
            if (global) self->eos_eval(true);
            else self->eos_quiescence = self->trigger_sources_ended();  // try again at the next quiescence
            if (self->outstanding.fetch_sub(1) == 1) {
                self->idle_cv.notify_all();
                if (self->eos_quiescence) self->post_eos_quiescent();  // other work ended while this ran
            }
        });
    }

    void driver_ended(BlockRt& b) {
        EosNotes n;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            if (b.ended) return;
            eos_any = true;
            end_block(b, n);
        }
        eos_dispatch(n);
        eos_eval();
    }

    // The EOS structure of the box (§4.3), once its blocks exist
    void build_eos() {
        remote_ended.assign(model.remote_in.size(), 0);
        callers.assign(blocks.size(), {});
        trigger_sources.clear();
        trigger_remotes.clear();
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            const auto& d = *b.desc;
            const std::size_t n_data = d.kind == BlockKind::algorithm ? b.n_in : d.inputs.size();
            b.in_connected.assign(n_data, 0);
            b.in_upstream.assign(n_data, std::nullopt);
            b.in_ended.assign(n_data, 1);
            b.h_done.assign(b.h.size(), 0);
            b.h_running.assign(b.h.size(), 0);
            b.call_done.assign(d.calls.size(), 0);
            b.out_ended.assign(d.outputs.size(), 0);
            b.held.assign(std::max<std::size_t>(d.serves.size(), d.kind == BlockKind::ros_service_out ? 1 : 0), 0);
            callers[b.index].assign(b.held.size(), {});
        }
        for (auto& bp : blocks)  // in-box upstreams
            for (std::size_t j = 0; j < bp->targets.size(); ++j)
                for (const auto& t : bp->targets[j]) {
                    BlockRt& tb = *blocks[t.block];
                    if (t.port >= tb.in_connected.size()) continue;
                    tb.in_connected[t.port] = 1;
                    tb.in_upstream[t.port] = internal::PortRef{bp->index, j};
                }
        for (std::size_t r = 0; r < model.remote_in.size(); ++r) {  // cross-box upstreams
            bool trig = false;
            for (const auto& t : model.remote_in_targets[r]) {
                BlockRt& tb = *blocks[t.block];
                if (t.port < tb.in_connected.size()) tb.in_connected[t.port] = 1;
                if (tb.desc->inputs[t.port].trigger != Trigger::latest) trig = true;
            }
            if (trig) trigger_remotes.push_back(r);
        }
        for (auto& bp : blocks) {  // callers of each serve port, in this box (calls never cross boxes)
            for (std::size_t k = 0; k < model.call_target[bp->index].size(); ++k)
                if (const auto& t = model.call_target[bp->index][k]; t && t->port < callers[t->block].size())
                    callers[t->block][t->port].push_back({bp->index, k});
        }
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            const auto& d = *b.desc;
            // Trigger sources (§4.3): drivers and ROS inputs feeding trigger / sync inputs (in this box or another),
            // and ros_service_in. A source feeding only latest inputs does not count (R6)
            bool source = d.kind == BlockKind::ros_service_in;
            if (d.kind == BlockKind::ros_input || d.kind == BlockKind::driver) {
                for (const auto& tl : b.targets)
                    for (const auto& t : tl)
                        if (blocks[t.block]->desc->inputs[t.port].trigger != Trigger::latest) source = true;
                for (const auto& r : b.remote)
                    if (r && model.remote_out[*r].feeds_trigger) source = true;
            }
            if (source) trigger_sources.push_back(&b);
            // Whether a handler waits for something (else the sources rule)
            b.eos_waits = false;
            for (const auto& h : d.handlers) {
                if (h.kind == HandlerKind::data)
                    for (auto p : h.trigger_ports)
                        if (b.in_connected[p]) b.eos_waits = true;
                if (h.kind == HandlerKind::serve && !callers[b.index][*h.serve_port].empty()) b.eos_waits = true;
            }
        }
    }

    // At activate: a new round (§4.3)
    void eos_reset() {
        std::lock_guard<std::mutex> lk(eos_mu);
        eos_any = false;
        eos_quiescence = false;
        eos_complete = false;
        std::fill(remote_ended.begin(), remote_ended.end(), 0);
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            std::lock_guard<std::mutex> bl(b.mu);
            for (std::size_t i = 0; i < b.in_ended.size(); ++i) b.in_ended[i] = b.in_connected[i] ? 0 : 1;
            std::fill(b.h_done.begin(), b.h_done.end(), 0);
            std::fill(b.call_done.begin(), b.call_done.end(), 0);
            std::fill(b.out_ended.begin(), b.out_ended.end(), 0);
            b.ended = false;
            b.finishing = false;
            b.eos_called = false;
        }
    }

    // ---- on_error (§5) ----
    // The block entered error (set_health, no lock held)
    void on_block_error(BlockRt& b) {
        if (b.ended) return;  // an error at its end (ON_EOS, §4.3) is reported, not acted on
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

    void request_stop(const std::string& why) {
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
            if (stopper.joinable()) stopper.detach();  // a previous stop has long finished
            stopper = std::thread(self_stop);
        }
    }

    // Restarts allowed within restart_window; b.mu held
    bool restart_allowed(BlockRt& b, SteadyTime now) {
        if (b.restart_window)
            while (!b.restart_times.empty() && b.restart_times.front() < now - *b.restart_window) b.restart_times.pop_front();
        return !b.max_restarts || b.restart_times.size() < *b.max_restarts;
    }

    void schedule_restart(BlockRt& b) {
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
            if (b.is_driver() && sources_on) driver_ended(b);  // its data ended with an error (§4.3)
            return;
        }
        kick_timer();
    }

    void kick_timer() {
        {
            std::lock_guard<std::mutex> lk(timer_mu);
            timer_kick = true;
        }
        timer_cv.notify_all();
    }

    // On the timer: due restarts start, a restart waiting too long for a running handler is given up
    void process_restarts(SteadyTime now) {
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
                emit(Severity::error, "block '" + b.name + "': restart given up: a handler did not return within "
                                      "stop_timeout; only restarting the process recovers it (§5)");
                finished_one();
            }
        }
    }

    // When the timer wakes for restarts (backoff ends, idle waits time out)
    std::optional<SteadyTime> next_restart_event() {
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

    void post_restart(BlockRt& b) {
        auto self = shared_from_this();
        BlockRt* pb = &b;
        pool.post([self, pb] { self->restart_instance(*pb); });
    }

    // Runs one block's lifecycle callbacks of a kind (restart); false and why when one threw
    bool lifecycle_one(BlockRt& b, HandlerKind kind, std::string* why) {
        bool ok = true;
        if (!b.inst) return false;
        for (std::size_t k = 0; k < b.h.size(); ++k) {
            if (b.h[k].d->kind != kind) continue;
            Invocation inv;
            inv.block = b.desc;
            inv.stamp = clock->now();
            inv.inputs.assign(b.desc->inputs.size(), nullptr);
            inv.outputs.resize(b.desc->outputs.size());
            InvCtx ctx(*this, b, k, inv.stamp);
            std::string err;
            if (!call(b, k, inv, ctx, &err)) {
                ok = false;
                if (why && why->empty()) *why = b.h[k].d->name + " threw: " + err;
            }
            for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
            b.h[k].calls.add();
        }
        return ok;
    }

    // An algorithm's restart, on a worker, holding the block (running == 1): the old instance goes, a new one
    // comes; queues and latest values stay (§5)
    void restart_instance(BlockRt& b) {
        const SteadyTime t0 = Steady::now();
        {
            std::lock_guard<std::mutex> lk(b.mu);
            b.restart_times.push_back(t0);
        }
        if (b.inst) {  // the old instance may be broken, but may hold devices or files: let it release them
            lifecycle_one(b, HandlerKind::deactivate, nullptr);
            lifecycle_one(b, HandlerKind::cleanup, nullptr);
        }
        b.inst_gen.fetch_add(1);  // replies to the old instance's calls are not delivered from now on
        b.inst.reset();           // Responders it held end as abandoned
        drop_orphaned_replies(b);
        std::string why;
        try {
            b.inst = b.desc->create();
        } catch (const std::exception& e) {
            why = std::string("the constructor threw: ") + e.what();
        } catch (...) {
            why = "the constructor threw a non-standard exception";
        }
        if (why.empty() && !lifecycle_one(b, HandlerKind::configure, &why)) b.inst.reset();
        if (why.empty() && !lifecycle_one(b, HandlerKind::activate, &why)) b.inst.reset();
        b.restart_ns.add(static_cast<std::uint64_t>(ns(Steady::now() - t0)));
        if (!why.empty()) {  // a failed attempt: another after restart_backoff, unless max_restarts is reached
            b.inst.reset();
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
            if (gave_up) finished_one();  // no instance: its data stays queued (discarded when draining)
            else kick_timer();
            return;
        }
        b.restarts.add();
        for (auto src : {HealthSource::report, HealthSource::exceptions, HealthSource::lifecycle})
            set_health(b, src, Health::ok, {});
        b.exceptions_in_window = 0;
        emit(Severity::info, "block '" + b.name + "' restarted (" + std::to_string(b.restarts.get()) + ")");
        {
            std::lock_guard<std::mutex> lk(b.mu);
            // The time spent restarting is not waiting behind another handler (§4.3 blocking detection)
            const SteadyTime now = Steady::now();
            for (auto& in : b.in)
                for (auto& it : in.items)
                    if (it.runnable_since) {
                        it.runnable_since = now;
                        if (in.track) it.busy_snapshot = busy_now(b, now);
                    }
            for (auto& hr : b.h)
                if (hr.tick_runnable) hr.tick_runnable = now;
            b.restart = BlockRt::Restart::none;
            --b.running;
        }
        if (auto w = claim(b)) post(std::move(*w));
        finished_one();  // after the claim, so the box never looks quiescent in between
    }

    // Replies queued for the old instance's calls: counted, not delivered (§5)
    void drop_orphaned_replies(BlockRt& b) {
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

    void restart_driver(BlockRt& b) {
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

    // ---- automatic health (§5) ----
    void note_exception(BlockRt& b, std::size_t h, const std::string& what) {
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
    void check_exceptions() {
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

    // input_timeout (§5), on the ROS clock; returns when to look again (steady time), if any port has a timeout
    std::optional<SteadyTime> check_inputs() {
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
                        const SteadyTime t = now + std::max(std::chrono::nanoseconds(left + 1), std::chrono::nanoseconds(1000000));
                        if (!next || t < *next) next = t;
                    }
                }
            }
            if (changed) set_health(b, HealthSource::input, late.empty() ? Health::ok : Health::degraded, late);
        }
        return next;
    }

    // Delivers to one input; returns the block to try next (none for a ROS output, which publishes right here)
    BlockRt* deliver(const internal::PortRef& ref, const AnyMsg& msg) {
        BlockRt& t = *blocks[ref.block];
        if (t.is_ros_output()) {
            send_ros(t, ref.port, msg);
            return nullptr;
        }
        std::lock_guard<std::mutex> lk(t.mu);
        auto& in = t.in[ref.port];
        in.received.add();
        const SteadyTime now = Steady::now();
        if (in.timeout_ns) {  // input_timeout (§5): the timer clears the health
            in.last_seen_ns = clock->now().ns;
            if (in.timed_out) kick_timer();
        }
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
        purge_expired(in);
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
                send_remote(b, j, *outs[j]);
                for (const auto& ref : b.targets[j]) {
                    BlockRt* t = deliver(ref, *outs[j]);
                    if (t && std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
                }
            }
            // Release the block only now: a non-reentrant block's next execution cannot overtake these outputs,
            // so downstream (and the cross-box sequence) sees them in execution order
            bool restart_now = false;
            {
                std::lock_guard<std::mutex> lk(b.mu);
                --b.running;
                if (!w.eos_finish && b.h_running[w.h] > 0) --b.h_running[w.h];
                if (b.running == 0) b.running_h = -1;
                if (b.running == 0 && b.restart == BlockRt::Restart::idle) {  // a restart waited for this (§5)
                    b.restart = BlockRt::Restart::running;
                    ++b.running;
                    restart_now = true;
                }
            }
            if (restart_now) post_restart(b);
            std::vector<Work> next;
            for (BlockRt* t : affected)
                if (auto nw = claim(*t)) next.push_back(std::move(*nw));
            if (auto nw = claim(b)) next.push_back(std::move(*nw));
            if (!w.eos_finish && b.h[w.h].d->kind == HandlerKind::period && b.h[w.h].d->period->catchup)
                kick_timer();  // catchup (§4.3): the next missed tick, if any, now that this one ran
            if (w.eos_finish) eos_block_done(b, w.ok, w.error);
            else if (eos_any) eos_eval();  // a handler may be done now (§4.3); before finished_one, like the claims
            finished_one();  // after the follow-up claims, so the box never looks quiescent in between
            if (next.empty()) return;
            for (std::size_t k = 1; k < next.size(); ++k) post(std::move(next[k]));
            w = std::move(next.front());
        }
    }

    // Hands a cross-box output to the ROS boundary (§4.3), on this worker, after the handler returned (R4)
    void send_remote(const BlockRt& b, std::size_t j, const AnyMsg& msg) {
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
    }

    // Publishes to a ROS output (§4.12) on the delivering thread
    void send_ros(const BlockRt& b, std::size_t i, const AnyMsg& msg) {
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
    }

    // A source's output (driver, ROS input): to other boxes and to this box's inputs
    void emit_source(BlockRt& b, std::size_t j, const AnyMsg& msg) {
        record_output(b, j, msg);
        send_remote(b, j, msg);
        deliver_and_post(b.targets[j], msg);
    }

    void record_output(BlockRt& b, std::size_t j, const AnyMsg& msg) {
        auto& o = b.out[j];
        o.sent.add();
        if (TapRt* t = o.tap.load(std::memory_order_acquire)) tap(*t, msg);
        if (replay_lossless) return;  // §5: data age means nothing while a lossless replay waits for the box
        const std::int64_t age = clock->now().ns - msg.stamp.ns;
        if (age < 0) o.stamp_in_future.add();
        else o.age.record(age);
    }

    // The box priority on the calling thread (§5); configure checked that it applies, so a failure here is reported
    void apply_box_priority(const std::string& thread) {
        if (!box.priority.set()) return;
        if (auto why = apply_priority(box.priority); !why.empty())
            emit(Severity::error, "box '" + box_name + "': " + thread + " thread: " + why);
    }

    // ---- taps (§4.10) ----
    // On the sending thread: a flag check and a pointer into the queue; a full queue drops (never back-pressure)
    void tap(TapRt& t, const AnyMsg& msg) {
        const bool rec = t.record.load(std::memory_order_relaxed), pub = t.publish.load(std::memory_order_relaxed);
        if (!rec && !pub) return;
        tq_pending.fetch_add(1);  // before the item is visible: idle never misses it
        if (tq.push({&t, msg, rec, pub})) {
            t.queued.add();
            tq_cv.notify_one();  // without tq_mu: the tap thread also wakes on a short timeout
            return;
        }
        finish_tap_item();
        t.dropped.add();
        if (!t.drop_logged.exchange(true))
            emit(Severity::warning, "tap '" + t.ep.block + "." + t.ep.port + "': the tap queue (tap_queue " +
                                        std::to_string(box.tap_queue) + ") is full, tapped messages are dropped "
                                        "(further drops are counted, not logged)");
    }

    // An item is done (written, dropped or refused by a full queue)
    void finish_tap_item() {
        if (tq_pending.fetch_sub(1) == 1) tq_idle.notify_all();  // without tq_mu, as finished_one
    }

    void tap_loop() {
        TapItem it;
        std::uint64_t pos = 0;
        std::uint64_t discarded = 0;
        for (;;) {
            if (tq.pop(it, pos)) {
                const bool drop = pos < tq_discard.load(std::memory_order_acquire);  // deactivate gave up on it
                if (drop) {
                    it.tap->dropped.add();
                    ++discarded;
                }
                // Warned at the end of a run of dropped items, before they count as done (so idle sees the warning)
                if (discarded && (!drop || !tq.ready())) {
                    emit(Severity::warning, "deactivate: " + std::to_string(discarded) + " tapped message(s) were not "
                                            "recorded within stop_timeout and were dropped");
                    discarded = 0;
                }
                if (!drop) write_tap(it);
                it = {};  // release the message before reporting idle
                finish_tap_item();
                continue;
            }
            std::unique_lock<std::mutex> lk(tq_mu);
            if (tq_stop && tq_pending.load(std::memory_order_acquire) == 0) return;  // stopping and drained
            // A sender's notify can come between this check and the wait: the timeout bounds that delay
            tq_cv.wait_for(lk, std::chrono::milliseconds(5), [this] { return tq_stop || tq.ready(); });
        }
    }

    void write_tap(const TapItem& it) {
        TapRt& t = *it.tap;
        if (it.msg.stamp.ns < 0) t.stamp_invalid.add();
        try {
            std::vector<std::uint8_t> bytes;
            t.codec->to_cdr(
                it.msg.data.get(), nullptr,
                [](void* c, const std::uint8_t* d, std::size_t n) { static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n); },
                &bytes);
            if (tap_sink) {
                TapEndpoint ep = t.ep;
                ep.record = it.record;
                ep.publish = it.publish;
                tap_sink(t.index, ep, it.msg, bytes.data(), bytes.size());
            }
            t.written.add();
            t.bytes.add(bytes.size());
        } catch (const std::exception& e) {
            t.failed.add();
            if (!t.fail_logged.exchange(true))
                emit(Severity::error, "tap '" + t.ep.block + "." + t.ep.port + "' failed: " + e.what() +
                                          " (further failures are counted, not logged)");
        }
    }

    // Waits until the tap queue is empty and nothing is in progress
    bool wait_taps_until(SteadyTime deadline) { return wait_counter_zero(tq_pending, tq_idle_mu, tq_idle, deadline); }

    void start_taps() {
        tq.reset(std::max<std::size_t>(box.tap_queue, 1));  // no sender before configure finishes
        tq_discard = 0;
        {
            std::lock_guard<std::mutex> lk(tq_mu);
            tq_stop = false;
        }
        auto self = shared_from_this();
        tap_thread = std::thread([self] { self->tap_loop(); });
    }

    void stop_taps() {
        {
            std::lock_guard<std::mutex> lk(tq_mu);
            tq_stop = true;
        }
        tq_cv.notify_all();
        if (tap_thread.joinable()) tap_thread.join();
    }

    // Finds or creates the tap of a local output; tap_mu held
    TapRt& tap_of(BlockRt& b, std::size_t j) {
        if (TapRt* t = b.out[j].tap.load()) return *t;
        auto t = std::make_unique<TapRt>();
        t->index = taps.size();
        const auto& p = b.desc->outputs[j];
        t->ep.block = b.name;
        t->ep.port = p.name;
        t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + p.name;
        t->ep.type = p.type;
        t->ep.view = p.wire.empty();
        t->ep.schema = t->ep.view ? p.view : p.wire;
        t->codec = t->ep.view ? p.view_codec : p.codec;
        b.out[j].tap.store(t.get(), std::memory_order_release);
        taps.push_back(std::move(t));
        return *taps.back();
    }

    // ---- threads (§4.3) ----
    // A block's parallel_for pool counts against its own THREADS, like any thread it creates
    std::atomic<std::int64_t> fw_threads{0};  // threads of fw::parallel_for pools alive now
    std::mutex thread_mu;                     // the process check's state: activate sets it, the timer reads it
    std::int64_t thread_baseline = -1;        // process threads after activate; -1: not checked
    std::int64_t fw_threads_at_baseline = 0;
    std::int64_t thread_allowed = 0;          // declared extra threads not yet present at the baseline
    std::int64_t thread_current = 0;
    bool thread_over = false;                 // the last check was over budget (warn on the way up only)
    bool thread_check_off_logged = false;

    void parallel(BlockRt& b, std::size_t begin, std::size_t end, std::size_t grain,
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
                b.pool->start(n - 1);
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
    void release_pools() {
        for (auto& bp : blocks) {
            {
                std::lock_guard<std::mutex> lk(bp->pool_mu);
                bp->pool.reset();  // joins
            }
            fw_threads -= static_cast<std::int64_t>(bp->pool_size.exchange(0));
        }
    }

    // Once per stats window: the process's threads against the box's budget (§4.3)
    void check_threads() {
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
        const std::int64_t now = internal::process_threads();
        if (now <= 0) return;
        thread_current = now;
        const std::int64_t added = now - thread_baseline;
        const bool over = added > thread_allowed;
        if (over && !thread_over)
            emit(Severity::warning, "box '" + box_name + "' exceeds its thread budget: " + std::to_string(added) +
                                        " thread(s) more than after activate, " + std::to_string(thread_allowed) +
                                        " declared and not yet created (fw::parallel_for pools included). Common "
                                        "sources: OpenMP (a team per calling thread, use fw::parallel_for), OpenCV "
                                        "cv::parallel_for_, TBB; declare them with THREADS(n). DDS may also add threads.");
        thread_over = over;
    }

    void deliver_and_post(const std::vector<internal::PortRef>& refs, const AnyMsg& msg) {
        std::vector<BlockRt*> affected;
        for (const auto& ref : refs) {
            BlockRt* t = deliver(ref, msg);
            if (t && std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
        }
        for (BlockRt* t : affected)
            if (auto w = claim(*t)) post(std::move(*w));
    }

    bool wait_quiescent_until(SteadyTime deadline) { return wait_counter_zero(outstanding, idle_mu, idle_cv, deadline); }

    // ---- timers and blocking detection ----
    void timer_loop() {
        SteadyTime next_stats = Steady::now() + box.stats_window;
        // Restarts and input timeouts (§5): computed without timer_mu, since they take block locks and a delivery
        // holding a block lock may kick the timer
        auto health_due = [this] {
            auto a = next_restart_event();
            auto b = check_inputs();
            if (!a) return b;
            if (!b) return a;
            return std::optional<SteadyTime>(std::min(*a, *b));
        };
        std::optional<SteadyTime> extra = health_due();
        std::optional<SteadyTime> tick_due = process_ticks(Steady::now());
        std::unique_lock<std::mutex> lk(timer_mu);
        while (!timer_stop) {
            SteadyTime due = next_stats;
            if (extra) due = std::min(due, *extra);
            if (tick_due) due = std::min(due, *tick_due);
            {
                std::lock_guard<std::mutex> clk(calls_mu);
                if (!pending.empty()) due = std::min(due, pending.begin()->first);
            }
            timer_cv.wait_until(lk, due, [this] { return timer_stop || timer_kick; });
            if (timer_stop) break;
            timer_kick = false;  // a kick (a new call, a restart, the clock moved) re-evaluates everything below
            lk.unlock();
            const SteadyTime now = Steady::now();
            expire_calls(now);
            process_restarts(now);
            tick_due = process_ticks(now);
            if (now >= next_stats) {
                detect_blocking(now);
                check_threads();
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
    std::optional<SteadyTime> process_ticks(SteadyTime now) {
        if (!sources_on) return std::nullopt;  // PERIOD stops with the sources; call timeouts go on while draining
        const std::int64_t now_ros = clock->now().ns;
        if (now_ros <= 0) return std::nullopt;  // simulated time before the first /clock: no ticks
        const bool back = last_ros_ns > 0 && now_ros < last_ros_ns;
        if (back)
            emit(Severity::info, "box '" + box_name + "': the ROS clock jumped back by " +
                                     ms_text(static_cast<double>(last_ros_ns - now_ros)) +
                                     "; PERIOD starts again from the new time");
        last_ros_ns = now_ros;
        std::optional<std::int64_t> next_ns;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            bool ticked = false;
            {
                std::lock_guard<std::mutex> blk(b.mu);
                if (b.ended || b.finishing) continue;  // PERIOD stops with the block's end (§4.3)
                for (std::size_t k = 0; k < b.h.size(); ++k) {
                    auto& hr = b.h[k];
                    if (hr.d->kind != HandlerKind::period) continue;
                    const std::int64_t p = hr.d->period->period.count();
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
                        if (hr.d->period->catchup) {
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
        if (!next_ns || clock->simulated()) return std::nullopt;
        return now + std::chrono::nanoseconds(std::max<std::int64_t>(*next_ns - now_ros, 0));
    }

    // use_sim_time without /clock: PERIOD never ticks; say so once (§4.3)
    void check_clock(SteadyTime now) {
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
                if (hr.d->kind == HandlerKind::period) hr.next_tick_ns = 0;  // from the clock's first time (§4.3)
            for (auto& in : bp->in) in.samples_since = now;
        }
        last_ros_ns = 0;
        activated_at = now;
        clock_warned = false;
        timer_stop = false;
        timer = std::thread([this] {
            apply_box_priority("timer");
            timer_loop();
        });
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
            if (b.is_driver() || !b.inst) continue;  // no instance: its restart failed (§5)
            for (std::size_t k = 0; k < b.h.size(); ++k) {
                if (b.h[k].d->kind != kind) continue;
                Invocation inv;
                inv.block = b.desc;
                inv.stamp = clock->now();
                inv.inputs.assign(b.desc->inputs.size(), nullptr);
                inv.outputs.resize(b.desc->outputs.size());
                InvCtx ctx(*this, b, k, inv.stamp);
                // Configure-time detection (§4.3): callbacks run one at a time, so the change is this block's;
                // fw::parallel_for pools are the framework's and do not count
                const bool measure = (kind == HandlerKind::configure || kind == HandlerKind::activate) && configure_detection();
                const std::int64_t t0 = measure ? internal::process_threads() : 0, f0 = fw_threads;
                std::string error;
                const bool done = call(b, k, inv, ctx, &error);
                ok = done && ok;
                // Transitions that cannot be undone go on; the block reports error (§5). After cleanup the block
                // is gone, so the box keeps it until it is activated again.
                if (!done && (kind == HandlerKind::deactivate || kind == HandlerKind::cleanup)) {
                    const std::string why = b.h[k].d->name + " threw: " + error;
                    set_health(b, HealthSource::lifecycle, Health::error, why);
                    if (kind == HandlerKind::cleanup) {
                        std::lock_guard<std::mutex> bl(box_health_mu);
                        box_error = "block '" + b.name + "': " + why;
                    }
                }
                if (measure && t0 > 0) b.configure_created += internal::process_threads() - t0 - (fw_threads - f0);
                for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
                b.h[k].calls.add();
            }
            const auto extra = static_cast<std::int64_t>(b.threads) - 1;
            if ((kind == HandlerKind::configure || kind == HandlerKind::activate) && !b.thread_warned &&
                b.configure_created > extra) {
                b.thread_warned = true;
                emit(Severity::warning, "block '" + b.name + "' created " + std::to_string(b.configure_created) +
                                            " thread(s) in its constructor / ON_CONFIGURE / ON_ACTIVATE but declares THREADS(" +
                                            std::to_string(b.threads) + "), which allows " + std::to_string(extra) +
                                            "; declare them with OPTIONS(THREADS(n)) or the graph's threads (§4.3)");
            }
        }
        return ok;
    }

    // Configure-time detection (§4.3) reads process threads, so it is off while several boxes share the process
    bool configure_detection() {
        if (internal::containers() <= 1) return true;
        if (!thread_check_off_logged) {
            thread_check_off_logged = true;
            emit(Severity::info, "box '" + box_name + "': several boxes run in this process, so the thread checks "
                                 "cannot tell them apart and are off");
        }
        return false;
    }

    // The process check's baseline, after activate: the declared extra threads not yet created count as allowed
    void thread_baseline_now() {
        std::lock_guard<std::mutex> lk(thread_mu);
        thread_baseline = internal::process_threads();
        if (thread_baseline <= 0) {
            thread_baseline = -1;
            return;
        }
        fw_threads_at_baseline = fw_threads;
        thread_allowed = 0;
        for (auto& bp : blocks) {
            const auto extra = static_cast<std::int64_t>(bp->threads) - 1;
            thread_allowed += std::max<std::int64_t>(0, extra - std::max<std::int64_t>(0, bp->configure_created) -
                                                            static_cast<std::int64_t>(bp->pool_size.load()));
        }
        thread_over = false;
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
        void eos() override {
            if (b_->eos_called.exchange(true)) return;
            if (core_->sources_on) core_->driver_ended(*b_);  // deactivating: not an end of the data (§4.3)
        }
        const ReplayBinding* replay() const override { return b_->desc->mcap_player ? &b_->replay : nullptr; }
        bool wait_idle() override {  // lossless (§4.7): the box idle (this driver is no work of its own)
            while (ok())
                if (core_->wait_quiescent_until(Steady::now() + std::chrono::milliseconds(50)) &&
                    core_->wait_taps_until(Steady::now() + std::chrono::milliseconds(50)) &&
                    core_->wait_quiescent_until(Steady::now()))
                    return true;
            return false;
        }
        void publish_clock(Time t) override {
            if (core_->clock_sink) core_->clock_sink(t);
            core_->kick_timer();  // in this box at once (PERIOD, input_timeout)
        }
        void set_lossless(bool on) override { core_->replay_lossless = on; }

    protected:
        void emit_any(std::size_t output, AnyMsg msg) override {
            if (b_->eos_called)
                throw std::logic_error("fw: driver '" + b_->name + "' emitted after ctx.eos()");
            if (!core_->dispatch) return;  // the box is no longer active
            if (b_->desc->mcap_player) core_->replay_last_ns = msg.stamp.ns;  // ON_EOS of a lossless replay (§4.3)
            core_->emit_source(*b_, output, msg);
        }

    private:
        std::shared_ptr<Core> core_;
        BlockRt* b_;
    };

    void start_drivers() {
        std::lock_guard<std::mutex> rl(driver_restart_mu);  // a driver that ends at once may be restarted meanwhile
        for (auto& bp : blocks)
            if (bp->is_driver()) start_driver(*bp);
    }

    // driver_restart_mu held: BlockRt::driver is written here and by restart_driver
    void start_driver(BlockRt& block) {
        BlockRt* b = &block;
        {
            std::lock_guard<std::mutex> lk(stop_mu);
            b->driver_done = false;
        }
        auto self = shared_from_this();
        b->driver = std::thread([self, b] {
            self->apply_box_priority("driver '" + b->name + "'");
            DriverCtx ctx(self, b);
            std::string why;
            try {
                b->desc->run(ctx);
            } catch (const std::exception& e) {
                why = std::string("run() threw: ") + e.what();
            } catch (...) {
                why = "run() threw a non-standard exception";
            }
            if (why.empty() && self->sources_on && !b->eos_called)
                why = "run() returned while the box is active without ctx.eos(); a finite driver ends with ctx.eos(), "
                      "otherwise this is an error (§4.7)";
            {
                std::lock_guard<std::mutex> lk(self->stop_mu);
                b->driver_done = true;
            }
            self->stop_cv.notify_all();
            if (!why.empty()) {
                self->set_health(*b, HealthSource::driver, Health::error, why);  // may schedule a restart
                // Its data ended with an error (§4.3): downstream gets EOS, unless it is restarted
                bool restarting;
                {
                    std::lock_guard<std::mutex> lk(b->mu);
                    restarting = b->restart != BlockRt::Restart::none;
                }
                if (!restarting && self->sources_on) self->driver_ended(*b);
            }
        });
    }

    bool join_drivers_until(SteadyTime deadline) {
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

    // ---- building the runtime ----
    void build() {
        blocks.clear();
        for (std::size_t bi = 0; bi < model.desc.size(); ++bi) {
            auto b = std::make_unique<BlockRt>();
            b->index = bi;
            b->name = model.names[bi];
            b->desc = model.desc[bi];
            b->targets = model.targets[bi];
            b->remote = model.remote_of[bi];
            b->ros_out = model.ros_out_of[bi];
            b->out = std::vector<OutputRt>(b->desc->outputs.size());
            b->threads = model.threads[bi];
            const GraphSpec::Block* spec = nullptr;
            for (const auto& gb : g.blocks)
                if (gb.name == b->name) spec = &gb;
            if (spec && b->desc->mcap_player) {  // its files, topics and play settings (§4.7)
                b->replay.files = spec->files;
                b->replay.params = spec->params;
                for (const auto& [port, rp] : spec->ros) b->replay.topics[port] = rp.topic;
            }
            if (spec) {  // on_error (§5)
                b->on_error = spec->on_error;
                b->restart_backoff = spec->restart_backoff;
                b->max_restarts = spec->max_restarts;
                b->restart_window = spec->restart_window;
            }
            if (b->desc->kind == BlockKind::algorithm) {
                const auto& d = *b->desc;
                const std::int64_t t0 = configure_detection() ? internal::process_threads() : 0;
                b->inst = d.create();
                if (t0 > 0) b->configure_created += internal::process_threads() - t0;
                b->reentrant = d.options.reentrant;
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
                    in.max_wait = model.max_wait[bi][i];
                    if (d.inputs[i].init) in.latest = d.inputs[i].init;
                    if (spec)
                        if (auto it = spec->input_timeout.find(in.name); it != spec->input_timeout.end())
                            in.timeout_ns = it->second.count();
                }
                b->h = std::vector<HandlerRt>(d.handlers.size());
                for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                    b->h[k].d = &d.handlers[k];
                    for (std::size_t p : d.handlers[k].trigger_ports) b->in[p].handler = static_cast<int>(k);
                    if (d.handlers[k].call_port) b->in[b->n_in + *d.handlers[k].call_port].handler = static_cast<int>(k);
                    if (d.handlers[k].serve_port)
                        b->in[b->n_in + d.calls.size() + *d.handlers[k].serve_port].handler = static_cast<int>(k);
                }
                b->busy_ns.assign(d.handlers.size(), 0);
                const bool detect = !b->reentrant && d.data_handlers() >= 2;
                for (auto& in : b->in)
                    in.track = detect && in.trigger != Trigger::latest && !(in.max_wait && in.max_wait->unbounded);
            }
            if (b->desc->kind == BlockKind::ros_service_in) b->calls = std::vector<CallRt>(b->desc->calls.size());
            blocks.push_back(std::move(b));
        }
        build_eos();
        rout = std::vector<RemoteOutRt>(model.remote_out.size());
        std::atomic_store(&rin, std::make_shared<std::vector<RemoteInRt>>(model.remote_in.size()));
        std::atomic_store(&rosin, std::make_shared<std::vector<RosInRt>>(model.ros_in.size()));
        std::atomic_store(&rosout, std::make_shared<std::vector<RosOutRt>>(model.ros_out.size()));
        {  // the graph's taps on this box's outputs (checked by check())
            std::lock_guard<std::mutex> lk(tap_mu);
            taps.clear();
            for (const auto& ts : g.taps) {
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
            for (std::size_t i = 0; i < ins.size(); ++i) inputs_by_name[blocks[bi]->name + "." + ins[i].name] = {bi, i};
        }
    }
};

// ---- Container ----

Container::Container(GraphSpec graph) : Container(std::move(graph), Options{}) {}

Container::Container(GraphSpec graph, Options options) : core_(std::make_shared<Core>()) {
    internal::container_created();
    core_->g = std::move(graph);
    core_->clock = options.clock ? options.clock : std::make_shared<SystemClock>();
    core_->log = std::move(options.log);
    core_->egress = std::move(options.egress);
    core_->ros_egress = std::move(options.ros_egress);
    core_->ros_call = std::move(options.ros_call);
    core_->tap_sink = std::move(options.tap_sink);
    core_->health_changed = std::move(options.health_changed);
    core_->remote_output_ended = std::move(options.remote_output_ended);
    core_->eos_done_cb = std::move(options.eos_done);
    core_->clock_sink = std::move(options.clock_sink);
    core_->stop_request = std::move(options.stop_request);
    if (!core_->stop_request) core_->self_stop = [this] { deactivate(); };  // stop_box without a ROS boundary
    auto& c = *core_;
    c.box_name = internal::choose_box(c.g, options.box, c.box_report);
    if (c.box_name.empty()) c.box_name = options.box.empty() ? std::string(kDefaultBox) : options.box;  // for messages
    if (auto it = c.g.boxes.find(c.box_name); it != c.g.boxes.end()) c.box = it->second;
}

Container::~Container() {
    internal::container_destroyed();
    if (!core_) return;
    if (core_->state == LifecycleState::needs_restart) {
        // Threads that did not return still use the core; keep it alive until the process is restarted (§5).
        core_->pool.detach();
        if (core_->tap_thread.joinable()) core_->tap_thread.detach();
        for (auto& bp : core_->blocks)
            if (bp->driver.joinable()) bp->driver.detach();
        if (core_->stopper.joinable()) core_->stopper.detach();
        new std::shared_ptr<Core>(core_);  // intentional leak
        return;
    }
    shutdown();
}

LoadReport Container::validate() const {
    LoadReport r = core_->box_report;
    auto m = internal::resolve(core_->g, r);
    if (r.ok()) internal::check(core_->g, m, r);
    return r;
}

const std::string& Container::box() const { return core_->box_name; }
const BoxSpec& Container::box_spec() const { return core_->box; }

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
    // The whole graph is checked in every box, so all boxes report the same problems (§4.3)
    LoadReport r = c.box_report;
    const auto whole = internal::resolve(c.g, r);
    if (r.ok()) internal::check(c.g, whole, r);
    for (const auto& w : r.warnings) c.emit(Severity::warning, w);
    for (const auto& e : r.errors) c.emit(Severity::error, e);
    if (!r.ok()) return Result::error;
    // Box priority (§5): checked before anything is built (platform, permission); a priority that cannot be applied
    // is an error, never a silent fallback to normal scheduling
    if (auto why = prepare_priority(c.box.priority); !why.empty()) {
        c.emit(Severity::error, "box '" + c.box_name + "': " + why);
        return Result::error;
    }
    // mcap drivers (§4.7): files, topics, types and play settings, before anything is built
    bool replay_ok = true;
    for (const auto& blk : c.g.blocks) {
        if (internal::box_of(blk) != c.box_name) continue;
        const auto* d = Registry::instance().find(blk.type);
        if (!d || !d->mcap_player || !d->check_replay) continue;
        ReplayBinding rb{blk.files, {}, blk.params};
        for (const auto& [port, rp] : blk.ros) rb.topics[port] = rp.topic;
        if (auto why = d->check_replay(*d, rb); !why.empty()) {
            c.emit(Severity::error, "block '" + blk.name + "': " + why);
            replay_ok = false;
        }
    }
    if (!replay_ok) return Result::error;

    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
        c.model = internal::restrict(c.g, whole, c.box_name);
        c.build();
    }
    if (!c.model.remote_out.empty() && !c.egress)
        c.emit(Severity::warning, "box '" + c.box_name + "' has cross-box outputs but no egress; they are not sent "
                                  "(run the box through the ROS boundary)");
    if (!c.model.ros_out.empty() && !c.ros_egress)
        c.emit(Severity::warning, "box '" + c.box_name + "' has ROS outputs but no ROS egress; they are not published "
                                  "(run the box through the ROS boundary)");
    if (!c.taps.empty() && !c.tap_sink)
        c.emit(Severity::warning, "box '" + c.box_name + "' has taps but no tap sink; tapped messages are serialized "
                                  "and discarded (run the box through the ROS boundary)");
    c.pool.start(c.box.workers, [core = &c] { core->apply_box_priority("worker"); });  // the pool lives in core
    c.start_taps();
    c.dispatch = false;
    if (!c.run_lifecycle(HandlerKind::configure)) {
        c.pool.stop();
        c.stop_taps();
        ++c.generation;
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
        c.release_pools();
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
    {
        const std::int64_t now_ros = c.clock->now().ns;  // input_timeout counts from activate (§5)
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> bl(bp->mu);
            for (auto& in : bp->in) {
                in.last_seen_ns = now_ros;
                in.timed_out = false;
                in.upstream_ended = false;  // a new round (§4.3 EOS)
            }
        }
        for (auto& bp : c.blocks) c.set_health(*bp, HealthSource::input, Health::ok, {});
        std::lock_guard<std::mutex> bl(c.box_health_mu);
        c.box_error.clear();  // a stop_box stop, or a cleanup failure, is over once the box runs again
    }
    c.stop_pending = false;
    c.eos_reset();  // a new round (§4.3)
    c.replay_lossless = false;
    c.replay_last_ns = 0;
    c.dispatch = true;
    c.sources_on = true;
    c.start_timer();
    c.start_drivers();
    internal::box_activated();
    c.thread_baseline_now();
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
    const SteadyTime deadline = Steady::now() + c.box.stop_timeout;
    internal::box_deactivated();
    {
        std::lock_guard<std::mutex> tl(c.thread_mu);
        c.thread_baseline = -1;
    }

    // 1. stop the sources: external input, drivers, timers
    c.sources_on = false;  // new pushes return false without taking the lock
    {
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu, deadline);  // pushes already in flight
        if (!ingress.owns_lock()) {
            c.emit(Severity::error, "deactivate: external input did not stop within stop_timeout; the process must be restarted");
            c.stop_timer();  // the timer is ours and never blocks; only user threads are left behind
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
    }
    c.stop_cv.notify_all();  // PERIOD stops with sources_on; the timer keeps expiring calls while draining
    // Restarts (§5): a driver's is cancelled (the sources stop); an algorithm's skips the rest of its backoff, so
    // the drain below is done by the new instance
    for (auto& bp : c.blocks) {
        std::lock_guard<std::mutex> bl(bp->mu);
        if (bp->restart != BlockRt::Restart::backoff) continue;
        if (bp->is_driver()) bp->restart = BlockRt::Restart::none;
        else bp->restart_due = Steady::now();
    }
    c.kick_timer();
    if (!c.join_drivers_until(deadline)) {
        c.stop_timer();
        c.state = LifecycleState::needs_restart;
        return Result::restart_required;
    }

    // 2. drain: process everything already in the box until it is quiescent (§4.3). Once quiescent, endings
    // that can still produce data come first, each followed by another drain: (a) SYNC_TIMEOUT groups (with sync),
    // (b) blocked requests answered abandoned, whose reply handlers may emit what other blocked data waits for.
    // (c) Only when none is left, the remaining blocked data is discarded; that produces nothing, so it ends.
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> abandon_rounds;  // caller (block, call port) -> rounds
    for (;;) {
        if (!c.wait_quiescent_until(deadline)) {
            std::string why;
            std::vector<std::pair<std::size_t, std::string>> repeat;
            for (const auto& [port, rounds] : abandon_rounds)
                if (rounds >= 2)
                    repeat.push_back({rounds, "'" + c.blocks[port.first]->name + "." +
                                                  c.blocks[port.first]->desc->calls[port.second].name + "'"});
            std::sort(repeat.rbegin(), repeat.rend());
            for (const auto& [rounds, name] : repeat)
                why += (why.empty() ? "; " : ", ") + name + " kept calling again after abandoned replies (" +
                       std::to_string(rounds) + " rounds)";
            if (!why.empty()) why += ". A reply handler should not retry on abandoned";
            c.emit(Severity::error, "deactivate: the box did not drain within stop_timeout" + why +
                                        "; the process must be restarted");
            c.stop_timer();  // the timer is ours and never blocks; only user threads are left behind
            c.state = LifecycleState::needs_restart;
            return Result::restart_required;
        }
        // (b) blocked requests
        std::vector<std::shared_ptr<detail::CallRecord>> abandoned;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            Core::take_blocked_requests(*bp, abandoned);
        }
        if (!abandoned.empty()) {
            c.discarded_blocked += abandoned.size();
            c.emit(Severity::warning, "deactivate: answered " + std::to_string(abandoned.size()) +
                                          " blocked request(s) abandoned");
            std::set<std::pair<std::size_t, std::size_t>> callers;
            for (const auto& r : abandoned) callers.insert({r->caller_block, r->call_port});
            for (const auto& k : callers) ++abandon_rounds[k];
            for (auto& r : abandoned)
                c.finish_call(r, CallStatus::abandoned, {}, "the request was still blocked when the box stopped");
            continue;  // the replies may make other blocked data runnable: drain again
        }
        // (c) the rest of the blocked data
        std::uint64_t discarded = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            discarded += Core::discard_blocked(*bp);
        }
        if (discarded) {
            c.discarded_blocked += discarded;
            c.emit(Severity::warning, "deactivate: discarded " + std::to_string(discarded) +
                                          " blocked item(s) whose latest inputs never arrived");
        }
        break;
    }
    // The tap queue (§4.10): only for the rest of stop_timeout; what is left is dropped, never a restart
    // The tap thread drops what is still queued (counted, and warned once it got to them); the item it is writing
    // finishes. Deactivate does not wait for that.
    if (!c.wait_taps_until(deadline)) c.tq_discard.store(c.tq.tail(), std::memory_order_release);
    c.stop_timer();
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
    c.stop_taps();  // the queue is empty or was dropped by deactivate
    ++c.generation;  // replies to calls of this run are ignored from now on
    std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
    c.release_pools();
    c.blocks.clear();  // clean restart: instances, queues and latest values are destroyed (§5)
    {
        std::lock_guard<std::mutex> clk(c.calls_mu);
        c.pending.clear();
    }
    c.inputs_by_name.clear();
    c.state = LifecycleState::unconfigured;
    return Result::ok;
}

Result Container::shutdown() {
    // A stop_box stop under way finishes first (it runs deactivate on its own thread)
    if (core_->stopper.joinable() && core_->stopper.get_id() != std::this_thread::get_id()) core_->stopper.join();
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

PushResult Container::push_any(const std::string& port, AnyMsg msg) {
    auto& c = *core_;
    if (!c.sources_on) return PushResult::not_active;  // only while active (§5); checked before the lock so
                                                        // that a stopped box is never contended by pushes
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) return PushResult::not_active;  // deactivate started between the check and the lock
    auto it = c.inputs_by_name.find(port);
    if (it == c.inputs_by_name.end()) return PushResult::no_such_port;
    if (c.blocks[it->second.block]->desc->inputs[it->second.port].type != msg.type) return PushResult::type_mismatch;
    c.deliver_and_post({it->second}, msg);
    return PushResult::accepted;
}

PushResult Container::push_remote(std::size_t remote_in, AnyMsg msg) {
    auto& c = *core_;
    auto count = [&c, remote_in](internal::Counter RemoteInRt::*field) {
        auto rin = std::atomic_load(&c.rin);
        if (remote_in < rin->size()) ((*rin)[remote_in].*field).add();
    };
    if (!c.sources_on) {
        count(&RemoteInRt::not_active);
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        count(&RemoteInRt::not_active);
        return PushResult::not_active;
    }
    if (remote_in >= c.model.remote_in.size()) return PushResult::no_such_port;
    if (c.model.remote_in[remote_in].type != msg.type) {
        count(&RemoteInRt::type_mismatch);
        return PushResult::type_mismatch;
    }
    count(&RemoteInRt::received);
    c.deliver_and_post(c.model.remote_in_targets[remote_in], msg);
    return PushResult::accepted;
}

void Container::note_remote(std::size_t remote_in, RemoteEvent e, std::uint64_t n) {
    auto rin = std::atomic_load(&core_->rin);
    if (remote_in >= rin->size()) return;
    auto& r = (*rin)[remote_in];
    switch (e) {
        case RemoteEvent::lost: r.lost.add(n); break;
        case RemoteEvent::type_mismatch: r.type_mismatch.add(n); break;
        case RemoteEvent::malformed: r.malformed.add(n); break;
    }
}

PushResult Container::push_ros(std::size_t ros_in, std::shared_ptr<void> payload, std::optional<Time> header_stamp) {
    auto& c = *core_;
    auto stats = std::atomic_load(&c.rosin);
    auto count = [&](internal::Counter RosInRt::*field) {
        if (ros_in < stats->size()) ((*stats)[ros_in].*field).add();
    };
    if (!c.sources_on) {
        count(&RosInRt::not_active);
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        count(&RosInRt::not_active);
        return PushResult::not_active;
    }
    if (ros_in >= c.model.ros_in.size()) return PushResult::no_such_port;
    stats = std::atomic_load(&c.rosin);  // current under the lock
    const auto& ep = c.model.ros_in[ros_in];
    auto& rs = (*stats)[ros_in];
    // Envelope stamp from the port's setting (§4.3)
    Time stamp;
    const bool zero = !header_stamp || header_stamp->ns == 0;
    switch (ep.stamp) {
        case RosStamp::header:
            if (zero) {
                rs.zero_stamp.add();
                if (!rs.zero_logged.exchange(true)) {
                    const std::string m = "ROS input '" + ep.block + "." + ep.port + "' (" + ep.topic +
                                          ") received header.stamp 0 and dropped it (stamp: header); use stamp: "
                                          "header_or_receive to stamp such messages with the receive time";
                    c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], HealthSource::ros, Health::degraded, m);
                }
                return PushResult::zero_stamp;
            }
            stamp = *header_stamp;
            break;
        case RosStamp::header_or_receive: stamp = zero ? c.clock->now() : *header_stamp; break;
        default: stamp = c.clock->now(); break;
    }
    rs.received.add();
    const auto& ref = c.model.ros_in_ref[ros_in];
    c.emit_source(*c.blocks[ref.block], ref.port, AnyMsg{ep.type, stamp, nullptr, std::move(payload)});
    return PushResult::accepted;
}

void Container::note_ros_in(std::size_t ros_in, RosEvent e, const std::string& detail) {
    auto& c = *core_;
    auto s = std::atomic_load(&c.rosin);
    if (ros_in >= s->size()) return;
    auto& r = (*s)[ros_in];
    if (e == RosEvent::malformed) {
        r.malformed.add();
        return;
    }
    r.qos_incompatible.add();
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (ros_in >= c.model.ros_in.size() || c.model.ros_in_ref[ros_in].block >= c.blocks.size()) return;
    const auto& ep = c.model.ros_in[ros_in];
    c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], HealthSource::ros, Health::degraded,
                 "ROS input '" + ep.block + "." + ep.port + "' (" + ep.topic +
                     "): a publisher's QoS is incompatible with the subscription" +
                     (detail.empty() ? "" : " (" + detail + ")") + "; its messages are not received");
}

void Container::note_ros_out(std::size_t ros_out, RosEvent e, const std::string& detail) {
    auto& c = *core_;
    auto s = std::atomic_load(&c.rosout);
    if (ros_out >= s->size()) return;
    auto& r = (*s)[ros_out];
    if (e == RosEvent::malformed) {
        r.failed.add();
        return;
    }
    r.qos_incompatible.add();
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (ros_out >= c.model.ros_out.size() || c.model.ros_out_ref[ros_out].block >= c.blocks.size()) return;
    const auto& ep = c.model.ros_out[ros_out];
    c.set_health(*c.blocks[c.model.ros_out_ref[ros_out].block], HealthSource::ros, Health::degraded,
                 "ROS output '" + ep.block + "." + ep.port + "' (" + ep.topic +
                     "): a subscriber's QoS is incompatible with the publisher" +
                     (detail.empty() ? "" : " (" + detail + ")") + "; it receives nothing");
}

PushResult Container::call_ros(std::size_t service_in, std::shared_ptr<void> request, RosCallDone done) {
    auto& c = *core_;
    // New external requests are refused once deactivate starts; calls already made finish with the drain (§4.7)
    if (!c.sources_on) {
        done(CallStatus::unavailable, {}, "box '" + c.box_name + "' is not active");
        return PushResult::not_active;
    }
    std::shared_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    if (!c.sources_on) {
        ingress.unlock();
        done(CallStatus::unavailable, {}, "box '" + c.box_name + "' is not active");
        return PushResult::not_active;
    }
    if (service_in >= c.model.srv_in.size()) {
        ingress.unlock();
        done(CallStatus::unavailable, {}, "no such service");
        return PushResult::no_such_port;
    }
    auto& b = *c.blocks[c.model.srv_in_block[service_in]];
    b.srv_requests.add();
    if (!b.desc->service_error_reply) {
        BlockRt* pb = &b;
        done = [pb, done = std::move(done)](CallStatus st, AnyMsg response, std::string error) {
            if (st != CallStatus::ok) pb->srv_unanswered.add();
            done(st, std::move(response), std::move(error));
        };
    }
    AnyMsg req{c.model.srv_in[service_in].request, c.clock->now(), nullptr, std::move(request)};
    c.send_call(b, 0, std::move(req), std::move(done));
    return PushResult::accepted;
}

std::vector<RosServiceEndpoint> Container::ros_services_in() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.srv_in;
}

std::vector<RosServiceEndpoint> Container::ros_services_out() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.srv_out;
}

std::vector<RosEndpoint> Container::ros_inputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.ros_in;
}

std::vector<RosEndpoint> Container::ros_outputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.ros_out;
}

const char* to_string(RosStamp s) {
    switch (s) {
        case RosStamp::header: return "header";
        case RosStamp::header_or_receive: return "header_or_receive";
        case RosStamp::receive: return "receive";
        case RosStamp::envelope: return "envelope";
        case RosStamp::message: return "message";
    }
    return "?";
}

std::vector<RemoteEndpoint> Container::remote_outputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.remote_out;
}

std::vector<RemoteEndpoint> Container::remote_inputs() const {
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu);
    return core_->model.remote_in;
}

const char* to_string(PushResult r) {
    switch (r) {
        case PushResult::accepted: return "accepted";
        case PushResult::not_active: return "not_active";
        case PushResult::no_such_port: return "no_such_port";
        case PushResult::type_mismatch: return "type_mismatch";
        case PushResult::zero_stamp: return "zero_stamp";
    }
    return "?";
}

void Container::remote_input_ended(std::size_t remote_in) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (remote_in >= c.remote_ended.size() || !c.sources_on) return;
    Core::EosNotes n;
    {
        std::lock_guard<std::mutex> el(c.eos_mu);
        if (c.remote_ended[remote_in]) return;
        c.remote_ended[remote_in] = 1;
        c.eos_any = true;
        for (const auto& t : c.model.remote_in_targets[remote_in]) {
            auto& tb = *c.blocks[t.block];
            if (t.port < tb.in_ended.size() && tb.desc->inputs[t.port].trigger != Trigger::latest) tb.in_ended[t.port] = 1;
            if (t.port < tb.in.size()) c.mark_upstream_ended(tb.in[t.port]);
        }
    }
    c.eos_dispatch(n);
    c.eos_eval();
}

bool Container::eos_done() const { return core_->eos_complete; }

void Container::clock_changed() { core_->kick_timer(); }

bool Container::wait_quiescent(Duration timeout) {
    return core_->wait_quiescent_until(Steady::now() + timeout);
}

bool Container::wait_idle(Duration timeout) {
    // The tap thread produces no work for the box, so quiescent then taps done is idle
    const SteadyTime deadline = Steady::now() + timeout;
    return core_->wait_quiescent_until(deadline) && core_->wait_taps_until(deadline) &&
           core_->wait_quiescent_until(deadline);
}

std::string Container::set_tap(const std::string& output, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    std::string blk, port;
    if (!internal::split_port_ref(output, blk, port)) return "tap '" + output + "': outputs are written block.port";
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    for (auto& bp : c.blocks) {
        if (bp->name != blk) continue;
        if (auto why = internal::tap_problem(*bp->desc, blk, port, record, c.box_name, c.box.tap_dir); !why.empty())
            return why;
        for (std::size_t j = 0; j < bp->desc->outputs.size(); ++j) {
            if (bp->desc->outputs[j].name != port) continue;
            std::lock_guard<std::mutex> tl(c.tap_mu);
            TapRt& t = c.tap_of(*bp, j);
            t.record = record;
            t.publish = publish;
        }
        return {};
    }
    return "tap '" + output + "': block '" + blk + "' is not in box '" + c.box_name + "'";
}

std::vector<TapEndpoint> Container::taps() const {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.tap_mu);
    std::vector<TapEndpoint> r;
    for (const auto& t : c.taps) {
        TapEndpoint ep = t->ep;
        ep.record = t->record;
        ep.publish = t->publish;
        r.push_back(std::move(ep));
    }
    return r;
}

BoxStats Container::stats() const {
    BoxStats s;
    auto& c = *core_;
    // Only guards the blocks' lifetime (configure / cleanup); no scheduler lock is taken (§4.11)
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    Health box_worst = Health::ok;
    std::string box_worst_message;
    for (auto& bp : c.blocks) {
        for (std::size_t j = 0; j < bp->out.size(); ++j) {
            const auto& o = bp->out[j];
            s.outputs.push_back({bp->name, bp->desc->outputs[j].name, o.sent.get(), o.age.snapshot(), o.stamp_in_future.get()});
        }
        for (std::size_t j = 0; j < bp->remote.size(); ++j) {
            if (!bp->remote[j]) continue;
            const auto& ro = c.rout[*bp->remote[j]];
            s.remote_out.push_back({bp->name, bp->desc->outputs[j].name, c.model.remote_out[*bp->remote[j]].topic,
                                    ro.sent.get(), ro.failed.get(), ro.serialize.snapshot(), ro.bytes.get(),
                                    static_cast<std::uint64_t>(ro.max_bytes.get())});
        }
        {  // health: every block, drivers included (§5)
            const auto hs = bp->read_health();
            const auto w = hs.worst();
            BlockHealth bh;
            bh.block = bp->name;
            bh.health = hs.level[w];
            bh.message = hs.level[w] == Health::ok ? std::string() : hs.message[w];
            for (std::size_t i = 0; i < kHealthSources; ++i)
                if (hs.level[i] != Health::ok) bh.sources.push_back({static_cast<HealthSource>(i), hs.level[i], hs.message[i]});
            bh.restarts = bp->restarts.get();
            bh.restart_time = Duration(static_cast<std::int64_t>(bp->restart_ns.get()));
            if (bh.health > box_worst) {
                box_worst = bh.health;
                box_worst_message = "block '" + bp->name + "': " + bh.message;
            }
            s.health.push_back(std::move(bh));
        }
        if (bp->is_driver()) continue;
        for (std::size_t i = 0; i < bp->in.size(); ++i) {
            const auto& in = bp->in[i];
            s.ports.push_back({bp->name, in.name, in.received.get(), in.dropped.get(), in.discarded.get(),
                               in.expired.get(), in.track, in.records.load(std::memory_order_relaxed), in.wait.snapshot(),
                               in.blocked.snapshot()});
        }
        for (std::size_t k = 0; k < bp->calls.size(); ++k) {
            const auto& cr = bp->calls[k];
            s.calls.push_back({bp->name, bp->desc->calls[k].name, cr.sent.get(), cr.ok.get(), cr.failed.get(), cr.timeouts.get(),
                               cr.unavailable.get(), cr.busy.get(), cr.abandoned.get(), cr.late.get(), cr.orphaned.get()});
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
    {
        auto rin = std::atomic_load(&c.rin);
        for (std::size_t i = 0; i < rin->size() && i < c.model.remote_in.size(); ++i) {
            const auto& r = (*rin)[i];
            s.remote_in.push_back({c.model.remote_in[i].topic, c.model.remote_in[i].latest, r.received.get(), r.lost.get(), r.not_active.get(),
                                   r.type_mismatch.get(), r.malformed.get()});
        }
    }
    {
        auto ri = std::atomic_load(&c.rosin);
        for (std::size_t i = 0; i < ri->size() && i < c.model.ros_in.size(); ++i) {
            const auto& r = (*ri)[i];
            const auto& ep = c.model.ros_in[i];
            s.ros_in.push_back({ep.block, ep.port, ep.topic, r.received.get(), r.zero_stamp.get(), r.not_active.get(),
                                r.malformed.get(), r.qos_incompatible.get()});
        }
        auto ro = std::atomic_load(&c.rosout);
        for (std::size_t i = 0; i < ro->size() && i < c.model.ros_out.size(); ++i) {
            const auto& r = (*ro)[i];
            const auto& ep = c.model.ros_out[i];
            s.ros_out.push_back({ep.block, ep.port, ep.topic, r.sent.get(), r.failed.get(), r.qos_incompatible.get(),
                                 r.serialize.snapshot()});
        }
    }
    for (std::size_t k = 0; k < c.model.srv_in.size() && c.model.srv_in_block[k] < c.blocks.size(); ++k) {
        const auto& b = *c.blocks[c.model.srv_in_block[k]];
        s.ros_services.push_back({b.name, c.model.srv_in[k].service, b.srv_requests.get(), b.srv_unanswered.get(), 0});
    }
    for (std::size_t k = 0; k < c.model.srv_out.size() && c.model.srv_out_block[k] < c.blocks.size(); ++k) {
        const auto& b = *c.blocks[c.model.srv_out_block[k]];
        s.ros_services.push_back({b.name, c.model.srv_out[k].service, b.srv_requests.get(), 0, b.srv_unavailable.get()});
    }
    {
        std::lock_guard<std::mutex> tl(c.tap_mu);
        for (const auto& t : c.taps)
            s.taps.push_back({t->ep.block, t->ep.port, t->ep.topic, t->record, t->publish, t->queued.get(), t->written.get(),
                              t->dropped.get(), t->failed.get(), t->stamp_invalid.get(), t->bytes.get()});
    }
    for (auto& bp : c.blocks)
        s.threads.push_back({bp->name, bp->threads, bp->pool_size.load(), bp->configure_created});
    {
        std::lock_guard<std::mutex> tl(c.thread_mu);
        s.process_threads = {c.thread_baseline >= 0 && internal::active_boxes() <= 1, c.thread_current, c.thread_baseline,
                             c.fw_threads.load() - c.fw_threads_at_baseline, c.thread_allowed};
    }
    s.discarded_blocked = c.discarded_blocked;
    {
        std::lock_guard<std::mutex> bl(c.box_health_mu);
        if (!c.box_error.empty()) {  // stopped by stop_box, or a lifecycle callback threw at cleanup
            s.box_health = Health::error;
            s.box_message = c.box_error;
        } else {
            s.box_health = box_worst;
            s.box_message = box_worst == Health::ok ? std::string() : box_worst_message;
        }
    }
    return s;
}

thread_local Container::Core::InvCtx* Container::Core::current = nullptr;

}  // namespace fw
