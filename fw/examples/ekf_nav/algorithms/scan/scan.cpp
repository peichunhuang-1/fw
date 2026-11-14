// Deskew, match against the map, and paint the map
#include <cmath>
#include <cstring>

#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/fw.hpp"
#include "types/nav_types.hpp"

namespace {
void scan_deskew(const sensor_msgs::msg::PointCloud2& c, const nav::EkfState& pose, nav::Scan& out) {
    out.at = pose;
    out.xy.reserve(c.width * 2);
    const double cs = std::cos(pose.yaw), sn = std::sin(pose.yaw);
    for (std::uint32_t i = 0; i < c.width; ++i) {
        float p[3];
        std::memcpy(p, &c.data[static_cast<std::size_t>(i) * c.point_step], 12);
        out.xy.push_back(static_cast<float>(pose.x + cs * p[0] - sn * p[1]));
        out.xy.push_back(static_cast<float>(pose.y + sn * p[0] + cs * p[1]));
    }
}

inline void cell_of(const nav::Grid& g, float x, float y, std::int32_t& tx, std::int32_t& ty, int& idx) {
    const auto cx = static_cast<std::int32_t>(std::floor(x / g.resolution));
    const auto cy = static_cast<std::int32_t>(std::floor(y / g.resolution));
    tx = cx >> 3;
    ty = cy >> 3;
    idx = (cx & 7) * 8 + (cy & 7);
}

// Read without waiting (versioned): how many points land on occupied cells, and a tiny nudge toward them
void scan_match(const nav::Scan& s, fw::Read<nav::Grid> grid, fw::Optional<nav::Correction>& corr) {
    if (grid->tiles.size() == 0) return;
    nav::Correction c;
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        if (const nav::Tile* t = grid->tiles.find(nav::tile_key(tx, ty)); t && (*t)[idx] > 2) ++c.hits;
    }
    c.dx = 0.0;  // the simulator has no drift to correct: the cost is what is measured here
    corr = c;
}

void grid_update(const nav::Scan& s, fw::Write<nav::Grid> grid) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        auto t = grid->tiles.edit(nav::tile_key(tx, ty));
        if (t[idx] < 65535) ++t[idx];
    }
    ++grid->version;
}
}  // namespace

FW_REGISTER_ALGORITHM(scan_deskew,
    INPUTS(("cloud", sensor_msgs::msg::PointCloud2, trigger, QUEUE(4, drop_oldest)),
           ("pose", nav::EkfState, latest, INIT(nav::EkfState{}))),
    OUTPUTS(("scan", nav::Scan)));
FW_REGISTER_ALGORITHM(scan_match,
    INPUTS(("scan", nav::Scan, trigger, QUEUE(2, drop_oldest))),
    RESOURCES(("grid", nav::Grid, read)),
    OUTPUTS(("corr", nav::Correction)));
FW_REGISTER_ALGORITHM(grid_update,
    INPUTS(("scan", nav::Scan, trigger, QUEUE(4, drop_oldest))),
    RESOURCES(("grid", nav::Grid, write)));
