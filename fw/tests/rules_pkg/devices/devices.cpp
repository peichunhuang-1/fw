// The rule fixtures' devices (tests/fixtures/rules): what a group's cycle reads, and what the world stands in for.
// fw check only loads them; nothing runs them.
#include <sensor_msgs/msg/joint_state.hpp>

#include "fw/fw.hpp"
#include "fw/ros_io.hpp"
#include "types/rules.hpp"

namespace {
using JointState = sensor_msgs::msg::JointState;

struct ReadingDevice {  // reads every cycle (ON_READ at its PERIOD); its cmd is written by an actuator
    void read(fw::ReadContext& ctx) { ctx.emit("joints", 0, ctx.now()); }
    void write(const int&) {}
};

struct JointDevice {  // the world serves its joints and its cmd; params is a latest input, which the world does not serve
    void read(fw::ReadContext& ctx, fw::Optional<const int&>) { ctx.emit("joints", JointState{}, ctx.now()); }
    void write(const JointState&) {}
};

struct SpeedDevice {  // a type of the project, with no .msg form
    void read(fw::ReadContext& ctx) { ctx.emit("speed", rules::Speed{}, ctx.now()); }
};
}  // namespace

FW_REGISTER_DEVICE(ReadingDevice, OUTPUTS(("joints", int)), ON_READ(&ReadingDevice::read),
                   ON(("cmd", int, trigger), &ReadingDevice::write), PERIOD(20ms));
FW_REGISTER_DEVICE(JointDevice, INPUTS(("params", int, latest)), OUTPUTS(("joints", JointState)), ON_READ(&JointDevice::read, USES("params")),
                   ON(("cmd", JointState, trigger), &JointDevice::write), PERIOD(20ms));
FW_REGISTER_DEVICE(SpeedDevice, OUTPUTS(("speed", rules::Speed)), ON_READ(&SpeedDevice::read), PERIOD(20ms));
