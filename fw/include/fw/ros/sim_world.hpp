#pragma once

// A box's connection to the simulated world under the sim target (sim-protocol.md): before the box starts, it waits
// for the world (/fw_sim/world), checks it against the graph and settles which robot in it the box drives; it says
// hello before it activates and bye when it stops; once active, it checks that the world's /clock moves. When the
// world starts over (reset), it hands the box the world's reset and start (next_control), and tells the world when
// the box stopped (ready).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw::ros {

// Lockstep (sim-protocol.md): the box's ROS clock. It is moved to a step's time only once that step's data arrived,
// so whatever is due at that time sees it.
class StepClock final : public Clock {
public:
    Time now() const override { return Time{t_.load()}; }
    bool simulated() const override { return true; }
    void set(Time t) { t_ = t.ns; }

private:
    std::atomic<std::int64_t> t_{0};
};

class SimWorld {
public:
    // Its own node and executor thread (rclcpp must be initialized); box: the box this process runs
    SimWorld(const GraphSpec& g, std::string box);
    ~SimWorld();  // says bye when it said hello
    SimWorld(const SimWorld&) = delete;
    SimWorld& operator=(const SimWorld&) = delete;

    // Waits up to timeout for the world, then checks it (the table in sim-protocol.md, "Before it activates").
    // Sets the instance of the robot the box drives (g.sim_robot()). Empty when it may start, else why not.
    std::string connect(GraphSpec& g, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    // Publishes hello for the box's node (its full name)
    void hello(const std::string& node);
    // After hello: the world runs in the mode of the launch that connects (sim-protocol.md, hello). Empty once
    // /fw_sim/world says it runs in the graph's mode (the box counts from that world's epoch), else why not
    std::string mode_taken(std::chrono::milliseconds timeout = std::chrono::seconds(5));
    // realtime: empty once /clock moved within timeout of the call, else why not
    std::string clock_moves(std::chrono::milliseconds timeout = std::chrono::seconds(5));

    // The world's message as JSON, for the checks (empty before connect). world_json() is a copy; world() is a copy
    // kept per thread, valid until the same thread calls world() again (of any SimWorld)
    const std::string& world() const;
    std::string world_json() const;

    // A reset or start from the world (/fw_sim/control). Only a reset of a newer epoch than the current one counts,
    // and only the start of the epoch being reset; others are dropped.
    struct Control {
        enum class Op { reset, start } op;
        std::int64_t epoch = 0;
    };
    std::optional<Control> next_control();
    // Called (on a ROS thread) when a control message is waiting
    void on_control(std::function<void()> wake);
    // The box stopped for the reset of epoch (/fw_sim/status)
    void ready(std::int64_t epoch);
    std::int64_t epoch() const;

    // Lockstep: answers the world's steps for the box on a thread of its own until stop_lockstep (before the box
    // goes): for each step, waits until the data the world sent arrived (at most step_timeout, then reports it lost),
    // moves clock to the step's time, waits until the box settled and says done; again when what crossed the box's
    // boundary changes before the next step. Only while the box is active. bridges: the box's blocks bound to the
    // world (whose ROS inputs carry the world's sensor topics, relative to the robot's namespace). links_missing:
    // the box's connections to other boxes whose receivers are not there yet ("" once all are); the first done
    // waits for them (at most step_timeout), so the first message between boxes is not lost to discovery.
    void start_lockstep(Container& box, std::shared_ptr<StepClock> clock, std::set<std::string> bridges,
                        Duration step_timeout, std::function<std::string()> links_missing = {});
    // And input_publishers: how many publishers the box's subscription of ROS input i has matched (DDS's match, not
    // the ROS graph's); the first done waits until each world topic's has one, so the world's first data is not lost.
    // An overload, not a parameter more: 0.2.x keeps the ABI of 0.2.0 (docs/concepts/versioning.md)
    void start_lockstep(Container& box, std::shared_ptr<StepClock> clock, std::set<std::string> bridges,
                        Duration step_timeout, std::function<std::string()> links_missing,
                        std::function<std::size_t(std::size_t)> input_publishers);
    void stop_lockstep();
    // Lockstep: whether a step came within timeout
    bool has_step(std::chrono::milliseconds timeout);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// What fw sim world finds, without starting a box (rclcpp must be initialized): the world's message; for a graph with
// sim: (g, not null) whether it may run in it and the robot it would drive, and whether the world publishes each sensor
// topic the graph binds and subscribes to each command topic; whether /clock moves, and how fast against the wall.
struct WorldProbe {
    std::string world;       // its /fw_sim/world (JSON); empty: none within the timeout
    std::string problem;     // why the graph may not run in it; empty: it may (or no graph)
    std::string instance;    // the robot the graph would drive
    std::size_t clocks = 0;  // /clock messages while watched
    double clock_rate = 0;   // of them, per second
    double rtf = 0;          // simulated seconds per wall second while watched
    struct Topic {
        std::string resource, topic;
        bool actuator = false;
        std::size_t peers = 0;  // the world's publishers of a sensor topic, subscribers of a command topic
    };
    std::vector<Topic> topics;
};
WorldProbe probe_world(GraphSpec* g, std::chrono::milliseconds timeout = std::chrono::seconds(10),
                       std::chrono::milliseconds watch = std::chrono::seconds(2));

// The checks of connect on a world message (sim-protocol.md), without ROS: empty when g may run in it, its robot.yaml
// the same as the one the world loaded; sets
// the instance of g.sim_robot(), and what a robot named only has. Exposed for the tests.
std::string check_world(const std::string& world_json, GraphSpec& g);

}  // namespace fw::ros
