#include <chrono>
#include <cmath>

#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
// A WGS84 fix of the fake circle, as a receiver gives it (and as fw_sim's gps does): x east and y north of the
// site, R = 6378137, lat = site_lat + deg(y / R), lon = site_lon + deg(x / (R cos site_lat)). GpsLocal turns it into
// the EKF's local metres.
void gps_fake(fw::DriverContext& ctx) {
    fw::SystemClock clock;
    std::mt19937 rng(3);
    const std::int64_t t0 = clock.now().ns;
    for (;;) {
        const auto p = ctx.params<ekf_nav::FakeParams>();  // re-read every sample: hot reload
        std::normal_distribution<double> n(0, p->noise * 50);
        const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
        if (!ctx.sleep_period(period)) return;
        const fw::Time stamp = clock.now();
        const double t = ekf_nav::now_s(stamp.ns - t0);
        if (p->dropout_every > 0 && std::fmod(t, p->dropout_every) < 3.0) continue;  // an outage
        const auto tr = ekf_nav::truth_at(t, p->radius, p->speed);
        sensor_msgs::msg::NavSatFix f;
        f.header.frame_id = "gps";
        constexpr double kR = 6378137.0, kDeg = 3.14159265358979323846 / 180.0;
        const double x = tr.x + n(rng), y = tr.y + n(rng);
        f.latitude = p->site_lat + y / kR / kDeg;
        f.longitude = p->site_lon + x / (kR * std::cos(p->site_lat * kDeg)) / kDeg;
        f.status.status = sensor_msgs::msg::NavSatStatus::STATUS_FIX;
        f.status.service = sensor_msgs::msg::NavSatStatus::SERVICE_GPS;
        f.position_covariance[0] = f.position_covariance[4] = 1.0;
        ctx.emit("fix", std::move(f), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(gps_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("fix", sensor_msgs::msg::NavSatFix, STREAM(16))));
