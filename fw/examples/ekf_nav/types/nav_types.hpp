#pragma once
// In-process types of ekf_nav. None has a .msg form: they stay inside the est box.

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <ekf_nav/msg/grid_summary.hpp>

#include "fw/fw.hpp"

namespace nav {

struct EkfState {
    double x = 0, y = 0, yaw = 0, v = 0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::uint64_t updates = 0;
};

struct Scan {  // a deskewed cloud in the map frame
    std::vector<float> xy;  // x0 y0 x1 y1 ...
    EkfState at;
};

struct Correction {
    double dx = 0, dy = 0, dyaw = 0;
    std::uint32_t hits = 0;
};

struct KeyPose {
    std::uint64_t id = 0;
    double x = 0, y = 0, yaw = 0;
};

struct LoopProblem {
    std::uint64_t query = 0;
    std::vector<KeyPose> poses;  // a copy of the graph taken under the read lock
};

struct LoopResult {
    std::uint64_t query = 0;
    std::vector<KeyPose> poses;
};

struct Goal {
    double x = 0, y = 0;
};

// Occupancy map, copy on write: a scan touches a few tiles, readers never wait
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
inline std::int64_t tile_key(std::int32_t tx, std::int32_t ty) {
    return (static_cast<std::int64_t>(tx) << 32) ^ static_cast<std::uint32_t>(ty);
}

// Pose graph, writer_pref, saved to data:// between runs
struct PoseGraph {
    std::vector<KeyPose> poses;
    std::uint64_t restored = 0;
    std::uint64_t optimizations = 0;
};
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);

void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);

}  // namespace nav

FW_COW_TYPE(nav::Grid, resolution, version, tiles);
FW_REGISTER_TYPE(nav::EkfState, "nav/EkfState")
FW_REGISTER_TYPE(nav::Scan, "nav/Scan")
FW_REGISTER_TYPE(nav::Correction, "nav/Correction")
FW_REGISTER_TYPE(nav::KeyPose, "nav/KeyPose")
FW_REGISTER_TYPE(nav::LoopProblem, "nav/LoopProblem")
FW_REGISTER_TYPE(nav::LoopResult, "nav/LoopResult")
FW_REGISTER_TYPE(nav::Goal, "nav/Goal")
FW_REGISTER_TYPE(nav::Grid, "nav/Grid", VIEW(ekf_nav::msg::GridSummary, &nav::grid_summary))
FW_REGISTER_TYPE(nav::PoseGraph, "nav/PoseGraph")
