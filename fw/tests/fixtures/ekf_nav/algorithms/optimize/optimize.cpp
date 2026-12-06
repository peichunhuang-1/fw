#include <chrono>
#include <cmath>
#include <thread>

#include "fw/fw.hpp"
#include "types/pose_graph.hpp"

namespace {
void optimize(fw::Context& ctx, const ekf_nav::LoopProblem& lp, ekf_nav::LoopResult& out) {
    out.query = lp.query;
    out.poses = lp.poses;
    fw::parallel_for(ctx, 0, out.poses.size(), [&](std::size_t i) {
        double acc = 0;
        for (int k = 0; k < 2000; ++k) acc += std::sin(out.poses[i].x * k);
        out.poses[i].yaw += acc * 1e-12;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}
}  // namespace

FW_REGISTER_ALGORITHM(optimize,
    INPUTS(("problem", ekf_nav::LoopProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", ekf_nav::LoopResult)),
    OPTIONS(THREADS(2)));
