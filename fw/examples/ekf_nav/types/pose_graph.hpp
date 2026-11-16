#pragma once
// The pose graph and what goes in and out of its optimization

#include <cstdint>
#include <filesystem>
#include <vector>

#include "fw/fw.hpp"

namespace ekf_nav {

struct KeyPose {
    std::uint64_t id = 0;
    double x = 0, y = 0, yaw = 0;
};

struct LoopProblem {
    std::uint64_t query = 0;
    std::vector<KeyPose> poses;  // a copy of the graph taken under the lock
};

struct LoopResult {
    std::uint64_t query = 0;
    std::vector<KeyPose> poses;
};

// A shared resource, saved to data:// between runs
struct PoseGraph {
    std::vector<KeyPose> poses;
    std::uint64_t restored = 0;
    std::uint64_t optimizations = 0;
};
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::KeyPose, "ekf_nav/KeyPose")
FW_REGISTER_TYPE(ekf_nav::LoopProblem, "ekf_nav/LoopProblem")
FW_REGISTER_TYPE(ekf_nav::LoopResult, "ekf_nav/LoopResult")
FW_REGISTER_TYPE(ekf_nav::PoseGraph, "ekf_nav/PoseGraph")
