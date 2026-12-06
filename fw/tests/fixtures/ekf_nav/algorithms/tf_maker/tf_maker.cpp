#include <cmath>

#include <geometry_msgs/msg/transform_stamped.hpp>

#include "fw/fw.hpp"
#include "types/ekf_state.hpp"

namespace {
void tf_maker(const ekf_nav::EkfState& s, geometry_msgs::msg::TransformStamped& tf) {
    tf.header.frame_id = "map";
    tf.child_frame_id = "base_link";
    tf.transform.translation.x = s.x;
    tf.transform.translation.y = s.y;
    tf.transform.rotation.z = std::sin(s.yaw / 2);
    tf.transform.rotation.w = std::cos(s.yaw / 2);
}
}  // namespace

FW_REGISTER_ALGORITHM(tf_maker,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(2, drop_oldest))),
    OUTPUTS(("tf", geometry_msgs::msg::TransformStamped)));
