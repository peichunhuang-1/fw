#pragma once
// MotorSpec: written by fw scaffold.
// What it needs of the robot's hardware, in its own names and units. Its values are the robot's
// (robot.yaml hardware:, robot://<robot>/hardware), never this project's, so FW_HARDWARE has no DEFAULT.

#include "fw/fw.hpp"

namespace demo {

struct MotorSpec {
    double time_constant = 0;  // s
    double max_speed = 0;      // rad/s
};

}  // namespace demo

FW_HARDWARE(demo::MotorSpec,
            FIELD(time_constant, UNIT("s"), DESC("how fast it follows a command: 63% of the way in this time")),
            FIELD(max_speed, UNIT("rad/s")))
