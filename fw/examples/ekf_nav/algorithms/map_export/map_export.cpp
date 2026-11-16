#include <cmath>

#include <nav_msgs/msg/occupancy_grid.hpp>

#include "fw/fw.hpp"
#include "types/grid.hpp"

namespace {
// Every 2 s: the map around the origin as an OccupancyGrid (160 x 160 cells)
void map_export(fw::Read<ekf_nav::Grid> grid, nav_msgs::msg::OccupancyGrid& out) {
    constexpr int kSide = 160;
    out.header.frame_id = "map";
    out.info.resolution = static_cast<float>(grid->resolution);
    out.info.width = out.info.height = kSide;
    out.info.origin.position.x = out.info.origin.position.y = -kSide / 2 * grid->resolution;
    out.data.assign(kSide * kSide, -1);
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const int cx = x - kSide / 2, cy = y - kSide / 2;
            const ekf_nav::Tile* t = grid->tiles.find(ekf_nav::tile_key(cx >> 3, cy >> 3));
            if (t) out.data[y * kSide + x] = (*t)[(cx & 7) * 8 + (cy & 7)] > 2 ? 100 : 0;
        }
}
}  // namespace

FW_REGISTER_ALGORITHM(map_export,
    RESOURCES(("grid", ekf_nav::Grid, read)),
    OUTPUTS(("map", nav_msgs::msg::OccupancyGrid)),
    PERIOD(2s));
