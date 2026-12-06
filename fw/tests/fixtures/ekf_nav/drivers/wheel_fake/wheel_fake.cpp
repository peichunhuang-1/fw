#include <chrono>

#include <nav_msgs/msg/odometry.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
void wheel_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(2);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        nav_msgs::msg::Odometry o;
        o.header.frame_id = "odom";
        o.child_frame_id = "base_link";
        o.twist.twist.linear.x = tr.v * (1 + n(rng));
        o.twist.twist.angular.z = tr.w + n(rng);
        ctx.emit("odom", std::move(o), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(wheel_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200))));
