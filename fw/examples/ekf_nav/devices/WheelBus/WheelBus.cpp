// WheelBus (step 11): the device of the motor controller, the only block that talks to it. Each cycle of the group
// drive_loop it reads the wheel speeds first; what WheelMotors sends it is written at once. Here the controller is
// simulated (types/motors.hpp); on the robot read and write are the serial link's.
#include "fw/fw.hpp"
#include "params/drive_params.hpp"
#include "types/motors.hpp"

namespace {
class WheelBus {
  public:
    void read(fw::ReadContext& ctx, const ekf_nav::DriveParams& p) {
        motors_.advance(ctx.now().ns, p.tau);  // the simulation: on the hardware this is the read over the serial link
        ctx.emit("speeds", motors_.speed, ctx.now());
    }
    void write(const ekf_nav::MotorCommand& c) {
        motors_.command = c.speed;
        motors_.braked = c.brake;
    }

  private:
    ekf_nav::Motors motors_;
};
}  // namespace

FW_REGISTER_DEVICE(WheelBus,
    INPUTS(("params", ekf_nav::DriveParams, latest)),
    OUTPUTS(("speeds", ekf_nav::WheelSpeeds)),
    ON_READ(&WheelBus::read, USES("params")),
    ON(("cmd", ekf_nav::MotorCommand, trigger), &WheelBus::write));
