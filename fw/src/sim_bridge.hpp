#pragma once

// The bridges of the sim target (sim-protocol.md, plan isaac-sim D5), made when the container is created
// (expand_target): a block bound to the world (its graph sim:) is replaced by one with the same ports.
//
//   fw/sim/Source: a driver whose outputs are the world's sensor topics (instead of a driver, or a block that exists
//                  only in the world); each message is sent as it arrives, and its loop only waits for the box to stop
//   fw/sim/Device: a device. The world's data on its outputs is kept, the newest per output, and sent when the device
//                  is read (in its group's cycle, or at its period); what it is written is published to the world's
//                  command topic, at once on the writer's thread, as a device writes its hardware.
//
// The ROS layer subscribes and publishes their topics as for any ROS boundary port (the box's ros_inputs() and
// ros_outputs()): the model lists a bridge's outputs as ROS inputs and a device bridge's inputs as ROS outputs.

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "fw/descriptor.hpp"

namespace fw::internal {

inline constexpr const char* kSimSource = "fw/sim/Source";
inline constexpr const char* kSimDevice = "fw/sim/Device";

// fw/sim/Source's run: the box stopping ends it
void run_source(DriverContext& ctx);

// What a device bridge's instances share with the container: its world data, newest per output, and how to publish
struct SimDeviceState {
    std::mutex mu;
    std::vector<std::optional<AnyMsg>> latest;  // per output: the newest not yet read
    // Publishes a value written to input `i` (set by the container when it builds the block)
    std::function<void(std::size_t, const AnyMsg&)> publish;

    void store(std::size_t output, AnyMsg m) {
        std::lock_guard<std::mutex> l(mu);
        if (output < latest.size()) latest[output] = std::move(m);
    }
};

class SimDeviceInstance final : public BlockInstance {
public:
    explicit SimDeviceInstance(std::shared_ptr<SimDeviceState> s) : state(std::move(s)) {}
    // Handler 0 reads (when it has outputs); the others write their input, in the order of the inputs
    void invoke(std::size_t handler, Invocation& inv) override;
    std::shared_ptr<SimDeviceState> state;
};

}  // namespace fw::internal
