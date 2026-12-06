#pragma once
// DriveGeometry (step 12): what the drive loop needs of the robot's hardware, in its own names and units. Its values
// are the robot's (robot.yaml hardware:, robot://<robot>/hardware), never this project's: FW_HARDWARE has no DEFAULT.

#include "fw/fw.hpp"

namespace ekf_nav {

struct DriveGeometry {
    double wheel_radius = 0;  // m
    double track = 0;         // m between the wheels
    double max_speed = 0;     // rad/s at a wheel
};

}  // namespace ekf_nav

FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m"), DESC("between the wheels' contact points")),
            FIELD(max_speed, UNIT("rad/s"), DESC("the motors' top speed at a wheel")))
