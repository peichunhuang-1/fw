// Container::Core, the runtime of one box (§4.3): the types it runs on and its declaration. container.cpp has
// the public Container and the few helpers above Core's first section; container_<part>.cpp has the bodies of
// Core's methods by its sections (each section's line below names its file). Only these files include it.
#pragma once

#include "fw/container.hpp"
#include <limits>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include "fw/bt_msgs.hpp"
#include "fw/data_file.hpp"
#include "fw/driver.hpp"
#include "fw/literal.hpp"
#include "fw/params.hpp"
#include "fw/plugin.hpp"
#include "fw/priority.hpp"
#include "fw/registry.hpp"
#include "fw/resource.hpp"
#include "fw/tiled_map.hpp"
#include "fw/tree_file.hpp"
#include "bt_exec.hpp"
#include "file_watch.hpp"
#include "model.hpp"
#include "recording.hpp"
#include "sha256.hpp"
#include "stats.hpp"
#include "sync_match.hpp"
#include "sim_bridge.hpp"
#include "tap_ring.hpp"
#include "threads.hpp"
#include "tree_eos.hpp"
#include "wake.hpp"

namespace fw {
namespace detail {
struct FileAccess {
    static void set(File& f, std::string path, std::string uri) {
        f.path_ = std::move(path);
        f.uri_ = std::move(uri);
    }
};
}  // namespace detail

// The runtime's own types. They were in an anonymous namespace while container.cpp was one file; a named one keeps
// a single definition for all of container_*.cpp, and the using-directive keeps the lookup that namespace gave.
namespace internal::rt {

using Steady = std::chrono::steady_clock;
using SteadyTime = Steady::time_point;

inline std::int64_t ns(Steady::duration d) { return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(); }

inline std::string ms_text(double nanoseconds) {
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
    // init runs first on each worker (the box priority, §5). stand_ins: a worker that has to wait for something
    // another task holds gets a stand-in (below); not for a pool whose tasks must stay on one thread.
    // name: the threads' name, "<name>-<i>" (set_thread_name; the benchmarks tell the framework's threads apart by it)
    void start(std::size_t n, std::function<void()> init = {}, bool stand_ins = false, std::string name = "fw:worker") {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        init_ = init;
        stand_ins_allowed_ = stand_ins;
        name_ = name;
        for (std::size_t i = 0; i < std::max<std::size_t>(n, 1); ++i)
            threads_.emplace_back([this, init, tn = name + "-" + std::to_string(threads_.size())] {
                internal::set_thread_name(tn);
                if (init) init();
                loop();
            });
    }
    bool waiting() {
        std::lock_guard<std::mutex> lk(mu_);
        return !tasks_.empty();
    }
    // A worker of a pool is about to sleep until another task gives something up (a resource, §4.4). That task
    // may be waiting in this pool, and with every worker asleep like this it would never run: for as long as the
    // returned object lives, another thread takes the worker's place. Null when the caller is not such a worker.
    struct StandIn {
        WorkerPool& pool;
        // Shared with the stand-in's thread, which never holds this object: its destructor takes the pool's lock,
        // and the thread looks at the flag with that lock held
        std::shared_ptr<std::atomic<bool>> over = std::make_shared<std::atomic<bool>>(false);
        explicit StandIn(WorkerPool& p) : pool(p) {}
        ~StandIn() {
            std::lock_guard<std::mutex> lk(pool.mu_);  // with the lock: the stand-in is waiting or has not looked yet
            *over = true;
            pool.cv_.notify_all();
        }
    };
    static std::shared_ptr<StandIn> stand_in() {
        WorkerPool* p = current();
        if (!p) return nullptr;
        auto s = std::make_shared<StandIn>(*p);
        std::lock_guard<std::mutex> lk(p->mu_);
        if (!p->stand_ins_allowed_ || p->stop_) return nullptr;
        p->reap_stand_ins();
        auto gone = std::make_shared<std::atomic<bool>>(false);
        ++p->stand_ins_started_;  // before its thread exists
        p->stand_in_threads_.emplace_back(std::thread([p, over = s->over, gone, init = p->init_, tn = p->name_ + "-si"] {
            internal::set_thread_name(tn);
            if (init) init();
            p->loop([&] { return over->load(); });
            *gone = true;  // joined later (reap_stand_ins): the thread is not gone yet
        }), gone);
        return s;
    }
    // The process's threads as count() reads them, without the stand-ins: those are the framework's own, not a
    // block's (the thread budget check, §4.3). A stand-in may start or end while count() reads, so every one alive
    // at any moment of the reading is left out: those started by its end, less those joined before its start. One is
    // started before its thread exists and joined after its thread ended (join() returns once the kernel marked it
    // exiting, and process_threads() skips such a thread), so a stand-in count() saw is always left out; one it did
    // not see may be left out too, which only counts fewer.
    std::int64_t without_stand_ins(const std::function<std::int64_t()>& count) {
        std::uint64_t joined = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            reap_stand_ins();  // those over: joined, so not left out again
            joined = stand_ins_joined_;
        }
        const std::int64_t threads = count();
        std::lock_guard<std::mutex> lk(mu_);
        return threads - static_cast<std::int64_t>(stand_ins_started_ - joined);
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
        decltype(stand_in_threads_) leaving;
        {
            std::lock_guard<std::mutex> lk(mu_);  // not held while joining: a stand-in still waiting needs it to leave
            leaving.swap(stand_in_threads_);
        }
        for (auto& t : leaving) t.first.join();
        std::lock_guard<std::mutex> lk(mu_);
        stand_ins_joined_ += leaving.size();  // stopped: no new ones
    }
    void detach() {
        for (auto& t : threads_) t.detach();
        threads_.clear();
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& t : stand_in_threads_) t.first.detach();
        stand_in_threads_.clear();
        stand_ins_joined_ = stand_ins_started_;  // no longer this pool's to count
    }

private:
    // Joins the stand-ins that are over, with mu_ held (a leaving stand-in no longer takes it)
    void reap_stand_ins() {
        for (auto it = stand_in_threads_.begin(); it != stand_in_threads_.end();)
            if (it->second->load()) {
                it->first.join();
                it = stand_in_threads_.erase(it);
                ++stand_ins_joined_;
            } else {
                ++it;
            }
    }
    static WorkerPool*& current() {
        thread_local WorkerPool* p = nullptr;
        return p;
    }
    // over: a stand-in leaves once the worker it stands in for is back (after the task it is running)
    void loop(const std::function<bool()>& over = {}) {
        current() = this;
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return stop_ || !tasks_.empty() || (over && over()); });
                if (over && over()) return;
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
    std::string name_ = "fw:worker";
    std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> stand_in_threads_;
    std::function<void()> init_;
    bool stand_ins_allowed_ = false;
    std::uint64_t stand_ins_started_ = 0, stand_ins_joined_ = 0;  // stand-in threads so far; with mu_
    bool stop_ = false;
};

// fw::parallel_for (§4.3): set on every thread while it runs a parallel body (nested calls run sequentially)
inline thread_local bool in_parallel = false;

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
    std::int64_t arrived_ros = 0;  // sync ports with SYNC_TIMEOUT: arrival on the ROS clock
};

// A group taken out of the sync ports (§4.3), waiting to run. It.msg stays empty; msgs has one per sync port,
// empty where an incomplete group has nothing.
struct SyncGroup {
    Item it;
    std::vector<AnyMsg> msgs;
    Time stamp;
};

struct InputRt {
    enum class Kind { data, reply, request };
    Kind kind = Kind::data;  // reply / request: the internal queues of a CALLS / SERVES port (§4.3)
    std::string name;
    Trigger trigger = Trigger::trigger;
    QueueSpec queue{1, QueuePolicy::drop_oldest};
    bool coalesce = false;  // COALESCE (§4.8)
    internal::Counter coalesced;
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
    // An actuator's WATCHDOG (§4.7), ROS clock, guarded by BlockRt::mu: armed by the first command since activate
    std::optional<std::int64_t> watchdog_ns;
    bool wd_armed = false;
    std::int64_t wd_last_ns = 0;
    // Sync ports (§4.3): their items wait here for a group and are never runnable themselves
    internal::Counter sync_unmatched;
    internal::Counter sync_out_of_order;
    std::optional<std::int64_t> sync_last;  // the last stamp taken in
    bool sync_warned = false;
};

// A block's group of sync ports (§4.3); guarded by BlockRt::mu
struct SyncRt {
    // Items lost before the first group ever formed: warned once per activation (§4.3)
    bool formed = false;
    bool lost_unformed = false;
    bool no_group_warned = false;
    std::vector<std::size_t> ports;
    std::size_t handler = 0;                     // ON_SYNC
    std::optional<std::size_t> timeout_handler;  // SYNC_TIMEOUT
    std::optional<std::int64_t> timeout_ns;
    std::optional<std::int64_t> slop_ns;
    bool exact = false;
    std::size_t depth = 1;       // of each queue below: the smallest depth of the sync ports
    std::deque<SyncGroup> ready;  // aligned, for ON_SYNC
    std::deque<SyncGroup> timed;  // incomplete, for SYNC_TIMEOUT
    internal::Counter groups;
    internal::Counter timeouts;
    internal::Counter ready_dropped;
    internal::Histogram span;
};

struct HandlerRt {
    const HandlerDesc* d = nullptr;
    bool tick_pending = false;
    std::uint64_t tick_seq = 0;
    Time tick_stamp;
    std::optional<SteadyTime> tick_runnable;
    std::int64_t next_tick_ns = 0;  // the next tick, ROS time (§4.3); 0 until the clock has a time
    std::int64_t period_ns = 0;     // PERIOD / ON_PERIOD on the box's timer; 0: no timer (in a group, a device, or none)
    internal::Counter calls;
    internal::Counter exceptions;
    internal::Counter coalesced;
    internal::Counter discarded_ticks;
    internal::Counter exec_total_ns;
    internal::MaxNs exec_max_ns;
};

struct ResourceRt;
struct BehaviorRt;

// A tapped output, or a tapped resource (§4.10)
struct TapRt {
    std::size_t index = 0;
    // A behavior block's trace, tree info or checkpoint tap (§6 M9 S1-4): a drop asks for a checkpoint
    BehaviorRt* bt = nullptr;
    bool bt_info = false;
    TapEndpoint ep;                  // flags below are the current ones
    mutable TapEndpoint sink_ep;     // ep with one item's destinations, as the sinks get it (tap thread only)
    mutable bool sink_ep_set = false;
    const WireCodec* codec = nullptr;
    std::atomic<bool> record{false}, publish{false};
    std::atomic<bool> stream{false};  // to fw_agent (§6 M9 L1)
    Container::StreamKind skind = Container::StreamKind::output;  // what streams it, by what name (set_stream)
    std::string sname;
    bool on() const {
        return record.load(std::memory_order_relaxed) || publish.load(std::memory_order_relaxed) ||
               stream.load(std::memory_order_relaxed);
    }
    internal::Counter queued, written, dropped, failed, stamp_invalid, bytes;
    std::atomic<bool> drop_logged{false}, fail_logged{false};
    // A resource tap: sampled every period_ns on the ROS clock (next_ns: the next sample, 0: start again); a sample
    // is skipped when the resource did not change since the last one (last_change, tap thread only)
    ResourceRt* res = nullptr;
    std::atomic<std::int64_t> period_ns{0}, next_ns{0};
    std::uint64_t last_change = ~std::uint64_t{0};
    internal::Counter sampled, unchanged;
    std::atomic<bool> resample{false};  // the next sample is taken even when unchanged (a new stream watcher)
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
    internal::Counter received, lost, not_active, type_mismatch, malformed, dropped, after_end;
};

// ROS boundary ports (§4.7 §4.12)
struct RosInRt {
    internal::Counter received, zero_stamp, not_active, malformed, qos_incompatible, dropped, old_epoch;
    std::atomic<bool> zero_logged{false};
    // The sim target after a reset (plan isaac-sim D6): the world's data from before it, still on its way, is dropped:
    // stamped at or after the time the box stopped, until the first message from before that time (the new epoch's)
    std::atomic<bool> stale_gate{false};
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

struct BlockRt;

// A shared resource of the box (§4.4): its value, and the lock the scheduler takes for handlers. The lock is a count
// with a FIFO wait list of blocks: a block takes it only when no one waits ahead of it (a reader also when only
// readers wait ahead), so neither readers nor writers starve.
struct ResourceRt {
    std::string name;
    TypeId type;
    BlockRt* node = nullptr;              // its block: the version port, its EOS
    std::vector<BlockRt*> writers;        // blocks writing it: it ends with them (§4.4)
    std::shared_ptr<void> value;
    std::mutex mu;                        // guards the fields below
    int readers = 0;
    bool writer = false;
    struct Waiter {
        BlockRt* b;
        bool write;
    };
    std::deque<Waiter> queue;
    std::uint64_t version = 0;
    // Every write (lifecycle callbacks too) and the trigger stamp of the last one (0 for a lifecycle callback): a
    // resource tap samples only what changed (§4.10)
    std::uint64_t changes = 0;
    Time change_stamp{};
    std::atomic<TapRt*> tap{nullptr};
    internal::Counter reads, writes;
    internal::Histogram wait, hold;       // waiting for the lock; holding it
    // COW types (§4.4): TileRefs end with each write. policy: versioned: `value` is the published version (read
    // under mu); readers pin it and never wait, a writer works on a copy that is published when it returns
    const CowOps* cow = nullptr;
    bool versioned = false;
    std::optional<std::uint64_t> max_retained;  // max_retained_tiles
    detail::TileAccount* account = nullptr;     // versioned: where its tiles are counted
    bool retained_over = false;                 // its warning fired (timer thread)
    // Files (§4.4, M4 S7): a fw::File (no lock: its users get the value directly), or a store: of a shared
    // resource. Opened at configure before the blocks, closed at cleanup after them.
    bool file = false;
    const ResourcePortDesc* port = nullptr;
    ResourceSpec spec;
    bool data_writer = false;  // a read_write user (a file)
    bool data_open = false;
    std::string data_path, data_copy;
    ~ResourceRt() {
        value.reset();
        if (account) detail::release(account);
    }
};

// A behavior block (§4.13 S4): its tree's executor, and what the box keeps for it
struct BehaviorRt {
    std::shared_ptr<const internal::TreePlan> plan;
    std::shared_ptr<const TreeSpec> tree;
    std::deque<HandlerDesc> extra;  // tick(wake:x) and tick(framework): handlers that are not in the descriptor
    std::size_t fw_h = 0;           // the framework tick's handler
    bool period = false;            // tick: period: the tree never ends (EOS)
    std::unique_ptr<internal::TreeHost> host;
    std::unique_ptr<internal::TreeExec> exec;  // null: its restart failed; changed only with set_exec
    // Guarded by BlockRt::mu
    std::vector<std::uint64_t> arrived, applied;  // per input: latest values that arrived / were written to keys
    std::int64_t deadline_ns = 0;  // its earliest timer, ROS time (0: none)
    bool clock_back = false;       // the ROS clock jumped back: its timers start over before the next tick
    bool ending = false;           // EOS: every trigger unit is done; no tick is claimed any more (§4.13)
    // Its EOS (§4.13 "After EOS"), guarded by Core::eos_mu: draining (no tick is claimed, the running ones finish),
    // halting (the tree was RUNNING: its halt is posted or running), closed (what a halt can send has ended; the
    // block ends once what it reads has). Ended is BlockRt::ended.
    enum class Eos : std::uint8_t { active, draining, halting, closed };
    Eos eos = Eos::active;
    std::vector<char> halt_out;    // per output: a halt can send it (tree_eos.hpp); fixed at build
    std::atomic<bool> overflow_warned{false}, bad_status_warned{false};  // per activation
    // Taps (§4.13): made at most once per configure (like OutputRt::tap); on while record or publish
    std::atomic<TapRt*> trace{nullptr}, info{nullptr};
    std::vector<std::atomic<TapRt*>> key_taps;  // per slot
    std::atomic<TapRt*> checkpoint{nullptr};    // with trace and info (§6 M9 C1)
    std::atomic<std::int64_t> checkpoint_ns{3'000'000'000};  // the checkpoint period, ROS clock (C4; default 3s)
    // Asked of the tree's thread (S1-3, S1-4, S1-7): the trace tap turned on, key taps turned on (key_resend per
    // slot), tapped trace data was dropped (resend_info: the tree info was)
    std::atomic<bool> want_tap_on{false}, want_keys{false}, resync{false}, resend_info{false};
    // Activated on simulated time before the first /clock: its tree info, checkpoint and keys wait for a time, so a
    // recording does not start the segment at log time 0 (§6 M9 C3)
    std::atomic<bool> want_activate{false};
    std::vector<std::atomic<bool>> key_resend;
    // The tree's thread only
    std::int64_t last_checkpoint_ns = 0;  // the stamp of the last checkpoint
    bool mute_keys = false;               // activate: its key writes are sent once afterwards (S1-7)
    // Per slot: a port using it, for key taps and the statistics' value text
    struct SlotPort {
        TypeId wire, view;
        const WireCodec* codec = nullptr;
        const WireCodec* view_codec = nullptr;
        const ParamsSchema* params = nullptr;
    };
    std::vector<SlotPort> slot_port;
    // The statistics' snapshot (§4.13 T2): stats() asks, the worker makes it at the end of the next tick, or at once
    // when the tree is idle (ask_snapshot)
    struct Snapshot {
        TreeStats stats;
        std::optional<Time> since;  // the root RUNNING since
    };
    std::atomic<bool> want_snapshot{false};
    std::mutex snap_mu;
    std::shared_ptr<const Snapshot> snapshot;
};

// An actuator (§4.7): a block with SAFE_STOP. Guarded by BlockRt::mu, except the counters
struct ActuatorRt {
    std::size_t safe_stop = 0;         // its SAFE_STOP handler
    bool stopped = false;              // SAFE_STOP is due or done since the last command it handled
    bool latched = false;              // an emergency stop: commands are not handled until the next activate
    std::optional<StopReason> pending; // SAFE_STOP to run; claimed before anything else
    // The latest stamp of a command it handled since activate: its stop values are never stamped before it, so what
    // it sends does not go back in time (in lockstep the ROS clock can be a step behind the data, issue
    // 2026-12-21-isaac-s7-last-command-unread)
    std::int64_t last_ns = std::numeric_limits<std::int64_t>::min();
    std::array<internal::Counter, kStopReasons> safe_stops;
    internal::Counter latched_commands, watchdog_trips;
};

// A device (§4.7): what it writes runs where it is sent, at once (device_write); its calls never overlap (BlockRt::running)
struct DeviceRt {
    bool drive = true;  // false: a replay or a job without actuate: true (fixed when built): it is never opened
    std::vector<std::vector<BlockRt*>> writers;  // per input: the actuators that write it
    internal::Counter writes, write_errors, reads, read_errors, suppressed;
};

// A control-loop group (§4.3 groups): its members run on its own thread, once per period: its devices read first
struct GroupRt {
    std::string name;
    std::int64_t period_ns = 0;
    double jitter_warn = 0.1;
    // A device that reads, outside a group: the same thread and loop, for it alone; no jitter is measured or warned
    // (that is what declaring a group asks for), and it is not in the statistics' groups
    bool implicit = false;
    BoxPriority priority;              // its rt_priority / cpu
    std::vector<BlockRt*> order;       // devices that read, then the others in the order of the group's trigger connections
    std::vector<BlockRt*> devices;     // its devices that read (and are opened)
    std::vector<BlockRt*> actuators;   // its actuators
    std::thread thread;
    std::mutex mu;                     // guards stop and wakes
    std::condition_variable cv;
    bool stop = false;
    std::uint64_t wakes = 0;           // a resource a member waits for, or the simulated clock, moved
    std::atomic<bool> ended{false};    // a device's read called ctx.eos(): no more cycles until the next activate
    std::atomic<bool> exited{true};    // its thread left its loop
    // Lockstep (Container::settled, next_due): every cycle due at or before seen_ns has run; the next is due at next_ns
    std::atomic<std::int64_t> seen_ns{std::numeric_limits<std::int64_t>::min()};
    std::atomic<std::int64_t> next_ns{0};
    ~GroupRt() {
        if (thread.joinable()) thread.detach();  // it did not stop within stop_timeout: the process must restart
    }
    // Statistics (since configure) and its warnings' last times (its thread only)
    internal::Counter cycles, overruns, late_starts, skipped, aborted;
    internal::Histogram start_delay, cycle_time;
    internal::MaxNs longest_gap;  // from one cycle's start to the next (ROS clock)
    SteadyTime late_warned{}, overrun_warned{};
    bool priority_warned = false;
    void wake() {
        {
            std::lock_guard<std::mutex> lk(mu);
            ++wakes;
        }
        cv.notify_all();
    }
};

struct BlockRt {
    std::size_t index = 0;
    GroupRt* group = nullptr;  // the group it runs in (§4.3 groups): only the group's thread runs its data
    std::size_t n_in = 0;  // data inputs; reply queues follow, then request queues
    std::unique_ptr<SyncRt> sync;  // it has sync ports
    bool retry_claim = false;  // claim_locked popped an expired request; pick again
    std::string name;
    const BlockDescriptor* desc = nullptr;
    std::unique_ptr<BlockInstance> inst;
    // A sim device bridge (sim_bridge.hpp): the world's data it keeps for its reads, shared by its instances
    std::shared_ptr<internal::SimDeviceState> sim_state;
    // Filesystem plugins (§4.8): the instance, its URI, file and fragment, and which outputs sent a value
    std::unique_ptr<PluginInstance> plugin;
    std::string uri, path, fragment;
    std::optional<ConfigOverrides> overrides;  // config:// of a sub-graph instance with its config pin connected
    std::string path_pattern;  // path as the graph wrote it: {box} and {start} are filled in at each configure
    std::vector<std::atomic<bool>> plugin_sent;
    std::mutex plugin_mu;  // its callbacks never overlap: lifecycle, ON_FILE_CHANGED, write handlers (§4.8)
    std::unique_ptr<WorkerPool> writer;  // a plugin with write ports: its writer thread (§4.8), configure to cleanup
    // An instance that runs handlers: an algorithm's, or a plugin with write ports (§4.8)
    bool has_handlers() const { return inst || (plugin && writer) || (bt && bt->exec); }
    std::unique_ptr<BehaviorRt> bt;  // a behavior block (§4.13)
    std::unique_ptr<ActuatorRt> actuator;  // an actuator (§4.7)
    std::unique_ptr<DeviceRt> dev;    // a device (§4.7)
    internal::Counter bytes_written;     // ... its statistics: bytes it reported, time per write, most items waiting
    internal::Histogram write_time;
    std::size_t max_queued = 0;          // guarded by mu
    // Shared resources (§4.4): a resource node owns its resource; a block has one per resource port. Guarded by mu:
    // the resource it waits for (in that resource's queue), since when
    std::unique_ptr<ResourceRt> resource;
    std::vector<ResourceRt*> res;
    ResourceRt* waiting_on = nullptr;
    SteadyTime wait_since;
    bool lock_wait = false;  // the last claim stopped at a busy resource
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
    // Whether one of its handlers finishing may move EOS on (review E9): a block whose trigger inputs all still
    // have a running upstream cannot be done, so its handlers finishing skip the box-wide evaluation. eos_always
    // (fixed at build): calls, serves, resources, sync, a behavior tree, no data handler, not an algorithm.
    // eos_touched (set under eos_mu, read without it): an input of it ended, or has no upstream.
    bool eos_always = false;
    std::atomic<bool> eos_touched{false};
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
    bool halt_tree = false;   // a behavior block's halt when the box stops (§4.13)
    bool tree_eos_halt = false;  // a behavior block's halt at EOS (§4.13 "After EOS"): its halted outputs end after it
    bool snapshot_tree = false;  // only a behavior block's statistics snapshot, no tick (§4.13 T2)
    std::optional<StopReason> stop;  // an actuator's SAFE_STOP (§4.7), and why
    bool sample_eos = false;         // a device's read called ctx.eos() (§4.7), set by execute
    bool ok = true;           // set by execute
    std::string error;
    std::optional<std::size_t> port;
    AnyMsg trig;
    std::vector<AnyMsg> group;  // a sync group: one per sync port, empty where it has nothing
    std::vector<std::optional<AnyMsg>> latest;
    Time stamp;
    // Resources taken for it (§4.4): one pointer per resource port (null: not used, or NONBLOCKING not taken), the
    // locks with their mode (versioned: the pinned version, or the writer's copy), and when they were taken
    struct ResLock {
        ResourceRt* r;
        bool write;
        std::shared_ptr<void> obj;
        bool per_leaf = false;  // a behavior block's versioned write: its leaves publish (§4.13), not the release
    };
    std::vector<void*> res;
    std::vector<ResLock> locks;
    SteadyTime locked_at;
};

}  // namespace internal::rt
using namespace internal::rt;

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

struct Container::Core : detail::CallSink, std::enable_shared_from_this<Container::Core> {
    GraphSpec g;
    std::shared_ptr<Clock> clock;
    LogSink log;
    std::string box_name;  // the box this container runs
    LoadReport box_report; // choosing the box failed: reported by validate / configure
    std::unique_ptr<internal::FileWatcher> watcher;  // hot reload (§4.8): from configure to cleanup
    BoxSpec box;           // its settings
    std::function<std::size_t(std::size_t, const AnyMsg&)> egress;
    std::function<bool()> before_start;
    std::function<void(std::size_t, const AnyMsg&)> ros_egress;
    std::function<std::function<void()>(std::size_t, const AnyMsg&, RosCallDone)> ros_call;
    std::function<void(std::size_t, const TapEndpoint&, const AnyMsg&, const std::uint8_t*, std::size_t)> tap_sink;
    std::function<bool()> tap_tick;
    std::mutex stream_mu;  // held while stream_sink runs
    std::function<void(const Container::StreamItem&)> stream_sink;

    // Taps (§4.10): entries live from configure to cleanup (pointers stay valid); one tap thread per box
    std::mutex tap_mu;
    std::vector<std::unique_ptr<TapRt>> taps;
    struct TapItem {
        TapRt* tap = nullptr;
        AnyMsg msg;
        bool record = false, publish = false, stream = false;
    };
    // The tap queue is lock-free for senders (§4.10): a worker never waits for the tap thread, whatever its
    // priority. tq_mu and the condition variables are only for the tap thread and for waiting on it.
    internal::TapRing<TapItem> tq;
    std::atomic<std::size_t> tq_pending{0};      // queued or being written: unfinished work (§4.3 idle)
    std::atomic<std::uint64_t> tq_discard{0};    // items queued before this position are dropped (deactivate)
    std::mutex tq_mu;
    internal::Wake tq_wake;           // items, stop: senders wake the tap thread without a lock (wake.hpp)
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
    // The sim target: the ROS time when the box last deactivated (a reset stops it there); -1: not yet (D6). Set by
    // world_started_over: the next activate drops the world's data from before
    std::atomic<std::int64_t> stopped_at_ns{-1};
    std::atomic<bool> started_over{false};
    std::shared_ptr<std::vector<RosOutRt>> rosout = std::make_shared<std::vector<RosOutRt>>();
    std::vector<std::unique_ptr<BlockRt>> blocks;
    std::vector<std::unique_ptr<GroupRt>> groups;  // control-loop groups of this box (§4.3 groups), with the blocks
    // Changed under lifecycle_mu; atomic so that state_now() can read it while a transition runs
    std::atomic<LifecycleState> state{LifecycleState::unconfigured};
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
    std::mutex stopper_mu;             // stopper and closing: a worker sets them (request_stop) as shutdown joins
    bool closing = false;              // shutdown is under way: it deactivates itself, no stopper starts
    std::mutex driver_restart_mu;
    // PERIOD on the ROS clock (§4.3), timer thread only
    std::int64_t last_ros_ns = 0;
    // Lockstep (Container::settled, next_due): the ROS time the timer last looked at the PERIOD ticks, after posting
    // every one due then; and when the next tick or tree deadline is due (0: none)
    std::atomic<std::int64_t> ticks_seen_ns{std::numeric_limits<std::int64_t>::min()};
    std::atomic<std::int64_t> ticks_next_ns{0};
    // Lockstep (Container::wait_for_change): its waiter looks again once something it may read changed. changed()
    // never blocks (wake.hpp), so a worker of any priority calls it (§5)
    internal::Wake change_wake;
    void changed() { change_wake.notify(); }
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
    // Cross-box output ends noted (eos_mu) but not yet handed to remote_output_ended (outside it). eos_done waits for
    // them: a process that stops once every block ended would otherwise close before the last Flow is sent (§4.3)
    std::atomic<int> remote_ends_pending{0};
    // FW_EOS_CHECK (tests): wherever an evaluation is skipped, and whenever the box turns idle, evaluating the whole
    // box must find nothing to do; if it does, something changed without an evaluation after it, and the process
    // aborts naming the blocks. eos_flux counts the threads between a change and the evaluation that follows it: a
    // check that overlaps one cannot tell and does not count. Set to a path, the counts are appended there at exit.
    const bool eos_check = std::getenv("FW_EOS_CHECK") != nullptr;
    std::atomic<int> eos_flux{0};
    std::atomic<std::uint64_t> eos_flux_seq{0};
    struct EosFlux {
        Core& c;
        bool on;
        explicit EosFlux(Core& core) : c(core), on(core.eos_check) {
            if (!on) return;
            c.eos_flux_seq.fetch_add(1);
            c.eos_flux.fetch_add(1);
        }
        void end() {
            if (on) c.eos_flux.fetch_sub(1);
            on = false;
        }
        ~EosFlux() { end(); }
        EosFlux(const EosFlux&) = delete;
        EosFlux& operator=(const EosFlux&) = delete;
    };
    struct EosCheckStats {
        std::atomic<std::uint64_t> checked{0}, skipped{0};
        static void append(const std::string& line) {
            const char* path = std::getenv("FW_EOS_CHECK");
            if (!path || !std::strchr(path, '/')) return;
            if (std::FILE* f = std::fopen(path, "a")) {
                std::fputs(line.c_str(), f);
                std::fclose(f);
            }
        }
        ~EosCheckStats() {
            if (checked.load() || skipped.load())
                append("checked " + std::to_string(checked.load()) + " skipped " + std::to_string(skipped.load()) + "\n");
        }
    };
    static EosCheckStats& eos_check_stats();
    std::vector<char> remote_ended;            // per model.remote_in
    // Per model.remote_in: whether it ended, for what is pushed to it (§4.3). A message that comes after the end
    // (it did not arrive within eos_timeout) would reach handlers that are done, whose outputs may have ended: it is
    // turned away. push_remote checks and delivers under mu; remote_input_ended closes it under mu before EOS moves
    // on, so a message is either in a queue before the end is evaluated or turned away. Pushes to one input come one
    // at a time (its ingress lane), so mu is not contended but by the end. Rebuilt with the blocks (ingress_mu and
    // blocks_mu exclusive); reopened at activate, before sources_on (no push reads it then). Never under eos_mu.
    struct RemoteGate {
        std::mutex mu;
        bool closed = false;            // guarded by mu
        std::atomic<bool> said{false};  // the first message after the end was said (once per round)
    };
    std::vector<RemoteGate> remote_gates;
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

    void emit(Severity s, const std::string& msg) const;
    bool about_this_box(const Where& w) const;
    void warn_remote_loss(std::size_t remote_in) const;

    // ---- scheduling (§4.3) ---- container_schedule.cpp
    static bool ready(const BlockRt& b, std::size_t h);
    static std::vector<std::int64_t> busy_now(const BlockRt& b, SteadyTime now);
    static void mark_runnable(BlockRt& b, std::size_t h, SteadyTime now);
    static void purge_expired(InputRt& in);
    std::optional<Work> claim(BlockRt& b);
    static bool emergency_queued(const BlockRt& b);
    static GroupRt*& current_group();
    std::optional<Work> claim_inner(BlockRt& b);

    // ---- shared resources (§4.4) ---- container_schedule.cpp
    std::mutex wake_mu;
    std::vector<ResourceRt*> to_wake;  // resources whose waiters try again (drain_wakes, without block locks)

    void wake_later(ResourceRt* r);
    void drain_wakes();
    void leave_queue(BlockRt& b);
    bool take_resources(BlockRt& b, std::size_t h, Work& w);
    void release_resources(Work& w, bool versions = true);
    void take_resources_waiting(BlockRt& b, std::size_t h, Work& w);
    std::optional<Work> claim_locked(BlockRt& b);
    std::optional<Work> claim_safe_stop(BlockRt& b);
    static bool want_safe_stop(BlockRt& b, StopReason why);
    void post_safe_stop(BlockRt& b, StopReason why);
    void safe_stop_now(BlockRt& b, StopReason why);
    static Time stop_stamp(const BlockRt& b, Time now);  // b.mu held
    void device_write(BlockRt& t, std::size_t port, const AnyMsg& msg);
    void wake_group_of(BlockRt& t);
    void safe_stop_done(BlockRt& b, StopReason why, bool ok, const std::string& error);
    void finished_one();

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
                throw std::logic_error("fw: ctx.call inside fw::parallel_for; make the call from the handler itself");
            const auto& cs = b_.desc->calls;
            std::size_t k = 0;
            while (k < cs.size() && cs[k].name != port) ++k;
            if (k == cs.size())
                throw std::invalid_argument("fw: block '" + b_.name + "' has no CALLS port '" + std::string(port) + "'");
            const auto& allowed = b_.h[h_].d->calls;
            if (std::find(allowed.begin(), allowed.end(), k) == allowed.end())
                throw std::logic_error("fw: handler '" + b_.h[h_].d->name + "' calls '" + std::string(port) +
                                       "' without listing it in its USES");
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

    bool call(BlockRt& b, std::size_t h, Invocation& inv, InvCtx& ctx, std::string* error = nullptr);
    std::vector<std::optional<AnyMsg>> execute(Work& w);

    // ---- behavior blocks (§4.13 S4) ---- container_trees.cpp
    // What a tree's executor asks of the box. Set up for one tick, halt or lifecycle pass at a time (the block is
    // not reentrant), on the thread running it.
    class TreeHostImpl final : public internal::TreeHost {
    public:
        TreeHostImpl(Core& c, BlockRt& b) : c_(c), b_(b) {}

        void begin(Work& w, InvCtx& ctx, Time stamp, bool lifecycle) {
            w_ = &w;
            ctx_ = &ctx;
            stamp_ = stamp;
            lifecycle_ = lifecycle;
            cur_.assign(b_.res.size(), nullptr);
            open_.assign(b_.res.size(), nullptr);
            for (std::size_t k = 0; k < b_.res.size(); ++k) {
                ResourceRt* r = b_.res[k];
                if (!r || !r->versioned) continue;
                for (const auto& l : w.locks)  // the version pinned for this tick: read, or the writer's latest
                    if (l.r == r) {
                        if (!l.write) {
                            cur_[k] = l.obj;
                        } else {
                            std::lock_guard<std::mutex> lk(r->mu);
                            cur_[k] = r->value;
                        }
                    }
            }
        }
        void end() {
            cur_.clear();
            open_.clear();
            w_ = nullptr;
            ctx_ = nullptr;
        }

        Time now() override { return c_.clock->now(); }
        void emit(std::size_t j, const AnyMsg& m) override {  // a leaf returned: sent now (§4.13)
            c_.check_not_ended(b_, j);
            c_.record_output(b_, j, m);
            c_.send_remote(b_, j, m);
            c_.deliver_and_post(b_.targets[j], m);
        }
        void status(bt::Status result, std::uint64_t tick_seq, std::uint64_t root_ticks) override {
            auto s = std::make_shared<BtStatus>(BtStatus{result, tick_seq, root_ticks});
            emit(b_.desc->outputs.size() - 1, AnyMsg{type_id<BtStatus>(), stamp_, nullptr, std::move(s)});
        }
        void* resource(std::size_t k, bool write) override {
            ResourceRt* r = k < b_.res.size() ? b_.res[k] : nullptr;
            if (!r || !w_) return nullptr;
            if (r->file) return r->value.get();
            if (!r->versioned) return k < w_->res.size() ? w_->res[k] : nullptr;
            if (!write) return cur_[k].get();
            if (!open_[k]) open_[k] = r->cow->copy(cur_[k].get());  // this leaf's copy (§4.13)
            return open_[k].get();
        }
        Context* context() override { return ctx_; }
        bool tracing() override {
            const TapRt* t = b_.bt->trace.load(std::memory_order_acquire);
            return t && t->on();
        }
        void leaf_error(std::size_t n, LeafError kind, const std::string& what) override {
            const std::string msg = "leaf '" + b_.bt->plan->nodes[n].path + "' (" + b_.bt->plan->nodes[n].type + ") " + what;
            switch (kind) {
                case LeafError::exception:
                    c_.emit(Severity::error, "block '" + b_.name + "' " + msg);
                    if (w_ && w_->h < b_.h.size()) b_.h[w_->h].exceptions.add();
                    c_.note_failure(b_, msg);
                    break;
                case LeafError::bad_status:
                    if (!b_.bt->bad_status_warned.exchange(true))
                        c_.emit(Severity::warning, "block '" + b_.name + "' " + msg +
                                                       " (further ones are counted, not logged, until the next activate)");
                    break;
                case LeafError::lifecycle:
                    c_.emit(Severity::error, "block '" + b_.name + "' " + msg);
                    c_.set_health(b_, HealthSource::lifecycle, Health::error, msg);
                    break;
            }
        }
        // A versioned writer's copy is published when its leaf returns; the rest of the tick sees it (§4.13)
        void leaf_done(std::size_t, bool ok) override {
            for (std::size_t k = 0; k < open_.size(); ++k) {
                if (!open_[k]) continue;
                ResourceRt* r = b_.res[k];
                auto copy = std::move(open_[k]);
                r->cow->freeze(copy.get());
                if (!ok) continue;  // dropped: a leaf that threw publishes nothing
                r->cow->bind(copy.get(), r->account);
                std::shared_ptr<void> old;
                std::uint64_t v = 0;
                {
                    std::lock_guard<std::mutex> lk(r->mu);
                    old = std::move(r->value);
                    r->value = copy;
                    ++r->changes;
                    r->change_stamp = lifecycle_ ? Time{0} : stamp_;
                    if (!lifecycle_) v = ++r->version;
                }
                cur_[k] = std::move(copy);
                old.reset();
                if (v && r->node && c_.dispatch)  // lifecycle writes send no version (§4.4)
                    c_.emit_source(*r->node, 0, AnyMsg{type_id<ResourceVersion>(), stamp_, nullptr,
                                                       std::make_shared<ResourceVersion>(ResourceVersion{v})});
            }
        }
        void key_written(std::size_t slot, const AnyMsg& v) override {
            if (!v || slot >= b_.bt->key_taps.size() || b_.bt->mute_keys) return;
            if (TapRt* t = b_.bt->key_taps[slot].load(std::memory_order_acquire)) {
                AnyMsg m = v;
                m.stamp = stamp_;  // when it became the key's value: the tick's stamp (§6 M9 S1-8)
                c_.tap(*t, m);
            }
        }

    private:
        Core& c_;
        BlockRt& b_;
        Work* w_ = nullptr;
        InvCtx* ctx_ = nullptr;
        Time stamp_;
        bool lifecycle_ = false;
        std::vector<std::shared_ptr<void>> cur_, open_;
    };

    void note_failure(BlockRt& b, const std::string& what);
    void request_framework(BlockRt& b);
    void tree_run(Work& w);
    void ask_snapshot(BlockRt& b);
    void ask_tree(BlockRt& b);
    void tree_snapshot(BlockRt& b);
    void send_tree_info(BlockRt& b, Time stamp);
    static bool tap_on(const TapRt* t);
    void send_checkpoint(BlockRt& b, BtCheckpoint::Reason reason, Time stamp);
    void send_keys(BlockRt& b, Time stamp, bool all);
    void tree_taps(BlockRt& b, Time stamp, bool ticked);
    bool tree_lifecycle(BlockRt& b, HandlerKind kind, std::string* why);
    bool halt_running_trees();

    // ---- call connections (§4.3) ---- container_calls.cpp
    void complete(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response, std::string error) override;
    void deliver_reply(BlockRt& b, std::size_t k, detail::ReplyAny reply);
    void send_call(BlockRt& b, std::size_t k, AnyMsg request, RosCallDone external = {});
    void forward_call(BlockRt& p, const std::shared_ptr<detail::CallRecord>& r);
    void finish_call(const std::shared_ptr<detail::CallRecord>& r, CallStatus s, AnyMsg response, std::string error);
    void expire_calls(SteadyTime now);
    void set_health(BlockRt& b, HealthSource src, Health h, std::string message);

    // ---- EOS (§4.3) ---- container_eos.cpp
    // What an evaluation found, done once eos_mu is released
    struct EosNotes {
        std::vector<std::size_t> remote_outs;                       // cross-box outputs that ended
        std::vector<Work> posts;                                    // ON_EOS executions
        std::vector<std::shared_ptr<detail::CallRecord>> abandon;   // blocked requests of ending blocks
        std::vector<std::pair<BlockRt*, std::string>> errors;       // ON_EOS not called
        std::vector<std::pair<BlockRt*, std::uint64_t>> discarded;  // blocked items dropped by ending blocks
        std::vector<std::pair<BlockRt*, std::uint64_t>> unrun;      // items of ending blocks that have no instance
        std::vector<BlockRt*> kicks;                                // sync groups that EOS made ready
        bool done = false;                                          // every block ended
    };

    static bool is_unit(const HandlerDesc& h);
    bool trigger_sources_ended();
    void end_output(BlockRt& b, std::size_t j, EosNotes& n);
    void mark_upstream_ended(InputRt& in);
    void end_block(BlockRt& b, EosNotes& n);
    bool never_ends_quietly(const BlockRt& b) const;
    void eos_dispatch(EosNotes& n);
    bool latest_never_comes(const BlockRt& b, std::size_t h, bool global) const;
    bool blocked_resolvable(const BlockRt& b, bool global) const;
    static void take_blocked_requests(BlockRt& b, std::vector<std::shared_ptr<detail::CallRecord>>& abandon);
    static std::uint64_t discard_blocked(BlockRt& b);
    void begin_finish(BlockRt& b, EosNotes& n);
    void eos_block_done(BlockRt& b, bool ok, const std::string& error);
    void begin_tree_halt(BlockRt& b, EosNotes& n);
    void tree_halt_done(BlockRt& b);
    bool eval_block(BlockRt& b, bool global, EosNotes& n);
    void eos_eval(bool global = false);
    void eos_eval_at(std::initializer_list<BlockRt*> at);
    void eval_all(bool global, EosNotes& n, std::vector<std::string>* moved = nullptr);
    void check_not_ended(const BlockRt& b, std::size_t j);
    void eos_check_now(const char* where, const BlockRt* at, int own);
    void post_eos_quiescent();
    void driver_ended(BlockRt& b);
    void build_eos();
    bool eos_may_move(const BlockRt& b) const;
    void eos_reset();

    // ---- on_error (§5) ---- container_errors.cpp
    void on_block_error(BlockRt& b);
    void request_stop(const std::string& why);
    bool restart_allowed(BlockRt& b, SteadyTime now);
    void schedule_restart(BlockRt& b);
    void kick_timer();
    // Simulated time (lockstep, lossless replay): whether the timer and every running group have looked at the
    // clock at t or later, and not past the clock now (a look past now was before the clock went back)
    bool seen_time(std::int64_t t);
    void wake_clock();  // the timer and the groups look at the clock again (Container::clock_changed)
    void process_restarts(SteadyTime now);
    std::optional<SteadyTime> next_restart_event();
    void post_restart(BlockRt& b);
    bool lifecycle_one(BlockRt& b, HandlerKind kind, std::string* why);
    void set_exec(BlockRt& b, std::unique_ptr<internal::TreeExec> e);
    void restart_instance(BlockRt& b);
    void drop_orphaned_replies(BlockRt& b);
    void restart_driver(BlockRt& b);

    // ---- automatic health (§5) ---- container_errors.cpp
    void note_exception(BlockRt& b, std::size_t h, const std::string& what);
    void check_exceptions();
    std::optional<SteadyTime> check_inputs();
    std::optional<SteadyTime> check_watchdogs();

    // ---- sync groups (§4.3) ---- container_sync.cpp
    void push_group(BlockRt& b, std::deque<SyncGroup>& q, std::size_t h, std::vector<AnyMsg> msgs, Time stamp, SteadyTime now);
    void emit_sync_group(BlockRt& b, SteadyTime now);
    void sync_match(BlockRt& b, std::optional<std::int64_t> arrived, bool final);
    void take_anchor_group(BlockRt& b, SteadyTime now);
    static bool sync_has_items(const BlockRt& b);
    static bool sync_runnable(const BlockRt& b);
    bool sync_flush(BlockRt& b);
    bool sync_after_eos(BlockRt& b);
    static void sync_reset(BlockRt& b);
    BlockRt* deliver_sync(BlockRt& t, std::size_t port, const AnyMsg& msg, SteadyTime now, std::unique_lock<std::mutex>& lk);
    std::optional<SteadyTime> check_sync_timeouts();
    BlockRt* deliver(const internal::PortRef& ref, const AnyMsg& msg);
    void write_dropped(BlockRt& t, std::size_t port, std::unique_lock<std::mutex>& lk);
    void post(Work w);
    void run(Work w);
    void send_remote(const BlockRt& b, std::size_t j, const AnyMsg& msg);
    void send_ros(const BlockRt& b, std::size_t i, const AnyMsg& msg);
    void emit_source(BlockRt& b, std::size_t j, const AnyMsg& msg);
    void record_output(BlockRt& b, std::size_t j, const AnyMsg& msg);
    void apply_box_priority(const std::string& thread);

    // ---- the tap recording's run information (§6 M9 D1, D2, D4, R4, S1-11), once per configure ---- container_taps.cpp
    static std::string yq(const std::string& v);
    template <class Ports>
    static void yaml_ports(std::ostringstream& o, const char* what, const Ports& ports);
    std::string manifest_fragment();
    static void tree_files(const TreeSpec& t, std::vector<const TreeSpec*>& out);
    std::shared_ptr<const TapRecording> make_recording(const std::string& session);

    // ---- taps (§4.10) ---- container_taps.cpp
    void tap(TapRt& t, const AnyMsg& msg);
    void finish_tap_item();
    void tap_loop();
    void sink(const TapRt& t, const TapItem& it, const AnyMsg& msg, const std::vector<std::uint8_t>& bytes);

    // The serialized message of the tap thread: one buffer for all of them. A large one (a map, a point cloud) is
    // given back afterwards, so the thread never keeps more than kTapBytesKept between messages.
    static constexpr std::size_t kTapBytesKept = 1 << 20;
    std::vector<std::uint8_t> tap_bytes;
    struct TapBytes {
        explicit TapBytes(std::vector<std::uint8_t>& b) : bytes(b) {}
        ~TapBytes() {
            if (bytes.capacity() > kTapBytesKept) std::vector<std::uint8_t>().swap(bytes);
        }
        std::vector<std::uint8_t>& bytes;
    };

    void write_tap(const TapItem& it);

    // ---- resource taps (§4.10) ---- container_taps.cpp
    void write_resource_tap(const TapItem& it);
    SteadyTime resource_read(ResourceRt& r);
    void resource_unread(ResourceRt& r, SteadyTime locked_at);
    void start_resource_tap(TapRt& t);
    std::optional<SteadyTime> process_resource_taps(SteadyTime now);
    static std::optional<SteadyTime> earliest(std::optional<SteadyTime> a, std::optional<SteadyTime> b);
    TapRt& resource_tap_of(BlockRt& node);
    bool wait_taps_until(SteadyTime deadline);
    void start_taps();
    void stop_taps();
    TapRt& tap_of(BlockRt& b, std::size_t j);
    void set_trace_taps(BlockRt& b, bool record, bool publish);
    std::array<TapRt*, 3> trace_taps_of(BlockRt& b);
    static std::optional<std::size_t> key_slot(const BlockRt& b, const std::string& ref);
    TapRt* key_tap_of(BlockRt& b, std::size_t slot);

    // ---- threads (§4.3) ---- container_threads.cpp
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
                  const std::function<void(std::size_t, std::size_t)>& chunk);
    void release_pools();

    // A versioned resource's tiles (§4.4): the current version's, and those only old versions or copies keep alive
    struct ResourceTiles {
        std::int64_t tiles = 0, bytes = 0, retained_tiles = 0, retained_bytes = 0;
    };
    ResourceTiles tiles_of(ResourceRt& r);
    void check_retained();
    void check_threads();
    void deliver_and_post(const std::vector<internal::PortRef>& refs, const AnyMsg& msg);
    bool wait_quiescent_until(SteadyTime deadline);

    // ---- timers and blocking detection ---- container_threads.cpp
    void timer_loop();
    std::optional<SteadyTime> process_ticks(SteadyTime now);
    void check_clock(SteadyTime now);
    void detect_blocking(SteadyTime now);
    void start_timer();
    void stop_timer();

    // ---- lifecycle callbacks ---- container_lifecycle.cpp
    bool open_files(const std::string& start);
    void close_files(bool clean);
    bool run_lifecycle(HandlerKind kind);
    bool configure_detection();
    void thread_baseline_now();

    // ---- drivers ---- container_lifecycle.cpp
    class DriverCtx final : public DriverContext {
    public:
        DriverCtx(std::shared_ptr<Core> core, BlockRt* b) : core_(std::move(core)), b_(b) {}
        bool ok() const override { return core_->sources_on.load(); }
        bool sleep_for(Duration d) override {
            std::unique_lock<std::mutex> lk(core_->stop_mu);
            core_->stop_cv.wait_for(lk, d, [this] { return !core_->sources_on.load(); });
            return ok();
        }
        bool sleep_period(Duration period) override {
            const SteadyTime now = Steady::now();
            if (!due_set_) due_ = now, due_set_ = true;
            due_ += period;
            if (due_ + period < now) due_ = now;  // more than a period late: from now, nothing is caught up
            // Not waited for when already due: a wait with a deadline in the past may still take a timer tick
            if (due_ > now) {
                std::unique_lock<std::mutex> lk(core_->stop_mu);
                core_->stop_cv.wait_until(lk, due_, [this] { return !core_->sources_on.load(); });
            }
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
            // lossless (§4.7): what is due by t (PERIOD, group cycles) runs before the data stamped t, as at a
            // lockstep step; otherwise a tick and the next message race, and two replays sample different states.
            // Only when this box's clock took t (it is the box's own /clock).
            // Woken when the timer or a group has looked (changed()); the only waiter in a replay's box, lockstep's
            // being for the sim target. 50 ms: a wake no one gave cannot hold it, and stopping is seen.
            if (!core_->replay_lossless || core_->clock->now().ns != t.ns) return;
            core_->wake_clock();
            while (ok() && !core_->seen_time(t.ns)) {
                core_->change_wake.wait([&] { return !ok() || core_->seen_time(t.ns); },
                                        Steady::now() + std::chrono::milliseconds(50));
                if (!core_->seen_time(t.ns)) core_->wake_clock();
            }
            wait_idle();
        }
        void set_lossless(bool on) override {
            core_->replay_lossless = on;
            if (!on) return;
            // lossless waits for this box only (§4.7): what goes to another box is sent as fast as this one is
            // done, and the other box's queues drop what it cannot take. Said here, since nothing else shows it.
            std::string outs;
            for (std::size_t j = 0; j < b_->remote.size(); ++j)
                if (b_->remote[j])
                    outs += std::string(outs.empty() ? "" : ", ") + "'" + b_->desc->outputs[j].name + "' (" +
                            core_->model.remote_out[*b_->remote[j]].topic + ")";
            if (!outs.empty())
                core_->emit(Severity::warning,
                            "driver '" + b_->name + "' replays lossless, but its output " + outs + " goes to another box: "
                            "lossless waits only for box '" + core_->box_name + "', so the other box may drop data (it says "
                            "how much when that input ends; see also its input statistics). For a replay that loses nothing, put the driver and the blocks "
                            "it feeds in one box");
        }

    protected:
        AnyMsg params_any() const override {  // its PARAMS port (§4.8)
            std::lock_guard<std::mutex> lk(b_->mu);
            return b_->in.empty() || !b_->in[0].latest ? AnyMsg{} : *b_->in[0].latest;
        }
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
        SteadyTime due_{};  // sleep_period: when the current period ends
        bool due_set_ = false;
    };

    // Filesystem plugins (§4.8): their callbacks get this context; they send from configure or their own threads
    class PluginCtx final : public PluginContext {
    public:
        PluginCtx(std::shared_ptr<Core> core, BlockRt* b) : core_(std::move(core)), b_(b) {}
        const std::string& uri() const override { return b_->uri; }
        const std::string& path() const override { return b_->path; }
        const std::string& fragment() const override { return b_->fragment; }
        const ConfigOverrides* overrides() const override { return b_->overrides ? &*b_->overrides : nullptr; }
        const BlockDescriptor& descriptor() const override { return *b_->desc; }
        const InputPortDesc& target() const override {
            for (const auto& tl : b_->targets)
                for (const auto& t : tl) return core_->blocks[t.block]->desc->inputs[t.port];
            throw std::logic_error("fw: plugin '" + b_->name + "' feeds no input");  // every instance comes from a connection
        }
        const std::string& root() const override { return core_->g.runtime_root.empty() ? core_->g.root : core_->g.runtime_root; }
        void report(Health h, std::string message) override {
            core_->set_health(*b_, HealthSource::report, h, std::move(message));
        }
        void warn(const std::string& message) override {
            core_->emit(Severity::warning, "plugin '" + b_->name + "': " + message);
        }
        void wrote(std::size_t bytes) override { b_->bytes_written.add(bytes); }
        Source source(std::size_t input) const override {
            for (const auto& e : core_->model.edges)
                if (e.to.block == b_->index && e.to.port == input) {
                    const BlockRt& from = *core_->blocks[e.from.block];
                    return {from.name + "." + from.desc->outputs[e.from.port].name, &from.desc->outputs[e.from.port]};
                }
            return {};
        }
        Time now() const override { return core_->clock->now(); }
        std::shared_ptr<PluginContext> keep() const override { return std::make_shared<PluginCtx>(core_, b_); }

    protected:
        AnyMsg params_any() const override {  // its PARAMS port (§4.8)
            std::lock_guard<std::mutex> lk(b_->mu);
            for (std::size_t i = 0; i < b_->desc->inputs.size() && i < b_->in.size(); ++i)
                if (b_->desc->inputs[i].name == "params" && b_->in[i].latest) return *b_->in[i].latest;
            return {};
        }
        void emit_any(std::size_t output, std::shared_ptr<const void> payload) override {
            if (output >= b_->desc->outputs.size()) throw std::out_of_range("fw: plugin '" + b_->name + "': no such output");
            b_->plugin_sent[output] = true;
            core_->emit_source(*b_, output, AnyMsg{b_->desc->outputs[output].type, core_->clock->now(), nullptr, std::move(payload)});
        }

    private:
        std::shared_ptr<Core> core_;
        BlockRt* b_;
    };

    bool run_plugins(HandlerKind kind);
    std::vector<std::string> watched_paths();
    std::mutex tap_record_mu;
    std::shared_ptr<const TapRecording> recording;  // this configure's (§6 M9 R2); null: not recording
    std::atomic<bool> recording_on{false};
    std::string start_text;       // this configure's {start} (YYYYmmdd-HHMMSS)
    std::mutex watch_mu;
    bool watch_live = false;              // configure is done: changes go to the plugins at once
    std::set<std::string> watch_early;    // changes seen before that
    void start_watching();
    void watch_event(const std::string& path);
    void watch_go_live();
    void stop_watching();
    void file_changed(const std::string& path);

    // ---- control-loop groups (§4.3 groups) ---- container_groups.cpp
    void build_groups();
    void start_groups();
    bool stop_groups_until(SteadyTime deadline);
    void group_warn(GroupRt& gr, SteadyTime& last, SteadyTime now, const std::string& what);
    void group_loop(GroupRt& gr);
    void run_cycle(GroupRt& gr, Time stamp);
    bool run_in_group(Work w, bool& ended);
    void start_drivers();
    void start_driver(BlockRt& block);
    bool join_drivers_until(SteadyTime deadline);

    // ---- building the runtime ---- container_build.cpp
    void build_tree(BlockRt& b, const GraphSpec::Block& spec);
    void build_actuator(BlockRt& b, const GraphSpec::Block* spec);
    void build_device(BlockRt& b, const GraphSpec::Block* spec);
    void build_device_writers();
    const GraphSpec::Group* in_group(const std::string& block) const;
    void build();
};

}  // namespace fw
