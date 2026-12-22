#pragma once

// The C++ file of a block (block_text.cpp), written from a checked request (scaffold_block.cpp).

#include <string>
#include <utility>
#include <vector>

#include "spec.hpp"

namespace fw_cli {

using Watchdogs = std::vector<std::pair<std::string, std::string>>;  // a command port, its std::chrono expression

// The port of that name; null when there is none
const ScaffoldPort* find_port(const std::vector<ScaffoldPort>& list, const std::string& name);
const CallPort* find_call(const std::vector<CallPort>& list, const std::string& name);
// A handler's kind: configure, activate, deactivate, cleanup
bool is_lifecycle(const std::string& kind);
// The ROS boundary's blocks and the mcap driver: a registration of ports and types, with no code of its own
inline bool is_boundary_kind(const std::string& kind) {
    return kind == "mcap_driver" || kind == "ros_input" || kind == "ros_output" || kind == "tf_output" ||
           kind == "ros_service_in" || kind == "ros_service_out";
}
// What the project's build must say for these types, as the file's first lines; empty when nothing
std::string ros_needs(const ScaffoldTypes& types);

// The file's text. period: a std::chrono expression, empty when there is none. result.actuator: it writes a device
std::string block_text(const BlockRequest& r, const std::string& period, const Watchdogs& watchdogs,
                       ScaffoldTypes& types, SpecResult& result);

}  // namespace fw_cli
