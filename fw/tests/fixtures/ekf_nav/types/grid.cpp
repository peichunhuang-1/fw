#include "types/grid.hpp"

namespace ekf_nav {

void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out) {
    out.tiles = g.tiles.size();
    out.version = g.version;
    std::uint64_t hits = 0;
    g.tiles.for_each([&](const std::int64_t&, const Tile& t) {
        for (auto c : t) hits += c;
    });
    out.cells_hit = hits;
}

}  // namespace ekf_nav
