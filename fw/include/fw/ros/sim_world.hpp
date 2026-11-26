#pragma once

// A box's connection to the simulated world under the sim target (sim-protocol.md): before the box starts, it waits
// for the world (/fw_sim/world), checks it against the graph and settles which robot in it the box drives; it says
// hello before it activates and bye when it stops; once active, it checks that the world's /clock moves.

#include <chrono>
#include <memory>
#include <string>

#include "fw/container.hpp"

namespace fw::ros {

class SimWorld {
public:
    // Its own node and executor thread (rclcpp must be initialized); box: the box this process runs
    SimWorld(const GraphSpec& g, std::string box);
    ~SimWorld();  // says bye when it said hello
    SimWorld(const SimWorld&) = delete;
    SimWorld& operator=(const SimWorld&) = delete;

    // Waits up to timeout for the world, then checks it (the table in sim-protocol.md, "Before it activates").
    // Sets g.sim->instance to the robot the box drives. Empty when it may start, else why not.
    std::string connect(GraphSpec& g, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    // Publishes hello for the box's node (its full name)
    void hello(const std::string& node);
    // realtime: empty once /clock moved within timeout of the call, else why not
    std::string clock_moves(std::chrono::milliseconds timeout = std::chrono::seconds(5));

    // The world's message as JSON, for the checks (empty before connect)
    const std::string& world() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The checks of connect on a world message (sim-protocol.md), without ROS: empty when g may run in it; sets
// g.sim->instance. Exposed for the tests.
std::string check_world(const std::string& world_json, GraphSpec& g);

}  // namespace fw::ros
