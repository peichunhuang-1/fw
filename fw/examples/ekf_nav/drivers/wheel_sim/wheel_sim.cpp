#include <chrono>

#include <nav_msgs/msg/odometry.hpp>

#include "fw/fw.hpp"
#include "params/nav_params.hpp"
#include "params/truth.hpp"

namespace {
void wheel_sim(fw::DriverContext& ctx) {
    const auto p = ctx.params<nav::SimParams>();
    fw::SystemClock clock;
    std::mt19937 rng(2);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_for(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = nav::truth_at(nav::now_s(stamp.ns - t0), p->radius, p->speed);
        nav_msgs::msg::Odometry o;
        o.header.frame_id = "odom";
        o.child_frame_id = "base_link";
        o.twist.twist.linear.x = tr.v * (1 + n(rng));
        o.twist.twist.angular.z = tr.w + n(rng);
        ctx.emit("odom", std::move(o), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(wheel_sim, PARAMS(nav::SimParams), OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200))));
