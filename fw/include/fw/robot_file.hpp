#pragma once

// The robot description robot.yaml (sim-protocol.md, fw_robot: 1): what a robot offers a graph under the sim target.
//
// The file belongs to the robot's repository and to the world as much as to fw, so keys fw does not read (a world's
// prim:, assets, meshes) are not errors; only what fw reads is checked.

#include <string>
#include <vector>

#include "fw/container.hpp"

namespace fw {

struct RobotFileResult {
    // Set when there are no errors: robot_name and resources filled; robot (the path) as given
    std::optional<SimSpec> robot;
    std::vector<std::string> errors;
    std::vector<Diagnostic> diagnostics;  // Diagnostic::file is the path as given
};

// Reads robot.yaml at path; messages name the path as given
RobotFileResult parse_robot_file(const std::string& path);
RobotFileResult parse_robot_text(const std::string& text, const std::string& path);

// The message type of a sensor or actuator kind (sim-protocol.md); empty for custom (the entry's type:) and for a kind
// it does not know. camera_info: the type of a camera's or depth's <name>/camera_info.
std::string robot_kind_type(const std::string& kind, bool actuator, bool scan = false);

}  // namespace fw
