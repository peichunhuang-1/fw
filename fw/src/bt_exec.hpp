#pragma once

// The executor of a behavior block's tree: built-in nodes with BT.CPP 4.11's semantics, the
// blackboard, halt, timers and the framework ticks nodes ask for. It runs a TreePlan; what the container provides
// (the clock, sending outputs, resources) comes through TreeHost. Not thread-safe: the host runs one tick at a time
// and never calls set_input during one (the behavior block is not reentrant).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fw/bt.hpp"
#include "fw/descriptor.hpp"
#include "bt_plan.hpp"
#include "stats.hpp"

namespace fw {
class Context;
}  // namespace fw

namespace fw::internal {

class TreeHost {
public:
    virtual ~TreeHost() = default;
    virtual Time now() = 0;                                      // the ROS clock
    virtual void emit(std::size_t output, const AnyMsg& m) = 0;  // a root output was written (sent at once)
    // The root completed (SUCCESS / FAILURE): the `status` output
    virtual void status(bt::Status result, std::uint64_t tick_seq, std::uint64_t root_ticks) = 0;
    virtual void* resource(std::size_t resource, bool write) = 0;  // the tree's resource, for one leaf call
    virtual Context* context() = 0;
    virtual bool tracing() { return false; }  // record status changes for BtTrace
    // A leaf threw (exception) or returned a status its kind cannot (bad_status); lifecycle: in ON_DEACTIVATE /
    // ON_CLEANUP (ON_CONFIGURE / ON_ACTIVATE throw out of configure() / activate())
    enum class LeafError { exception, bad_status, lifecycle };
    virtual void leaf_error(std::size_t /*node*/, LeafError /*kind*/, const std::string& /*what*/) {}
    // A leaf's handler returned (ok: it did not throw); after every call that asked for resources, lifecycle
    // callbacks included: a versioned writer's copy is published here
    virtual void leaf_done(std::size_t /*node*/, bool /*ok*/) {}
    // A key was written or cleared (value empty), for key taps
    virtual void key_written(std::size_t /*slot*/, const AnyMsg& /*value*/) {}
};

// Per node; relaxed atomics, read by the statistics without a lock
struct BtNodeStats {
    Counter ticks, success, failure, running, skipped;
    Counter missing_input, bad_status, exceptions;
    std::atomic<std::uint8_t> status{0};       // bt::Status now
    std::atomic<std::uint8_t> last_result{0};  // the last status it returned
    std::atomic<std::uint64_t> last_tick{0};   // the tick that last ticked it (1, 2, ...; 0: never)
    Counter exec_total_ns;                     // leaves: time in their handlers (ticks and halts)
    MaxNs exec_max_ns;
};

struct BtKey {
    AnyMsg value;           // empty: no value
    std::uint64_t seq = 0;  // write count since activate (a write of the same value counts)
};

class TreeExec {
public:
    TreeExec(std::shared_ptr<const TreePlan> plan, TreeHost& host);
    ~TreeExec();
    TreeExec(const TreeExec&) = delete;
    TreeExec& operator=(const TreeExec&) = delete;

    // Lifecycle: one instance per leaf, its callbacks in preorder. configure throws (naming the node) when a
    // leaf's ON_CONFIGURE does; activate starts from IDLE with the inputs' and blackboard's init; deactivate halts the
    // tree (stamp: now), then clears the blackboard
    void configure();
    void activate();
    void deactivate();
    void cleanup();

    void set_input(std::size_t input, AnyMsg m);  // a root input arrived (no tick)
    bt::Status tick(Time stamp);                  // one tick from the root
    void halt(Time stamp);                        // halts the whole tree

    // Timers (Delay, Sleep, Timeout): the earliest deadline; the host ticks the tree once it passed
    std::optional<Time> next_deadline() const;
    void clock_reset(Time now);                // the clock jumped back: running timers start over from now
    bool wants_tick() const { return wake_; }  // a node asked for a framework tick during the last tick

    // Inspection
    const TreePlan& plan() const { return *plan_; }
    const BtKey& key(std::size_t slot) const { return bb_[slot]; }
    bt::Status node_status(std::size_t node) const { return st_[node].status; }
    const BtNodeStats& stats(std::size_t node) const { return stats_[node]; }
    std::uint64_t tick_seq() const { return tick_seq_; }
    std::optional<Time> root_running_since() const { return root_since_; }
    std::uint64_t root_running_since_tick() const { return root_since_tick_; }  // 0: the root is not RUNNING
    std::vector<std::pair<std::uint32_t, bt::Status>> take_trace() { return std::exchange(trace_, {}); }
    // While tracing: the nodes ticked in the last tick, each once, in the order first ticked
    std::vector<std::uint32_t> take_ticked() { return std::exchange(ticked_, {}); }

private:
    struct State {
        bt::Status status = bt::Status::IDLE;
        std::size_t idx = 0, skipped = 0;
        int running_child = -1;
        std::int64_t count = 0;       // Repeat / Retry
        std::vector<bool> completed;  // Parallel / ParallelAll
        std::size_t successes = 0, failures = 0;
        bool started = false, complete = false;  // Delay / Timeout
        std::optional<Time> deadline;
        bool still = false;      // SkipUnlessUpdated / WaitValueUpdate: its child is running
        std::uint64_t seen = 0;  // ... the entry's last write seen
        bool done = false;       // RunOnce
        bt::Status returned = bt::Status::IDLE;
    };

    std::shared_ptr<const TreePlan> plan_;
    TreeHost& host_;
    std::vector<BtKey> bb_;
    std::vector<State> st_;
    std::unique_ptr<BtNodeStats[]> stats_;
    std::vector<std::unique_ptr<BlockInstance>> inst_;  // per node: its leaf's instance
    struct Handlers {
        std::size_t tick = kNoSlot, start = kNoSlot, running = kNoSlot, halted = kNoSlot;
    };
    std::vector<Handlers> h_;
    Time stamp_{}, now_{};
    std::uint64_t tick_seq_ = 0, root_ticks_ = 0;
    std::optional<Time> root_since_;
    std::uint64_t root_since_tick_ = 0;
    bool wake_ = false, tracing_ = false;
    std::vector<std::pair<std::uint32_t, bt::Status>> trace_;
    std::vector<std::uint32_t> ticked_;

    bt::Status exec(std::size_t n);  // BT.CPP's executeTick
    bt::Status tick_node(std::size_t n);
    bt::Status leaf(std::size_t n);
    void set(std::size_t n, bt::Status s);
    void reset(std::size_t n) { set(n, bt::Status::IDLE); }
    void halt_node(std::size_t n);
    void halt_child(std::size_t c);  // BT.CPP's haltChild / resetChild: halts it when RUNNING, then IDLE
    void reset_children(std::size_t n);
    void write(std::size_t slot, AnyMsg m);
    void clear_key(std::size_t slot);
    // A leaf's Invocation: inputs point at the keys' values (local: literals and INITs; hold: extra references)
    void prepare(std::size_t n, Invocation& inv, std::vector<AnyMsg>& local, std::vector<AnyMsg>& hold);
    // Calls a leaf's handler; false when it threw (counted, reported)
    bool call(std::size_t n, std::size_t handler, Invocation& inv);
    void store(std::size_t n, Invocation& inv);  // writes its outputs and InOut ports to their keys
    void lifecycle(HandlerKind kind, bool stop_on_throw);
    bt::Status control(std::size_t n);
    bt::Status in_order(std::size_t n);  // sequences and fallbacks
    bt::Status reactive(std::size_t n);
    bt::Status parallel(std::size_t n);
    bt::Status parallel_all(std::size_t n);
    bt::Status if_then_else(std::size_t n);
    bt::Status while_do_else(std::size_t n);
    bt::Status switch_n(std::size_t n);
    bt::Status decorator(std::size_t n);
};

}  // namespace fw::internal
