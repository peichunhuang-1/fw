#pragma once

// The robot description robot.yaml (sim-protocol.md, fw_robot: 1 and 2): what a robot offers a graph under the sim
// target.
//
// The file belongs to the robot's repository and to the world as much as to fw, so keys fw does not read (a world's
// prim:, assets, meshes) are not errors; only what fw reads is checked.

#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw {

struct RobotFileResult {
    // Set when there are no errors
    std::optional<RobotDescription> robot;
    std::vector<std::string> errors;
    // The errors, and as warnings the sensors and actuators skipped for a kind this fw does not know. Diagnostic::file
    // is the path as given.
    std::vector<Diagnostic> diagnostics;
};

// Reads robot.yaml at path; messages name the path as given
RobotFileResult parse_robot_file(const std::string& path);
RobotFileResult parse_robot_text(const std::string& text, const std::string& path);

// The one rule for a robot's names (sim-protocol.md): robot.yaml's name: (the robot's kind, also its folder under
// /robots), the graph's name for it (robots: <name>) and the world's instance (its namespace): a-z, 0-9 and _
bool is_robot_name(const std::string& name);

// The message type of a sensor or actuator kind (sim-protocol.md); empty for custom (the entry's type:) and for a kind
// it does not know. camera_info: the type of a camera's or depth's <name>/camera_info.
std::string robot_kind_type(const std::string& kind, bool actuator, bool scan = false);

}  // namespace fw
