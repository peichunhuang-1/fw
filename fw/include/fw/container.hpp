#pragma once

// A process box (§4.10 A): links the blocks of one box in memory and runs them with the framework scheduler
// (§4.3). This is the ROS-independent core; the LifecycleNode wrapper (fw_container) drives it.
//
// M1 builds the graph in code (GraphSpec); the graph file parser of M3 produces the same structure.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fw/descriptor.hpp"
#include "fw/time.hpp"

namespace fw {

using namespace std::chrono_literals;

// ---- Graph (M1: built in code) ----
struct GraphSpec {
    struct Block {
        std::string name;                         // instance name
        std::string type;                         // registered block name
        std::map<std::string, QueueSpec> queue;   // per-port queue override
        std::map<std::string, MaxWait> max_wait;  // per-port MAX_WAIT override
    };
    struct Edge {
        std::string from;  // "block.output"
        std::string to;    // "block.input"
    };

    std::string box = "box";
    std::size_t workers = 2;
    Duration stop_timeout = 5s;  // driver join + drain on deactivate (§5)
    Duration stats_window = 1s;  // cross-handler blocking detection window (§4.3)
    // Samples a port needs before it is judged with the default allowed wait (mean arrival interval);
    // fewer samples carry over to the next window. Ports with an explicit MAX_WAIT are judged on any sample.
    std::size_t detection_min_samples = 20;
    std::vector<Block> blocks;
    std::vector<Edge> edges;

    GraphSpec& add(std::string name, std::string type) {
        blocks.push_back({std::move(name), std::move(type), {}, {}});
        return *this;
    }
    GraphSpec& connect(std::string from, std::string to) {
        edges.push_back({std::move(from), std::move(to)});
        return *this;
    }
};

// ---- Logging, clock ----
enum class Severity { info, warning, error };
using LogSink = std::function<void(Severity, const std::string&)>;

// ROS clock time (§4.3). The core uses system time; the ROS boundary supplies ROS / simulated time.
class Clock {
public:
    virtual ~Clock() = default;
    virtual Time now() const = 0;
};

class SystemClock final : public Clock {
public:
    Time now() const override;
};

// ---- Load-time checks (appendix C) ----
struct LoadReport {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    bool ok() const { return errors.empty(); }
};

// ---- Statistics (§5) ----
// Cumulative since configure. Percentiles come from a fixed log histogram (about 12% resolution);
// show them with `count`, since a p95 of a few samples is just the maximum.
struct LatencyStats {
    std::uint64_t count = 0;
    Duration mean{};
    Duration p95{};
    Duration max{};
};

struct PortStats {
    std::string block;
    std::string port;
    std::uint64_t received = 0;
    std::uint64_t dropped = 0;    // queue overflow
    std::uint64_t discarded = 0;  // blocked items discarded when draining (§4.3)
    bool blocking_detection = false;   // cross-handler blocking detection applies to this port
    std::size_t detection_records = 0; // records held for that detection (bounded by one stats window)
    LatencyStats wait;     // runnable -> start of the handler (real time): the delay the scheduler adds
    LatencyStats blocked;  // arrival -> runnable, for items that waited for a latest input (real time)
};

// Data age at each output: ROS clock when sent minus the envelope stamp. It includes everything before the
// framework (sensor, driver) and is only meaningful on a real-time clock synchronised with the stamps;
// stamps overridden by the algorithm, forwarded envelopes and PERIOD outputs change its meaning (§5).
struct OutputStats {
    std::string block;
    std::string port;
    std::uint64_t sent = 0;
    LatencyStats age;
    std::uint64_t stamp_in_future = 0;  // negative age: the stamp's clock is ahead of the ROS clock
};

struct HandlerStats {
    std::string block;
    std::string handler;
    std::uint64_t calls = 0;
    std::uint64_t exceptions = 0;
    std::uint64_t coalesced_ticks = 0;     // PERIOD ticks merged because the previous one had not run yet
    std::uint64_t discarded_ticks = 0;     // blocked PERIOD ticks discarded when draining
    std::uint64_t blocking_warnings = 0;   // cross-handler blocking warnings on its trigger port
    Duration exec_total{};
    Duration exec_max{};
};

struct BoxStats {
    std::vector<PortStats> ports;
    std::vector<OutputStats> outputs;
    std::vector<HandlerStats> handlers;
    std::uint64_t discarded_blocked = 0;  // blocked data discarded when draining (§4.3)
};

enum class LifecycleState { unconfigured, inactive, active, needs_restart, finalized };

enum class Result {
    ok,
    error,             // the transition failed; see the log
    restart_required,  // stop_timeout exceeded: the process must be restarted (§5)
};

class Container {
public:
    struct Options {
        std::shared_ptr<Clock> clock;  // default: SystemClock
        LogSink log;                   // default: stderr
    };

    explicit Container(GraphSpec graph);
    Container(GraphSpec graph, Options options);
    ~Container();
    Container(const Container&) = delete;
    Container& operator=(const Container&) = delete;

    // Static checks, also run by configure()
    LoadReport validate() const;

    // Lifecycle transitions (§5)
    Result configure();
    Result activate();
    Result deactivate();
    Result cleanup();
    Result shutdown();
    LifecycleState state() const;

    // Delivers a message to an input port from outside the box ("block.input"), as the ROS boundary will.
    // Thread-safe against lifecycle transitions. Returns false when the port does not exist, the type
    // differs, or the box is not active (deactivate stops external input before draining, §5).
    // Takes Msg<T> (built with fw::make_msg) so the payload is never a const object (§4.2 ownership).
    template <class T>
    bool push(const std::string& port, Msg<T> msg) {
        return push_any(port, std::move(msg).any());
    }

    // Waits until the box is quiescent (§4.3). Returns false on timeout.
    bool wait_quiescent(Duration timeout);

    BoxStats stats() const;

    struct Core;

private:
    bool push_any(const std::string& port, AnyMsg msg);

    std::shared_ptr<Core> core_;
};

}  // namespace fw
