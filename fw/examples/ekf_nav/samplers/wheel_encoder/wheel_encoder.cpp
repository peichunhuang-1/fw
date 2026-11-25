// wheel_encoder (step 11): each period, the wheel speeds the motor controller measures. A sampler takes one sample and
// returns; the group drive_loop calls it at the start of each cycle.
#include "fw/fw.hpp"
#include "params/drive_params.hpp"
#include "types/motors.hpp"

namespace {
void wheel_encoder(fw::SampleContext& ctx, const ekf_nav::DriveParams& p, fw::Write<ekf_nav::Motors> motors) {
    motors->advance(ctx.now().ns, p.tau);  // the simulation: on the hardware this is the read over the serial link
    ctx.emit("speeds", motors->speed, ctx.now());
}
}  // namespace

FW_REGISTER_SAMPLER(wheel_encoder,
    INPUTS(("params", ekf_nav::DriveParams, latest)),
    RESOURCES(("motors", ekf_nav::Motors, write)),
    OUTPUTS(("speeds", ekf_nav::WheelSpeeds)));
