#include <chrono>
#include <cmath>

#include <sensor_msgs/msg/imu.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
void imu_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(1);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        sensor_msgs::msg::Imu s;
        s.header.frame_id = "imu";
        s.angular_velocity.z = tr.w + n(rng);
        s.linear_acceleration.y = tr.v * tr.w + n(rng);
        s.linear_acceleration.z = 9.81;
        s.orientation.z = std::sin(tr.yaw / 2);  // the heading, as an IMU with a compass gives it (the world's does too)
        s.orientation.w = std::cos(tr.yaw / 2);
        ctx.emit("imu", std::move(s), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(imu_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800))));
