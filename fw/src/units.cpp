#include "fw/units.hpp"

#include <cmath>

namespace fw {

namespace {
constexpr double kPi = 3.14159265358979323846;
const UnitInfo kUnits[] = {
    {"m", "length", 1.0},           {"cm", "length", 0.01},          {"mm", "length", 0.001},
    {"rad", "angle", 1.0},          {"deg", "angle", kPi / 180.0},   {"s", "time", 1.0},
    {"ms", "time", 0.001},          {"kg", "mass", 1.0},             {"m/s", "speed", 1.0},
    {"rad/s", "angular speed", 1.0}, {"rpm", "angular speed", 2.0 * kPi / 60.0},
    {"N", "force", 1.0},            {"N*m", "torque", 1.0},          {"A", "current", 1.0},
    {"V", "voltage", 1.0},          {"Hz", "frequency", 1.0},        {"1", "no unit", 1.0},
};
}  // namespace

const UnitInfo* find_unit(std::string_view name) {
    for (const auto& u : kUnits)
        if (name == u.name) return &u;
    return nullptr;
}

std::string unit_names() {
    std::string out;
    for (const auto& u : kUnits) out += (out.empty() ? "" : ", ") + std::string(u.name);
    return out;
}

std::optional<double> convert_unit(double value, std::string_view from, std::string_view to, std::string& why) {
    const UnitInfo* a = find_unit(from);
    const UnitInfo* b = find_unit(to);
    if (!a || !b) {
        why = "unknown unit '" + std::string(!a ? from : to) + "' (" + unit_names() + ")";
        return std::nullopt;
    }
    if (std::string_view(a->dimension) != b->dimension) {
        why = std::string(a->name) + " is a " + a->dimension + ", " + b->name + " a " + b->dimension;
        return std::nullopt;
    }
    if (a == b) return value;
    return value * a->factor / b->factor;
}

}  // namespace fw
