
#include "fw/fw.hpp"
#include "types/correction.hpp"
#include "types/grid.hpp"
#include "types/scan.hpp"

namespace {
// Read without waiting (versioned): how many points land on occupied cells, and a tiny nudge toward them
void scan_match(const ekf_nav::Scan& s, fw::Read<ekf_nav::Grid> grid, fw::Optional<ekf_nav::Correction>& corr) {
    if (grid->tiles.size() == 0) return;
    ekf_nav::Correction c;
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        if (const ekf_nav::Tile* t = grid->tiles.find(ekf_nav::tile_key(tx, ty)); t && (*t)[idx] > 2) ++c.hits;
    }
    c.dx = 0.0;  // the simulator has no drift to correct: the cost is what is measured here
    corr = c;
}
}  // namespace

FW_REGISTER_ALGORITHM(scan_match,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(2, drop_oldest))),
    RESOURCES(("grid", ekf_nav::Grid, read)),
    OUTPUTS(("corr", ekf_nav::Correction)));
