#pragma once
// The occupancy map: a shared resource, copy on write, so a scan touches a few tiles and readers never wait

#include <array>
#include <cmath>
#include <cstdint>

#include <ekf_nav/msg/grid_summary.hpp>

#include "fw/fw.hpp"

namespace ekf_nav {

using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
inline std::int64_t tile_key(std::int32_t tx, std::int32_t ty) {
    return (static_cast<std::int64_t>(tx) << 32) ^ static_cast<std::uint32_t>(ty);
}
// The tile of a point and the cell's index in it
inline void cell_of(const Grid& g, float x, float y, std::int32_t& tx, std::int32_t& ty, int& idx) {
    const auto cx = static_cast<std::int32_t>(std::floor(x / g.resolution));
    const auto cy = static_cast<std::int32_t>(std::floor(y / g.resolution));
    tx = cx >> 3;
    ty = cy >> 3;
    idx = (cx & 7) * 8 + (cy & 7);
}

// What a tap records of the map: its size, not its tiles
void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out);

}  // namespace ekf_nav

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);
FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid", VIEW(ekf_nav::msg::GridSummary, &ekf_nav::grid_summary))
