// GpsLocal (step 4, 12): a GPS fix (WGS84 degrees) as the EKF reads one: metres east (latitude) and north (longitude)
// of a local origin. The origin is not configured. When GPS is there, it is the mean of the first `fixes` fixes whose
// status is at least `min_status` (config://gps_local.yaml); that origin then overrides the saved one and is written
// to state:// (`origin`). Until then, or without GPS, it is the origin saved there (`saved`), if any; with neither,
// nothing is sent and the EKF goes on without GPS. Found again whenever the box starts (a world that starts over:
// the new epoch's first fixes). The same on the robot (gps_fake) and in the world (fw_sim's gps).
#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>

#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "params/gps_local_params.hpp"

namespace {
using sensor_msgs::msg::NavSatFix;
constexpr double kEarthR = 6378137.0;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

class GpsLocal {
  public:
    void on_activate() { n_ = 0, mean_lat_ = mean_lon_ = 0, solved_ = false; }
    void on_fix(const NavSatFix& fix, const ekf_nav::GpsLocalParams& p, fw::Optional<const NavSatFix&> saved,
                fw::Optional<NavSatFix>& out, fw::Optional<NavSatFix>& origin) {
        // gps_fake before step 12 wrote local metres into latitude / longitude and left status.service 0; a bag recorded
        // then does not replay into this graph: say so rather than read metres as degrees
        if (fix.status.service == 0)
            throw std::runtime_error("a fix with status.service 0: gps_fake wrote such fixes, in local metres, before it wrote "
                                     "WGS84 degrees (step 12); a bag recorded then no longer replays: record it again");
        if (fix.status.status < p.min_status || !std::isfinite(fix.latitude) || !std::isfinite(fix.longitude)) return;
        if (!solved_) {  // finding the origin from GPS: a running mean
            ++n_;
            mean_lat_ += (fix.latitude - mean_lat_) / n_;
            mean_lon_ += (fix.longitude - mean_lon_) / n_;
            if (n_ >= p.fixes) {
                solved_ = true, lat0_ = mean_lat_, lon0_ = mean_lon_;
                last_ = {lat0_, lon0_};  // what it wrote last: state:// was read when the box started
                origin = fix;  // to state://: the next start has it before its own fixes
                origin->latitude = lat0_, origin->longitude = lon0_;
            } else if (last_) {
                lat0_ = last_->first, lon0_ = last_->second;  // meanwhile: the last one saved (this run's)
            } else if (saved) {
                lat0_ = saved->latitude, lon0_ = saved->longitude;  // ... or the one of an earlier run
            } else {
                return;
            }
        }
        out = fix;
        out->latitude = (fix.longitude - lon0_) * kDeg * kEarthR * std::cos(lat0_ * kDeg);  // x, east
        out->longitude = (fix.latitude - lat0_) * kDeg * kEarthR;                          // y, north
    }

  private:
    int n_ = 0;
    double mean_lat_ = 0, mean_lon_ = 0;
    bool solved_ = false;
    double lat0_ = 0, lon0_ = 0;
    std::optional<std::pair<double, double>> last_;  // the origin it last wrote to state://, kept across a reset
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(GpsLocal,
    INPUTS(("params", ekf_nav::GpsLocalParams, latest), ("saved", NavSatFix, latest)),
    OUTPUTS(("local", NavSatFix), ("origin", NavSatFix)),
    ON(("fix", NavSatFix, trigger), &GpsLocal::on_fix, USES("params", "saved"), EMITS("local", "origin")),
    ON_ACTIVATE(&GpsLocal::on_activate));
