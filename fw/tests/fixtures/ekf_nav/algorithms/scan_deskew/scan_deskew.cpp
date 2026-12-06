#include <cmath>
#include <cstring>

#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/fw.hpp"
#include "types/ekf_state.hpp"
#include "types/scan.hpp"

namespace {
void scan_deskew(const sensor_msgs::msg::PointCloud2& c, const ekf_nav::EkfState& pose, ekf_nav::Scan& out) {
    out.at = pose;
    out.xy.reserve(c.width * 2);
    const double cs = std::cos(pose.yaw), sn = std::sin(pose.yaw);
    for (std::uint32_t i = 0; i < c.width; ++i) {
        float p[3];
        std::memcpy(p, &c.data[static_cast<std::size_t>(i) * c.point_step], 12);
        out.xy.push_back(static_cast<float>(pose.x + cs * p[0] - sn * p[1]));
        out.xy.push_back(static_cast<float>(pose.y + sn * p[0] + cs * p[1]));
    }
}
}  // namespace

FW_REGISTER_ALGORITHM(scan_deskew,
    INPUTS(("cloud", sensor_msgs::msg::PointCloud2, trigger, QUEUE(4, drop_oldest)),
           ("pose", ekf_nav::EkfState, latest, INIT(ekf_nav::EkfState{}))),
    OUTPUTS(("scan", ekf_nav::Scan)));
