
#include "fw/fw.hpp"
#include "params/keyframe_params.hpp"
#include "types/pose_graph.hpp"

namespace {
class PoseGraphBlock {
  public:
    void on_kf(const ekf_nav::KeyPose& kf, const ekf_nav::KeyframeParams& p, fw::Write<ekf_nav::PoseGraph> g,
               fw::Optional<ekf_nav::LoopProblem>& problem) {
        g->poses.push_back(kf);
        if (g->poses.size() % static_cast<std::size_t>(p.loop_every) != 0) return;
        ekf_nav::LoopProblem lp;
        lp.query = kf.id;
        // keep the problem bounded: the last 400 poses
        const std::size_t from = g->poses.size() > 400 ? g->poses.size() - 400 : 0;
        lp.poses.assign(g->poses.begin() + static_cast<std::ptrdiff_t>(from), g->poses.end());
        problem = std::move(lp);
    }
    void on_result(const ekf_nav::LoopResult& r, fw::Write<ekf_nav::PoseGraph> g) {
        // The graph grew meanwhile: match by id, skip what is gone
        std::size_t j = 0;
        for (auto& p : g->poses) {
            while (j < r.poses.size() && r.poses[j].id < p.id) ++j;
            if (j < r.poses.size() && r.poses[j].id == p.id) p = r.poses[j];
        }
        ++g->optimizations;
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(PoseGraphBlock,
    INPUTS(("params", ekf_nav::KeyframeParams, latest)),
    RESOURCES(("graph", ekf_nav::PoseGraph, write)),
    OUTPUTS(("problem", ekf_nav::LoopProblem)),
    ON(("kf", ekf_nav::KeyPose, trigger), &PoseGraphBlock::on_kf, USES("params", "graph"), EMITS("problem")),
    ON(("result", ekf_nav::LoopResult, trigger, QUEUE(4, drop_oldest)), &PoseGraphBlock::on_result, USES("graph")));
