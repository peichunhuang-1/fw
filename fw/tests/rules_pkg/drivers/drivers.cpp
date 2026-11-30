// The rule fixtures' drivers (tests/fixtures/rules): a driver runs its own loop, so a group cannot call it; the world
// may stand in for one
#include <sensor_msgs/msg/imu.hpp>

#include "fw/fw.hpp"
#include "fw/ros_io.hpp"

namespace {
void Counter(fw::DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::milliseconds(10))) ctx.emit("out", 1, fw::Time{0});
}
void ImuDriver(fw::DriverContext& ctx) {
    while (ctx.sleep_for(std::chrono::milliseconds(10))) ctx.emit("imu", sensor_msgs::msg::Imu{}, fw::Time{0});
}
}  // namespace

FW_REGISTER_DRIVER(Counter, OUTPUTS(("out", int)));
FW_REGISTER_DRIVER(ImuDriver, OUTPUTS(("imu", sensor_msgs::msg::Imu)));
