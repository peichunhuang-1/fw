#pragma once

#include <chrono>
#include <cstdint>

namespace fw {

// Envelope timestamp: ROS clock time in nanoseconds (lossless to and from builtin_interfaces/Time).
// The core does not depend on rclcpp; reading the ROS clock lives in the ROS boundary layer.
struct Time {
    std::int64_t ns = 0;

    friend constexpr bool operator==(Time a, Time b) { return a.ns == b.ns; }
    friend constexpr bool operator!=(Time a, Time b) { return a.ns != b.ns; }
    friend constexpr bool operator<(Time a, Time b) { return a.ns < b.ns; }
};

using Duration = std::chrono::nanoseconds;

// MAX_WAIT(fw::unbounded): never warn (§4.3)
struct Unbounded {};
inline constexpr Unbounded unbounded{};

}  // namespace fw
