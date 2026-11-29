// WheelMotors (step 12): the actuator that tells the motors their speeds, within the limit. The framework calls
// safe_stop whenever commands stop: the box stops, the commands pause for longer than the watchdog, /nav/estop says so;
// what it sends then is written to the device WheelBus at once.
#include <algorithm>
#include <chrono>

#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/drive_geometry.hpp"
#include "types/motors.hpp"

namespace {
class WheelMotors {
  public:
    void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveGeometry& hw, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -hw.max_speed, hw.max_speed), std::clamp(cmd.right, -hw.max_speed, hw.max_speed)},
                                    false};
    }
    bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
    void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{{}, why == fw::StopReason::emergency};  // an emergency also brakes
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("hw", ekf_nav::DriveGeometry, latest)),
    OUTPUTS(("out", ekf_nav::MotorCommand)),
    ON(("cmd", ekf_nav::WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("hw"), EMITS("out")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &WheelMotors::on_estop),
    SAFE_STOP(&WheelMotors::safe_stop, EMITS("out")),
    WATCHDOG("cmd", std::chrono::milliseconds(50)));
