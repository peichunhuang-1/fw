#include "fw/container.hpp"

#include <algorithm>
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
#include "fw/registry.hpp"
#include "model.hpp"
#include "stats.hpp"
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

class WorkerPool {
public:
    WorkerPool() = default;
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    ~WorkerPool() {
        if (!threads_.empty()) stop();
    }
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
    internal::Counter sent, busy, unavailable, timeouts, abandoned, failed, ok, late;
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

    std::mutex health_mu;
    Health health = Health::ok;
    std::string health_message;

    std::thread driver;
    bool driver_done = true;  // guarded by Core::stop_mu

    bool is_driver() const { return desc->kind == BlockKind::driver; }
    bool is_ros_output() const { return desc->kind == BlockKind::ros_output; }

    // ROS service blocks (§4.7)
    internal::Counter srv_requests, srv_unanswered, srv_unavailable;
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
        TapRt* tap;
        AnyMsg msg;
        bool record, publish;
    };
    std::mutex tq_mu;
    std::condition_variable tq_cv;    // items, stop
    std::condition_variable tq_idle;  // the queue became empty with nothing in progress
    std::deque<TapItem> tq;
    std::size_t tq_busy = 0;          // items taken, not yet finished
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

    std::mutex idle_mu;
    std::condition_variable idle_cv;
    std::size_t outstanding = 0;  // claimed works not yet finished

    std::mutex stop_mu;
    std::condition_variable stop_cv;

    std::thread timer;
    std::mutex timer_mu;
    std::condition_variable timer_cv;
    bool timer_stop = false;
    bool timer_kick = false;  // a new call deadline: re-evaluate when to wake

    std::atomic<std::uint64_t> discarded_blocked{0};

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
        if (!dispatch || !b.inst) return std::nullopt;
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
                std::lock_guard<std::mutex> ilk(idle_mu);
                ++outstanding;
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

    class InvCtx final : public Context {
    public:
        InvCtx(Core& c, BlockRt& b, std::size_t h, Time stamp) : c_(c), b_(b), h_(h), stamp_(stamp) {}
        void report(Health h, std::string message) override { c_.set_health(b_, h, std::move(message)); }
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
    bool call(BlockRt& b, std::size_t h, Invocation& inv, InvCtx& ctx) {
        struct Current {
            explicit Current(InvCtx* c) { current = c; }
            ~Current() { current = nullptr; }
        } scope(&ctx);
        inv.ctx = &ctx;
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
        if (w.port && *w.port < b.n_in) inv.inputs[*w.port] = &w.trig;
        else if (w.port) inv.trigger = &w.trig;  // a reply or a request
        for (std::size_t i = 0; i < b.n_in; ++i)
            if (w.latest[i]) inv.inputs[i] = &*w.latest[i];

        InvCtx ctx(*this, b, w.h, w.stamp);
        const SteadyTime t0 = Steady::now();
        const bool ok = call(b, w.h, inv, ctx);
        const SteadyTime t1 = Steady::now();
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
            else deliver_reply(b, k, {std::move(request), {}, s, std::move(error)});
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
        r->call_port = k;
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
            std::lock_guard<std::mutex> ilk(idle_mu);
            ++outstanding;
        }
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
                    self->set_health(*pb, Health::degraded, "external service " + service + " is not available");
                } else {
                    self->set_health(*pb, Health::ok, {});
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
        else deliver_reply(b, r->call_port, {r->request, std::move(response), s, std::move(error)});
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

    void set_health(BlockRt& b, Health h, std::string message) {
        bool changed;
        {
            std::lock_guard<std::mutex> lk(b.health_mu);
            changed = b.health != h || b.health_message != message;
            b.health = h;
            b.health_message = message;
        }
        if (!changed) return;
        const char* level = h == Health::ok ? "ok" : h == Health::degraded ? "degraded" : "error";
        emit(h == Health::error ? Severity::error : h == Health::degraded ? Severity::warning : Severity::info,
             "block '" + b.name + "' reports " + level + (message.empty() ? "" : ": " + message));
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
            {
                std::lock_guard<std::mutex> lk(b.mu);
                --b.running;
                if (b.running == 0) b.running_h = -1;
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
        const std::int64_t age = clock->now().ns - msg.stamp.ns;
        if (age < 0) o.stamp_in_future.add();
        else o.age.record(age);
    }

    // ---- taps (§4.10) ----
    // On the sending thread: a flag check and a pointer into the queue; a full queue drops (never back-pressure)
    void tap(TapRt& t, const AnyMsg& msg) {
        const bool rec = t.record.load(std::memory_order_relaxed), pub = t.publish.load(std::memory_order_relaxed);
        if (!rec && !pub) return;
        {
            std::lock_guard<std::mutex> lk(tq_mu);
            if (tq.size() >= std::max<std::size_t>(box.tap_queue, 1)) {
                t.dropped.add();
            } else {
                tq.push_back({&t, msg, rec, pub});
                t.queued.add();
                tq_cv.notify_one();
                return;
            }
        }
        if (!t.drop_logged.exchange(true))
            emit(Severity::warning, "tap '" + t.ep.block + "." + t.ep.port + "': the tap queue (tap_queue " +
                                        std::to_string(box.tap_queue) + ") is full, tapped messages are dropped "
                                        "(further drops are counted, not logged)");
    }

    void tap_loop() {
        std::unique_lock<std::mutex> lk(tq_mu);
        for (;;) {
            tq_cv.wait(lk, [this] { return tq_stop || !tq.empty(); });
            if (tq.empty()) return;  // stopping and drained
            TapItem it = std::move(tq.front());
            tq.pop_front();
            ++tq_busy;
            lk.unlock();
            write_tap(it);
            it.msg = {};  // release the message before reporting idle
            lk.lock();
            if (--tq_busy == 0 && tq.empty()) tq_idle.notify_all();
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
    bool wait_taps_until(SteadyTime deadline) {
        std::unique_lock<std::mutex> lk(tq_mu);
        return tq_idle.wait_until(lk, deadline, [this] { return tq.empty() && tq_busy == 0; });
    }

    void start_taps() {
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

    bool wait_quiescent_until(SteadyTime deadline) {
        std::unique_lock<std::mutex> lk(idle_mu);
        return idle_cv.wait_until(lk, deadline, [this] { return outstanding == 0; });
    }

    // ---- timers and blocking detection ----
    void timer_loop() {
        SteadyTime next_stats = Steady::now() + box.stats_window;
        std::unique_lock<std::mutex> lk(timer_mu);
        while (!timer_stop) {
            SteadyTime due = next_stats;
            if (sources_on)
                for (auto& bp : blocks)
                    for (auto& hr : bp->h)
                        if (hr.d->kind == HandlerKind::period) due = std::min(due, hr.next_tick);
            {
                std::lock_guard<std::mutex> clk(calls_mu);
                if (!pending.empty()) due = std::min(due, pending.begin()->first);
            }
            timer_cv.wait_until(lk, due, [this] { return timer_stop || timer_kick; });
            if (timer_stop) break;
            if (timer_kick) {
                timer_kick = false;
                continue;
            }
            lk.unlock();
            const SteadyTime now = Steady::now();
            expire_calls(now);
            for (auto& bp : blocks) {
                if (!sources_on) break;  // PERIOD stops with the sources; call timeouts keep running while draining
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
                check_threads();
                next_stats = now + box.stats_window;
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
                InvCtx ctx(*this, b, k, inv.stamp);
                // Configure-time detection (§4.3): callbacks run one at a time, so the change is this block's;
                // fw::parallel_for pools are the framework's and do not count
                const bool measure = (kind == HandlerKind::configure || kind == HandlerKind::activate) && configure_detection();
                const std::int64_t t0 = measure ? internal::process_threads() : 0, f0 = fw_threads;
                ok = call(b, k, inv, ctx) && ok;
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

    protected:
        void emit_any(std::size_t output, AnyMsg msg) override {
            if (!core_->dispatch) return;  // the box is no longer active
            core_->emit_source(*b_, output, msg);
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
    c.pool.start(c.box.workers);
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
            for (auto& in : bp->in) {
                if (in.kind != InputRt::Kind::request) continue;
                Core::purge_expired(in);
                in.discarded.add(in.items.size());
                for (const auto& it : in.items)
                    abandoned.push_back(static_cast<const detail::RequestAny*>(it.msg.data.get())->record);
                in.items.clear();
            }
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
    // The tap queue (§4.10): only for the rest of stop_timeout; what is left is dropped, never a restart
    if (!c.wait_taps_until(deadline)) {
        std::uint64_t left = 0;
        {
            std::lock_guard<std::mutex> lk(c.tq_mu);
            for (auto& it : c.tq) it.tap->dropped.add();
            left = c.tq.size();
            c.tq.clear();
        }
        c.emit(Severity::warning, "deactivate: " + std::to_string(left) + " tapped message(s) were not recorded within "
                                  "stop_timeout and were dropped");
    }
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
                    c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], Health::degraded, m);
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
    c.set_health(*c.blocks[c.model.ros_in_ref[ros_in].block], Health::degraded,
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
    c.set_health(*c.blocks[c.model.ros_out_ref[ros_out].block], Health::degraded,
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
                               cr.unavailable.get(), cr.busy.get(), cr.abandoned.get(), cr.late.get()});
        }
        {
            std::lock_guard<std::mutex> hl(bp->health_mu);
            s.health.push_back({bp->name, bp->health, bp->health_message});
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
    return s;
}

thread_local Container::Core::InvCtx* Container::Core::current = nullptr;

}  // namespace fw
