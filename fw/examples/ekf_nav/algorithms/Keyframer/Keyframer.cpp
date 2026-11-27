#include <cmath>

#include "fw/fw.hpp"
#include "params/keyframe_params.hpp"
#include "types/ekf_state.hpp"
#include "types/pose_graph.hpp"

namespace {
class Keyframer {
  public:
    void operator()(const ekf_nav::EkfState& s, const ekf_nav::KeyframeParams& p, fw::Optional<ekf_nav::KeyPose>& kf) {
        if (have_ && std::hypot(s.x - lx_, s.y - ly_) < p.min_dist) return;
        have_ = true;
        lx_ = s.x;
        ly_ = s.y;
        kf = ekf_nav::KeyPose{++id_, s.x, s.y, s.yaw};
    }

    // A start (or a world that starts over, D6) is a new local frame: its first state is a keyframe. Ids go on, so
    // they stay unique in the pose graph.
    void on_activate() { have_ = false; }

  private:
    bool have_ = false;
    double lx_ = 0, ly_ = 0;
    std::uint64_t id_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Keyframer,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(4, drop_oldest)), ("params", ekf_nav::KeyframeParams, latest)),
    OUTPUTS(("kf", ekf_nav::KeyPose, STREAM(64))), ON_ACTIVATE(&Keyframer::on_activate));
