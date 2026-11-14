#include "types/nav_types.hpp"

#include <fstream>
#include <stdexcept>

namespace nav {

void fw_save(const PoseGraph& g, const std::filesystem::path& file) {
    std::ofstream out(file);
    out << (g.restored + g.poses.size()) << " " << g.optimizations << "\n";
    for (const auto& p : g.poses) out << p.id << " " << p.x << " " << p.y << " " << p.yaw << "\n";
}

void fw_load(PoseGraph& g, const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!(in >> g.restored >> g.optimizations)) throw std::runtime_error("not a pose graph file: " + file.string());
    // Only the count is restored: the poses of an earlier run are in another map frame
}

void grid_summary(const Grid& g, ekf_nav::msg::GridSummary& out) {
    out.tiles = g.tiles.size();
    out.version = g.version;
    std::uint64_t hits = 0;
    g.tiles.for_each([&](const std::int64_t&, const Tile& t) {
        for (auto c : t) hits += c;
    });
    out.cells_hit = hits;
}

}  // namespace nav
