#pragma once

// Units of a robot's hardware parameters (plan isaac-sim D10): robot.yaml's hardware: names a unit for each number,
// FW_HARDWARE's FIELD(..., UNIT("m")) the unit the algorithm wants, and fw converts between units of one dimension.
//
//   length m cm mm · angle rad deg · time s ms · mass kg · speed m/s · angular speed rad/s rpm · force N
//   torque N*m · current A · voltage V · frequency Hz · no unit 1

#include <optional>
#include <string>
#include <string_view>

namespace fw {

struct UnitInfo {
    const char* name;
    const char* dimension;  // "length", "angle", ...: units convert only within one
    double factor;          // to the dimension's first unit (m, rad, s, ...)
};

// The unit of that name, or null when the table has none
const UnitInfo* find_unit(std::string_view name);
// Every unit's name, for a message: "m, cm, mm, rad, ..."
std::string unit_names();
// `value` in `from` as a value in `to`; nullopt with `why` when either is unknown or they are of two dimensions
std::optional<double> convert_unit(double value, std::string_view from, std::string_view to, std::string& why);

}  // namespace fw
