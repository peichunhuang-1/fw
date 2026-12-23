#pragma once

// robot://<robot>/hardware: the robot's hardware parameters into a FW_HARDWARE port. The values
// are robot.yaml's hardware: (the real target: the file of the graph's robots: path; the sim target: what the world
// sent), filled in field by field (the block's hardware: names a field's entry, else the entry of the field's name)
// and converted to each field's UNIT. One instance per port it feeds; read-only.

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fw/container.hpp"

namespace fw {

// Registers the built-in robot:// source (reading a graph file does it, with config://). Calling it again does nothing.
void register_robot_source();

// Under the sim target: the hardware the world sent for the graph's robot `robot` (its robots: name), when the box
// connects. Until then, and under the real target, a robot's hardware is its robot.yaml's.
void set_world_hardware(const std::string& robot, Hardware hardware);
void clear_world_hardware();

// A robot:// instance's path when its robot is named only, under the sim target: its hardware is what the world
// sends (set_world_hardware), not a file's. The path is a plain string (a plugin's ctx.path()), hence a marked one.
inline std::string world_hardware_path(const std::string& robot) { return "@world:" + robot; }
// The robot of such a path; empty when the path is a file's (or empty)
inline std::string world_hardware_robot(const std::string& path) {
    return path.rfind("@world:", 0) == 0 ? path.substr(7) : std::string();
}

// The fragment of a robot:// instance for one port: "<block>/<port>" and, when its hardware: names some fields,
// "?field=entry,..." (sorted)
inline std::string robot_fragment(const std::string& block, const std::string& port,
                                  const std::map<std::string, std::string>& map) {
    std::string f = block + "/" + port, m;
    for (const auto& [field, entry] : map) m += (m.empty() ? "" : ",") + field + "=" + entry;
    return m.empty() ? f : f + "?" + m;
}

// The value of a FW_HARDWARE structure from a robot's hardware, or null with every problem in `errors`. what names
// the port ("speed.hw"), robot the robot ("rover").
std::shared_ptr<void> hardware_value(const ParamsSchema& schema, const Hardware& hw,
                                     const std::map<std::string, std::string>& map, const std::string& what,
                                     const std::string& robot, std::vector<std::string>& errors);

// One field of a FW_HARDWARE structure as a robot's hardware fills it (the editor's mapping):
// the entry it reads (the block's hardware: names it, else the field's own name), that entry's value in the field's
// unit or why there is none, and every entry that would fill it, with the value it would give
struct HardwareFieldView {
    std::string field;
    std::string unit;     // the field's; empty for a bool or a string
    std::string entry;    // the entry it reads
    bool mapped = false;  // named in the block's hardware:, not the field's own name
    std::string value;    // as YAML text, in the field's unit; empty when it has none
    std::string problem;  // why it has no value; empty when it has one
    std::string closest;  // when the robot has no such entry: the nearest name of an entry that would fill it, or empty
    std::vector<std::pair<std::string, std::string>> fits;  // entry, the value it would give, by the entry's name
};
// Each field of the structure, in its order, as `hw` fills it with the block's hardware: `map` (field -> entry).
// The same rules as hardware_value, one field at a time; a field of the map that the structure has not is left out.
std::vector<HardwareFieldView> hardware_fields(const ParamsSchema& schema, const Hardware& hw,
                                               const std::map<std::string, std::string>& map);

// The two descriptions of one robot's hardware, entry by entry: what differs, or empty
std::vector<std::string> hardware_differences(const Hardware& file, const Hardware& world);

}  // namespace fw
