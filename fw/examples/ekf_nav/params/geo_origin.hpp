#pragma once
// GeoOrigin (step 12): the WGS84 point of the world frame's origin, which gps_local measures from. It is the world's
// (fw_sim's fwSim.geoOrigin, sent as geo_origin in /fw_sim/world); config/geo.yaml must say the same.

#include "fw/fw.hpp"

namespace ekf_nav {

struct GeoOrigin {
    double lat = 47.3977;  // deg
    double lon = 8.5456;   // deg
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::GeoOrigin,
          FIELD(lat, DEFAULT(47.3977), RANGE(-90, 90), DESC("latitude of the world's origin, in degrees")),
          FIELD(lon, DEFAULT(8.5456), RANGE(-180, 180), DESC("longitude of the world's origin, in degrees")))
