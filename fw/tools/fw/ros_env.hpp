#pragma once
// What `fw doctor` and `fw launch` say about this shell's ROS middleware: the RMW and the DDS domain.
// fw's default RMW is Cyclone DDS (/opt/fw/setup.bash sets it when RMW_IMPLEMENTATION is unset): Humble's Fast DDS 2.6
// can crash when processes stop together (docs/plans/issues/2026-12-21-job-box-crashes-after-eos.md), and eProsima
// does not fix 2.6.x.
#include <cstdlib>
#include <string>
#include <vector>

namespace fw::cli {

inline constexpr const char* kDefaultRmw = "rmw_cyclonedds_cpp";

inline std::string env_or_empty(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

/// The ROS_DOMAIN_ID problem, or "": above 101 a domain's ports fall in Linux's ephemeral range (32768-60999), where
/// any socket may take them first and a participant then fails to start ("failed to create domain")
inline std::string domain_id_problem() {
    const std::string d = env_or_empty("ROS_DOMAIN_ID");
    if (d.empty()) return {};
    char* end = nullptr;
    const long v = std::strtol(d.c_str(), &end, 10);
    if (end == d.c_str() || *end != '\0' || v < 0 || v > 232)
        return "ROS_DOMAIN_ID '" + d + "' is not a domain ID (0-101; DDS allows up to 232)";
    if (v > 101)
        return "ROS_DOMAIN_ID " + d + " is above 101: its DDS ports fall in Linux's ephemeral port range, where " +
               "another socket can take them and a node then fails to start; use 0-101";
    return {};
}

/// The RMW and domain warnings of `fw doctor`
inline std::vector<std::string> ros_env_warnings() {
    std::vector<std::string> w;
    const std::string rmw = env_or_empty("RMW_IMPLEMENTATION");
    if (rmw.empty())
        w.push_back(std::string("RMW_IMPLEMENTATION is not set: ROS uses Fast DDS, whose Humble version can crash ") +
                    "when several processes stop at once; source /opt/fw/setup.bash, which sets " + kDefaultRmw);
    else if (rmw == "rmw_fastrtps_cpp")
        w.push_back(std::string("RMW_IMPLEMENTATION is rmw_fastrtps_cpp: Humble's Fast DDS can crash when several ") +
                    "processes stop at once (a known bug that eProsima does not fix in 2.6); fw's default is " +
                    kDefaultRmw);
    // An RMW that is not installed is not one of them: rcl's check when fw loads ends the process first
    if (auto d = domain_id_problem(); !d.empty()) w.push_back(d);
    return w;
}

}  // namespace fw::cli
