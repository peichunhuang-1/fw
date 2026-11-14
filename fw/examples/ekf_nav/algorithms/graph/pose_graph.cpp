// Keyframes into a pose graph; every N of them a loop problem is copied out and optimized outside the lock
#include <chrono>
#include <cmath>
#include <thread>

#include <geometry_msgs/msg/transform_stamped.hpp>

#include "fw/fw.hpp"
#include "params/nav_params.hpp"
#include "types/nav_types.hpp"

namespace {
class Keyframer {
public:
    void operator()(const nav::EkfState& s, const nav::KeyframeParams& p, fw::Optional<nav::KeyPose>& kf) {
        if (have_ && std::hypot(s.x - lx_, s.y - ly_) < p.min_dist) return;
        have_ = true;
        lx_ = s.x;
        ly_ = s.y;
        kf = nav::KeyPose{++id_, s.x, s.y, s.yaw};
    }

private:
    bool have_ = false;
    double lx_ = 0, ly_ = 0;
    std::uint64_t id_ = 0;
};

class PoseGraphBlock {
public:
    void on_kf(const nav::KeyPose& kf, const nav::KeyframeParams& p, fw::Write<nav::PoseGraph> g,
               fw::Optional<nav::LoopProblem>& problem) {
        g->poses.push_back(kf);
        if (g->poses.size() % static_cast<std::size_t>(p.loop_every) != 0) return;
        nav::LoopProblem lp;
        lp.query = kf.id;
        // keep the problem bounded: the last 400 poses
        const std::size_t from = g->poses.size() > 400 ? g->poses.size() - 400 : 0;
        lp.poses.assign(g->poses.begin() + static_cast<std::ptrdiff_t>(from), g->poses.end());
        problem = std::move(lp);
    }
    void on_result(const nav::LoopResult& r, fw::Write<nav::PoseGraph> g) {
        // The graph grew meanwhile: match by id, skip what is gone
        std::size_t j = 0;
        for (auto& p : g->poses) {
            while (j < r.poses.size() && r.poses[j].id < p.id) ++j;
            if (j < r.poses.size() && r.poses[j].id == p.id) p = r.poses[j];
        }
        ++g->optimizations;
    }
};

void optimize(fw::Context& ctx, const nav::LoopProblem& lp, nav::LoopResult& out) {
    out.query = lp.query;
    out.poses = lp.poses;
    fw::parallel_for(ctx, 0, out.poses.size(), [&](std::size_t i) {
        double acc = 0;
        for (int k = 0; k < 2000; ++k) acc += std::sin(out.poses[i].x * k);
        out.poses[i].yaw += acc * 1e-12;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

void tf_maker(const nav::EkfState& s, geometry_msgs::msg::TransformStamped& tf) {
    tf.header.frame_id = "map";
    tf.child_frame_id = "base_link";
    tf.transform.translation.x = s.x;
    tf.transform.translation.y = s.y;
    tf.transform.rotation.z = std::sin(s.yaw / 2);
    tf.transform.rotation.w = std::cos(s.yaw / 2);
}
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Keyframer,
    INPUTS(("state", nav::EkfState, trigger, QUEUE(4, drop_oldest)), ("params", nav::KeyframeParams, latest)),
    OUTPUTS(("kf", nav::KeyPose, STREAM(64))));
FW_REGISTER_ALGORITHM_CLASS(PoseGraphBlock,
    INPUTS(("params", nav::KeyframeParams, latest)),
    RESOURCES(("graph", nav::PoseGraph, write)),
    OUTPUTS(("problem", nav::LoopProblem)),
    ON(("kf", nav::KeyPose, trigger), &PoseGraphBlock::on_kf, USES("params", "graph"), EMITS("problem")),
    ON(("result", nav::LoopResult, trigger, QUEUE(4, drop_oldest)), &PoseGraphBlock::on_result, USES("graph")));
FW_REGISTER_ALGORITHM(optimize,
    INPUTS(("problem", nav::LoopProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", nav::LoopResult)),
    OPTIONS(THREADS(2)));
FW_REGISTER_ALGORITHM(tf_maker,
    INPUTS(("state", nav::EkfState, trigger, QUEUE(2, drop_oldest))),
    OUTPUTS(("tf", geometry_msgs::msg::TransformStamped)));
