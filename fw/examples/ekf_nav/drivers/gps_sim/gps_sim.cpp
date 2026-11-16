#include <chrono>

#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/sim_params.hpp"

namespace {
// Local metric coordinates carried in latitude / longitude (a simulator shortcut)
void gps_sim(fw::DriverContext& ctx) {
    fw::SystemClock clock;
    std::mt19937 rng(3);
    const std::int64_t t0 = clock.now().ns;
    for (;;) {
        const auto p = ctx.params<ekf_nav::SimParams>();  // re-read every sample: hot reload
        std::normal_distribution<double> n(0, p->noise * 50);
        const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
        if (!ctx.sleep_period(period)) return;
        const fw::Time stamp = clock.now();
        const double t = ekf_nav::now_s(stamp.ns - t0);
        if (p->dropout_every > 0 && std::fmod(t, p->dropout_every) < 3.0) continue;  // an outage
        const auto tr = ekf_nav::truth_at(t, p->radius, p->speed);
        sensor_msgs::msg::NavSatFix f;
        f.header.frame_id = "gps";
        f.latitude = tr.x + n(rng);
        f.longitude = tr.y + n(rng);
        f.position_covariance[0] = f.position_covariance[4] = 1.0;
        ctx.emit("fix", std::move(f), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(gps_sim, PARAMS(ekf_nav::SimParams), OUTPUTS(("fix", sensor_msgs::msg::NavSatFix, STREAM(16))));
