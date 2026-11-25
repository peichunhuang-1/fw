// WheelMotors (step 11): the effector that sends the wheel speeds to the motor controller. The framework calls
// safe_stop whenever commands stop: the box stops, the commands pause for longer than the watchdog, /nav/estop says so.
#include <algorithm>
#include <chrono>

#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/drive_params.hpp"
#include "types/motors.hpp"

namespace {
class WheelMotors {
  public:
    void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveParams& p, fw::Write<ekf_nav::Motors> motors) {
        motors->command = {std::clamp(cmd.left, -p.max_speed, p.max_speed), std::clamp(cmd.right, -p.max_speed, p.max_speed)};
        motors->braked = false;
    }
    bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
    void safe_stop(fw::StopReason why, fw::Write<ekf_nav::Motors> motors) {
        motors->command = {};
        motors->braked = why == fw::StopReason::emergency;  // an emergency also brakes
    }
};
}  // namespace

FW_REGISTER_EFFECTOR_CLASS(WheelMotors,
    INPUTS(("params", ekf_nav::DriveParams, latest)),
    RESOURCES(("motors", ekf_nav::Motors, write)),
    ON(("cmd", ekf_nav::WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("params", "motors")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &WheelMotors::on_estop),
    SAFE_STOP(&WheelMotors::safe_stop, USES("motors")),
    WATCHDOG("cmd", std::chrono::milliseconds(50)));
