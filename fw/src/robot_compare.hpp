#pragma once

// Whether two descriptions are the same robot (sim-protocol.md, "The same robot on both sides"): a graph's robot.yaml
// against the one the world loaded, and a project's robot against the shared one of its name.
//
// One rule, for every key and for those fw does not know: read as YAML, both are the same data. Comments, layout, the
// order of a mapping's keys and how a number is written do not count; the level a key is on and the order of a list
// do. The file `model:` names has the same bytes on both sides, too.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace fw::internal {

struct RobotContent {
    std::string yaml;             // robot.yaml's text
    std::filesystem::path model;  // the file its model: names, when it is there and can be read here
    std::string model_sha256;     // that file's, when only this is known (the world's); empty: there is no such file
};

// A place where they differ. The values are on one line, a long one cut short; empty: that side has none.
struct RobotDifference {
    std::string path;  // sensors.imu.rate; the model file's path when its content differs
    std::string ours, theirs;
};

// The robot in folder; none, and why, when its robot.yaml cannot be read
std::optional<RobotContent> read_robot_content(const std::filesystem::path& folder, std::string& why);

// Empty when they are the same. why is set, and the result is empty, when one of them is not YAML.
std::vector<RobotDifference> robot_differences(const RobotContent& ours, const RobotContent& theirs, std::string& why);

// "sensors.imu.rate is 50 in <ours>, 200 in <theirs>; ...", the first few and how many more there are
std::string differences_text(const std::vector<RobotDifference>& differences, const std::string& ours,
                             const std::string& theirs, std::size_t most = 8);

// A robot's folder against the shared robot of its name, in this machine's robots root (robots_root.hpp)
struct SharedRobot {
    enum class State {
        shared,      // the folder is the shared robot's own
        same,        // two copies of one robot
        different,   // another robot of that name
        not_shared,  // the robots root has none of that name
        unknown,     // it cannot be said: why
    };
    State state = State::unknown;
    std::filesystem::path folder;  // the shared one's, as it is here
    std::vector<RobotDifference> differences;
    std::string why;
};
SharedRobot compare_with_shared(const std::filesystem::path& folder, const std::string& name);
const char* to_string(SharedRobot::State s);  // "same", "not_shared", ...

}  // namespace fw::internal
