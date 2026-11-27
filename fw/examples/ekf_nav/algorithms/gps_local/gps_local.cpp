// gps_local (step 12): a real GPS fix (WGS84 degrees) as the EKF reads one, local metres in latitude / longitude
// (x east, y north from the world's origin; gps_sim writes them that way). The inverse of fw_sim's gps: R = 6378137,
// lat = lat0 + deg(y / R), lon = lon0 + deg(x / (R cos lat0)). Only in the world: on the robot gps_sim feeds the EKF.
#include <cmath>

#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "params/geo_origin.hpp"

namespace {
constexpr double kEarthR = 6378137.0;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

void gps_local(const sensor_msgs::msg::NavSatFix& fix, const ekf_nav::GeoOrigin& o, sensor_msgs::msg::NavSatFix& out) {
    out = fix;
    out.latitude = (fix.longitude - o.lon) * kDeg * kEarthR * std::cos(o.lat * kDeg);  // x, east
    out.longitude = (fix.latitude - o.lat) * kDeg * kEarthR;                          // y, north
}
}  // namespace

FW_REGISTER_ALGORITHM(gps_local, INPUTS(("fix", sensor_msgs::msg::NavSatFix, trigger), ("origin", ekf_nav::GeoOrigin, latest)),
                      OUTPUTS(("local", sensor_msgs::msg::NavSatFix)));
