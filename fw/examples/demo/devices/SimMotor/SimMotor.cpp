// SimMotor: a motor in software, so that the graph runs without hardware (chapter 03). It follows its command as a
// real one does, late: 63% of the way in time_constant
#include <chrono>
#include <cmath>
#include <optional>

#include "fw/fw.hpp"
#include "params/motor_spec.hpp"
#include <std_msgs/msg/float64.hpp>

namespace {
class SimMotor {
public:
    void open(const demo::MotorSpec& spec) {
        time_constant_ = spec.time_constant;
        command_ = speed_ = 0;
        last_.reset();
    }
    void read(fw::ReadContext& ctx) {
        if (last_) {
            const double passed = static_cast<double>(ctx.now().ns - last_->ns) * 1e-9;
            speed_ += (command_ - speed_) * (1 - std::exp(-passed / time_constant_));
        }
        last_ = ctx.now();
        std_msgs::msg::Float64 speed;
        speed.data = speed_;
        ctx.emit("speed", speed, ctx.now());
    }
    void write_cmd(const std_msgs::msg::Float64& cmd) { command_ = cmd.data; }

private:
    double time_constant_ = 1, command_ = 0, speed_ = 0;
    std::optional<fw::Time> last_;  // the last read
};
}  // namespace

FW_REGISTER_DEVICE(SimMotor, INPUTS(("spec", demo::MotorSpec, latest)),
                   OUTPUTS(("speed", std_msgs::msg::Float64, STREAM(100))), ON_READ(&SimMotor::read),
                   ON(("cmd", std_msgs::msg::Float64, trigger), &SimMotor::write_cmd),
                   ON_CONFIGURE(&SimMotor::open, USES("spec")), PERIOD(std::chrono::milliseconds(10)));
