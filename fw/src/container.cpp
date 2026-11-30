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
    // init runs first on each worker (the box priority, §5). stand_ins: a worker that has to wait for something
    // another task holds gets a stand-in (below); not for a pool whose tasks must stay on one thread.
    void start(std::size_t n, std::function<void()> init = {}, bool stand_ins = false) {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        init_ = init;
        stand_ins_allowed_ = stand_ins;
        for (std::size_t i = 0; i < std::max<std::size_t>(n, 1); ++i)
            threads_.emplace_back([this, init] {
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
        for (auto it = p->stand_in_threads_.begin(); it != p->stand_in_threads_.end();)  // those that are over
            if (it->second->load()) {
                it->first.join();
                it = p->stand_in_threads_.erase(it);
            } else {
                ++it;
            }
        auto gone = std::make_shared<std::atomic<bool>>(false);
        ++p->stand_ins_;
        p->stand_in_threads_.emplace_back(std::thread([p, over = s->over, gone, init = p->init_] {
            if (init) init();
            p->loop([&] { return over->load(); });
            --p->stand_ins_;
            *gone = true;
        }), gone);
        return s;
    }
    // Stand-in threads running now: the framework's own, not a block's (the thread budget check, §4.3). One that is
    // leaving is no longer counted a moment before its thread is gone.
    std::int64_t stand_ins() const { return stand_ins_.load(); }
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
        for (auto& t : stand_in_threads_) t.first.join();
        stand_in_threads_.clear();
    }
    void detach() {
        for (auto& t : threads_) t.detach();
        threads_.clear();
        for (auto& t : stand_in_threads_) t.first.detach();
        stand_in_threads_.clear();
    }

private:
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
    std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> stand_in_threads_;
    std::function<void()> init_;
    bool stand_ins_allowed_ = false;
    std::atomic<std::int64_t> stand_ins_{0};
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
        case HealthSource::ticks: return "ticks";
        case HealthSource::actuator: return "actuator";
    }
    return "unknown";
}

const char* to_string(Link l) { return l == Link::shm ? "shm" : "ros"; }
const char* to_string(Profile p) { return p == Profile::prod ? "prod" : "dev"; }
const char* to_string(Target t) { return t == Target::sim ? "sim" : "real"; }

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
    std::mutex driver_restart_mu;
    // PERIOD on the ROS clock (§4.3), timer thread only
    std::int64_t last_ros_ns = 0;
    // Lockstep (Container::settled, next_due): the ROS time the timer last looked at the PERIOD ticks, after posting
    // every one due then; and when the next tick or tree deadline is due (0: none)
    std::atomic<std::int64_t> ticks_seen_ns{std::numeric_limits<std::int64_t>::min()};
    std::atomic<std::int64_t> ticks_next_ns{0};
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
    static EosCheckStats& eos_check_stats() {
        static EosCheckStats s;
        return s;
    }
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

    void emit(Severity s, const std::string& msg) const {
        if (log) {
            log(s, msg);
            return;
        }
        const char* tag = s == Severity::error ? "error" : s == Severity::warning ? "warn" : "info";
        std::cerr << "[fw:" << box_name << "] [" << tag << "] " << msg << "\n";
    }

    // Whether a check's finding names something of this box: a block of it (by itself, a port or an end of an edge),
    // the box, one of its resources, or a tree when the box runs one. What names nothing is about the graph as a whole.
    // When in doubt (a URI that is no block's name) it counts as this box's: a warning is rather said twice than not.
    bool about_this_box(const Where& w) const {
        auto block_here = [&](const std::string& name) {
            for (const auto& b : g.blocks)
                if (b.name == name) return internal::box_of(b) == box_name;
            return false;
        };
        auto here = [&](const std::string& ref) {
            if (block_here(ref) || box.resources.count(ref)) return true;
            const auto dot = ref.rfind('.');
            if (dot != std::string::npos && (block_here(ref.substr(0, dot)) || box.resources.count(ref.substr(0, dot)))) return true;
            const auto colon = ref.rfind(':');  // a plugin's port: map://site.bin:snapshot
            if (colon != std::string::npos && colon > 0 && ref[colon - 1] != ':' && block_here(ref.substr(0, colon))) return true;
            if (ref.find("://") == std::string::npos) return false;
            bool elsewhere = false;  // a URI: here unless it is only another box's plugin instance
            for (const auto& b : g.blocks) {
                if (b.name != ref && b.uri != ref) continue;
                if (internal::box_of(b) == box_name) return true;
                elsewhere = true;
            }
            return !elsewhere;
        };
        if (std::find(w.boxes.begin(), w.boxes.end(), box_name) != w.boxes.end()) return true;
        for (const auto& b : w.blocks)
            if (here(b)) return true;
        for (const auto& p : w.ports)
            if (here(p)) return true;
        for (const auto& [from, to] : w.edges)
            if (here(from) || here(to)) return true;
        for (const auto& res : w.resources)
            if (box.resources.count(res)) return true;
        if (!w.tree.empty() || !w.nodes.empty() || !w.keys.empty())
            for (const auto& b : g.blocks)
                if (b.tree && internal::box_of(b) == box_name) return true;
        return false;
    }

    // A cross-box input ended (EOS): what of it this box lost, said once, so a replay that lost data across boxes
    // says how much (§4.7 lossless covers the driver's own box only). The counts are final: nothing more comes on
    // that input, and an input has no other source (no fan-in). A latest input keeps only the newest: not loss.
    // Caller holds blocks_mu.
    void warn_remote_loss(std::size_t remote_in) const {
        if (remote_in >= model.remote_in.size() || model.remote_in[remote_in].latest) return;
        auto rin = std::atomic_load(&this->rin);
        std::uint64_t way = 0, away = 0, queues = 0, ingress = 0;
        if (remote_in < rin->size()) {
            const auto& r = (*rin)[remote_in];
            way = r.lost.get();
            away = r.not_active.get() + r.type_mismatch.get() + r.malformed.get();
            ingress = r.dropped.get();
        }
        std::string where;
        for (const auto& t : model.remote_in_targets[remote_in]) {
            const auto& tb = *blocks[t.block];
            if (t.port >= tb.in.size()) continue;
            const auto d = tb.in[t.port].dropped.get();
            if (d == 0) continue;
            queues += d;
            where += std::string(where.empty() ? "" : ", ") + tb.name + "." + tb.in[t.port].name + " " + std::to_string(d);
        }
        const auto total = way + away + ingress + queues;
        if (total == 0) return;
        std::string parts;
        auto part = [&parts](std::uint64_t n, const std::string& what) {
            if (n) parts += std::string(parts.empty() ? "" : "; ") + std::to_string(n) + " " + what;
        };
        part(way, "lost on the way (sequence gaps, or not arrived within eos_timeout)");
        part(away, "turned away (box not active, wrong type or malformed)");
        part(ingress, "dropped at the ROS boundary (waiting for a worker; more workers would take them)");
        part(queues, "dropped by full input queues (" + where + ")");
        emit(Severity::warning, "input " + model.remote_in[remote_in].topic + " ended; box '" + box_name + "' lost " +
                                    std::to_string(total) + " of its message(s) (received " +
                                    std::to_string(remote_in < rin->size() ? (*rin)[remote_in].received.get() : 0) +
                                    "): " + parts);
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
    // and they do not take room from live requests (§4.3). Caller holds b.mu.
    static void purge_expired(InputRt& in) {
        if (in.kind != InputRt::Kind::request) return;
        const auto n = in.items.size();
        in.items.erase(std::remove_if(in.items.begin(), in.items.end(),
                                      [](const Item& it) {
                                          return static_cast<const detail::RequestAny*>(it.msg.data.get())
                                                     ->record->state.load() == detail::CallRecord::State::done;
                                      }),
                       in.items.end());
        in.expired.add(n - in.items.size());
    }

    std::optional<Work> claim(BlockRt& b) {
        std::optional<Work> w;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            w = claim_inner(b);
        }
        drain_wakes();  // resources whose waiters may go on now (§4.4)
        return w;
    }

    // b.mu held: an actuator has data on an emergency port. In a group it is not kept for the next cycle: claim takes it
    // first, wherever it is claimed (§4.7)
    static bool emergency_queued(const BlockRt& b) {
        for (std::size_t i = 0; i < b.n_in; ++i)
            if (!b.in[i].items.empty() && b.in[i].handler >= 0 && b.h[static_cast<std::size_t>(b.in[i].handler)].d->emergency)
                return true;
        return false;
    }

    // The group whose thread this is (§4.3 groups), null elsewhere
    static GroupRt*& current_group() {
        static thread_local GroupRt* g = nullptr;
        return g;
    }

    // b.mu held
    std::optional<Work> claim_inner(BlockRt& b) {
        // A group's member runs on its group's thread only, in the cycle's order; it keeps its place in a resource's
        // queue (the group waits there). Its pending SAFE_STOP and its emergency data run wherever claimed (§4.7)
        if (b.group && current_group() != b.group && !(b.actuator && (b.actuator->pending || emergency_queued(b)))) return std::nullopt;
        // restart before has_handlers: a restart changes the instance without mu, while restart says so. An
        // actuator's SAFE_STOP does not wait for a restart's backoff: the old instance stops its hardware (§4.7)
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

    // ---- shared resources (§4.4) ----
    std::mutex wake_mu;
    std::vector<ResourceRt*> to_wake;  // resources whose waiters try again (drain_wakes, without block locks)

    void wake_later(ResourceRt* r) {
        std::lock_guard<std::mutex> lk(wake_mu);
        if (std::find(to_wake.begin(), to_wake.end(), r) == to_wake.end()) to_wake.push_back(r);
    }

    // Without block locks: the waiters of each resource to wake try again, in queue order
    void drain_wakes() {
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
                if (wb->group) {  // its group's thread waits for it, and claims it itself (§4.3 groups)
                    wb->group->wake();
                    continue;
                }
                if (auto w = claim(*wb)) post(std::move(*w));
            }
        }
        draining = false;
    }

    // b.mu held: b no longer waits for a resource
    void leave_queue(BlockRt& b) {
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
    bool take_resources(BlockRt& b, std::size_t h, Work& w) {
        const auto& ports = b.h[h].d->resources;
        w.res.assign(b.res.size(), nullptr);
        if (ports.empty()) return true;
        std::vector<ResourceRt*> rs;
        for (auto k : ports)
            if (b.res[k] && !b.res[k]->file && std::find(rs.begin(), rs.end(), b.res[k]) == rs.end()) rs.push_back(b.res[k]);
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
            if (r->versioned && !pd.write) continue;  // nor does a versioned read: it takes the published version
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
            if (r->file) {  // no lock (§4.4): one read_write user is a load-time check
                w.res[k] = r->value.get();
                continue;
            }
            const auto& pd = b.desc->resources[k];
            if (r->versioned && !pd.write) {  // pins the published version for the whole call (§4.4)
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
                // takes its own copy and publishes it when it returns (§4.13)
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

    // The handler returned (§4.4): its locks go (before its outputs leave), each write sends the resource's version
    // (`versions`: not for lifecycle callbacks, nor for work taken for nothing). A COW type's TileRefs end here; a
    // versioned writer's copy is published when the handler succeeded (w.ok), otherwise it is dropped.
    void release_resources(Work& w, bool versions = true) {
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
                emit_source(*r->node, 0, AnyMsg{type_id<ResourceVersion>(), w.stamp, nullptr, std::make_shared<ResourceVersion>(ResourceVersion{v})});
        drain_wakes();
    }

    // ON_EOS and a restart's lifecycle callbacks (outside the claim): wait for the resources in turn. A claim holds
    // its resources from the moment it is made, while its work may still wait for a worker: a worker that sleeps
    // here has a stand-in, or with every worker here (always, with one) that work would never run.
    void take_resources_waiting(BlockRt& b, std::size_t h, Work& w) {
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

    std::optional<Work> claim_locked(BlockRt& b) {
        b.retry_claim = false;
        for (auto& in : b.in) purge_expired(in);
        if (b.actuator && b.actuator->pending) return claim_safe_stop(b);  // before any command (§4.7)
        constexpr std::uint64_t none = ~std::uint64_t{0};
        std::uint64_t best = none;
        std::optional<std::size_t> best_port;
        constexpr std::size_t none_tick = ~std::size_t{0};
        std::size_t best_tick = none_tick;  // a plain index: GCC 11 cannot follow an optional through the branches below
        bool best_emergency = false;  // an actuator's emergency ports go before its commands (§4.7)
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
            if (b.bt && k == b.bt->fw_h && !sources_on) continue;  // no framework tick once the sources stop (§4.13)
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
        // Its resources first (§4.4): when one is busy, the work stays where it is and the block waits in that
        // resource's queue (the worker does other work)
        if (!take_resources(b, best_group ? group_h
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
                    s.busy_ns[k] = k == w.h ? 0 : s.busy_ns[k] - (k < g.it.busy_snapshot.size() ? g.it.busy_snapshot[k] : 0);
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
                // the box from being quiescent. A request still blocked in the queue is blocked data (§4.3).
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
            const std::size_t k = best_tick;  // best != none: neither a group nor a port, so a tick
            auto& hr = b.h[k];
            hr.tick_pending = false;
            hr.tick_runnable.reset();
            w.h = k;
            w.stamp = hr.tick_stamp;
        }
        if (b.bt) {  // any tick meets a pending framework tick (§4.13)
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

    // b.mu held: an actuator's pending SAFE_STOP (§4.7), with the resources it USES
    std::optional<Work> claim_safe_stop(BlockRt& b) {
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
        w.stamp = clock->now();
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

    // b.mu held: an actuator stops (§4.7). SAFE_STOP is called once each time it goes from driving to stopped; an
    // emergency stop is called unless it is latched already, and latches. False: nothing new to run.
    static bool want_safe_stop(BlockRt& b, StopReason why) {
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

    // b.mu not held, b not claimed by the caller: its SAFE_STOP runs as soon as the block is free (§4.7)
    void post_safe_stop(BlockRt& b, StopReason why) {
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (!want_safe_stop(b, why)) return;
        }
        if (auto w = claim(b)) post(std::move(*w));
    }

    // An actuator's SAFE_STOP now, on this thread, outside the scheduler: deactivate and a restart, which hold the
    // block (§4.7). A pending one runs with its own reason. Nothing when it stopped already. The stop values it emits
    // are written to its devices before this returns.
    void safe_stop_now(BlockRt& b, StopReason why) {
        std::optional<StopReason> r;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            auto& e = *b.actuator;
            if (!e.stopped || e.pending) r = e.pending ? *e.pending : why;
            e.stopped = true;
            e.pending.reset();
        }
        if (!r || !b.inst) return;
        const std::size_t k = b.actuator->safe_stop;
        Invocation inv;
        inv.block = b.desc;
        inv.stamp = clock->now();
        inv.stop_reason = *r;
        inv.inputs.assign(b.desc->inputs.size(), nullptr);
        inv.outputs.resize(b.desc->outputs.size());
        std::vector<AnyMsg> used(b.desc->inputs.size());
        {
            std::lock_guard<std::mutex> bl(b.mu);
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
        std::string err;
        const bool done = call(b, k, inv, ctx, &err);
        locks.ok = done;
        release_resources(locks, false);
        safe_stop_done(b, *r, done, err);
        b.h[k].calls.add();
        if (!done) return;
        for (std::size_t j = 0; j < inv.outputs.size(); ++j) {  // no data flows now, except to its devices (§4.7)
            if (!inv.outputs[j]) continue;
            record_output(b, j, *inv.outputs[j]);
            for (const auto& ref : b.targets[j])
                if (blocks[ref.block]->dev) deliver(ref, *inv.outputs[j]);
        }
    }

    // A device's write (§4.7): its ON handler for this input, on the sender's thread, when the device is free (its calls
    // never overlap). Not while it is not opened (a replay or job): counted. A write that throws stops its actuators
    // (SAFE_STOP(error)); one that throws while they are stopped means the hardware may not have stopped.
    void device_write(BlockRt& t, std::size_t port, const AnyMsg& msg) {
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
            read_due = !t.group && !t.h.empty() && t.h[0].tick_pending;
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
                           "device '" + t.name + "' could not write its stop value ('" + t.in[port].name + "' threw: " +
                               err + "); the hardware may not have stopped");
            else
                post_safe_stop(*a, StopReason::error);
        }
    }

    void wake_group_of(BlockRt& t) {
        if (!t.group) return;
        {
            std::lock_guard<std::mutex> lk(t.group->mu);
            ++t.group->wakes;
        }
        t.group->cv.notify_all();
    }

    void safe_stop_done(BlockRt& b, StopReason why, bool ok, const std::string& error) {
        b.actuator->safe_stops[static_cast<std::size_t>(why)].add();
        if (!ok)  // a stop that failed is never quiet (§4.7)
            set_health(b, HealthSource::actuator, Health::error,
                       std::string("SAFE_STOP (") + to_string(why) + ") threw: " + error + "; the hardware may not have stopped");
    }

    // Without idle_mu: a waiter that misses this notify sees the count on its next short wait (wait_counter_zero)
    void finished_one() {
        if (outstanding.fetch_sub(1) == 1) {
            idle_cv.notify_all();
            if (eos_check) eos_check_now("the box turned idle", nullptr, 0);
            // Nothing is expected to be due here: every change is followed by its own evaluation. Should one ever be
            // missed, the end comes late instead of never (FW_EOS_CHECK aborts on it above)
            if (eos_any && !eos_complete) eos_eval();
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
            if (b.plugin) {  // a write handler (§4.8): on its writer thread, never during the plugin's other callbacks
                PluginCtx pctx(shared_from_this(), &b);
                inv.plugin_ctx = &pctx;
                std::lock_guard<std::mutex> pl(b.plugin_mu);
                b.plugin->invoke(h, inv);
            } else {
                b.inst->invoke(h, inv);
            }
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
        if (b.bt && w.snapshot_tree) {  // the statistics asked while the tree was idle (§4.13 T2)
            tree_taps(b, clock->now(), false);
            if (b.bt->want_snapshot.exchange(false)) tree_snapshot(b);
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.running == 1) b.running_h = -1;
            return {};
        }
        if (b.bt) {  // a tick of a behavior block's tree (§4.13): its outputs left as its leaves returned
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
        } else if (b.actuator && b.h[w.h].d->kind == HandlerKind::data) {  // a command, or an emergency port (§4.7)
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
        if (!ok) note_exception(b, w.h, error);  // degraded (§5); not an error by itself
        w.ok = ok;
        if (!ok) w.error = error;
        w.sample_eos = inv.eos && b.desc->kind == BlockKind::device;  // its outputs of this call are sent first
        if (b.dev && w.h == 0 && b.desc->device_reads()) (ok ? b.dev->reads : b.dev->read_errors).add();
        if (b.actuator && w.stop) {
            safe_stop_done(b, *w.stop, ok, error);
        } else if (b.actuator && b.h[w.h].d->kind == HandlerKind::data) {
            // The block is still claimed: what is wanted here runs right after it (claim takes it first, §4.7)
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
        // R4: calls and replies leave after the handler returned. Calls of a failed execution are not sent
        // (like its outputs); replies are, since every call must get exactly one (§4.3).
        if (ok)
            for (auto& pc : ctx.calls) send_call(b, pc.port, std::move(pc.request));
        for (auto& dr : ctx.replies) finish_call(dr.record, dr.status, std::move(dr.response), std::move(dr.error));
        if (!ok) return {};  // the execution is skipped: nothing is sent
        return std::move(inv.outputs);
    }

    // ---- behavior blocks (§4.13 S4) ----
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

    // A leaf threw (§4.13 R5): the block's exceptions health, as a handler's
    void note_failure(BlockRt& b, const std::string& what) {
        b.exceptions_in_window.fetch_add(1);
        {
            std::lock_guard<std::mutex> lk(b.health_write_mu);
            b.last_exception = what;
        }
        const auto snap = b.read_health();
        if (snap.level[static_cast<std::size_t>(HealthSource::exceptions)] == Health::ok)
            set_health(b, HealthSource::exceptions, Health::degraded, what);
    }

    // b.mu held: a framework tick is pending (§4.13 L3); the caller claims the block
    void request_framework(BlockRt& b) {
        auto& hr = b.h[b.bt->fw_h];
        if (hr.tick_pending) return;
        hr.tick_pending = true;
        hr.tick_seq = seq++;
        hr.tick_runnable = Steady::now();
    }

    // One tick of the tree, or its halt (EOS, the box stopping); on a worker, holding the block and its resources
    void tree_run(Work& w) {
        BlockRt& b = *w.b;
        auto& bt = *b.bt;
        auto& host = static_cast<TreeHostImpl&>(*bt.host);
        std::vector<std::pair<std::size_t, AnyMsg>> latest;  // latest inputs that changed since the last tick
        bool back = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            for (std::size_t i = 0; i < bt.arrived.size(); ++i)
                if (bt.arrived[i] != bt.applied[i] && b.in[i].latest) {
                    latest.push_back({i, *b.in[i].latest});
                    bt.applied[i] = bt.arrived[i];
                }
            back = std::exchange(bt.clock_back, false);
        }
        const bool halt = w.eos_finish || w.halt_tree || w.tree_eos_halt;
        // Data ticks: the data's stamp; period: its tick time; the framework's ticks and halts: now (§4.13)
        const Time stamp = halt || w.h == bt.fw_h ? clock->now() : w.stamp;
        InvCtx ctx(*this, b, w.h, stamp);
        host.begin(w, ctx, stamp, false);
        try {
            for (auto& [i, m] : latest) bt.exec->set_input(i, std::move(m));
            if (halt) {
                bt.exec->halt(stamp);
            } else {
                if (w.port && *w.port < b.n_in) bt.exec->set_input(*w.port, w.trig);
                for (std::size_t k = 0; k < w.group.size(); ++k)
                    if (w.group[k]) bt.exec->set_input(b.sync->ports[k], w.group[k]);
                if (back) bt.exec->clock_reset(clock->now());
                bt.exec->tick(stamp);
            }
        } catch (const std::exception& e) {  // the executor's own checks; leaves' exceptions are caught inside
            w.ok = false;
            w.error = e.what();
            emit(Severity::error, "block '" + b.name + "': the tree failed: " + w.error);
            note_failure(b, w.error);
        }
        host.end();
        auto changes = bt.exec->take_trace();
        auto ticked = bt.exec->take_ticked();
        if (TapRt* t = bt.trace.load(std::memory_order_acquire); t && t->on()) {
            auto m = std::make_shared<BtTrace>();
            m->tick_seq = bt.exec->tick_seq();
            m->stamp = stamp;
            for (const auto& [n, s] : changes) {
                m->node.push_back(n);
                m->status.push_back(s);
            }
            m->ticked = std::move(ticked);
            tap(*t, AnyMsg{type_id<BtTrace>(), stamp, nullptr, std::move(m)});
        }
        tree_taps(b, stamp, !halt);
        if (bt.want_snapshot.exchange(false)) tree_snapshot(b);
        const auto next = bt.exec->next_deadline();
        bool kick = false;
        {
            std::lock_guard<std::mutex> lk(b.mu);
            const std::int64_t d = next ? std::max<std::int64_t>(next->ns, 1) : 0;
            kick = d != 0 && d != bt.deadline_ns;
            bt.deadline_ns = d;
            if (!halt && bt.exec->wants_tick() && sources_on && !bt.ending) request_framework(b);  // run() claims it
        }
        if (kick) kick_timer();
    }

    // The statistics ask for a tree's snapshot (§4.13 T2). A tree that is running or held makes it at the end of its
    // tick; an idle one gets a work item that only makes it, holding the block as a tick does, so a tree that stopped
    // ticking (EOS, its inputs stopped) is not left with an old one. Counted before sources_on is read: deactivate
    // turns that off and then waits for nothing to be outstanding, so the item never runs into its lifecycle.
    void ask_snapshot(BlockRt& b) {
        b.bt->want_snapshot = true;
        ask_tree(b);
    }

    // The tree's thread is asked for something (a snapshot, a checkpoint, key values): a running tree does it at the
    // end of its tick, an idle one gets a work item that only does that (as ask_snapshot, §4.13 T2)
    void ask_tree(BlockRt& b) {
        auto& bt = *b.bt;
        outstanding.fetch_add(1);
        bool idle = false;
        if (sources_on) {
            std::lock_guard<std::mutex> lk(b.mu);
            // Not while its EOS halt is posted or running (finishing until it ended); exec read under mu (set_exec)
            if (b.running == 0 && b.restart == BlockRt::Restart::none && (!b.finishing || b.ended) && bt.exec) {
                ++b.running;
                b.running_h = -1;
                b.run_start = Steady::now();
                idle = true;
            }
        }
        if (!idle) return finished_one();
        Work x;
        x.b = &b;
        x.h = bt.fw_h;
        x.snapshot_tree = true;
        post(std::move(x));
    }

    // The statistics' snapshot (§4.13 T2), by the thread running the tree
    void tree_snapshot(BlockRt& b) {
        auto& bt = *b.bt;
        if (!bt.exec) return;
        const auto& plan = *bt.plan;
        auto s = std::make_shared<BehaviorRt::Snapshot>();
        auto& t = s->stats;
        t.tick_seq = bt.exec->tick_seq();
        t.snapshot_tick = t.tick_seq;
        t.root = bt.exec->node_status(0);
        s->since = bt.exec->root_running_since();
        for (std::size_t n = 0; n < plan.nodes.size(); ++n) {
            const auto& p = plan.nodes[n];
            const auto& st = bt.exec->stats(n);
            TreeNodeStats ns;
            ns.path = p.path;
            ns.kind = p.type;
            ns.status = bt.exec->node_status(n);
            ns.last_result = static_cast<bt::Status>(st.last_result.load(std::memory_order_relaxed));
            ns.last_tick = st.last_tick.load(std::memory_order_relaxed);
            ns.ticks = st.ticks.get();
            ns.success = st.success.get();
            ns.failure = st.failure.get();
            ns.running = st.running.get();
            ns.skipped = st.skipped.get();
            ns.missing_input = st.missing_input.get();
            ns.bad_status = st.bad_status.get();
            ns.exceptions = st.exceptions.get();
            ns.exec_total = Duration(static_cast<std::int64_t>(st.exec_total_ns.get()));
            ns.exec_max = Duration(st.exec_max_ns.get());
            t.nodes.push_back(std::move(ns));
        }
        for (std::size_t k = 0; k < plan.slots.size(); ++k) {
            const auto& sl = plan.slots[k];
            const auto& key = bt.exec->key(k);
            TreeKeyStats ks;
            ks.name = sl.name;
            ks.aliases = sl.aliases;
            ks.type = std::string(sl.type);
            ks.writes = key.seq;
            ks.has_value = static_cast<bool>(key.value);
            if (key.value) {
                ks.stamp = key.value.stamp;
                const auto& sp = bt.slot_port[k];
                try {
                    if (literal_form(sl.type, sp.params).literal) {
                        ks.value = literal_text(sl.type, sp.params, key.value.data.get());
                    } else if (sp.codec && sp.codec->to_yaml) {
                        ks.value = sp.codec->to_yaml(key.value.data.get());
                        if (ks.value.size() > 256) ks.value = ks.value.substr(0, 256) + "...";
                    }
                } catch (const std::exception&) {
                    ks.value.clear();
                }
            }
            t.keys.push_back(std::move(ks));
        }
        std::lock_guard<std::mutex> lk(bt.snap_mu);
        bt.snapshot = std::move(s);
    }

    // BtTreeInfo (§4.13 G4): when the trace tap is turned on, and at every activate; on the tree's thread (S1-3)
    void send_tree_info(BlockRt& b, Time stamp) {
        TapRt* t = b.bt->info.load(std::memory_order_acquire);
        if (!t || !t->on()) return;
        const auto& plan = *b.bt->plan;
        auto m = std::make_shared<BtTreeInfo>();
        m->block = b.name;
        m->tree = b.bt->tree ? b.bt->tree->path : std::string();
        m->sha256 = b.bt->tree ? b.bt->tree->sha256 : std::string();
        m->parent.assign(plan.nodes.size(), -1);
        for (std::size_t n = 0; n < plan.nodes.size(); ++n) {
            m->path.push_back(plan.nodes[n].path);
            m->kind.push_back(plan.nodes[n].type);
            for (auto ch : plan.nodes[n].children) m->parent[ch] = static_cast<std::int32_t>(n);
        }
        tap(*t, AnyMsg{type_id<BtTreeInfo>(), stamp, nullptr, std::move(m)});
    }

    static bool tap_on(const TapRt* t) { return t && t->on(); }

    // The tree's whole state after its last tick (§6 M9 C2), on the tree's thread
    void send_checkpoint(BlockRt& b, BtCheckpoint::Reason reason, Time stamp) {
        auto& bt = *b.bt;
        TapRt* t = bt.checkpoint.load(std::memory_order_acquire);
        if (!tap_on(t) || !bt.exec) return;
        auto m = std::make_shared<BtCheckpoint>();
        m->tick_seq = bt.exec->tick_seq();
        m->stamp = stamp;
        m->reason = reason;
        const std::size_t n = bt.plan->nodes.size();
        m->status.reserve(n);
        m->result.reserve(n);
        m->last_tick.reserve(n);
        for (std::size_t k = 0; k < n; ++k) {
            const auto& st = bt.exec->stats(k);
            m->status.push_back(bt.exec->node_status(k));
            m->result.push_back(static_cast<bt::Status>(st.last_result.load(std::memory_order_relaxed)));
            m->last_tick.push_back(st.last_tick.load(std::memory_order_relaxed));
        }
        m->root_since = bt.exec->root_running_since_tick();
        bt.last_checkpoint_ns = stamp.ns;
        tap(*t, AnyMsg{type_id<BtCheckpoint>(), stamp, nullptr, std::move(m)});
    }

    // Key taps (§6 M9 D3, S1-7, S1-8): the keys' current values, stamped with when they are sent; all: every tapped
    // key (activate), otherwise the ones that were just turned on
    void send_keys(BlockRt& b, Time stamp, bool all) {
        auto& bt = *b.bt;
        if (!bt.exec) return;
        for (std::size_t k = 0; k < bt.key_taps.size(); ++k) {
            const bool asked = bt.key_resend[k].exchange(false);
            TapRt* t = bt.key_taps[k].load(std::memory_order_acquire);
            if (!(all || asked) || !tap_on(t)) continue;
            const auto& key = bt.exec->key(k);
            if (!key.value) continue;
            AnyMsg m = key.value;
            m.stamp = stamp;
            tap(*t, m);
        }
    }

    // After a tick or halt (ticked: a tick), or on an idle tree when asked: what the trace taps owe (§6 M9 C3)
    void tree_taps(BlockRt& b, Time stamp, bool ticked) {
        auto& bt = *b.bt;
        if (!bt.exec) {  // its restart failed: nothing to send, and nothing is asked again
            bt.want_tap_on = bt.want_keys = bt.want_activate = false;
            return;
        }
        if (stamp.ns > 0 && bt.want_activate.exchange(false)) {  // the activate's, now that the clock has a time
            bt.want_tap_on = false;
            bt.resync = false;
            bt.resend_info = false;
            bt.want_keys = false;
            for (auto& r : bt.key_resend) r = false;
            bt.last_checkpoint_ns = stamp.ns;
            send_tree_info(b, stamp);
            send_checkpoint(b, BtCheckpoint::Reason::activate, stamp);
            send_keys(b, stamp, true);
            return;
        }
        if (bt.want_activate) return;  // still no time: what is asked is sent with the activate's
        const bool on = tap_on(bt.trace.load(std::memory_order_acquire));
        if (bt.want_tap_on.exchange(false) && on) {
            bt.resync = false;
            bt.resend_info = false;
            send_tree_info(b, stamp);
            send_checkpoint(b, BtCheckpoint::Reason::tap_on, stamp);
        } else if (on && bt.resync.exchange(false)) {
            if (bt.resend_info.exchange(false)) send_tree_info(b, stamp);
            send_checkpoint(b, BtCheckpoint::Reason::resync, stamp);
        } else if (on && ticked) {
            const std::int64_t p = bt.checkpoint_ns.load(std::memory_order_relaxed);
            if (stamp.ns < bt.last_checkpoint_ns) bt.last_checkpoint_ns = stamp.ns;  // the clock went back: start over
            else if (stamp.ns - bt.last_checkpoint_ns >= p) send_checkpoint(b, BtCheckpoint::Reason::period, stamp);
        }
        if (bt.want_keys.exchange(false)) send_keys(b, stamp, false);
    }

    // A tree's lifecycle callbacks (§4.13 R1): every leaf, in preorder, holding the tree's resources. deactivate
    // halts the tree first (its leaves' ON_HALTED outputs are sent), then clears the blackboard.
    bool tree_lifecycle(BlockRt& b, HandlerKind kind, std::string* why) {
        auto& bt = *b.bt;
        if (!bt.exec) return false;  // its restart failed (§5)
        Work locks;
        locks.b = &b;
        locks.h = bt.fw_h;
        locks.stamp = clock->now();
        take_resources_waiting(b, bt.fw_h, locks);
        InvCtx ctx(*this, b, bt.fw_h, locks.stamp);
        auto& host = static_cast<TreeHostImpl&>(*bt.host);
        host.begin(locks, ctx, locks.stamp, true);
        std::string error;
        try {
            switch (kind) {
                case HandlerKind::configure: bt.exec->configure(); break;
                case HandlerKind::activate: {
                    bt.mute_keys = true;  // its key writes are sent together below (S1-7)
                    bt.exec->activate();
                    // Latest values the block holds (connected sources, DEFAULTs): the keys start with them, as a
                    // block's latest inputs keep theirs (§4.13)
                    std::vector<std::pair<std::size_t, AnyMsg>> held;
                    {
                        std::lock_guard<std::mutex> lk(b.mu);
                        for (std::size_t i = 0; i < bt.arrived.size(); ++i) {
                            bt.applied[i] = bt.arrived[i];
                            if (b.in[i].trigger == Trigger::latest && b.in[i].latest &&
                                (!b.desc->inputs[i].init || bt.arrived[i] > 0))
                                held.push_back({i, *b.in[i].latest});
                        }
                    }
                    for (auto& [i, m] : held) bt.exec->set_input(i, std::move(m));
                    break;
                }
                case HandlerKind::deactivate: bt.exec->deactivate(); break;
                case HandlerKind::cleanup: bt.exec->cleanup(); break;
                default: break;
            }
        } catch (const std::exception& e) {
            error = e.what();
        }
        host.end();
        bt.mute_keys = false;
        (void)bt.exec->take_trace();
        (void)bt.exec->take_ticked();
        locks.ok = error.empty();
        release_resources(locks, false);
        if (!error.empty()) {
            emit(Severity::error, "block '" + b.name + "': " + error);
            if (why && why->empty()) *why = error;
        }
        if (kind == HandlerKind::activate || kind == HandlerKind::deactivate) tree_snapshot(b);
        if (kind == HandlerKind::activate && error.empty()) {  // a new segment of the trace (§6 M9 C3)
            bt.want_tap_on = false;
            bt.resync = false;
            bt.resend_info = false;
            bt.last_checkpoint_ns = locks.stamp.ns;
            // Simulated time before the first /clock: sent once it has a time (process_ticks asks the tree)
            bt.want_activate = clock->simulated() && locks.stamp.ns <= 0;
            if (!bt.want_activate) {
                send_tree_info(b, locks.stamp);
                send_checkpoint(b, BtCheckpoint::Reason::activate, locks.stamp);
                send_keys(b, locks.stamp, true);
            }
        } else if (kind == HandlerKind::deactivate) {
            bt.want_activate = false;
        }
        {
            std::lock_guard<std::mutex> lk(b.mu);
            bt.deadline_ns = 0;
        }
        return error.empty();
    }

    // Deactivate (§4.13 R2): a tree whose root is RUNNING halts on a worker, so its outputs reach downstream
    // before the box stops. True when one was posted (the box drains again).
    bool halt_running_trees() {
        bool posted = false;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (!b.bt) continue;
            Work x;
            x.b = &b;
            x.h = b.bt->fw_h;
            x.halt_tree = true;
            {
                std::lock_guard<std::mutex> lk(b.mu);  // exec is read once nothing holds the block (set_exec)
                if (b.running > 0 || b.restart != BlockRt::Restart::none || !b.bt->exec) continue;
                if (static_cast<bt::Status>(b.bt->exec->stats(0).status.load()) != bt::Status::RUNNING) continue;
                ++b.running;
                b.running_h = -1;
                b.run_start = Steady::now();
            }
            outstanding.fetch_add(1);
            post(std::move(x));
            posted = true;
        }
        return posted;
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
        r->state = detail::CallRecord::State::held;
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
            ended = r->state.load() == detail::CallRecord::State::done;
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
        const detail::CallRecord::State was = r->state.exchange(detail::CallRecord::State::done);
        if (was == detail::CallRecord::State::done) {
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
        EosFlux flux(*this);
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
        BlockRt* provider = r->provider_block < blocks.size() ? blocks[r->provider_block].get() : nullptr;
        if (was == detail::CallRecord::State::held && provider) {
            std::lock_guard<std::mutex> plk(provider->mu);
            if (r->serve_port < provider->held.size() && provider->held[r->serve_port] > 0) --provider->held[r->serve_port];
        }
        // The caller's and the provider's EOS may wait for this call (§4.3)
        if (provider) eos_eval_at({&b, provider});
        else eos_eval_at({&b});
        if (eos_check) eos_check_now("a call ended", &b, 1);
        flux.end();
        if (was == detail::CallRecord::State::held) finished_one();  // releases the provider's hold, after the reply was claimed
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
        std::vector<std::pair<BlockRt*, std::uint64_t>> unrun;      // items of ending blocks that have no instance
        std::vector<BlockRt*> kicks;                                // sync groups that EOS made ready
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
            tb.eos_touched = true;  // latest ones too: blocked items may now be given up
            if (t.port < tb.in.size()) mark_upstream_ended(tb.in[t.port]);
        }
        if (b.remote[j]) {
            n.remote_outs.push_back(*b.remote[j]);
            remote_ends_pending.fetch_add(1);  // before eos_complete can be set: eos_done waits for its dispatch
        }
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
        if (b.desc->kind != BlockKind::ros_input && b.desc->kind != BlockKind::driver && !b.desc->device_reads() &&
            !b.desc->source_plugin())
            return false;
        return std::find(trigger_sources.begin(), trigger_sources.end(), &b) == trigger_sources.end();
    }

    void eos_dispatch(EosNotes& n) {
        for (auto r : n.remote_outs) {
            if (remote_output_ended) remote_output_ended(r);
            remote_ends_pending.fetch_sub(1);
        }
        for (auto& [b, why] : n.errors) set_health(*b, HealthSource::lifecycle, Health::error, why);
        for (auto& [b, count] : n.discarded)
            emit(Severity::warning, "EOS: block '" + b->name + "' discarded " + std::to_string(count) +
                                        " blocked item(s): sync items that never paired, or latest inputs that will never arrive");
        for (auto& [b, count] : n.unrun)
            emit(Severity::warning, "EOS: block '" + b->name + "' has no instance (its restart failed): " + std::to_string(count) +
                                        " queued item(s) discarded");
        for (auto& r : n.abandon)
            finish_call(r, CallStatus::abandoned, {}, "the request was still blocked when the provider ended (EOS)");
        for (auto& w : n.posts) post(std::move(w));
        for (auto* b : n.kicks)
            if (auto w = claim(*b)) post(std::move(*w));
        if (n.done) {
            emit(Severity::info, "box '" + box_name + "': every block has ended (EOS)");
            if (eos_done_cb) eos_done_cb();
        }
        if (eos_quiescence && outstanding.load() == 0) post_eos_quiescent();
    }

    // Whether a handler that is not ready never will be: a latest value it needs can no longer come (the cases are
    // listed below). b.mu held.
    bool latest_never_comes(const BlockRt& b, std::size_t h, bool global) const {
        auto port_dead = [&](std::size_t input) {
            if (input >= b.in_upstream.size()) return false;
            if (!b.in_connected[input]) return true;
            const auto& up = b.in_upstream[input];
            // Cross-box: its sender reported the output ended and its last message is in (remote_input_ended)
            if (!up) return global || (input < b.in.size() && b.in[input].upstream_ended.load());
            const BlockRt& ub = *blocks[up->block];
            if (ub.out_ended[up->port]) return true;
            return global && ub.desc->kind == BlockKind::ros_input;
        };
        for (const auto& u : b.h[h].d->uses)
            if (!u.optional && !b.in[u.input].latest && !port_dead(u.input)) return false;
        return true;
    }

    // Whether every blocked item of the block waits for latest values that can no longer come: the port has no
    // upstream, its in-box upstream output ended, or that upstream is a ROS input (it never ends: a value that did
    // not come by now is not waited for once the box is otherwise done). A cross-box latest is given up once its
    // sender reported the output ended (and its last message arrived, or eos_timeout passed); a sender that never
    // says so (it is gone, or runs an older version) is given up by `global` (every trigger source ended, the box
    // quiescent). A block still running upstream, a driver feeding only latest inputs included, may still send.
    // b.mu held.
    bool blocked_resolvable(const BlockRt& b, bool global) const {
        auto handler_dead = [&](std::size_t h) { return latest_never_comes(b, h, global); };
        if (b.sync) {
            for (const auto& g : b.sync->ready)
                if (!g.it.runnable_since && !handler_dead(b.sync->handler)) return false;
            for (const auto& g : b.sync->timed)
                if (!g.it.runnable_since && !handler_dead(*b.sync->timeout_handler)) return false;
        }
        for (std::size_t i = 0; i < b.in.size(); ++i) {
            const auto& in = b.in[i];
            if (in.trigger == Trigger::sync) continue;  // what is left there can never align: nothing to wait for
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
        if (b.sync) {
            const auto groups = b.sync->ready.size() + b.sync->timed.size();
            n += groups;
            b.in[b.sync->ports[0]].discarded.add(groups);
            b.sync->ready.clear();
            b.sync->timed.clear();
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
            std::optional<StopReason> stop;  // an actuator: SAFE_STOP instead of ON_EOS, unless it stopped (§4.7)
            if (b.actuator && (!b.actuator->stopped || b.actuator->pending)) {
                stop = b.actuator->pending ? *b.actuator->pending : StopReason::eos;
                b.actuator->stopped = true;
                b.actuator->pending.reset();
                he = b.actuator->safe_stop;
            }
            if (he < b.h.size()) {  // a behavior block has none: it halted before (eval_block)
                if (!b.has_handlers()) {
                    why = std::string(b.actuator ? "SAFE_STOP" : "ON_EOS") + " not called: the block has no instance (its restart failed)";
                } else if (!ready(b, he)) {
                    for (const auto& u : b.h[he].d->uses)
                        if (!u.optional && !b.in[u.input].latest)
                            why = "ON_EOS not called: latest input '" + b.in[u.input].name + "' has no value";
                } else {
                    Work x;
                    x.b = &b;
                    x.h = he;
                    x.eos_finish = true;
                    x.stop = stop;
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
        if (!ok) n.errors.push_back({&b, std::string(b.actuator ? "SAFE_STOP (eos)" : "ON_EOS") + " threw: " + error});
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            end_block(b, n);
        }
        eos_dispatch(n);
        eos_eval();
    }

    // eos_mu and b.mu held: a behavior block whose tree is RUNNING once its draining is done halts it (§4.13 "After
    // EOS"), holding the block as a tick does. It does not wait for what the tree reads (its halted handlers may see
    // old values): only the block's end does.
    void begin_tree_halt(BlockRt& b, EosNotes& n) {
        Work x;
        x.b = &b;
        x.h = b.bt->fw_h;
        x.tree_eos_halt = true;
        ++b.running;
        b.running_h = -1;
        b.run_start = Steady::now();
        outstanding.fetch_add(1);
        n.posts.push_back(std::move(x));
    }

    // After that halt (run(), what it sent delivered): the outputs it could send end; the block ends once what it
    // reads has (eval_block). A halt that failed was reported by tree_run; the tree still moves on.
    void tree_halt_done(BlockRt& b) {
        EosNotes n;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            b.bt->eos = BehaviorRt::Eos::closed;
            for (std::size_t j = 0; j < b.out_ended.size(); ++j) end_output(b, j, n);
        }
        eos_dispatch(n);
        eos_eval();
    }

    // eos_mu held. One block: handlers that can no longer run, ended outputs, and its end. True when it changed.
    bool eval_block(BlockRt& b, bool global, EosNotes& n) {
        const auto kind = b.desc->kind;
        if (kind == BlockKind::resource) {  // with its last writer (§4.4)
            if (b.ended) return false;
            for (const BlockRt* wr : b.resource->writers)
                if (!wr->ended) return false;
            end_block(b, n);
            if (TapRt* t = b.resource->tap.load()) tap(*t, AnyMsg{});  // its final state (§4.10), unless unchanged
            return true;
        }
        if (b.ended || kind == BlockKind::driver || b.desc->device_reads() || kind == BlockKind::ros_input ||
            kind == BlockKind::ros_service_in || b.desc->source_plugin())
            return false;  // sources: a driver or a device that reads ends with ctx.eos(), the others never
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
        if (b.sync && sync_after_eos(b)) n.kicks.push_back(&b);
        for (auto& in : b.in) purge_expired(in);  // a request whose call ended is not waited for
        // No instance and none to come (the restart failed for good, §5): what is queued can never run. inst is
        // read only once the restart is over.
        const bool no_instance = b.restart == BlockRt::Restart::none && b.restart_off && !b.has_handlers();
        if (no_instance) take_blocked_requests(b, n.abandon);  // its callers are told now, not at their timeout
        // Whether handler h still has work in what is queued: something it can run now, or something blocked whose
        // latest value may still come. Its outputs stay open for that: what it emits then is before their end (§4.3)
        bool waits_for_latest = false;
        auto pending = [&](bool any, bool runnable, std::size_t h) {
            if (!any || no_instance) return false;
            // ready: replies and requests that were blocked are not marked runnable when their latest value comes
            if (runnable || ready(b, h)) return true;
            if (latest_never_comes(b, h, global)) return false;  // discarded at the block's end
            waits_for_latest = true;
            return true;
        };
        auto pending_in = [&](std::size_t i, std::size_t h) {
            bool runnable = false;
            for (const auto& it : b.in[i].items) runnable = runnable || it.runnable_since.has_value();
            return pending(!b.in[i].items.empty(), runnable, h);
        };
        auto reply_handler = [&](std::size_t k) {
            for (std::size_t h = 0; h < b.h.size(); ++h)
                if (b.h[h].d->kind == HandlerKind::reply && b.h[h].d->call_port == k) return h;
            return b.h.size();
        };
        for (std::size_t h = 0; h < b.h.size(); ++h) {
            const auto& hd = *b.h[h].d;
            if (b.h_done[h] || !is_unit(hd)) continue;
            bool done = b.h_running[h] == 0;
            if (hd.kind == HandlerKind::data) {
                for (auto p : hd.trigger_ports) {
                    if (!b.in_ended[p]) done = false;
                    // what is left on a sync port can never align; its groups are below
                    else if (b.in[p].trigger != Trigger::sync && pending_in(p, h)) done = false;
                }
                if (b.sync && (h == b.sync->handler || b.sync->timeout_handler == h)) {
                    const auto& q = h == b.sync->handler ? b.sync->ready : b.sync->timed;
                    bool runnable = false;
                    for (const auto& g : q) runnable = runnable || g.it.runnable_since.has_value();
                    if (pending(!q.empty(), runnable, h)) done = false;
                }
            } else if (hd.kind == HandlerKind::reply) {
                if (!b.call_done[*hd.call_port]) done = false;  // done with its port (below)
            } else {
                const auto m = *hd.serve_port;
                if (!callers_done(m) || b.held[m] > 0 || pending_in(b.n_in + b.calls.size() + m, h)) done = false;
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
            const std::size_t rh = reply_handler(k);
            bool done = b.calls[k].inflight == 0 && b.calls[k].in_transit == 0 &&
                        !(rh < b.h.size() && pending_in(b.n_in + k, rh));  // replies it can still take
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
        // Outputs whose emitters can no longer run. A behavior block's end at its draining's (below): a wake or
        // framework tick may still run after its trigger units are done.
        for (std::size_t j = 0; !b.bt && j < b.out_ended.size(); ++j) {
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
        if (!all_units) {
            // A latest value from another box or a ROS input is given up only once every source ended and the box is
            // quiescent (latest_never_comes)
            if (waits_for_latest && !global && trigger_sources_ended()) eos_quiescence = true;
            return changed;
        }
        if (b.bt) {
            if (b.bt->period) return changed;  // tick: period: it never ends (§4.13)
            if (b.bt->eos == BehaviorRt::Eos::active) b.bt->eos = BehaviorRt::Eos::draining;
            b.bt->ending = true;               // no tick is claimed any more: the running one finishes
        }
        if (!b.eos_waits && !global) {  // the sources rule: once every source ended and the box is quiescent
            if (trigger_sources_ended()) eos_quiescence = true;
            return changed;
        }
        if (b.running > 0 || b.restart != BlockRt::Restart::none) return changed;
        if (b.bt) {  // its framework tick, timers and wake data are cancelled (§4.13 R3)
            auto& f = b.h[b.bt->fw_h];
            f.tick_pending = false;
            f.tick_runnable.reset();
            b.bt->deadline_ns = 0;
            for (const auto& hd : b.bt->extra)
                for (auto p : hd.trigger_ports) {
                    b.in[p].discarded.add(b.in[p].items.size());
                    b.in[p].items.clear();
                }
        }
        if (b.bt && b.bt->eos != BehaviorRt::Eos::closed) {
            if (b.bt->eos == BehaviorRt::Eos::halting) return changed;  // its halt is posted or running
            // Its draining is done: no tick runs or can be claimed, and exec is not in use (running == 0, b.mu held).
            // What a halt cannot send ends now, status too; a RUNNING tree halts first, before what it reads ended,
            // and the outputs its halted handlers send end after that (tree_halt_done).
            const bool halts = b.bt->exec && b.bt->exec->node_status(0) == bt::Status::RUNNING;
            for (std::size_t j = 0; j < b.out_ended.size(); ++j)
                if (!(halts && b.bt->halt_out[j])) end_output(b, j, n);
            if (halts) {
                b.bt->eos = BehaviorRt::Eos::halting;
                begin_tree_halt(b, n);
                return true;
            }
            b.bt->eos = BehaviorRt::Eos::closed;
            changed = true;
        }
        // A reader ends after the writers of what it reads: its ON_EOS sees their last writes (§4.4)
        for (std::size_t k = 0; k < b.res.size(); ++k)
            if (b.res[k] && !b.desc->resources[k].write && !b.res[k]->node->ended) return changed;
        bool blocked = false;
        for (std::size_t h = 0; h < b.h.size(); ++h)
            if (b.h[h].tick_pending) {
                if (b.h[h].tick_runnable) return changed;  // a tick to run first
                blocked = true;
            }
        for (const auto& in : b.in)
            if (!in.items.empty()) blocked = true;  // only blocked items are left (the handlers are done)
        if (b.sync && (!b.sync->ready.empty() || !b.sync->timed.empty())) blocked = true;
        if (blocked) {
            if (!no_instance && !blocked_resolvable(b, global)) {
                if (!global && trigger_sources_ended()) eos_quiescence = true;
                return changed;
            }
            take_blocked_requests(b, n.abandon);
            const auto count = discard_blocked(b);
            if (count) (no_instance ? n.unrun : n.discarded).push_back({&b, count});
        }
        // Set while running == 0 is still known: a claim or a tree's snapshot item (ask_snapshot) cannot take the
        // block before begin_finish holds it
        b.finishing = true;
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
            eval_all(global, n);
        }
        eos_dispatch(n);
    }

    // After a change that only these blocks can see (a handler of theirs finished, a call of theirs ended): what
    // another block's evaluation reads of them is under eos_mu and changes only in an evaluation, so the rest of
    // the box is evaluated only when one of them moved (review E9)
    void eos_eval_at(std::initializer_list<BlockRt*> at) {
        if (!sources_on || !eos_any) return;
        EosNotes n;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            bool changed = false;
            for (BlockRt* b : at) changed = eval_block(*b, false, n) || changed;
            if (changed) eval_all(false, n);
        }
        eos_dispatch(n);
    }

    // eos_mu held: every block, until nothing changes. moved: the blocks that changed (FW_EOS_CHECK)
    void eval_all(bool global, EosNotes& n, std::vector<std::string>* moved = nullptr) {
        for (bool changed = true; changed;) {
            changed = false;
            for (auto& bp : blocks) {
                if (!eval_block(*bp, global, n)) continue;
                changed = true;
                if (moved && std::find(moved->begin(), moved->end(), bp->name) == moved->end()) moved->push_back(bp->name);
            }
        }
    }

    // FW_EOS_CHECK: nothing is expected to be due here. own: the caller's own EosFlux, 0 or 1.
    // FW_EOS_CHECK: an output is ended only once nothing can send on it any more (§4.3, §4.13 "After EOS"), so a
    // send after its end is a wrong end, never a race. eos_mu is not held where blocks send; while the box is not
    // running (lifecycle callbacks) out_ended is the last round's and is not checked.
    void check_not_ended(const BlockRt& b, std::size_t j) {
        if (!eos_check || !sources_on) return;
        bool ended = false;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            ended = j < b.out_ended.size() && b.out_ended[j];
        }
        if (!ended) return;
        const std::string what = "FW_EOS_CHECK: box '" + box_name + "': block '" + b.name + "' sent '" +
                                 b.desc->outputs[j].name + "' after its end\n";
        std::fputs(what.c_str(), stderr);
        EosCheckStats::append(what);
        std::abort();
    }

    void eos_check_now(const char* where, const BlockRt* at, int own) {
        if (!eos_check || !sources_on || !eos_any) return;
        const auto seq = eos_flux_seq.load();
        if (eos_flux.load() != own) {
            eos_check_stats().skipped.fetch_add(1);
            return;
        }
        EosNotes n;
        std::vector<std::string> moved;
        {
            std::lock_guard<std::mutex> lk(eos_mu);
            eval_all(false, n, &moved);
        }
        const bool alone = eos_flux.load() == own && eos_flux_seq.load() == seq;
        if (!moved.empty() && alone) {
            std::string what = "FW_EOS_CHECK: box '" + box_name + "': an evaluation was due when " + where;
            if (at) what += " (block '" + at->name + "')";
            what += "; it moved:";
            for (const auto& m : moved) what += " " + m;
            what += "\n";
            std::fputs(what.c_str(), stderr);
            EosCheckStats::append(what);
            std::abort();
        }
        (moved.empty() ? eos_check_stats().checked : eos_check_stats().skipped).fetch_add(1);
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
        EosFlux flux(*this);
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
        remote_gates = std::vector<RemoteGate>(model.remote_in.size());
        callers.assign(blocks.size(), {});
        trigger_sources.clear();
        trigger_remotes.clear();
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            const auto& d = *b.desc;
            const std::size_t n_data = runs_handlers(d.kind) ? b.n_in : d.inputs.size();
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
            if (d.kind == BlockKind::ros_input || d.kind == BlockKind::driver || d.device_reads() ||
                d.source_plugin()) {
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
            bool has_data = false;
            for (const auto& h : d.handlers) has_data = has_data || h.kind == HandlerKind::data;
            bool has_res = false;
            for (const auto* r : b.res) has_res = has_res || r;
            b.eos_always = !runs_handlers(d.kind) || !has_data || !d.calls.empty() || !d.serves.empty() ||
                           has_res || b.sync || b.bt;
        }
    }

    // A handler of b finished: whether EOS may have moved on (review E9)
    bool eos_may_move(const BlockRt& b) const { return eos_any && (b.eos_always || b.eos_touched); }

    // At activate: a new round (§4.3)
    void eos_reset() {
        for (auto& gt : remote_gates) {  // not under eos_mu: a push holds mu and may evaluate EOS
            std::lock_guard<std::mutex> gl(gt.mu);
            gt.closed = false;
            gt.said = false;
        }
        std::lock_guard<std::mutex> lk(eos_mu);
        eos_any = false;
        eos_quiescence = false;
        eos_complete = false;
        std::fill(remote_ended.begin(), remote_ended.end(), 0);
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            std::lock_guard<std::mutex> bl(b.mu);
            bool touched = false;
            for (std::size_t i = 0; i < b.in_ended.size(); ++i) {
                b.in_ended[i] = b.in_connected[i] ? 0 : 1;
                touched = touched || b.in_ended[i];
            }
            b.eos_touched = touched;
            std::fill(b.h_done.begin(), b.h_done.end(), 0);
            std::fill(b.call_done.begin(), b.call_done.end(), 0);
            std::fill(b.out_ended.begin(), b.out_ended.end(), 0);
            b.ended = false;
            b.finishing = false;
            b.eos_called = false;
            if (b.bt) {
                b.bt->ending = false;
                b.bt->eos = BehaviorRt::Eos::active;
            }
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
        if (b.bt) return tree_lifecycle(b, kind, why);
        if (!b.inst) return false;
        for (std::size_t k = 0; k < b.h.size(); ++k) {
            if (b.h[k].d->kind != kind) continue;
            Invocation inv;
            inv.block = b.desc;
            inv.stamp = clock->now();
            inv.inputs.assign(b.desc->inputs.size(), nullptr);
            inv.outputs.resize(b.desc->outputs.size());
            std::vector<AnyMsg> used(b.desc->inputs.size());  // latest ports it USES (§4.8)
            {
                std::lock_guard<std::mutex> bl(b.mu);
                for (const auto& u : b.h[k].d->uses)
                    if (u.input < b.in.size() && b.in[u.input].latest) {
                        used[u.input] = *b.in[u.input].latest;
                        inv.inputs[u.input] = &used[u.input];
                    }
            }
            Work locks;  // a restart runs while the box is active: its resources are locked as usual (§4.4)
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
    void set_exec(BlockRt& b, std::unique_ptr<internal::TreeExec> e) {
        std::lock_guard<std::mutex> lk(b.mu);
        std::swap(b.bt->exec, e);
    }

    // An algorithm's restart, on a worker, holding the block (running == 1): the old instance goes, a new one
    // comes; queues and latest values stay (§5)
    void restart_instance(BlockRt& b) {
        EosFlux flux(*this);
        const SteadyTime t0 = Steady::now();
        {
            std::lock_guard<std::mutex> lk(b.mu);
            b.restart_times.push_back(t0);
        }
        std::string why;
        if (b.bt) {  // a behavior block (§4.13): halt (outputs sent), its leaves go, new ones from configure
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
                if (b.actuator) safe_stop_now(b, StopReason::error);  // an actuator stops its hardware first (§4.7)
                lifecycle_one(b, HandlerKind::deactivate, nullptr);
                lifecycle_one(b, HandlerKind::cleanup, nullptr);
            }
            b.inst_gen.fetch_add(1);  // replies to the old instance's calls are not delivered from now on
            b.inst.reset();           // Responders it held end as abandoned
            drop_orphaned_replies(b);
            try {
                b.inst = b.desc->create();
            } catch (const std::exception& e) {
                why = std::string("the constructor threw: ") + e.what();
            } catch (...) {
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
                if (eos_any) eos_eval();  // no handler may run after it: its EOS may be due now (§4.3)
                flux.end();
                finished_one();           // no instance: its data stays queued (discarded at its EOS, or when draining)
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
            // The time spent restarting is not waiting behind another handler (§4.3 blocking detection)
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
        if (eos_any) eos_eval();  // with nothing queued no handler runs after it: its EOS may be due now (§4.3)
        flux.end();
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
                        const SteadyTime t = now + std::max(std::chrono::nanoseconds(left + 1), std::chrono::nanoseconds(1000000));
                        if (!next || t < *next) next = t;
                    }
                }
            }
            if (changed) set_health(b, HealthSource::input, late.empty() ? Health::ok : Health::degraded, late);
        }
        return next;
    }

    // Actuators' WATCHDOG (§4.7), on the ROS clock like input_timeout: a command port that had a command since
    // activate and none for its time stops the actuator. Returns when to look again (steady time), if any is armed.
    std::optional<SteadyTime> check_watchdogs() {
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
                    const SteadyTime t = now + std::max(std::chrono::nanoseconds(left + 1), std::chrono::nanoseconds(1000000));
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

    // ---- sync groups (§4.3) ----
    // Each of these holds b.mu.
    void push_group(BlockRt& b, std::deque<SyncGroup>& q, std::size_t h, std::vector<AnyMsg> msgs, Time stamp, SteadyTime now) {
        auto& s = *b.sync;
        if (q.size() >= s.depth) {
            q.pop_front();
            s.ready_dropped.add();
        }
        SyncGroup g;
        g.it = Item{{}, seq++, now, std::nullopt, {}};
        if (ready(b, h)) {
            g.it.runnable_since = now;
            if (b.in[s.ports[0]].track) g.it.busy_snapshot = busy_now(b, now);
        }
        g.msgs = std::move(msgs);
        g.stamp = stamp;
        q.push_back(std::move(g));
    }

    // The heads of every port are a group for ON_SYNC
    void emit_sync_group(BlockRt& b, SteadyTime now) {
        auto& s = *b.sync;
        std::vector<AnyMsg> msgs;
        msgs.reserve(s.ports.size());
        std::int64_t lo = 0, hi = 0;
        for (std::size_t k = 0; k < s.ports.size(); ++k) {
            auto& in = b.in[s.ports[k]];
            const auto t = in.items.front().msg.stamp.ns;
            lo = k == 0 ? t : std::min(lo, t);
            hi = k == 0 ? t : std::max(hi, t);
            msgs.push_back(std::move(in.items.front().msg));
            in.items.pop_front();
        }
        s.formed = true;
        s.groups.add();
        s.span.record(hi - lo);
        auto& first = b.in[s.ports[0]];
        if (first.track) {
            if (first.arrivals++ == 0) first.first_arrival = now;
            first.last_arrival = now;
        }
        const Time stamp = msgs[0].stamp;  // the first declared port's (§4.3)
        push_group(b, s.ready, s.handler, std::move(msgs), stamp, now);
    }

    // Forms what the queues allow. `arrived`: the stamp just taken in. `final`: no port gets more data.
    void sync_match(BlockRt& b, std::optional<std::int64_t> arrived, bool final) {
        auto& s = *b.sync;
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
            emit_sync_group(b, now);
            return;
        }
        auto ended = [&](std::size_t p) { return final || b.in[s.ports[p]].upstream_ended.load(); };
        for (;;) {
            const auto step = internal::approximate_step(s.ports.size(), s.slop_ns, count, stamp, ended);
            if (step.kind == internal::SyncStep::Kind::wait) return;
            if (step.kind == internal::SyncStep::Kind::emit) {
                emit_sync_group(b, now);
                continue;
            }
            auto& in = b.in[s.ports[step.port]];
            in.items.pop_front();
            in.sync_unmatched.add();
            s.lost_unformed = s.lost_unformed || !s.formed;
        }
    }

    // Takes the group of the item that has waited longest (§4.3): SYNC_TIMEOUT's, or ON_SYNC's when complete
    void take_anchor_group(BlockRt& b, SteadyTime now) {
        auto& s = *b.sync;
        const Item* anchor = nullptr;
        for (auto p : s.ports)
            if (!b.in[p].items.empty() && (!anchor || b.in[p].items.front().seq < anchor->seq)) anchor = &b.in[p].items.front();
        const std::int64_t at = anchor->msg.stamp.ns;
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
            msgs[k] = std::move(items[i].msg);
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
            lo = std::min(lo, msgs[k].stamp.ns);
            hi = std::max(hi, msgs[k].stamp.ns);
            if (!first_stamp || msgs[k].stamp.ns < first_stamp->ns) first_stamp = msgs[k].stamp;
        }
        if (complete) {
            s.groups.add();
            s.span.record(hi - lo);
            const Time stamp0 = msgs[0].stamp;
            push_group(b, s.ready, s.handler, std::move(msgs), stamp0, now);
            return;
        }
        s.timeouts.add();
        push_group(b, s.timed, *s.timeout_handler, std::move(msgs), *first_stamp, now);
    }

    static bool sync_has_items(const BlockRt& b) {
        for (auto p : b.sync->ports)
            if (!b.in[p].items.empty()) return true;
        return false;
    }

    static bool sync_runnable(const BlockRt& b) {
        const auto& s = *b.sync;
        return (!s.ready.empty() && s.ready.front().it.runnable_since) ||
               (!s.timed.empty() && s.timed.front().it.runnable_since);
    }

    // No port gets more data (deactivate's drain, or every port ended): complete groups for ON_SYNC first, the rest
    // for SYNC_TIMEOUT when it can run; what stays is step c's. Whether any group can run now.
    bool sync_flush(BlockRt& b) {
        auto& s = *b.sync;
        sync_match(b, std::nullopt, true);
        if (s.timeout_handler && ready(b, *s.timeout_handler))
            while (sync_has_items(b)) take_anchor_group(b, Steady::now());
        return sync_runnable(b);
    }

    // EOS reached some of the sync ports: an ended port has no next item, which settles groups early (§4.3)
    bool sync_after_eos(BlockRt& b) {
        bool any = false, all = true;
        for (auto p : b.sync->ports) {
            if (b.in[p].upstream_ended.load()) any = true;
            else all = false;
        }
        if (!any) return false;
        if (all) return sync_flush(b);
        sync_match(b, std::nullopt, false);
        return sync_runnable(b);
    }

    // The ROS clock went back, or a new round: stamps start over (§4.3)
    static void sync_reset(BlockRt& b) {
        for (auto p : b.sync->ports) {
            auto& in = b.in[p];
            in.sync_unmatched.add(in.items.size());
            in.items.clear();
            in.sync_last.reset();
        }
    }

    BlockRt* deliver_sync(BlockRt& t, std::size_t port, const AnyMsg& msg, SteadyTime now, std::unique_lock<std::mutex>& lk) {
        auto& in = t.in[port];
        auto& s = *t.sync;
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
            return nullptr;
        }
        // Skipped items are normal once groups form (different rates). Items lost before any group formed mean the
        // ports may never pair, which nothing else would show. SYNC_TIMEOUT takes the unpaired itself. No group formed,
        // so there is nothing to dispatch.
        const auto finish = [&]() -> BlockRt* {
            if (s.timeout_ns || s.formed || !s.lost_unformed || s.no_group_warned) return &t;
            s.no_group_warned = true;
            const std::string why = "sync block '" + t.name + "': items are being dropped and no group has formed yet; "
                                    "check that the stamps of its ports line up (warned once)";
            lk.unlock();
            emit(Severity::warning, why);
            return nullptr;
        };
        if (in.items.size() >= in.queue.depth) {
            in.dropped.add();
            s.lost_unformed = s.lost_unformed || !s.formed;
            if (in.queue.policy == QueuePolicy::drop_newest) return finish();
            in.items.pop_front();
        }
        in.sync_last = stamp;
        const bool was_empty = !sync_has_items(t);
        Item it{msg, seq++, now, std::nullopt, {}};
        if (s.timeout_ns) it.arrived_ros = clock->now().ns;
        in.items.push_back(std::move(it));
        sync_match(t, stamp, false);
        if (s.timeout_ns && was_empty) kick_timer();
        return finish();
    }

    // SYNC_TIMEOUT (§4.3): on the ROS clock, from each item's arrival. Timer thread only.
    std::optional<SteadyTime> check_sync_timeouts() {
        if (!sources_on) return std::nullopt;  // the drain hands over what is left
        const std::int64_t now_ros = clock->now().ns;
        if (now_ros <= 0) return std::nullopt;  // simulated time before the first /clock
        const SteadyTime now = Steady::now();
        std::optional<SteadyTime> next;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (!b.sync || !b.sync->timeout_ns) continue;
            bool took = false;
            {
                std::lock_guard<std::mutex> lk(b.mu);
                if (b.ended || b.finishing) continue;
                for (;;) {
                    const Item* anchor = nullptr;
                    for (auto p : b.sync->ports)
                        if (!b.in[p].items.empty() && (!anchor || b.in[p].items.front().seq < anchor->seq))
                            anchor = &b.in[p].items.front();
                    if (!anchor) break;
                    const std::int64_t left = anchor->arrived_ros + *b.sync->timeout_ns - now_ros;
                    if (left > 0) {  // the ROS clock may run at another rate: look again then, at least 1 ms later
                        const SteadyTime t = now + std::max(std::chrono::nanoseconds(left), std::chrono::nanoseconds(1000000));
                        if (!next || t < *next) next = t;
                        break;
                    }
                    take_anchor_group(b, now);
                    took = true;
                }
            }
            if (took)
                if (auto w = claim(b)) post(std::move(*w));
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
        if (t.dev && ref.port < t.n_in && t.in[ref.port].trigger != Trigger::latest) {  // written at once (§4.7)
            device_write(t, ref.port, msg);
            return nullptr;
        }
        std::unique_lock<std::mutex> lk(t.mu);
        auto& in = t.in[ref.port];
        in.received.add();
        const SteadyTime now = Steady::now();
        if (in.timeout_ns) {  // input_timeout (§5): the timer clears the health
            in.last_seen_ns = clock->now().ns;
            if (in.timed_out) kick_timer();
        }
        if (in.watchdog_ns) {  // an actuator's WATCHDOG (§4.7): counts from its first command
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
            if (tripped) {
                t.actuator->watchdog_trips.add();
                const std::string why = "no command on '" + in.name + "' for more than " +
                                        ms_text(static_cast<double>(*in.watchdog_ns)) + ": SAFE_STOP (watchdog)";
                lk.unlock();
                set_health(t, HealthSource::actuator, Health::degraded, why);
                lk.lock();
            }
        }
        if (in.trigger == Trigger::latest) {
            const bool had = in.latest.has_value();
            in.latest = msg;
            if (t.bt) ++t.bt->arrived[ref.port];  // written to its key at the next tick (§4.13)
            if (!had) {
                for (std::size_t k = 0; k < t.h.size(); ++k)
                    for (const auto& u : t.h[k].d->uses)
                        if (u.input == ref.port && ready(t, k)) mark_runnable(t, k, now);
            }
            return &t;
        }
        if (in.trigger == Trigger::sync) return deliver_sync(t, ref.port, msg, now, lk);
        if (in.track) {
            if (in.arrivals++ == 0) in.first_arrival = now;
            in.last_arrival = now;
        }
        purge_expired(in);
        bool write_drop = false;  // a plugin's write port: data missing from the file (§4.8)
        if (in.items.size() >= in.queue.depth) {
            if (in.coalesce) {  // superseded by this one: not lost (§4.8)
                in.coalesced.add();
            } else {
                in.dropped.add();
                write_drop = t.writer != nullptr;
                if (t.bt && !t.bt->overflow_warned.exchange(true)) {  // once per activation (§4.13)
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
                if (write_drop) write_dropped(t, ref.port, lk);
                return &t;
            }
            in.items.pop_front();
        }
        Item it{msg, seq++, now, std::nullopt, {}};
        if (ready(t, static_cast<std::size_t>(in.handler))) {
            it.runnable_since = now;
            if (in.track) it.busy_snapshot = busy_now(t, now);
        }
        in.items.push_back(std::move(it));
        if (t.writer) {
            std::size_t queued = 0;
            for (std::size_t i = 0; i < t.n_in; ++i) queued += t.in[i].items.size();
            t.max_queued = std::max(t.max_queued, queued);
        }
        if (write_drop) write_dropped(t, ref.port, lk);
        return &t;
    }

    // Any drop at a plugin's write port makes it degraded (§4.8); the count is in its input statistics
    void write_dropped(BlockRt& t, std::size_t port, std::unique_lock<std::mutex>& lk) {
        const std::string why = "write port '" + t.in[port].name + "' dropped data (its queue of " +
                                std::to_string(t.in[port].queue.depth) + " was full); the file misses it";
        lk.unlock();
        set_health(t, HealthSource::input, Health::degraded, why);
    }

    void post(Work w) {
        auto self = shared_from_this();
        WorkerPool& on = w.b->writer ? *w.b->writer : pool;  // a plugin's writes run on its writer thread (§4.8)
        on.post([self, w = std::move(w)]() mutable { self->run(std::move(w)); });
    }

    // Runs a work item, then continues inline with the first runnable downstream block (§4.3); the rest go to
    // the pool. Outputs are sent only after the handler returned (R4).
    void run(Work w) {
        // A block whose every execution leaves it something to run (a tree asking for its next tick, an input that
        // fills as fast as it empties) would keep this worker for good, and what waits in the pool would never run
        constexpr int max_self_runs = 16;
        int self_runs = 0;
        for (;;) {
            BlockRt& b = *w.b;
            // ON_EOS and a tree's halt come from EOS / deactivate, not a claim (§4.4)
            if (w.eos_finish || w.halt_tree || w.tree_eos_halt) take_resources_waiting(b, w.h, w);
            auto outs = execute(w);
            release_resources(w);  // before the outputs leave (§4.4)
            std::vector<BlockRt*> affected;
            for (std::size_t j = 0; j < outs.size(); ++j) {
                if (!outs[j]) continue;
                check_not_ended(b, j);
                record_output(b, j, *outs[j]);
                send_remote(b, j, *outs[j]);
                for (const auto& ref : b.targets[j]) {
                    BlockRt* t = deliver(ref, *outs[j]);
                    if (t && std::find(affected.begin(), affected.end(), t) == affected.end()) affected.push_back(t);
                }
            }
            if (w.sample_eos) driver_ended(b);  // a device's data ended, after its last outputs (§4.7)
            // Release the block only now: a non-reentrant block's next execution cannot overtake these outputs,
            // so downstream (and the cross-box sequence) sees them in execution order
            bool restart_now = false, ask_again = false;
            EosFlux flux(*this);
            {
                std::lock_guard<std::mutex> lk(b.mu);
                --b.running;
                if (!w.eos_finish && !w.halt_tree && !w.tree_eos_halt && !w.snapshot_tree && b.h_running[w.h] > 0)
                    --b.h_running[w.h];
                if (b.running == 0) b.running_h = -1;
                if (b.running == 0 && b.restart == BlockRt::Restart::idle) {  // a restart waited for this (§5)
                    b.restart = BlockRt::Restart::running;
                    ++b.running;
                    restart_now = true;
                }
                // Asked while this tick was past its end (ask_tree found it running): the tree is idle now
                // (Held for the activate's while the clock has no time: process_ticks asks once it has one)
                ask_again = !restart_now && b.bt && b.running == 0 &&
                            (b.bt->want_tap_on || b.bt->want_keys || b.bt->want_activate) &&
                            (!b.bt->want_activate || clock->now().ns > 0);
            }
            if (restart_now) post_restart(b);
            if (ask_again) ask_tree(b);
            std::vector<Work> next;
            for (BlockRt* t : affected)
                if (auto nw = claim(*t)) next.push_back(std::move(*nw));
            if (auto nw = claim(b)) next.push_back(std::move(*nw));
            if (!w.eos_finish && b.h[w.h].d->kind == HandlerKind::period && b.h[w.h].d->period &&
                b.h[w.h].d->period->catchup)
                kick_timer();  // catchup (§4.3): the next missed tick, if any, now that this one ran
            if (w.eos_finish) eos_block_done(b, w.ok, w.error);
            else if (w.tree_eos_halt) tree_halt_done(b);
            else if (eos_may_move(b)) eos_eval_at({&b});  // a handler may be done now (§4.3); before finished_one, like the claims
            if (eos_check && !w.eos_finish) eos_check_now("a handler finished", &b, 1);
            flux.end();
            finished_one();  // after the follow-up claims, so the box never looks quiescent in between
            if (next.empty()) return;
            for (std::size_t k = 1; k < next.size(); ++k) post(std::move(next[k]));
            if (next.front().b->writer.get() != b.writer.get()) {  // another thread runs it (a plugin's writer, §4.8)
                post(std::move(next.front()));
                return;
            }
            self_runs = next.front().b == &b ? self_runs + 1 : 0;
            if (self_runs >= max_self_runs && (b.writer ? *b.writer : pool).waiting()) {  // the others' turn
                post(std::move(next.front()));
                return;
            }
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
        if (b.desc->kind == BlockKind::fs_plugin) return;  // a parameter or a file is not sensor data: no age (§4.8)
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

    // ---- the tap recording's run information (§6 M9 D1, D2, D4, R4, S1-11), once per configure ----
    static std::string yq(const std::string& v) {  // a YAML single-quoted scalar
        std::string r = "'";
        for (char ch : v) r += ch == '\'' ? std::string("''") : std::string(1, ch);
        return r + "'";
    }
    template <class Ports>
    static void yaml_ports(std::ostringstream& o, const char* what, const Ports& ports) {
        o << "    " << what << ":";
        if (ports.empty()) o << " []";
        o << "\n";
        for (const auto& p : ports) o << "      - {name: " << yq(p.name) << ", type: " << yq(std::string(p.type)) << "}\n";
    }
    // This box's blocks and its trees' leaf types: port names and types, bt_kind (D2)
    std::string manifest_fragment() {
        std::ostringstream o;
        o << "box: " << yq(box_name) << "\nblocks:\n";
        std::map<std::string, const BlockDescriptor*> leaves;
        for (const auto& bp : blocks) {
            const auto& d = *bp->desc;
            o << "  - name: " << yq(bp->name) << "\n    type: " << yq(d.name) << "\n";
            yaml_ports(o, "inputs", d.inputs);
            yaml_ports(o, "outputs", d.outputs);
            if (bp->bt)
                for (const auto& n : bp->bt->plan->nodes)
                    if (n.desc) leaves.emplace(n.desc->name, n.desc);
        }
        o << "leaves:";
        if (leaves.empty()) o << " []";
        o << "\n";
        for (const auto& [name, d] : leaves) {
            static const char* kinds[] = {"none", "action", "stateful", "condition"};
            o << "  - type: " << yq(name) << "\n    bt_kind: " << kinds[static_cast<int>(d->bt_kind)] << "\n";
            yaml_ports(o, "inputs", d->inputs);
            yaml_ports(o, "outputs", d->outputs);
        }
        return o.str();
    }
    static void tree_files(const TreeSpec& t, std::vector<const TreeSpec*>& out) {
        if (std::find(out.begin(), out.end(), &t) != out.end()) return;
        out.push_back(&t);
        std::vector<const TreeNode*> stack{&t.root};
        while (!stack.empty()) {
            const TreeNode* n = stack.back();
            stack.pop_back();
            if (n->subtree) tree_files(*n->subtree, out);
            for (const auto& ch : n->children) stack.push_back(&ch);
        }
    }
    std::shared_ptr<const TapRecording> make_recording(const std::string& session) {
        namespace fs = std::filesystem;
        auto r = std::make_shared<TapRecording>();
        r->session = session;
        r->path = (fs::path(internal::session_dir(g.root, session)) / internal::next_recording_name(box_name)).string();
        char run[17];
        std::snprintf(run, sizeof run, "%016llx", static_cast<unsigned long long>(process_run_id()));
        bool dirty = false;
        const std::string commit = internal::git_commit(g.root, &dirty);
        auto& m = r->run;
        m["run_id"] = run;
        m["session"] = session;
        m["box"] = box_name;
#ifdef FW_VERSION
        m["fw_version"] = FW_VERSION;
#endif
        m["abi"] = std::to_string(kAbiVersion) + "/" + FW_ABI_ARCH;
        m["sim_time"] = g.use_sim_time ? "true" : "false";
        m["git_commit"] = commit;
        m["git_dirty"] = commit.empty() ? "" : dirty ? "true" : "false";
        m["graph_sha256"] = g.file_sha256;
        if (!g.file.empty())
            r->attachments.push_back({"graph/" + fs::path(g.file).filename().string(), "application/yaml", g.file_text});
        std::vector<const TreeSpec*> trees;
        for (const auto& bp : blocks)
            if (bp->bt && bp->bt->tree) tree_files(*bp->bt->tree, trees);
        std::set<std::string> shas;
        std::string tree_sha;
        for (const TreeSpec* t : trees) {
            if (!shas.insert(t->sha256).second) continue;  // one copy per content (D1)
            tree_sha += (tree_sha.empty() ? "" : ",") + t->sha256;
            r->attachments.push_back({"trees/" + t->path, "application/yaml", t->text});
        }
        m["tree_sha256"] = tree_sha;
        std::string manifest = manifest_fragment();
        m["manifest_sha256"] = internal::sha256_hex(manifest);
        r->attachments.push_back({"manifest/" + box_name + ".yaml", "application/yaml", std::move(manifest)});
        return r;
    }

    // ---- taps (§4.10) ----
    // On the sending thread: a flag check and a pointer into the queue; a full queue drops (never back-pressure)
    void tap(TapRt& t, const AnyMsg& msg) {
        const bool rec = t.record.load(std::memory_order_relaxed), pub = t.publish.load(std::memory_order_relaxed),
                   str = t.stream.load(std::memory_order_relaxed);
        if (!rec && !pub && !str) return;
        tq_pending.fetch_add(1);  // before the item is visible: idle never misses it
        if (tq.push({&t, msg, rec, pub, str})) {
            t.queued.add();
            tq_wake.notify();  // without tq_mu, never waits
            return;
        }
        finish_tap_item();
        t.dropped.add();
        if (t.bt) {  // the next tick sends a checkpoint, so a replay is whole again (§6 M9 S1-4)
            if (t.bt_info) t.bt->resend_info = true;
            t.bt->resync = true;
        }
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
        SteadyTime next_tick = Steady::now();
        bool ticking = false;  // from a tapped message on, while tap_tick says it holds something
        bool tick_logged = false;
        for (;;) {
            if (ticking) {  // between messages, also while none come (the wait below ends at next_tick)
                const SteadyTime now = Steady::now();
                if (now >= next_tick) {
                    next_tick = now + std::chrono::milliseconds(100);
                    try {
                        ticking = tap_tick();
                    } catch (const std::exception& e) {
                        if (!std::exchange(tick_logged, true))
                            emit(Severity::error, std::string("the recording could not be brought to its file: ") +
                                                      e.what() + " (further failures are not logged)");
                    }
                }
            }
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
                if (tap_tick && !ticking) {
                    ticking = true;
                    next_tick = Steady::now() + std::chrono::milliseconds(100);
                }
                it = {};  // release the message before reporting idle
                finish_tap_item();
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(tq_mu);
                if (tq_stop && tq_pending.load(std::memory_order_acquire) == 0) return;  // stopping and drained
            }
            // Asleep until an item, the stop or the next tick: no polling (a sender's wake is never lost, wake.hpp)
            std::optional<SteadyTime> until;
            if (ticking) until = next_tick;
            tq_wake.wait([this] {
                if (tq.ready()) return true;
                std::lock_guard<std::mutex> lk(tq_mu);
                return tq_stop;
            }, until);
        }
    }

    // A serialized tapped message to its destinations: the recorder / publisher (tap_sink), and the stream (§6 M9 S5-8)
    void sink(const TapRt& t, const TapItem& it, const AnyMsg& msg, const std::vector<std::uint8_t>& bytes) {
        // ep is fixed once the tap exists: its strings are copied once, not for every message
        if (!t.sink_ep_set) {
            t.sink_ep = t.ep;
            t.sink_ep_set = true;
        }
        TapEndpoint& ep = t.sink_ep;
        ep.record = it.record && recording_on.load(std::memory_order_relaxed);  // no session: publish only
        ep.publish = it.publish;
        ep.stream = it.stream;
        if (tap_sink && (ep.record || ep.publish)) tap_sink(t.index, ep, msg, bytes.data(), bytes.size());
        if (!it.stream) return;
        std::lock_guard<std::mutex> lk(stream_mu);  // held while it runs: set_stream_sink waits for it
        if (stream_sink)
            stream_sink({t.index, &ep, t.skind, &t.sname, t.bt != nullptr, clock->now().ns, bytes.data(), bytes.size()});
    }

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

    void write_tap(const TapItem& it) {
        TapRt& t = *it.tap;
        if (t.res) return write_resource_tap(it);
        if (it.msg.stamp.ns < 0) t.stamp_invalid.add();
        try {
            TapBytes scratch(tap_bytes);  // the tap thread's buffer, used again for the next message
            std::vector<std::uint8_t>& bytes = scratch.bytes;
            t.codec->to_cdr(
                it.msg.data.get(), nullptr,
                [](void* c, const std::uint8_t* d, std::size_t n) { static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n); },
                &bytes);
            sink(t, it, it.msg, bytes);
            t.written.add();
            t.bytes.add(bytes.size());
        } catch (const std::exception& e) {
            t.failed.add();
            if (!t.fail_logged.exchange(true))
                emit(Severity::error, "tap '" + t.ep.block + "." + t.ep.port + "' failed: " + e.what() +
                                          " (further failures are counted, not logged)");
        }
    }

    // ---- resource taps (§4.10) ----
    // A sample, on the tap thread: versioned pins the published version; writer_pref takes a read lock through the
    // FIFO wait list (a COW type is copied in O(1) and the lock goes at once; any other type stays locked while it is
    // converted and serialized). Skipped when the resource did not change since the last sample.
    void write_resource_tap(const TapItem& it) {
        TapRt& t = *it.tap;
        ResourceRt& r = *t.res;
        std::shared_ptr<void> obj;
        Time stamp;
        std::uint64_t change = 0;
        {
            std::lock_guard<std::mutex> lk(r.mu);
            if (!t.resample.exchange(false) && r.changes == t.last_change) {
                t.unchanged.add();
                return;
            }
            if (r.versioned) {
                obj = r.value;
                change = r.changes;
                stamp = r.change_stamp;
                r.reads.add();
            }
        }
        bool held = false;
        SteadyTime locked_at{};
        if (!obj) {
            locked_at = resource_read(r);
            {
                std::lock_guard<std::mutex> lk(r.mu);
                change = r.changes;
                stamp = r.change_stamp;
            }
            if (r.cow) {
                obj = r.cow->copy(r.value.get());
                resource_unread(r, locked_at);
            } else {
                obj = r.value;
                held = true;
            }
        }
        if (stamp.ns < 0) t.stamp_invalid.add();
        try {
            TapBytes scratch(tap_bytes);  // the tap thread's buffer, used again for the next message
            std::vector<std::uint8_t>& bytes = scratch.bytes;
            t.codec->to_cdr(
                obj.get(), nullptr,
                [](void* c, const std::uint8_t* d, std::size_t n) { static_cast<std::vector<std::uint8_t>*>(c)->assign(d, d + n); },
                &bytes);
            if (held) {  // the value is the resource itself: it goes back before the sink, which gets only the stamp
                resource_unread(r, locked_at);
                held = false;
                obj.reset();
            }
            t.last_change = change;
            t.sampled.add();
            sink(t, it, AnyMsg{r.type, stamp, nullptr, obj}, bytes);
            t.written.add();
            t.bytes.add(bytes.size());
        } catch (const std::exception& e) {
            if (held) resource_unread(r, locked_at);
            t.failed.add();
            if (!t.fail_logged.exchange(true))
                emit(Severity::error, "tap on resource '" + r.name + "' failed: " + e.what() +
                                          " (further failures are counted, not logged)");
        }
    }

    // A read lock for a resource tap, in the FIFO wait list like any reader (its entry has no block: it polls). Held, it
    // counts as unfinished work, as a block holding it would.
    SteadyTime resource_read(ResourceRt& r) {
        const SteadyTime since = Steady::now();
        bool queued = false;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(r.mu);
                bool writer_ahead = false;
                for (const auto& q : r.queue) {
                    if (queued && !q.b) break;  // its own place
                    writer_ahead = writer_ahead || q.write;
                }
                if (!r.writer && !writer_ahead) {
                    ++r.readers;
                    r.reads.add();
                    outstanding.fetch_add(1);  // a block may wait for it: the box is not quiescent meanwhile
                    if (queued) {
                        r.queue.erase(std::find_if(r.queue.begin(), r.queue.end(), [](const auto& q) { return !q.b; }));
                        r.wait.record(ns(Steady::now() - since));
                    }
                    return Steady::now();
                }
                if (!queued) {
                    r.queue.push_back({nullptr, false});
                    queued = true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void resource_unread(ResourceRt& r, SteadyTime locked_at) {
        {
            std::lock_guard<std::mutex> lk(r.mu);
            --r.readers;
            if (!r.queue.empty()) wake_later(&r);
        }
        r.hold.record(ns(Steady::now() - locked_at));
        drain_wakes();  // who waited goes on (counted) before this read stops counting
        finished_one();
    }

    // A resource tap's schedule starts when the sources start or the tap is set, not when the timer thread first
    // looks: that may be after a simulated clock's last move. Before the first /clock (0) the timer starts it. tap_mu held
    void start_resource_tap(TapRt& t) {
        const std::int64_t now_ros = clock->now().ns;
        const std::int64_t p = t.period_ns.load();
        t.next_ns = now_ros > 0 && p > 0 ? now_ros + p : 0;
    }

    // Due resource samples (timer thread): on the ROS clock while the sources run, missed ones skipped, started
    // again when the clock went back. Returns when to look again on a real-time clock.
    std::optional<SteadyTime> process_resource_taps(SteadyTime now) {
        std::lock_guard<std::mutex> lk(tap_mu);
        const std::int64_t now_ros = clock->now().ns;
        std::optional<std::int64_t> next;
        for (auto& tp : taps) {
            TapRt& t = *tp;
            if (!t.res) continue;
            const std::int64_t p = t.period_ns.load();
            if (!sources_on || now_ros <= 0 || p <= 0 || !t.on()) {
                t.next_ns = 0;
                continue;
            }
            std::int64_t n = t.next_ns.load();
            if (n == 0 || now_ros < n - p) {  // the first time, or the clock went back
                n = now_ros + p;
            } else if (now_ros >= n) {
                tap(t, AnyMsg{});
                n += p;
                if (n <= now_ros) n = now_ros + p;  // missed samples are skipped
            }
            t.next_ns = n;
            if (!next || n < *next) next = n;
        }
        if (!next || clock->simulated()) return std::nullopt;
        return now + std::chrono::nanoseconds(std::max<std::int64_t>(*next - now_ros, 0));
    }
    static std::optional<SteadyTime> earliest(std::optional<SteadyTime> a, std::optional<SteadyTime> b) {
        if (!a) return b;
        if (!b) return a;
        return std::min(*a, *b);
    }

    // Finds or creates the tap of a resource of this box; tap_mu held
    TapRt& resource_tap_of(BlockRt& node) {
        ResourceRt& r = *node.resource;
        if (TapRt* t = r.tap.load()) return *t;
        auto t = std::make_unique<TapRt>();
        t->index = taps.size();
        const auto& p = *r.port;
        t->ep.block = r.name;
        t->ep.topic = "/fw/tap/" + box_name + "/" + r.name;
        t->ep.type = r.type;
        t->ep.view = p.wire.empty();
        t->ep.schema = t->ep.view ? p.view : p.wire;
        t->ep.resource = true;
        t->codec = t->ep.view ? p.view_codec : p.codec;
        t->res = &r;
        t->skind = Container::StreamKind::resource;
        t->sname = r.name;
        r.tap.store(t.get(), std::memory_order_release);
        taps.push_back(std::move(t));
        return *taps.back();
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
        tq_wake.post();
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
        t->sname = b.name + "." + p.name;
        b.out[j].tap.store(t.get(), std::memory_order_release);
        taps.push_back(std::move(t));
        return *taps.back();
    }

    // A behavior block's trace taps (§4.13 G4, §6 M9 C1): BtTrace per tick, BtTreeInfo, BtCheckpoint; all three are
    // on together; tap_mu held
    void set_trace_taps(BlockRt& b, bool record, bool publish) {
        for (TapRt* t : trace_taps_of(b)) {
            t->record = record;
            t->publish = publish;
        }
    }

    // A behavior block's three trace taps, made the first time; tap_mu held
    std::array<TapRt*, 3> trace_taps_of(BlockRt& b) {
        TapRt* tr = b.bt->trace.load();
        if (!tr) {
            auto make = [&](const char* port, TypeId type, TypeId wire, const WireCodec* codec) {
                auto t = std::make_unique<TapRt>();
                t->index = taps.size();
                t->bt = b.bt.get();
                t->ep.block = b.name;
                t->ep.port = port;
                t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + port;
                t->ep.type = type;
                t->ep.schema = wire;
                t->codec = codec;
                t->skind = Container::StreamKind::trace;
                t->sname = b.name;
                taps.push_back(std::move(t));
                return taps.back().get();
            };
            TapRt* info = make("_tree_info", type_id<BtTreeInfo>(), type_info<BtTreeInfo>().wire, detail::bt_tree_info_codec());
            info->bt_info = true;
            TapRt* cp = make("_checkpoint", type_id<BtCheckpoint>(), type_info<BtCheckpoint>().wire, detail::bt_checkpoint_codec());
            tr = make("_trace", type_id<BtTrace>(), type_info<BtTrace>().wire, detail::bt_trace_codec());
            b.bt->info.store(info, std::memory_order_release);
            b.bt->checkpoint.store(cp, std::memory_order_release);
            b.bt->trace.store(tr, std::memory_order_release);
        }
        return {b.bt->info.load(), b.bt->checkpoint.load(), tr};
    }

    // "block/key" (SubTree keys "block/approach/key") -> its slot in b, if b is that block
    static std::optional<std::size_t> key_slot(const BlockRt& b, const std::string& ref) {
        if (!b.bt || ref.size() <= b.name.size() + 1 || ref.compare(0, b.name.size(), b.name) != 0 || ref[b.name.size()] != '/')
            return std::nullopt;
        const std::string key = ref.substr(b.name.size() + 1);
        const auto& slots = b.bt->plan->slots;
        for (std::size_t k = 0; k < slots.size(); ++k)
            if (slots[k].name == key) return k;
        for (std::size_t k = 0; k < slots.size(); ++k)  // a SubTree's interface key remapped to the parent's (S6d L2)
            if (std::find(slots[k].aliases.begin(), slots[k].aliases.end(), key) != slots[k].aliases.end()) return k;
        return std::nullopt;
    }

    // A key tap (§4.13 U3); null when the key's type cannot be written out. tap_mu held
    TapRt* key_tap_of(BlockRt& b, std::size_t slot) {
        if (TapRt* t = b.bt->key_taps[slot].load()) return t;
        const auto& sp = b.bt->slot_port[slot];
        if (!sp.codec && !sp.view_codec) return nullptr;
        auto t = std::make_unique<TapRt>();
        t->index = taps.size();
        t->ep.block = b.name;
        t->ep.port = "_key/" + b.bt->plan->slots[slot].name;
        t->ep.topic = "/fw/tap/" + box_name + "/" + b.name + "/" + t->ep.port;
        t->ep.type = b.bt->plan->slots[slot].type;
        t->ep.view = !sp.codec;
        t->ep.schema = sp.codec ? sp.wire : sp.view;
        t->codec = sp.codec ? sp.codec : sp.view_codec;
        t->skind = Container::StreamKind::key;
        t->sname = b.name + "/" + b.bt->plan->slots[slot].name;
        b.bt->key_taps[slot].store(t.get(), std::memory_order_release);
        taps.push_back(std::move(t));
        return taps.back().get();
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

    // A versioned resource's tiles (§4.4): the current version's, and those only old versions or copies keep alive
    struct ResourceTiles {
        std::int64_t tiles = 0, bytes = 0, retained_tiles = 0, retained_bytes = 0;
    };
    ResourceTiles tiles_of(ResourceRt& r) {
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
    void check_retained() {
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
        // Without the pool's stand-ins: they take the place of workers that wait for a resource, and go with the wait
        const std::int64_t now = internal::process_threads() - pool.stand_ins();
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
    std::optional<SteadyTime> process_ticks(SteadyTime now) {
        if (!sources_on) return std::nullopt;  // PERIOD stops with the sources; call timeouts go on while draining
        const std::int64_t now_ros = clock->now().ns;
        if (now_ros <= 0) {  // simulated time before the first /clock: no ticks
            ticks_seen_ns = now_ros;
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
    // Files (§4.4, M4 S7), at configure before the blocks: each fw::File is opened by data:// (backups, the clean
    // mark, after_crash, copy_on_open), each store: is loaded. False (errors reported) when one cannot be.
    bool open_files(const std::string& start) {
        bool ok = true;
        for (auto& bp : blocks) {
            ResourceRt* r = bp->resource.get();
            if (!r || (!r->file && r->spec.store.empty())) continue;
            const bool store = !r->file;
            const std::string uri = store ? r->spec.store : r->spec.plugin;
            const std::string path = data::data_path(g.root, uri);
            const std::string what = "resource '" + r->name + "' (" + uri + ")";
            auto opened = data::open_data_file(path, r->spec, store || r->data_writer, store, box_name, start);
            for (const auto& n : opened.notes) emit(Severity::info, what + ": " + n);
            if (!opened.error.empty()) {
                emit(Severity::error, what + ": " + opened.error);
                ok = false;
                continue;
            }
            r->data_open = true;
            r->data_path = path;
            r->data_copy = opened.copy;
            if (!opened.degraded.empty()) set_health(*bp, HealthSource::report, Health::degraded, opened.degraded);
            if (r->file) {
                detail::FileAccess::set(*static_cast<File*>(r->value.get()), opened.path, uri);
            } else if (!opened.fresh) {
                try {
                    r->port->load(r->value.get(), opened.path);
                } catch (const std::exception& e) {
                    emit(Severity::error, what + ": fw_load threw: " + e.what());
                    ok = false;
                }
            }
        }
        return ok;
    }

    // At cleanup after all users (§4.4): a store: is saved (.partial, fsync, rename), a file is marked clean when
    // every user cleaned up without an error (otherwise after_crash applies next time), copies are removed
    void close_files(bool clean) {
        for (auto& bp : blocks) {
            ResourceRt* r = bp->resource.get();
            if (!r || !r->data_open) continue;
            r->data_open = false;
            const bool store = !r->file;
            const std::string what = "resource '" + r->name + "' (" + (store ? r->spec.store : r->spec.plugin) + ")";
            if (store && clean) {
                const std::string tmp = r->data_path + ".partial";
                std::string why;
                try {
                    r->port->save(r->value.get(), tmp);  // versioned: `value` is the last published version
                    why = data::fsync_path(tmp);
                    if (why.empty() && std::rename(tmp.c_str(), r->data_path.c_str()) != 0)
                        why = "cannot rename " + tmp + ": " + std::strerror(errno);
                } catch (const std::exception& e) {
                    why = std::string("fw_save threw: ") + e.what();
                }
                if (!why.empty()) emit(Severity::error, what + ": not saved: " + why);
            } else if (store) {
                emit(Severity::warning, what + ": not saved: the box did not clean up normally");
            }
            data::close_data_file(r->data_path, store || r->data_writer, store, clean, r->data_copy);
        }
    }

    bool run_lifecycle(HandlerKind kind) {
        bool ok = true;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (b.bt) {  // a behavior block: its leaves (§4.13)
                std::string why;
                const bool done = tree_lifecycle(b, kind, &why);
                ok = done && ok;
                continue;
            }
            if (b.is_driver() || !b.inst) continue;  // no instance: its restart failed (§5)
            if (b.dev && !b.dev->drive) continue;  // not opened in a replay or job (§4.7)
            if (b.actuator && kind == HandlerKind::deactivate) safe_stop_now(b, StopReason::deactivate);  // drained (§4.7)
            for (std::size_t k = 0; k < b.h.size(); ++k) {
                if (b.h[k].d->kind != kind) continue;
                Invocation inv;
                inv.block = b.desc;
                inv.stamp = clock->now();
                inv.inputs.assign(b.desc->inputs.size(), nullptr);
                inv.outputs.resize(b.desc->outputs.size());
                // Latest ports it USES (§4.8): guaranteed sources and DEFAULTs have a value; others are fw::Optional
                std::vector<AnyMsg> used(b.desc->inputs.size());
                {
                    std::lock_guard<std::mutex> bl(b.mu);
                    for (const auto& u : b.h[k].d->uses)
                        if (u.input < b.in.size() && b.in[u.input].latest) {
                            used[u.input] = *b.in[u.input].latest;
                            inv.inputs[u.input] = &used[u.input];
                        }
                }
                // Resources it USES (§4.4): no data flows during a transition, so the locks are free; taken as usual
                // all the same, so a versioned write is published (no version is sent) and TileRefs end
                Work locks;
                locks.b = &b;
                locks.stamp = inv.stamp;
                take_resources_waiting(b, k, locks);
                inv.resources = locks.res;
                inv.resources.resize(b.desc->resources.size(), nullptr);
                InvCtx ctx(*this, b, k, inv.stamp);
                // Configure-time detection (§4.3): callbacks run one at a time, so the change is this block's;
                // fw::parallel_for pools are the framework's and do not count
                const bool measure = (kind == HandlerKind::configure || kind == HandlerKind::activate) && configure_detection();
                const std::int64_t t0 = measure ? internal::process_threads() : 0, f0 = fw_threads;
                std::string error;
                const bool done = call(b, k, inv, ctx, &error);
                locks.ok = done;
                release_resources(locks, false);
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
        const BlockDescriptor& descriptor() const override { return *b_->desc; }
        const InputPortDesc& target() const override {
            for (const auto& tl : b_->targets)
                for (const auto& t : tl) return core_->blocks[t.block]->desc->inputs[t.port];
            throw std::logic_error("fw: plugin '" + b_->name + "' feeds no input");  // every instance comes from a connection
        }
        const std::string& root() const override { return core_->g.root; }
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

    // Runs one lifecycle callback of every plugin (§4.8); at configure, each GUARANTEED output must have sent a value
    bool run_plugins(HandlerKind kind) {
        bool ok = true;
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (b.desc->kind != BlockKind::fs_plugin || !b.plugin) continue;
            PluginCtx ctx(shared_from_this(), &b);
            std::string why;
            try {
                std::lock_guard<std::mutex> pl(b.plugin_mu);
                b.plugin->call(kind, ctx);
            } catch (const std::exception& e) {
                why = e.what();
            } catch (...) {
                why = "a non-standard exception";
            }
            if (why.empty() && kind == HandlerKind::configure)
                for (std::size_t j = 0; j < b.desc->outputs.size(); ++j)
                    if (b.desc->outputs[j].guaranteed && !b.plugin_sent[j])
                        why = "output '" + b.desc->outputs[j].name + "' is GUARANTEED but its ON_CONFIGURE sent no value";
            if (why.empty()) continue;
            ok = false;
            const char* when = kind == HandlerKind::configure    ? "configure"
                               : kind == HandlerKind::activate   ? "activate"
                               : kind == HandlerKind::deactivate ? "deactivate"
                                                                 : "cleanup";
            emit(Severity::error, "plugin '" + b.name + "' (" + b.desc->name + "): " + when + ": " + why);
            set_health(b, HealthSource::lifecycle, Health::error, std::string(when) + ": " + why);
        }
        return ok;
    }

    // Hot reload (§4.8): the files of plugins with ON_FILE_CHANGED, watched from configure to cleanup. The watch starts
    // before the plugins read their files; changes seen until configure is done are held and replayed then, so a
    // change written after a plugin's read is never missed. No file stamp is compared: Linux file times are coarse, and
    // a same-size rewrite within one tick keeps size, mtime and inode.
    std::vector<std::string> watched_paths() {
        std::vector<std::string> paths;
        for (auto& bp : blocks)
            if (bp->desc->kind == BlockKind::fs_plugin && bp->desc->watches_file && bp->plugin) paths.push_back(bp->path);
        return paths;
    }
    std::mutex tap_record_mu;
    std::shared_ptr<const TapRecording> recording;  // this configure's (§6 M9 R2); null: not recording
    std::atomic<bool> recording_on{false};
    std::string start_text;       // this configure's {start} (YYYYmmdd-HHMMSS)
    std::mutex watch_mu;
    bool watch_live = false;              // configure is done: changes go to the plugins at once
    std::set<std::string> watch_early;    // changes seen before that
    void start_watching() {
        {
            std::lock_guard<std::mutex> lk(watch_mu);
            watch_live = false;
            watch_early.clear();
        }
        auto paths = watched_paths();
        if (paths.empty()) return;
        std::weak_ptr<Core> weak = shared_from_this();
        watcher = std::make_unique<internal::FileWatcher>(paths, [weak](const std::string& path) {
            if (auto self = weak.lock()) self->watch_event(path);
        });
    }
    void watch_event(const std::string& path) {
        {
            std::lock_guard<std::mutex> lk(watch_mu);
            if (!watch_live) {
                watch_early.insert(path);
                return;
            }
        }
        file_changed(path);
    }
    void watch_go_live() {  // configure is done: replay what changed meanwhile
        std::set<std::string> early;
        {
            std::lock_guard<std::mutex> lk(watch_mu);
            watch_live = true;
            early.swap(watch_early);
        }
        for (const auto& p : early) file_changed(p);
    }
    void stop_watching() { watcher.reset(); }  // joins: no callback runs afterwards

    void file_changed(const std::string& path) {
        std::shared_lock<std::shared_timed_mutex> lk(blocks_mu);
        for (auto& bp : blocks) {
            BlockRt& b = *bp;
            if (b.desc->kind != BlockKind::fs_plugin || !b.desc->watches_file || !b.plugin || b.path != path) continue;
            PluginCtx ctx(shared_from_this(), &b);
            try {
                std::lock_guard<std::mutex> pl(b.plugin_mu);
                b.plugin->file_changed(ctx);
            } catch (const std::exception& e) {
                set_health(b, HealthSource::lifecycle, Health::error, std::string("ON_FILE_CHANGED threw: ") + e.what());
            }
        }
    }

    // ---- control-loop groups (§4.3 groups) ----
    // This box's groups: their members, devices that read first, then in the order of the group's trigger connections.
    // What a member sends a device is written at once (device_write): it does not order the cycle. A member's PERIOD
    // handlers are called by the cycle, not the box's timer.
    void build_groups() {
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
            // Kahn's order over the trigger connections inside the group (they form no cycle, R5)
            auto in_group = [&](const BlockRt* b) { return b->group == gr.get(); };
            auto orders = [&](const internal::PortRef& t) {  // a trigger connection in the group, not into a device
                const BlockRt* to = blocks[t.block].get();
                return in_group(to) && !to->dev && to->desc->inputs[t.port].trigger != Trigger::latest;
            };
            std::map<const BlockRt*, int> preds;
            for (BlockRt* m : members) preds[m] = 0;
            for (BlockRt* m : members)
                for (const auto& tl : m->targets)
                    for (const auto& t : tl)
                        if (orders(t)) ++preds[blocks[t.block].get()];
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
                    for (const auto& t : tl) {
                        BlockRt* to = blocks[t.block].get();
                        if (orders(t) && --preds[to] == 0 && !to->desc->device_reads()) ready.push_back(to);
                    }
            }
            groups.push_back(std::move(gr));
        }
        // A device that reads, outside a group: a thread of its own, at the graph's period:, else its PERIOD (§4.7)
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
    }

    void start_groups() {
        for (auto& gp : groups) {
            GroupRt& gr = *gp;
            gr.stop = false;
            gr.seen_ns = std::numeric_limits<std::int64_t>::min();  // a new round: nothing has run yet
            gr.next_ns = 0;
            gr.ended = false;
            gr.exited = false;
            gr.thread = std::thread([this, &gr] { group_loop(gr); });
        }
    }

    // Stops the groups after their running cycle; what their members were given and did not run is discarded: a
    // command for the next cycle is stale once there is none. Their actuators' SAFE_STOP is posted (§4.3 groups).
    // False: a cycle did not finish within stop_timeout (a handler that does not return)
    bool stop_groups_until(SteadyTime deadline) {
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
                emit(Severity::error, "deactivate: group '" + gp->name + "' did not finish its cycle within stop_timeout; "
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

    void group_warn(GroupRt& gr, SteadyTime& last, SteadyTime now, const std::string& what) {
        if (last != SteadyTime{} && now < last + std::chrono::seconds(1)) return;  // one a second of each kind
        last = now;
        emit(Severity::warning, "group '" + gr.name + "': " + what);
    }

    // The group's thread: one cycle per period on the ROS clock; missed periods are skipped (as PERIOD)
    void group_loop(GroupRt& gr) {
        current_group() = &gr;
        apply_box_priority((gr.implicit ? "device '" : "group '") + gr.name + "'");
        if (gr.priority.set())
            if (auto why = apply_priority(gr.priority); !why.empty() && !gr.priority_warned) {
                gr.priority_warned = true;
                emit(Severity::warning, "group '" + gr.name + "': " + why + "; it runs with normal scheduling");
            }
        const std::int64_t p = gr.period_ns;
        std::int64_t next = 0, last_start = 0;
        std::unique_lock<std::mutex> lk(gr.mu);
        while (!gr.stop && !gr.ended) {
            const std::int64_t now_ros = clock->now().ns;
            if (now_ros <= 0 || next == 0) {  // simulated time before the first /clock; or the first cycle
                if (now_ros > 0) next = now_ros + p;
                gr.next_ns = next;
                gr.seen_ns = now_ros;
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
                gr.seen_ns = now_ros;  // every cycle due by now has run
                if (clock->simulated()) {  // the clock moves when /clock says so (clock_changed wakes us)
                    const auto w = gr.wakes;
                    gr.cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return gr.stop || gr.wakes != w; });
                } else {
                    gr.cv.wait_for(lk, std::chrono::nanoseconds(next - now_ros), [&] { return gr.stop; });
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
                    group_warn(gr, gr.late_warned, t0, "a cycle started " + ms_text(static_cast<double>(late)) +
                                                           " late, more than " + std::to_string(static_cast<int>(gr.jitter_warn * 100 + 0.5)) +
                                                           "% of its period of " + ms_text(static_cast<double>(p)));
                }
            }
            run_cycle(gr, Time{start});
            const std::int64_t took = ns(Steady::now() - t0);
            gr.cycles.add();
            if (timed) gr.cycle_time.record(took);
            if (timed && took > p) {
                gr.overruns.add();
                group_warn(gr, gr.overrun_warned, t0, "a cycle took " + ms_text(static_cast<double>(took)) +
                                                          ", longer than its period of " + ms_text(static_cast<double>(p)));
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
        if (gr.ended)  // its devices' data end together: the group reads none of them again (§4.3 EOS)
            for (BlockRt* sp : gr.devices) driver_ended(*sp);
        current_group() = nullptr;
        gr.exited = true;
    }

    // One cycle: each device reads, each member's PERIOD handlers are called, and every member runs what this cycle
    // gave it, in order
    void run_cycle(GroupRt& gr, Time stamp) {
        for (BlockRt* sp : gr.order) {
            std::lock_guard<std::mutex> lk(sp->mu);
            if (sp->ended || sp->finishing || (sp->dev && !sp->dev->drive)) continue;
            for (std::size_t k = 0; k < sp->h.size(); ++k) {
                if (sp->h[k].d->kind != HandlerKind::period) continue;
                auto& hr = sp->h[k];
                if (hr.tick_pending) hr.coalesced.add();  // the last one never ran (its resource was held)
                hr.tick_pending = true;
                hr.tick_seq = seq++;
                hr.tick_stamp = stamp;
                if (ready(*sp, k)) hr.tick_runnable = Steady::now();
            }
        }
        bool ended = false;
        for (std::size_t k = 0; k < gr.order.size(); ++k) {
            BlockRt& b = *gr.order[k];
            for (;;) {
                auto w = claim(b);
                if (!w) {
                    bool waits;
                    {
                        std::lock_guard<std::mutex> lk(b.mu);
                        // a resource held elsewhere, or a device busy with a write from elsewhere (an emergency stop)
                        waits = b.waiting_on != nullptr || (b.dev && b.running > 0 && b.h[0].tick_pending);
                    }
                    if (!waits) break;
                    // The group waits for it, which shows as this cycle's time (§4.3 groups)
                    std::unique_lock<std::mutex> gl(gr.mu);
                    const auto seen = gr.wakes;
                    gr.cv.wait_for(gl, std::chrono::milliseconds(1), [&] { return gr.stop || gr.wakes != seen; });
                    if (gr.stop) return;
                    continue;
                }
                const bool stop_work = w->stop.has_value();
                const bool ok = run_in_group(std::move(*w), ended);
                if (ok || stop_work) continue;
                // A member threw: the rest of this cycle does not run, and the group's actuators stop (§4.3 groups)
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
                        if (auto sw = claim(*e)) run_in_group(std::move(*sw), ended);
                }
                if (ended) gr.ended = true;
                return;
            }
        }
        if (ended) gr.ended = true;
    }

    // One work of a member on the group's thread (run(), without going on to downstream): what it sends to the group
    // waits in their queues for their turn in this cycle; what it sends elsewhere is dispatched as usual. False: it threw.
    bool run_in_group(Work w, bool& ended) {
        BlockRt& b = *w.b;
        auto outs = execute(w);
        release_resources(w);
        std::vector<BlockRt*> affected;
        for (std::size_t j = 0; j < outs.size(); ++j) {
            if (!outs[j]) continue;
            check_not_ended(b, j);
            record_output(b, j, *outs[j]);
            send_remote(b, j, *outs[j]);
            for (const auto& ref : b.targets[j]) {
                BlockRt* t = deliver(ref, *outs[j]);
                if (t && t->group != b.group && std::find(affected.begin(), affected.end(), t) == affected.end())
                    affected.push_back(t);
            }
        }
        if (w.sample_eos) {  // a device's data ended: this cycle finishes, then no more (§4.3 groups)
            ended = true;
            driver_ended(b);
        }
        bool restart_now = false;
        EosFlux flux(*this);
        {
            std::lock_guard<std::mutex> lk(b.mu);
            --b.running;
            if (b.h_running[w.h] > 0) --b.h_running[w.h];
            if (b.running == 0) b.running_h = -1;
            if (b.running == 0 && b.restart == BlockRt::Restart::idle) {
                b.restart = BlockRt::Restart::running;
                ++b.running;
                restart_now = true;
            }
        }
        if (restart_now) post_restart(b);
        for (BlockRt* t : affected)
            if (auto nw = claim(*t)) post(std::move(*nw));
        if (eos_may_move(b)) eos_eval_at({&b});
        if (eos_check) eos_check_now("a handler finished", &b, 1);
        flux.end();
        finished_one();
        return w.ok;
    }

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
    // A behavior block's tree (§4.13 S4): its wake inputs tick it (queued, but not waited for by EOS) and its
    // framework tick, as handlers of their own; the executor and the ports that tell how each key is written out
    void build_tree(BlockRt& b, const GraphSpec::Block& spec) {
        auto bt = std::make_unique<BehaviorRt>();
        bt->plan = spec.plan;
        bt->tree = spec.tree;
        bt->period = spec.tree && spec.tree->tick_period.has_value();
        const auto& d = *b.desc;
        HandlerDesc proto;
        proto.kind = HandlerKind::bt_tick;  // not a unit: EOS does not wait for it (§4.13)
        for (std::size_t i = 0; i < d.inputs.size(); ++i)
            if (d.inputs[i].trigger == Trigger::latest) proto.uses.push_back({i, true});
        for (std::size_t r = 0; r < d.resources.size(); ++r) proto.resources.push_back(r);
        if (spec.tree)
            for (std::size_t i = 0; i < spec.tree->inputs.size() && i < b.in.size(); ++i) {
                const auto& tp = spec.tree->inputs[i];
                if (tp.mode != TreeInputMode::wake) continue;
                auto& hd = bt->extra.emplace_back(proto);
                hd.name = "tick(wake:" + tp.name + ")";
                hd.trigger_ports = {i};
                auto& in = b.in[i];
                in.trigger = Trigger::trigger;
                if (tp.queue) in.queue = *tp.queue;
                in.latest.reset();
                in.track = false;
                in.handler = static_cast<int>(b.h.size() + bt->extra.size() - 1);
            }
        auto& fw = bt->extra.emplace_back(proto);
        fw.name = "tick(framework)";
        // It emits what a halt can send (halted's EMITS and InOut ports, tree_eos.hpp): the same summary R6 reads.
        // The tree's outputs end at its EOS (eval_block), those after its halt.
        bt->halt_out = internal::tree_halt_outputs(*spec.plan, d.outputs.size());
        for (std::size_t o = 0; o < d.outputs.size(); ++o)
            if (bt->halt_out[o]) fw.emits.push_back(o);
        {  // HandlerRt holds atomics: a new vector, only `d` and `period_ns` are set so far
            std::vector<HandlerRt> h(b.h.size() + bt->extra.size());
            for (std::size_t k = 0; k < b.h.size(); ++k) {
                h[k].d = b.h[k].d;
                h[k].period_ns = b.h[k].period_ns;  // tick: period: (§4.13)
            }
            for (std::size_t k = 0; k < bt->extra.size(); ++k) h[b.h.size() + k].d = &bt->extra[k];
            b.h.swap(h);
        }
        bt->fw_h = b.h.size() - 1;
        b.busy_ns.assign(b.h.size(), 0);
        bt->arrived.assign(d.inputs.size(), 0);
        bt->applied.assign(d.inputs.size(), 0);
        const auto& plan = *bt->plan;
        bt->key_taps = std::vector<std::atomic<TapRt*>>(plan.slots.size());
        bt->key_resend = std::vector<std::atomic<bool>>(plan.slots.size());
        bt->slot_port.assign(plan.slots.size(), {});
        auto note = [&](std::size_t slot, TypeId wire, TypeId view, const WireCodec* codec, const WireCodec* vc,
                        const ParamsSchema* params) {
            if (slot == internal::kNoSlot || slot >= bt->slot_port.size()) return;
            auto& sp = bt->slot_port[slot];
            if (!sp.codec && !sp.view_codec) sp = {wire, view, codec, vc, params};
            if (!sp.params) sp.params = params;
        };
        for (std::size_t i = 0; i < d.inputs.size() && i < plan.input_slots.size(); ++i)
            note(plan.input_slots[i], d.inputs[i].wire, {}, d.inputs[i].codec, nullptr, d.inputs[i].params);
        for (std::size_t o = 0; o < plan.output_slots.size() && o < d.outputs.size(); ++o)
            note(plan.output_slots[o], d.outputs[o].wire, d.outputs[o].view, d.outputs[o].codec, d.outputs[o].view_codec,
                 d.outputs[o].params);
        for (const auto& n : plan.nodes) {
            if (!n.desc) continue;
            for (std::size_t i = 0; i < n.in_slots.size() && i < n.desc->inputs.size(); ++i)
                note(n.in_slots[i], n.desc->inputs[i].wire, {}, n.desc->inputs[i].codec, nullptr, n.desc->inputs[i].params);
            for (std::size_t o = 0; o < n.out_slots.size() && o < n.desc->outputs.size(); ++o)
                note(n.out_slots[o], n.desc->outputs[o].wire, n.desc->outputs[o].view, n.desc->outputs[o].codec,
                     n.desc->outputs[o].view_codec, n.desc->outputs[o].params);
        }
        bt->host = std::make_unique<TreeHostImpl>(*this, b);
        bt->exec = std::make_unique<internal::TreeExec>(bt->plan, *bt->host);
        b.bt = std::move(bt);
    }

    // An actuator (§4.7): its SAFE_STOP and its watchdogs (the graph's override, zero: none)
    void build_effector(BlockRt& b, const GraphSpec::Block* spec) {
        b.actuator = std::make_unique<ActuatorRt>();
        b.actuator->safe_stop = *b.desc->safe_stop_handler();
        for (std::size_t i = 0; i < b.desc->inputs.size(); ++i) {
            std::optional<Duration> d = b.desc->inputs[i].watchdog;
            if (spec)
                if (auto it = spec->watchdog.find(b.desc->inputs[i].name); it != spec->watchdog.end()) d = it->second;
            if (d && *d > Duration::zero()) b.in[i].watchdog_ns = d->count();
        }
    }

    // A device (§4.7): whether it is opened: not while the graph replays (an mcap driver) or is a job, unless the graph
    // says actuate: true. Its writers are known once the blocks' targets are (build_device_writers).
    void build_device(BlockRt& b, const GraphSpec::Block* spec) {
        b.dev = std::make_unique<DeviceRt>();
        b.dev->writers.resize(b.desc->inputs.size());
        std::string replay;
        for (const auto& gb : g.blocks)
            if (const auto* d = internal::descriptor_of(gb); d && d->mcap_player) {
                replay = gb.name;
                break;
            }
        const bool job = g.mode == Mode::job;
        if ((replay.empty() && !job) || (spec && spec->actuate.value_or(false))) return;
        b.dev->drive = false;
        emit(Severity::info, "device '" + b.name + "' is not opened: the graph " +
                                 (!replay.empty() ? "replays (mcap driver '" + replay + "')" : std::string("is a job")) +
                                 "; what is sent to it is counted, not written. actuate: true opens it (§4.7)");
    }

    void build_device_writers() {
        for (auto& bp : blocks)
            for (const auto& tl : bp->targets)
                for (const auto& t : tl) {
                    BlockRt& to = *blocks[t.block];
                    if (to.dev && t.port < to.dev->writers.size() &&
                        std::find(to.dev->writers[t.port].begin(), to.dev->writers[t.port].end(), bp.get()) ==
                            to.dev->writers[t.port].end())
                        to.dev->writers[t.port].push_back(bp.get());
                }
    }

    // The group a block of this box runs in (§4.3 groups), if any
    const GraphSpec::Group* in_group(const std::string& block) const {
        for (const auto& gr : g.groups)
            if (std::find(gr.blocks.begin(), gr.blocks.end(), block) != gr.blocks.end()) return &gr;
        return nullptr;
    }

    void build() {
        groups.clear();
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
            if (spec && b->desc->mcap_player) {  // its files and topics (§4.7)
                b->replay.files = spec->files;
                for (const auto& [port, rp] : spec->ros) b->replay.topics[port] = rp.topic;
            }
            if (spec) {  // on_error (§5)
                b->on_error = spec->on_error;
                b->restart_backoff = spec->restart_backoff;
                b->max_restarts = spec->max_restarts;
                b->restart_window = spec->restart_window;
            }
            const bool writes = b->desc->kind == BlockKind::fs_plugin && !b->desc->handlers.empty();  // §4.8
            const bool behavior = b->desc->kind == BlockKind::behavior;  // §4.13: built as an algorithm, plus its tree
            if (runs_handlers(b->desc->kind) || writes || behavior) {
                const auto& d = *b->desc;
                if (behavior) {
                    // its leaves are made at configure (TreeExec::configure)
                } else if (!writes) {
                    const std::int64_t t0 = configure_detection() ? internal::process_threads() : 0;
                    b->inst = d.create();
                    if (t0 > 0) b->configure_created += internal::process_threads() - t0;
                    if (auto* sim = dynamic_cast<internal::SimDeviceInstance*>(b->inst.get())) {
                        BlockRt* raw = b.get();  // what it is written goes to the world as a ROS output does (§4.12)
                        sim->state->publish = [this, raw](std::size_t i, const AnyMsg& m) { send_ros(*raw, i, m); };
                        b->sim_state = sim->state;
                    }
                } else {
                    b->writer = std::make_unique<WorkerPool>();
                }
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
                    in.coalesce = d.inputs[i].coalesce;
                    in.max_wait = model.max_wait[bi][i];
                    if (d.inputs[i].init) in.latest = d.inputs[i].init;
                    if (spec)
                        if (auto it = spec->input_timeout.find(in.name); it != spec->input_timeout.end())
                            in.timeout_ns = it->second.count();
                }
                b->h = std::vector<HandlerRt>(d.handlers.size());
                for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                    b->h[k].d = &d.handlers[k];
                    // PERIOD / ON_PERIOD on the box's timer; a device reads on a thread of its own instead, and a group
                    // calls its members' (build_groups)
                    if (d.handlers[k].kind == HandlerKind::period && d.kind != BlockKind::device && d.handlers[k].period)
                        b->h[k].period_ns = d.handlers[k].period->period.count();
                    if (!d.handlers[k].sync_timeout)  // SYNC_TIMEOUT shares the ports of ON_SYNC
                        for (std::size_t p : d.handlers[k].trigger_ports) b->in[p].handler = static_cast<int>(k);
                    if (d.handlers[k].call_port) b->in[b->n_in + *d.handlers[k].call_port].handler = static_cast<int>(k);
                    if (d.handlers[k].serve_port)
                        b->in[b->n_in + d.calls.size() + *d.handlers[k].serve_port].handler = static_cast<int>(k);
                }
                b->busy_ns.assign(d.handlers.size(), 0);
                const bool detect = !b->reentrant && d.data_handlers() >= 2;
                for (auto& in : b->in)
                    in.track = detect && in.trigger != Trigger::latest && !(in.max_wait && in.max_wait->unbounded);
                for (std::size_t k = 0; k < d.handlers.size(); ++k) {
                    const auto& hd = d.handlers[k];
                    if (hd.kind != HandlerKind::data || hd.trigger_ports.empty() ||
                        d.inputs[hd.trigger_ports[0]].trigger != Trigger::sync)
                        continue;
                    if (!b->sync) b->sync = std::make_unique<SyncRt>();
                    if (hd.sync_timeout) {
                        b->sync->timeout_handler = k;
                        b->sync->timeout_ns = hd.sync_timeout->count();
                        continue;
                    }
                    b->sync->handler = k;
                    b->sync->ports = hd.trigger_ports;
                    b->sync->exact = d.options.sync_exact;
                    if (d.options.sync_slop) b->sync->slop_ns = d.options.sync_slop->count();
                    b->sync->depth = b->in[hd.trigger_ports[0]].queue.depth;
                    for (auto p : hd.trigger_ports) {
                        b->sync->depth = std::min(b->sync->depth, b->in[p].queue.depth);
                        if (p != hd.trigger_ports[0]) b->in[p].track = false;  // detection is per group
                    }
                }
            }
            if (b->desc->safe_stop_handler()) build_effector(*b, spec);
            if (b->desc->kind == BlockKind::device) build_device(*b, spec);
            if (behavior && spec && spec->plan) build_tree(*b, *spec);
            if (b->desc->kind == BlockKind::ros_service_in) b->calls = std::vector<CallRt>(b->desc->calls.size());
            // A driver's PARAMS port, or a plugin's without write ports (§4.8): a latest input, no handler
            if (b->desc->kind == BlockKind::driver || (b->desc->kind == BlockKind::fs_plugin && !writes)) {
                b->n_in = b->desc->inputs.size();
                b->in = std::vector<InputRt>(b->n_in);
                for (std::size_t i = 0; i < b->n_in; ++i) {
                    b->in[i].name = b->desc->inputs[i].name;
                    b->in[i].trigger = Trigger::latest;
                }
            }
            if (b->desc->kind == BlockKind::resource) {  // the box makes its resource (§4.4)
                b->resource = std::make_unique<ResourceRt>();
                b->resource->name = b->name;
                b->resource->type = b->desc->resources[0].type;
                b->resource->value = b->desc->resources[0].create();
                b->resource->node = b.get();
                b->resource->cow = b->desc->resources[0].cow;
                b->resource->file = b->desc->resources[0].file;
                b->resource->port = &b->desc->resources[0];
                if (auto it = box.resources.find(b->name); it != box.resources.end()) b->resource->spec = it->second;
                if (auto it = box.resources.find(b->name); it != box.resources.end() && it->second.versioned && b->resource->cow) {
                    b->resource->versioned = true;
                    b->resource->max_retained = it->second.max_retained_tiles;
                    b->resource->account = detail::new_tile_account();
                    b->resource->cow->bind(b->resource->value.get(), b->resource->account);
                }
            }
            if (b->desc->kind == BlockKind::fs_plugin) {
                b->plugin = b->desc->create_plugin();
                b->plugin_sent = std::vector<std::atomic<bool>>(b->desc->outputs.size());
                if (spec) {
                    b->uri = spec->uri;
                    b->path = spec->path;
                    b->path_pattern = spec->path;
                    b->fragment = spec->fragment;
                }
            }
            // An unconnected parameter port takes its DEFAULTs (§4.8; check() made sure every field has one)
            for (std::size_t i = 0; i < b->desc->inputs.size() && i < b->in.size(); ++i) {
                const auto& in = b->desc->inputs[i];
                if (!in.params) continue;
                bool connected = false;
                for (const auto& e : model.edges) connected = connected || (e.to.block == bi && e.to.port == i);
                if (connected) continue;
                ParamNode empty;
                empty.kind = ParamNode::Kind::map;
                ParamDecoder dec(b->name + "." + in.name + " (DEFAULTs)");
                if (auto v = in.params->decode(empty, dec)) b->in[i].latest = AnyMsg{in.type, Time{0}, nullptr, std::move(v)};
            }
            blocks.push_back(std::move(b));
        }
        for (std::size_t bi = 0; bi < blocks.size(); ++bi) {  // resource ports: the resources of this box (§4.4)
            BlockRt& b = *blocks[bi];
            b.res.assign(b.desc->resources.size(), nullptr);
            if (b.desc->kind == BlockKind::resource) continue;
            for (std::size_t k = 0; k < b.res.size(); ++k) {
                const auto& r = model.resource_of[bi][k];
                if (!r || !blocks[*r]->resource) continue;
                b.res[k] = blocks[*r]->resource.get();
                if (b.desc->resources[k].write) {
                    b.res[k]->writers.push_back(&b);
                    b.res[k]->data_writer = true;
                }
            }
        }
        build_eos();
        build_device_writers();
        build_groups();
        rout = std::vector<RemoteOutRt>(model.remote_out.size());
        std::atomic_store(&rin, std::make_shared<std::vector<RemoteInRt>>(model.remote_in.size()));
        std::atomic_store(&rosin, std::make_shared<std::vector<RosInRt>>(model.ros_in.size()));
        std::atomic_store(&rosout, std::make_shared<std::vector<RosOutRt>>(model.ros_out.size()));
        {  // the graph's taps on this box's outputs (checked by check())
            std::lock_guard<std::mutex> lk(tap_mu);
            taps.clear();
            for (const auto& ts : g.taps) {
                if (!ts.trace.empty() || !ts.key.empty()) {  // a behavior block's trace or key (§4.13)
                    for (auto& bp : blocks) {
                        if (!bp->bt) continue;
                        if (!ts.trace.empty() && bp->name == ts.trace) {
                            set_trace_taps(*bp, ts.record, ts.publish);
                            if (ts.checkpoint) bp->bt->checkpoint_ns = ts.checkpoint->count();  // C4
                        }
                        if (!ts.key.empty())
                            if (auto slot = key_slot(*bp, ts.key))
                                if (TapRt* t = key_tap_of(*bp, *slot)) {
                                    t->record = ts.record;
                                    t->publish = ts.publish;
                                }
                    }
                    continue;
                }
                if (!ts.resource.empty()) {  // a resource tap (§4.10)
                    for (auto& bp : blocks)
                        if (bp->resource && bp->name == ts.resource && !bp->resource->file) {
                            TapRt& t = resource_tap_of(*bp);
                            t.record = ts.record;
                            t.publish = ts.publish;
                            t.period_ns = ts.period ? ts.period->count() : 0;
                        }
                    continue;
                }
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
    core_->before_start = std::move(options.before_start);
    core_->ros_egress = std::move(options.ros_egress);
    core_->ros_call = std::move(options.ros_call);
    core_->tap_sink = std::move(options.tap_sink);
    core_->tap_tick = std::move(options.tap_tick);
    core_->health_changed = std::move(options.health_changed);
    core_->remote_output_ended = std::move(options.remote_output_ended);
    core_->eos_done_cb = std::move(options.eos_done);
    core_->clock_sink = std::move(options.clock_sink);
    core_->stop_request = std::move(options.stop_request);
    if (!core_->stop_request) core_->self_stop = [this] { deactivate(); };  // stop_box without a ROS boundary
    auto& c = *core_;
    internal::expand_target(c.g, c.box_report);   // the run's target: sim bridges (sim-protocol.md)
    internal::expand_trees(c.g, c.box_report);    // tree files -> behavior block descriptors (§4.13)
    internal::expand_sources(c.g, c.box_report);  // URI connections -> plugin instances (§4.8)
    internal::expand_resources(c.g, c.box_report);  // box resources -> resource nodes and bindings (§4.4)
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
        for (auto& bp : core_->blocks) {
            if (bp->driver.joinable()) bp->driver.detach();
            if (bp->writer) bp->writer->detach();
        }
        if (core_->stopper.joinable()) core_->stopper.detach();
        new std::shared_ptr<Core>(core_);  // intentional leak
        return;
    }
    shutdown();
}

std::string Container::tap_record_path() const {
    std::lock_guard<std::mutex> lk(core_->tap_record_mu);
    return core_->recording ? core_->recording->path : std::string();
}

std::shared_ptr<const TapRecording> Container::tap_recording() const {
    std::lock_guard<std::mutex> lk(core_->tap_record_mu);
    return core_->recording;
}

LoadReport Container::validate() const {
    LoadReport r = core_->box_report;
    auto m = internal::resolve(core_->g, r);
    if (r.ok()) internal::check(core_->g, m, r);
    return r;
}

const std::string& Container::box() const { return core_->box_name; }
Mode Container::mode() const { return core_->g.mode; }

const BoxSpec& Container::box_spec() const { return core_->box; }

LifecycleState Container::state() const {
    std::lock_guard<std::mutex> lk(core_->lifecycle_mu);
    return core_->state;
}

LifecycleState Container::state_now() const { return core_->state.load(); }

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
    // Started by fw launch (it sets FW_LAUNCH_PID), which printed the whole graph's warnings before it started any
    // box: this box repeats only those about itself. Started alone, it says them all. Errors are always all said.
    const bool launched = std::getenv("FW_LAUNCH_PID") != nullptr;
    for (const auto& d : r.diagnostics)
        if (d.severity == Severity::warning && (!launched || c.about_this_box(d.where))) c.emit(Severity::warning, d.message);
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
        const auto* d = internal::descriptor_of(blk);
        if (!d || !d->mcap_player || !d->check_replay) continue;
        ReplayBinding rb{blk.files, {}};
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
    c.pool.start(c.box.workers, [core = &c] { core->apply_box_priority("worker"); }, true);  // the pool lives in core
    for (auto& bp : c.blocks)  // plugins' writer threads (§4.8): joined when the blocks go (cleanup)
        if (bp->writer) bp->writer->start(1, [core = &c] { core->apply_box_priority("plugin writer"); });
    c.start_taps();
    c.dispatch = false;
    // Filesystem sources first (§4.8): their values are there when the blocks configure
    {  // plugin paths (§4.8): {box}, and {start} as the system time of this configure
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_r(&t, &tm);
        char start[32];
        std::strftime(start, sizeof start, "%Y%m%d-%H%M%S", &tm);
        c.start_text = start;
        std::string session;  // {session} (§6 M9 R2): reserved only when something uses it
        auto need_session = [&] {
            if (!session.empty()) return true;
            const std::string why = internal::session(c.g.root, c.g.file, session);
            if (!why.empty()) c.emit(Severity::error, "box '" + c.box_name + "': no session: " + why);
            return why.empty();
        };
        for (auto& bp : c.blocks)
            if (bp->plugin) {
                const bool uses = bp->path_pattern.find("{session}") != std::string::npos;
                bp->path = internal::fill_path(bp->path_pattern, c.box_name, start,
                                               uses && need_session() ? session : std::string("{session}"));
            }
        std::shared_ptr<const TapRecording> rec;
        if (c.box.tap_record && !c.g.root.empty() && need_session()) rec = c.make_recording(session);
        else if (c.box.tap_record) c.emit(Severity::error, "box '" + c.box_name + "': taps are not recorded this run (see above); they are still published");
        std::lock_guard<std::mutex> tl(c.tap_record_mu);
        c.recording = rec;
        c.recording_on = static_cast<bool>(rec);
    }
    c.start_watching();  // hot reload (§4.8), until cleanup: before the plugins read their files
    const bool files_ok = c.open_files(c.start_text);  // fw::File and store: (§4.4), before the blocks
    if (!files_ok || !c.run_plugins(HandlerKind::configure) || !c.run_lifecycle(HandlerKind::configure)) {
        c.close_files(false);  // not clean: a user may have failed halfway
        c.stop_watching();
        c.pool.stop();
        c.stop_taps();
        ++c.generation;
        std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
        std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
        c.release_pools();
        c.groups.clear();  // they point into the blocks (§4.3 groups)
        c.blocks.clear();
        c.inputs_by_name.clear();
        return Result::error;
    }
    c.watch_go_live();
    c.state = LifecycleState::inactive;
    return Result::ok;
}

void Container::world_started_over() { core_->started_over = true; }

Result Container::activate() {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.lifecycle_mu);
    if (c.state != LifecycleState::inactive) {
        c.emit(Severity::error, "activate: the box is not inactive");
        return Result::error;
    }
    if (!c.run_plugins(HandlerKind::activate) || !c.run_lifecycle(HandlerKind::activate)) return Result::error;
    // The sim target: the world started over (its time went back), so its data from before, still on its way, is not
    // taken as this epoch's (plan isaac-sim D6): it is stamped at or after the time the box stopped
    {
        const bool over = c.started_over.exchange(false) && c.stopped_at_ns.load() >= 0;
        if (auto ri = std::atomic_load(&c.rosin))
            for (auto& r : *ri) r.stale_gate = over;
    }
    // Filesystem sources sent their values at configure (§4.8); drivers and timers start below (§5)
    {
        const std::int64_t now_ros = c.clock->now().ns;  // input_timeout counts from activate (§5)
        c.ticks_seen_ns = std::numeric_limits<std::int64_t>::min();  // lockstep: the timer has not looked yet
        c.ticks_next_ns = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> bl(bp->mu);
            for (auto& in : bp->in) {
                in.last_seen_ns = now_ros;
                in.timed_out = false;
                in.upstream_ended = false;  // a new round (§4.3 EOS)
                in.sync_last.reset();
                in.wd_armed = false;  // an actuator's watchdog waits for the first command again (§4.7)
            }
            if (bp->actuator) {  // driving again; an emergency latch ends here (§4.7)
                bp->actuator->stopped = false;
                bp->actuator->latched = false;
                bp->actuator->pending.reset();
            }
            if (bp->sim_state) {  // a sim device bridge reads nothing from before (a world that started over)
                std::lock_guard<std::mutex> sl(bp->sim_state->mu);
                for (auto& m : bp->sim_state->latest) m.reset();
            }
            if (bp->sync) {
                bp->sync->formed = false;
                bp->sync->lost_unformed = false;
                bp->sync->no_group_warned = false;
            }
        }
        for (auto& bp : c.blocks) {
            c.set_health(*bp, HealthSource::input, Health::ok, {});
            c.set_health(*bp, HealthSource::ticks, Health::ok, {});
            c.set_health(*bp, HealthSource::actuator, Health::ok, {});
            if (bp->bt) {  // per activation (§4.13)
                bp->bt->overflow_warned = false;
                bp->bt->bad_status_warned = false;
            }
        }
        std::lock_guard<std::mutex> bl(c.box_health_mu);
        c.box_error.clear();  // a stop_box stop, or a cleanup failure, is over once the box runs again
    }
    c.stop_pending = false;
    c.eos_reset();  // a new round (§4.3)
    c.replay_lossless = false;
    c.replay_last_ns = 0;
    c.dispatch = !c.before_start;
    c.sources_on = true;
    {
        std::lock_guard<std::mutex> lk(c.tap_mu);
        for (auto& tp : c.taps)
            if (tp->res) c.start_resource_tap(*tp);
    }
    bool start = true;
    if (c.before_start) {
        start = c.before_start();
        c.dispatch = true;
        for (auto& bp : c.blocks)  // what arrived meanwhile
            if (auto w = c.claim(*bp)) c.post(std::move(*w));
    }
    if (start) {
        c.start_timer();
        c.start_drivers();
        c.start_groups();  // after every member activated (§4.3 groups)
        for (auto& bp : c.blocks)  // a device that is not opened (a replay or job) has nothing to read: it ends (§4.7)
            if (bp->dev && !bp->dev->drive && bp->desc->device_reads()) c.driver_ended(*bp);
    }
    internal::box_activated();
    c.thread_baseline_now();
    c.state = LifecycleState::active;
    return start ? Result::ok : Result::error;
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
    if (c.g.target == Target::sim) c.stopped_at_ns = c.clock->now().ns;  // a reset: what is stamped later is from before it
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
    // Groups stop after their running cycle; their actuators' SAFE_STOP comes before the drain (§4.3 groups)
    if (!c.stop_groups_until(deadline)) {
        c.stop_timer();
        c.state = LifecycleState::needs_restart;
        return Result::restart_required;
    }

    // 2. drain: process everything already in the box until it is quiescent (§4.3). Once quiescent, endings
    // that can still produce data come first, each followed by another drain: (a) sync groups: complete ones, then SYNC_TIMEOUT,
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
        // (a) sync groups
        bool sync_ran = false;
        for (auto& bp : c.blocks) {
            if (!bp->sync) continue;
            bool runnable;
            {
                std::lock_guard<std::mutex> blk(bp->mu);
                runnable = c.sync_flush(*bp);
            }
            if (!runnable) continue;
            if (auto w = c.claim(*bp)) {  // a block that cannot run any more leaves them to step c
                sync_ran = true;
                c.post(std::move(*w));
            }
        }
        if (sync_ran) continue;  // they may emit what other blocked data waits for: drain again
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
        // Behavior blocks whose root is RUNNING halt, and their halted outputs drain like the rest (§4.13)
        if (c.halt_running_trees()) continue;
        // (c) the rest of the blocked data
        std::uint64_t discarded = 0;
        for (auto& bp : c.blocks) {
            std::lock_guard<std::mutex> blk(bp->mu);
            discarded += Core::discard_blocked(*bp);
        }
        if (discarded) {
            c.discarded_blocked += discarded;
            c.emit(Severity::warning, "deactivate: discarded " + std::to_string(discarded) +
                                          " blocked item(s): sync items that never paired, or latest inputs that never arrived");
        }
        break;
    }
    // The tap queue (§4.10): only for the rest of stop_timeout; what is left is dropped, never a restart
    // The tap thread drops what is still queued (counted, and warned once it got to them); the item it is writing
    // finishes. Deactivate does not wait for that.
    if (!c.wait_taps_until(deadline)) c.tq_discard.store(c.tq.tail(), std::memory_order_release);
    c.stop_timer();
    c.dispatch = false;

    // 3. lifecycle callback, then the filesystem plugins' (they serve the blocks to the end)
    c.run_lifecycle(HandlerKind::deactivate);
    c.run_plugins(HandlerKind::deactivate);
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
    c.stop_watching();  // no reload while the plugins clean up
    const bool users_clean = c.run_lifecycle(HandlerKind::cleanup);
    c.run_plugins(HandlerKind::cleanup);
    c.close_files(users_clean);  // after all users (§4.4): the clean mark, store: saved
    c.pool.stop();
    c.stop_taps();  // the queue is empty or was dropped by deactivate
    ++c.generation;  // replies to calls of this run are ignored from now on
    std::unique_lock<std::shared_timed_mutex> ingress(c.ingress_mu);
    std::unique_lock<std::shared_timed_mutex> blocks(c.blocks_mu);
    c.release_pools();
    c.groups.clear();  // they point into the blocks (§4.3 groups)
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
    // §4.3: after the input ended nothing it brings may trigger; checked and delivered under the gate (RemoteGate)
    auto& gate = c.remote_gates[remote_in];
    {
        std::lock_guard<std::mutex> gl(gate.mu);
        if (!gate.closed) {
            count(&RemoteInRt::received);
            c.deliver_and_post(c.model.remote_in_targets[remote_in], msg);
            return PushResult::accepted;
        }
    }
    count(&RemoteInRt::after_end);
    if (!gate.said.exchange(true))
        c.emit(Severity::warning, "input " + c.model.remote_in[remote_in].topic + ": a message came after its end (its sender's "
                                  "last message did not arrive within eos_timeout); box '" + c.box_name +
                                  "' turns away what comes on it until the next activate (see after_end in its input statistics)");
    return PushResult::ended;
}

// ---- the ROS boundary's ingress (§8 ROS 邊界的執行緒) ----
// One lane per subscription: items run on the box's workers in the order posted, one at a time, at most
// kIngressRun in a row before the lane goes to the back of the pool (as a block that keeps finding work, §4.3)
class IngressLane : public std::enable_shared_from_this<IngressLane> {
public:
    IngressLane(std::shared_ptr<Container::Core> core, std::size_t depth) : core_(std::move(core)), depth_(std::max<std::size_t>(depth, 1)) {}

    bool post(std::function<void()> work, std::function<void()> dropped) {
        auto& c = *core_;
        if (!c.sources_on) return false;
        std::function<void()> gone;
        bool start = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (q_.size() >= depth_) {  // the newest takes the oldest one's place (and its unfinished count)
                gone = std::move(q_.front().dropped);
                q_.pop_front();
            } else {
                c.outstanding.fetch_add(1);  // before it is visible: quiescence never misses it
            }
            q_.push_back({std::move(work), std::move(dropped)});
            if (!running_) running_ = start = true;
        }
        if (gone) gone();
        if (start) c.pool.post([self = shared_from_this()] { self->run(); });
        return true;
    }

private:
    static constexpr int kIngressRun = 16;
    struct Item {
        std::function<void()> work, dropped;
    };

    void run() {
        auto& c = *core_;
        for (int n = 0;; ++n) {
            Item it;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (q_.empty()) {
                    running_ = false;
                    return;
                }
                if (n == kIngressRun) {
                    c.pool.post([self = shared_from_this()] { self->run(); });
                    return;
                }
                it = std::move(q_.front());
                q_.pop_front();
            }
            try {
                it.work();
            } catch (...) {  // the ROS layer's work reports its own failures; nothing may escape a worker
            }
            c.finished_one();
        }
    }

    std::shared_ptr<Container::Core> core_;
    const std::size_t depth_;
    std::mutex mu_;
    std::deque<Item> q_;
    bool running_ = false;  // a task of this lane is in the pool or running
};

std::shared_ptr<IngressLane> Container::ingress_lane(std::size_t depth) {
    return std::make_shared<IngressLane>(core_, depth);
}

bool Container::post_ingress(IngressLane& lane, std::function<void()> work, std::function<void()> dropped) {
    return lane.post(std::move(work), std::move(dropped));
}

Time Container::now() const { return core_->clock->now(); }

void Container::note_remote(std::size_t remote_in, RemoteEvent e, std::uint64_t n) {
    auto rin = std::atomic_load(&core_->rin);
    if (remote_in >= rin->size()) return;
    auto& r = (*rin)[remote_in];
    switch (e) {
        case RemoteEvent::lost: r.lost.add(n); break;
        case RemoteEvent::type_mismatch: r.type_mismatch.add(n); break;
        case RemoteEvent::malformed: r.malformed.add(n); break;
        case RemoteEvent::dropped: r.dropped.add(n); break;
    }
}

void Container::remote_link_state(std::size_t remote_in, bool ok, const std::string& message) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (remote_in >= c.model.remote_in_targets.size()) return;
    for (const auto& t : c.model.remote_in_targets[remote_in])
        if (t.block < c.blocks.size())
            c.set_health(*c.blocks[t.block], HealthSource::ros, ok ? Health::ok : Health::error, ok ? std::string() : message);
}

PushResult Container::push_ros(std::size_t ros_in, std::shared_ptr<void> payload, std::optional<Time> header_stamp,
                               std::optional<Time> received) {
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
        case RosStamp::header_or_receive: stamp = zero ? (received ? *received : c.clock->now()) : *header_stamp; break;
        case RosStamp::world: stamp = header_stamp ? *header_stamp : received ? *received : c.clock->now(); break;
        default: stamp = received ? *received : c.clock->now(); break;
    }
    if (rs.stale_gate.load(std::memory_order_relaxed) && header_stamp) {  // judged by the time the world wrote
        if (header_stamp->ns >= c.stopped_at_ns.load()) {
            rs.old_epoch.add();
            return PushResult::old_epoch;
        }
        rs.stale_gate = false;  // the new epoch's data has come
    }
    rs.received.add();
    const auto& ref = c.model.ros_in_ref[ros_in];
    if (auto& sim = c.blocks[ref.block]->sim_state) {  // a sim device bridge: kept until it is read
        sim->store(ref.port, AnyMsg{ep.type, stamp, nullptr, std::move(payload)});
        return PushResult::accepted;
    }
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
    if (e == RosEvent::dropped) {
        r.dropped.add();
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
        case RosStamp::world: return "world";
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
        case PushResult::old_epoch: return "old_epoch";
        case PushResult::ended: return "ended";
    }
    return "?";
}

void Container::remote_input_ended(std::size_t remote_in) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (remote_in >= c.remote_ended.size() || !c.sources_on) return;
    {  // first: what is pushed from now on is turned away, what was pushed is queued and seen by the evaluation
        std::lock_guard<std::mutex> gl(c.remote_gates[remote_in].mu);
        c.remote_gates[remote_in].closed = true;
    }
    Core::EosFlux flux(c);
    Core::EosNotes n;
    {
        std::lock_guard<std::mutex> el(c.eos_mu);
        if (c.remote_ended[remote_in]) return;
        c.remote_ended[remote_in] = 1;
        c.eos_any = true;
        for (const auto& t : c.model.remote_in_targets[remote_in]) {
            auto& tb = *c.blocks[t.block];
            if (t.port < tb.in_ended.size() && tb.desc->inputs[t.port].trigger != Trigger::latest) tb.in_ended[t.port] = 1;
            tb.eos_touched = true;
            if (t.port < tb.in.size()) c.mark_upstream_ended(tb.in[t.port]);
        }
    }
    c.warn_remote_loss(remote_in);
    c.eos_dispatch(n);
    c.eos_eval();
}

bool Container::eos_done() const { return core_->eos_complete && core_->remote_ends_pending == 0; }

void Container::reload_file(const std::string& path) { core_->file_changed(path); }

bool Container::settled(Time t) {
    auto& c = *core_;
    if (!c.sources_on || c.ticks_seen_ns.load() < t.ns) return false;
    {
        std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
        for (auto& gp : c.groups) {
            std::lock_guard<std::mutex> gl(gp->mu);
            if (gp->stop || gp->ended || gp->exited) continue;
            if (gp->seen_ns.load() < t.ns) return false;
        }
    }
    const SteadyTime now = Steady::now();
    return c.wait_quiescent_until(now) && c.wait_taps_until(now) && c.wait_quiescent_until(now);
}

std::optional<Time> Container::next_due() {
    auto& c = *core_;
    std::optional<std::int64_t> next;
    auto take = [&](std::int64_t ns) {
        if (ns > 0 && (!next || ns < *next)) next = ns;
    };
    take(c.ticks_next_ns.load());
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    for (auto& gp : c.groups) {
        std::lock_guard<std::mutex> gl(gp->mu);
        if (!gp->stop && !gp->ended && !gp->exited) take(gp->next_ns.load());
    }
    for (auto& bp : c.blocks) {
        std::lock_guard<std::mutex> bl(bp->mu);
        if (bp->ended) continue;
        for (const auto& in : bp->in) {
            if (in.upstream_ended) continue;
            if (in.timeout_ns && !in.timed_out) take(in.last_seen_ns + *in.timeout_ns + 1);  // input_timeout
            if (bp->actuator && !bp->actuator->stopped && in.watchdog_ns && in.wd_armed)
                take(in.wd_last_ns + *in.watchdog_ns + 1);  // WATCHDOG
        }
    }
    if (!next) return std::nullopt;
    return Time{*next};
}

Container::FlowCounts Container::flow_counts() const {
    auto& c = *core_;
    FlowCounts f;
    if (auto ri = std::atomic_load(&c.rosin))
        for (const auto& r : *ri)
            f.ros_in.push_back(r.received.get() + r.zero_stamp.get() + r.not_active.get() + r.malformed.get() + r.dropped.get() +
                               r.old_epoch.get());
    if (auto ro = std::atomic_load(&c.rosout))
        for (const auto& r : *ro) f.ros_out.push_back(r.sent.get() + r.failed.get());
    if (auto ri = std::atomic_load(&c.rin))
        for (const auto& r : *ri)
            f.remote_in.push_back(r.received.get() + r.lost.get() + r.not_active.get() + r.type_mismatch.get() +
                                  r.malformed.get() + r.dropped.get() + r.after_end.get());
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    for (const auto& r : c.rout) f.remote_out.push_back(r.sent.get() + r.failed.get());
    return f;
}

void Container::clock_changed() {
    core_->kick_timer();
    std::shared_lock<std::shared_timed_mutex> lk(core_->blocks_mu, std::try_to_lock);  // groups poll anyway
    if (lk.owns_lock())
        for (auto& gp : core_->groups) gp->wake();  // a cycle may be due on the simulated clock (§4.3 groups)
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
        if (auto why = internal::tap_problem(*bp->desc, blk, port, record, c.box_name, c.box.tap_record); !why.empty())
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

std::string Container::set_resource_tap(const std::string& resource, bool record, bool publish, Duration period) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    for (auto& bp : c.blocks) {
        if (!bp->resource || bp->name != resource) continue;
        const bool on = record || publish;
        if (on)
            if (auto why = internal::resource_tap_problem(*bp->desc, resource, record, period, c.box_name, c.box.tap_record);
                !why.empty())
                return why;
        std::lock_guard<std::mutex> tl(c.tap_mu);
        if (bp->resource->file) return "tap on resource '" + resource + "': it is a fw::File; a file is not tapped";
        TapRt& t = c.resource_tap_of(*bp);
        if (on) t.period_ns = period.count();
        c.start_resource_tap(t);  // sampled from now on
        t.record = record;
        t.publish = publish;
        lk.unlock();
        c.kick_timer();
        return {};
    }
    return "tap on resource '" + resource + "': box '" + c.box_name + "' has no resource of that name";
}

std::string Container::set_trace_tap(const std::string& block, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    if (record && !c.box.tap_record)
        return "trace tap on '" + block + "': recording needs tap_record: true, and box '" + c.box_name + "' does not set it";
    for (auto& bp : c.blocks) {
        if (bp->name != block) continue;
        if (!bp->bt) return "trace tap on '" + block + "': it is not a behavior block (§4.13)";
        bool was;
        {
            std::lock_guard<std::mutex> tl(c.tap_mu);
            was = Core::tap_on(bp->bt->trace.load());
            c.set_trace_taps(*bp, record, publish);
        }
        // Tree info and a checkpoint, sent by the tree's thread (§6 M9 S1-3); activate sends them otherwise
        if (!was && (record || publish) && c.state == LifecycleState::active) {
            bp->bt->want_tap_on = true;
            c.ask_tree(*bp);
        }
        return {};
    }
    return "trace tap on '" + block + "': block '" + block + "' is not in box '" + c.box_name + "'";
}

std::string Container::set_key_tap(const std::string& key, bool record, bool publish) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    if (record && !c.box.tap_record)
        return "tap on key '" + key + "': recording needs tap_record: true, and box '" + c.box_name + "' does not set it";
    for (auto& bp : c.blocks) {
        if (!bp->bt || key.compare(0, bp->name.size() + 1, bp->name + "/") != 0) continue;
        const auto slot = Core::key_slot(*bp, key);
        if (!slot) return "tap on key '" + key + "': behavior block '" + bp->name + "' has no such key";
        std::lock_guard<std::mutex> tl(c.tap_mu);
        TapRt* t = c.key_tap_of(*bp, *slot);
        if (!t)
            return "tap on key '" + key + "': its type " + std::string(bp->bt->plan->slots[*slot].type) +
                   " is an in-process type without a view; it cannot be tapped (§4.10)";
        const bool was = Core::tap_on(t);
        t->record = record;
        t->publish = publish;
        // Its current value, sent by the tree's thread (§6 M9 D3); activate sends it otherwise
        if (!was && (record || publish) && c.state == LifecycleState::active) {
            bp->bt->key_resend[*slot] = true;
            bp->bt->want_keys = true;
            c.ask_tree(*bp);
        }
        return {};
    }
    return "tap on key '" + key + "': write it block/key, with a behavior block of box '" + c.box_name + "'";
}

std::string Container::set_stream(StreamKind kind, const std::string& name, bool on) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.blocks.empty()) return "box '" + c.box_name + "' is not configured";
    const bool active = c.state == LifecycleState::active;
    switch (kind) {
        case StreamKind::output: {
            std::string blk, port;
            if (!internal::split_port_ref(name, blk, port)) return "stream '" + name + "': outputs are written block.port";
            for (auto& bp : c.blocks) {
                if (bp->name != blk) continue;
                if (auto why = internal::tap_problem(*bp->desc, blk, port, false, c.box_name, c.box.tap_record); !why.empty())
                    return why;
                for (std::size_t j = 0; j < bp->desc->outputs.size(); ++j)
                    if (bp->desc->outputs[j].name == port) {
                        std::lock_guard<std::mutex> tl(c.tap_mu);
                        c.tap_of(*bp, j).stream = on;
                    }
                return {};
            }
            return "stream '" + name + "': block '" + blk + "' is not in box '" + c.box_name + "'";
        }
        case StreamKind::trace:
            for (auto& bp : c.blocks) {
                if (bp->name != name) continue;
                if (!bp->bt) return "stream of the trace of '" + name + "': it is not a behavior block (§4.13)";
                bool was;
                {
                    std::lock_guard<std::mutex> tl(c.tap_mu);
                    auto ts = c.trace_taps_of(*bp);
                    was = ts[2]->stream;
                    for (TapRt* t : ts) t->stream = on;
                }
                // The watcher starts from tree info and a checkpoint (§6 M9 C3), sent by the tree's thread
                if (on && !was && active) {
                    bp->bt->want_tap_on = true;
                    c.ask_tree(*bp);
                }
                return {};
            }
            return "stream of the trace of '" + name + "': block '" + name + "' is not in box '" + c.box_name + "'";
        case StreamKind::key:
            for (auto& bp : c.blocks) {
                if (!bp->bt || name.compare(0, bp->name.size() + 1, bp->name + "/") != 0) continue;
                const auto slot = Core::key_slot(*bp, name);
                if (!slot) return "stream of key '" + name + "': behavior block '" + bp->name + "' has no such key";
                bool was;
                {
                    std::lock_guard<std::mutex> tl(c.tap_mu);
                    TapRt* t = c.key_tap_of(*bp, *slot);
                    if (!t)
                        return "stream of key '" + name + "': its type " + std::string(bp->bt->plan->slots[*slot].type) +
                               " is an in-process type without a view; it cannot be tapped (§4.10)";
                    was = t->stream;
                    t->stream = on;
                }
                if (on && !was && active) {  // its current value (§6 M9 D3)
                    bp->bt->key_resend[*slot] = true;
                    bp->bt->want_keys = true;
                    c.ask_tree(*bp);
                }
                return {};
            }
            return "stream of key '" + name + "': write it block/key, with a behavior block of box '" + c.box_name + "'";
        case StreamKind::resource:
            for (auto& bp : c.blocks) {
                if (!bp->resource || bp->name != name) continue;
                if (bp->resource->file) return "stream of resource '" + name + "': it is a fw::File; a file is not tapped";
                if (auto why = internal::resource_tap_problem(*bp->desc, name, false, Duration{1}, c.box_name, c.box.tap_record); !why.empty()) return why;
                std::lock_guard<std::mutex> tl(c.tap_mu);
                TapRt& t = c.resource_tap_of(*bp);
                if (on && t.period_ns.load() <= 0)
                    return "stream of resource '" + name + "': a resource tap needs a period, and none was given; turn its "
                           "tap on with a period first (taps: in the graph, or the editor), then stream it";
                const bool was = t.on();
                t.stream = on;
                if (on) t.resample = true;
                if (on && !was) c.start_resource_tap(t);
                lk.unlock();
                c.kick_timer();
                return {};
            }
            return "stream of resource '" + name + "': box '" + c.box_name + "' has no resource of that name";
    }
    return "unknown stream kind";
}

void Container::clear_streams() {
    auto& c = *core_;
    std::lock_guard<std::mutex> tl(c.tap_mu);
    for (auto& t : c.taps) t->stream = false;
}

void Container::stream_resend(StreamKind kind, const std::string& name) {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    if (c.state != LifecycleState::active) return;  // activate sends them anyway
    for (auto& bp : c.blocks) {
        if (kind == StreamKind::trace && bp->name == name && bp->bt) {
            bp->bt->resend_info = true;
            bp->bt->resync = true;  // a RESYNC checkpoint (S1-4), also after the stream dropped some (S5-6)
            c.ask_tree(*bp);
            return;
        }
        if (kind == StreamKind::key && bp->bt && name.compare(0, bp->name.size() + 1, bp->name + "/") == 0) {
            if (const auto slot = Core::key_slot(*bp, name)) {
                bp->bt->key_resend[*slot] = true;
                bp->bt->want_keys = true;
                c.ask_tree(*bp);
            }
            return;
        }
        if (kind == StreamKind::resource && bp->resource && bp->name == name) {
            if (TapRt* t = bp->resource->tap.load()) t->resample = true;
            return;
        }
    }
}

void Container::set_stream_sink(std::function<void(const StreamItem&)> sink) {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.stream_mu);
    c.stream_sink = std::move(sink);
}

std::vector<Container::Tappable> Container::tappables() const {
    auto& c = *core_;
    std::shared_lock<std::shared_timed_mutex> lk(c.blocks_mu);
    std::vector<Tappable> r;
    const std::string pre = "/fw/tap/" + c.box_name + "/";
    for (auto& bp : c.blocks) {
        if (bp->resource) {
            if (bp->resource->file || !internal::resource_tap_problem(*bp->desc, bp->name, false, Duration{1}, c.box_name, c.box.tap_record).empty()) continue;
            const auto& p = *bp->resource->port;
            const TapRt* t = bp->resource->tap.load();
            r.push_back({StreamKind::resource, bp->name, pre + bp->name, std::string(p.wire.empty() ? p.view : p.wire),
                         t && t->period_ns.load() > 0});
            continue;
        }
        for (const auto& p : bp->desc->outputs)
            if (internal::tap_problem(*bp->desc, bp->name, p.name, false, c.box_name, c.box.tap_record).empty())
                r.push_back({StreamKind::output, bp->name + "." + p.name, pre + bp->name + "/" + p.name,
                             std::string(p.wire.empty() ? p.view : p.wire), false});
        if (!bp->bt) continue;
        r.push_back({StreamKind::trace, bp->name, pre + bp->name + "/_trace", std::string(type_info<BtTrace>().wire), false});
        const auto& slots = bp->bt->plan->slots;
        for (std::size_t k = 0; k < slots.size(); ++k) {
            const auto& sp = bp->bt->slot_port[k];
            if (!sp.codec && !sp.view_codec) continue;
            r.push_back({StreamKind::key, bp->name + "/" + slots[k].name, pre + bp->name + "/_key/" + slots[k].name,
                         std::string(sp.codec ? sp.wire : sp.view), false});
        }
    }
    return r;
}

std::vector<TapEndpoint> Container::taps() const {
    auto& c = *core_;
    std::lock_guard<std::mutex> lk(c.tap_mu);
    std::vector<TapEndpoint> r;
    for (const auto& t : c.taps) {
        TapEndpoint ep = t->ep;
        ep.record = t->record;
        ep.publish = t->publish;
        ep.stream = t->stream;
        ep.period = Duration{t->period_ns.load()};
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
        if (bp->actuator) {  // §4.7
            ActuatorStats es;
            es.block = bp->name;
            {
                std::lock_guard<std::mutex> bl(bp->mu);
                es.latched = bp->actuator->latched;
            }
            for (std::size_t r = 0; r < kStopReasons; ++r) es.safe_stops[r] = bp->actuator->safe_stops[r].get();
            es.latched_commands = bp->actuator->latched_commands.get();
            es.watchdog_trips = bp->actuator->watchdog_trips.get();
            s.actuators.push_back(std::move(es));
        }
        if (bp->dev) {  // §4.7
            DeviceStats ds;
            ds.block = bp->name;
            ds.drives = bp->dev->drive;
            ds.writes = bp->dev->writes.get();
            ds.write_errors = bp->dev->write_errors.get();
            ds.reads = bp->dev->reads.get();
            ds.read_errors = bp->dev->read_errors.get();
            ds.suppressed = bp->dev->suppressed.get();
            s.devices.push_back(std::move(ds));
        }
        if (bp->is_driver()) continue;
        for (std::size_t i = 0; i < bp->in.size(); ++i) {
            const auto& in = bp->in[i];
            s.ports.push_back({bp->name, in.name, in.received.get(), in.dropped.get(), in.coalesced.get(), in.discarded.get(),
                               in.expired.get(), in.track, in.records.load(std::memory_order_relaxed), in.wait.snapshot(),
                               in.blocked.snapshot(), in.sync_unmatched.get(), in.sync_out_of_order.get()});
        }
        if (bp->sync)
            s.syncs.push_back({bp->name, bp->sync->groups.get(), bp->sync->timeouts.get(), bp->sync->ready_dropped.get(),
                               bp->sync->span.snapshot()});
        for (std::size_t k = 0; k < bp->calls.size(); ++k) {
            const auto& cr = bp->calls[k];
            s.calls.push_back({bp->name, bp->desc->calls[k].name, cr.sent.get(), cr.ok.get(), cr.failed.get(), cr.timeouts.get(),
                               cr.unavailable.get(), cr.busy.get(), cr.abandoned.get(), cr.late.get(), cr.orphaned.get()});
        }
        if (bp->writer) {  // a plugin's writes (§4.8)
            PluginWriteStats pw;
            pw.block = bp->name;
            for (const auto& hr : bp->h) pw.writes += hr.calls.get();
            for (std::size_t i = 0; i < bp->n_in; ++i) pw.dropped += bp->in[i].dropped.get();
            pw.bytes = bp->bytes_written.get();
            pw.write = bp->write_time.snapshot();
            {
                std::lock_guard<std::mutex> bl(bp->mu);
                pw.max_queued = bp->max_queued;
            }
            for (const auto& h : s.health)
                if (h.block == bp->name && h.health != Health::ok) pw.last_error = h.message;
            s.plugin_writes.push_back(std::move(pw));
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
                                   r.type_mismatch.get(), r.malformed.get(), r.dropped.get(), r.after_end.get()});
        }
    }
    {
        auto ri = std::atomic_load(&c.rosin);
        for (std::size_t i = 0; i < ri->size() && i < c.model.ros_in.size(); ++i) {
            const auto& r = (*ri)[i];
            const auto& ep = c.model.ros_in[i];
            s.ros_in.push_back({ep.block, ep.port, ep.topic, r.received.get(), r.zero_stamp.get(), r.not_active.get(),
                                r.malformed.get(), r.qos_incompatible.get(), r.dropped.get(), r.old_epoch.get()});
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
            s.taps.push_back({t->ep.block, t->ep.port, t->ep.topic, t->record, t->publish, t->stream, t->queued.get(), t->written.get(),
                              t->dropped.get(), t->failed.get(), t->stamp_invalid.get(), t->bytes.get(), t->sampled.get(),
                              t->unchanged.get()});
    }
    for (auto& bp : c.blocks)
        s.threads.push_back({bp->name, bp->threads, bp->pool_size.load(), bp->configure_created});
    for (auto& bp : c.blocks) {  // behavior blocks (§4.13 T1): the snapshot of the last tick asked for
        if (!bp->bt) continue;
        auto& bt = *bp->bt;
        std::shared_ptr<const BehaviorRt::Snapshot> snap;
        {
            std::lock_guard<std::mutex> sl(bt.snap_mu);
            snap = bt.snapshot;
        }
        c.ask_snapshot(*bp);  // the next tick makes a new one, or a work item if the tree is idle
        TreeStats t = snap ? snap->stats : TreeStats{};
        t.block = bp->name;
        t.tree = bt.tree ? bt.tree->path : std::string();
        t.sha256 = bt.tree ? bt.tree->sha256 : std::string();
        t.files.clear();
        if (bt.plan)
            for (const auto& f : bt.plan->files) t.files.push_back({f.path, f.sha256});
        if (snap && snap->since) t.root_running = Duration(std::max<std::int64_t>(c.clock->now().ns - snap->since->ns, 0));
        s.trees.push_back(std::move(t));
    }
    for (auto& bp : c.blocks) {
        if (!bp->resource) continue;
        auto& r = *bp->resource;
        std::uint64_t version;
        {
            std::lock_guard<std::mutex> rl(r.mu);
            version = r.version;
        }
        ResourceStats rs{r.name, std::string(r.type), r.reads.get(), r.writes.get(), version, r.wait.snapshot(), r.hold.snapshot()};
        if (r.versioned) {
            const auto t = c.tiles_of(r);
            rs.versioned = true;
            rs.tiles = t.tiles;
            rs.bytes = t.bytes;
            rs.retained_tiles = t.retained_tiles;
            rs.retained_bytes = t.retained_bytes;
        }
        s.resources.push_back(std::move(rs));
    }
    {
        const auto t = detail::tile_totals();
        s.tiles_total = t.tiles;
        s.tile_bytes_total = t.bytes;
    }
    {
        std::lock_guard<std::mutex> tl(c.thread_mu);
        s.process_threads = {c.thread_baseline >= 0 && internal::active_boxes() <= 1, c.thread_current, c.thread_baseline,
                             c.fw_threads.load() - c.fw_threads_at_baseline, c.thread_allowed};
    }
    for (const auto& gp : c.groups)  // §4.3 groups
        if (!gp->implicit)
            s.groups.push_back({gp->name, Duration(gp->period_ns), gp->cycles.get(), gp->late_starts.get(), gp->overruns.get(),
                            gp->skipped.get(), gp->aborted.get(), gp->start_delay.snapshot(), gp->cycle_time.snapshot(),
                            Duration(gp->longest_gap.get())});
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
