// gps_local (step 12): a GPS fix (WGS84 degrees) as the EKF reads one: metres east (latitude) and north (longitude)
// of a local origin. The origin is not configured: it is the mean of the first `fixes` fixes whose status is at
// least `min_status` (config://gps_local.yaml), taken again whenever the box starts (a world that starts over:
// the new epoch's first fixes). Until it has its origin it sends nothing, and the EKF goes on without GPS.
// The same on the robot (gps_sim) and in the world (fw_sim's gps).
// The EKF's frame therefore starts where the robot was at its first fixes, give or take their noise.
#include <cmath>
#include <stdexcept>

#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "params/gps_local_params.hpp"

namespace {
constexpr double kEarthR = 6378137.0;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

class GpsLocal {
  public:
    void on_activate() { n_ = 0, lat0_ = lon0_ = 0; }
    void on_fix(const sensor_msgs::msg::NavSatFix& fix, const ekf_nav::GpsLocalParams& p,
                fw::Optional<sensor_msgs::msg::NavSatFix>& out) {
        // gps_sim before step 12 wrote local metres into latitude / longitude and left status.service 0; a bag recorded
        // then does not replay into this graph: say so rather than read metres as degrees
        if (fix.status.service == 0)
            throw std::runtime_error("a fix with status.service 0: gps_sim wrote such fixes, in local metres, before it wrote "
                                     "WGS84 degrees (step 12); a bag recorded then no longer replays: record it again");
        if (fix.status.status < p.min_status || !std::isfinite(fix.latitude) || !std::isfinite(fix.longitude)) return;
        if (n_ < p.fixes) {  // still finding the origin: a running mean
            ++n_;
            lat0_ += (fix.latitude - lat0_) / n_;
            lon0_ += (fix.longitude - lon0_) / n_;
            if (n_ < p.fixes) return;
        }
        out = fix;
        out->latitude = (fix.longitude - lon0_) * kDeg * kEarthR * std::cos(lat0_ * kDeg);  // x, east
        out->longitude = (fix.latitude - lat0_) * kDeg * kEarthR;                          // y, north
    }

  private:
    int n_ = 0;
    double lat0_ = 0, lon0_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(GpsLocal,
    INPUTS(("params", ekf_nav::GpsLocalParams, latest)),
    OUTPUTS(("local", sensor_msgs::msg::NavSatFix)),
    ON(("fix", sensor_msgs::msg::NavSatFix, trigger), &GpsLocal::on_fix, USES("params"), EMITS("local")),
    ON_ACTIVATE(&GpsLocal::on_activate));
