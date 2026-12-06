
#include "fw/fw.hpp"
#include "types/grid.hpp"
#include "types/scan.hpp"

namespace {
void grid_update(const ekf_nav::Scan& s, fw::Write<ekf_nav::Grid> grid) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        auto t = grid->tiles.edit(ekf_nav::tile_key(tx, ty));
        if (t[idx] < 65535) ++t[idx];
    }
    ++grid->version;
}
}  // namespace

FW_REGISTER_ALGORITHM(grid_update,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(4, drop_oldest))),
    RESOURCES(("grid", ekf_nav::Grid, write)));
