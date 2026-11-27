// SpeedPid (step 11): from the mission's velocity command to wheel speeds, a PI controller per wheel on the measured
// speeds. In the group drive_loop it runs right after WheelBus reads them, in the same cycle.
#include <algorithm>

#include <geometry_msgs/msg/twist.hpp>

#include "fw/fw.hpp"
#include "params/drive_geometry.hpp"
#include "params/drive_params.hpp"
#include "types/motors.hpp"

namespace {
class SpeedPid {
  public:
    void operator()(const fw::Msg<ekf_nav::WheelSpeeds>& speeds, fw::Optional<const geometry_msgs::msg::Twist&> target,
                    const ekf_nav::DriveGeometry& hw, const ekf_nav::DriveParams& p, fw::Msg<ekf_nav::WheelSpeeds>& cmd) {
        // The wanted wheel speeds of a differential drive; no command yet is standing still
        const double v = target ? target->linear.x : 0.0, w = target ? target->angular.z : 0.0;
        const double want_l = (v - w * hw.track / 2) / hw.wheel_radius, want_r = (v + w * hw.track / 2) / hw.wheel_radius;
        const double dt = last_ns_ == 0 ? 0.0 : (speeds.stamp().ns - last_ns_) * 1e-9;
        last_ns_ = speeds.stamp().ns;
        cmd = fw::make_msg(ekf_nav::WheelSpeeds{wheel(want_l, speeds->left, int_l_, dt, hw, p), wheel(want_r, speeds->right, int_r_, dt, hw, p)},
                           speeds.stamp());
    }

    void on_activate() { int_l_ = int_r_ = 0, last_ns_ = 0; }  // every start, and a world that starts over (D6)

  private:
    static double wheel(double want, double now, double& integral, double dt, const ekf_nav::DriveGeometry& hw,
                        const ekf_nav::DriveParams& p) {
        const double err = want - now;
        integral = std::clamp(integral + err * dt, -hw.max_speed, hw.max_speed);
        return std::clamp(want + p.kp * err + p.ki * integral, -hw.max_speed, hw.max_speed);
    }
    double int_l_ = 0, int_r_ = 0;
    std::int64_t last_ns_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(SpeedPid,
    INPUTS(("speeds", ekf_nav::WheelSpeeds, trigger), ("target", geometry_msgs::msg::Twist, latest),
           ("hw", ekf_nav::DriveGeometry, latest), ("params", ekf_nav::DriveParams, latest)),
    OUTPUTS(("cmd", ekf_nav::WheelSpeeds)), ON_ACTIVATE(&SpeedPid::on_activate));
