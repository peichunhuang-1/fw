#include <chrono>
#include <cstring>

#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
// A room of 4 walls around the circle, seen from the true pose (body frame)
void lidar_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(4);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    const double wall = p->radius + 5;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        sensor_msgs::msg::PointCloud2 c;
        c.header.frame_id = "lidar";
        c.height = 1;
        c.width = static_cast<std::uint32_t>(p->points);
        c.point_step = 12;
        c.row_step = c.point_step * c.width;
        c.is_dense = true;
        const char* names[] = {"x", "y", "z"};
        for (std::uint32_t k = 0; k < 3; ++k) {
            sensor_msgs::msg::PointField f;
            f.name = names[k];
            f.offset = 4 * k;
            f.datatype = sensor_msgs::msg::PointField::FLOAT32;
            f.count = 1;
            c.fields.push_back(f);
        }
        c.data.resize(c.row_step);
        for (int i = 0; i < p->points; ++i) {
            const double a = 2 * M_PI * i / p->points;  // world bearing
            const double dx = std::cos(a), dy = std::sin(a);
            // distance to the square |x|,|y| = wall from (tr.x, tr.y)
            double r = 1e9;
            if (dx > 1e-9) r = std::min(r, (wall - tr.x) / dx);
            if (dx < -1e-9) r = std::min(r, (-wall - tr.x) / dx);
            if (dy > 1e-9) r = std::min(r, (wall - tr.y) / dy);
            if (dy < -1e-9) r = std::min(r, (-wall - tr.y) / dy);
            r += n(rng);
            const double ba = a - tr.yaw;
            const float xyz[3] = {static_cast<float>(r * std::cos(ba)), static_cast<float>(r * std::sin(ba)), 0.f};
            std::memcpy(&c.data[static_cast<std::size_t>(i) * 12], xyz, 12);
        }
        ctx.emit("cloud", std::move(c), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(lidar_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("cloud", sensor_msgs::msg::PointCloud2)));
