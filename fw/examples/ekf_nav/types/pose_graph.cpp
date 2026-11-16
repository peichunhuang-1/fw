#include "types/pose_graph.hpp"

#include <fstream>
#include <stdexcept>

namespace ekf_nav {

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

}  // namespace ekf_nav
