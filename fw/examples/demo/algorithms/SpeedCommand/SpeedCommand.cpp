// SpeedCommand: what the motor is told, within its limit, and zero when commands stop (chapter 02, section 12)
#include <algorithm>
#include <chrono>

#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>
#include "params/motor_spec.hpp"

namespace {
class SpeedCommand {
public:
    void on_target(const std_msgs::msg::Float64& target, const demo::MotorSpec& spec, std_msgs::msg::Float64& cmd) {
        cmd.data = std::clamp(target.data, -spec.max_speed, spec.max_speed);
    }
    void safe_stop(fw::StopReason, std_msgs::msg::Float64& cmd) { cmd.data = 0; }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(
    SpeedCommand, INPUTS(("spec", demo::MotorSpec, latest)), OUTPUTS(("cmd", std_msgs::msg::Float64)),
    ON(("target", std_msgs::msg::Float64, trigger), &SpeedCommand::on_target, USES("spec"), EMITS("cmd")),
    SAFE_STOP(&SpeedCommand::safe_stop, EMITS("cmd")), WATCHDOG("target", std::chrono::milliseconds(500)));
