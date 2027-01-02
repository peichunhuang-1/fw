[fw documentation](../README.md) › [Example](README.md) › B4. Odometry and ROS

# B4. Odometry and ROS

After this chapter the robot works out its own position from the two wheels' encoders (wheel odometry), publishes ROS's `/odom` and `/tf`, and offers a `/reset_odom` service that sets the position back to zero. The communication with the outside lives in another box with a lower priority, so it does not compete with the control loop for the CPU.

This chapter uses these things for the first time:

- **Several handlers in the class form**: `ON` and `SERVES`
- **ROS boundary outputs, TF and services**
- **Splitting into boxes**: connections between boxes and their cost

## B4.1 WheelOdom

At every encoder reading, the distances `dl` and `dr` the wheels rolled move the body forward by `(dl + dr) / 2` and turn it by `(dr - dl) / track`. It integrates angles, not speeds: summing angle differences loses nothing to the estimator's filter.

```bash
fw scaffold OdomParams --kind params --field rate:double=50
fw scaffold WheelOdom --kind algorithm --class --input angles=diffbot_fw/WheelAngles:trigger \
    --input hw=diffbot_fw::DriveHardware:latest --input params=diffbot_fw::OdomParams:latest \
    --output pose=fw/PoseStamped --output odom=fw/Odometry --output tf=fw/TransformStamped
```

**`config/odom.yaml`**

```yaml
rate: 50.0   # Hz
```

Write `config/odom.yaml` yourself: `fw scaffold` writes no config file. With `--class`, the trigger input `angles` already has a handler of its own, `ON(...)`, in the skeleton. Add the reset service with `SERVES`: when a block has several handlers, each must state the inputs it uses (`USES`) and the outputs it may send (`EMITS`):

**`algorithms/WheelOdom/WheelOdom.cpp`**

```cpp
// WheelOdom: the robot's pose from its wheels (dead reckoning). Every encoder reading moves the pose by the distance
// each wheel rolled since the last one: forward (dl + dr) / 2 along the mean heading, turning (dr - dl) / track.
// Angles rather than speeds: summing angle differences loses nothing to the speed estimate's filter.
//
// It sends, at most `rate` times a second: the pose in the odom frame (`pose`, the controller's feedback by default),
// the same with the speeds as nav_msgs/Odometry (`odom`, for ROS's /odom) and the odom -> base_link transform (`tf`).
// The pose drifts: wheels slip, and the track is never exactly the robot's. Feedback that does not drift (ORB-SLAM3's
// pose, systems/diffbot_slam.graph.yaml) takes its place in the controller.
//
// It serves `reset` (std_srvs/Trigger; /reset_odom through the ROS boundary): the pose starts over at the origin,
// where the robot is now.
#include <cmath>
#include <cstdint>

#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/nav.hpp"
#include "params/drive_hardware.hpp"
#include "params/odom_params.hpp"
#include "types/wheels.hpp"

namespace {
fw::Quaternion yaw_to_quaternion(double yaw) { return {0, 0, std::sin(yaw / 2), std::cos(yaw / 2)}; }

// The angle a wheel turned between two readings: a jump of a whole number of turns is the encoder's angle wrapping
// (the world's joint_state gives it within [-2*pi, 2*pi)), not motion.
double turned(double now, double before) { return std::remainder(now - before, 2 * M_PI); }

class WheelOdom {
  public:
    void on_angles(const fw::Msg<diffbot_fw::WheelAngles>& angles, const diffbot_fw::DriveHardware& hw,
                    const diffbot_fw::OdomParams& p, fw::Optional<fw::PoseStamped>& pose,
                    fw::Optional<fw::Odometry>& odom, fw::Optional<fw::TransformStamped>& tf) {
        const std::int64_t now = angles.stamp().ns;
        if (!have_) {
            last_ = *angles, last_ns_ = sent_ns_ = now, have_ = true;
            return;
        }
        if (now <= last_ns_) return;
        const double dl = turned(angles->left, last_.left) * hw.wheel_radius;
        const double dr = turned(angles->right, last_.right) * hw.wheel_radius;
        const double dt = (now - last_ns_) * 1e-9;
        const double ds = (dl + dr) / 2, dyaw = (dr - dl) / hw.track;
        x_ += ds * std::cos(yaw_ + dyaw / 2);
        y_ += ds * std::sin(yaw_ + dyaw / 2);
        yaw_ = std::remainder(yaw_ + dyaw, 2 * M_PI);
        v_ += 0.2 * (ds / dt - v_), w_ += 0.2 * (dyaw / dt - w_);  // smoothed: the counts are coarse at 500 Hz
        last_ = *angles, last_ns_ = now;

        if ((now - sent_ns_) * 1e-9 < 1.0 / p.rate) return;
        sent_ns_ = now;
        fw::Pose here{{x_, y_, 0}, yaw_to_quaternion(yaw_)};
        pose = fw::PoseStamped{"odom", here};
        fw::Odometry o{"odom", "base_link", {here, {}}, {{{v_, 0, 0}, {0, 0, w_}}, {}}};
        odom = o;
        tf = fw::TransformStamped{"odom", "base_link", {{x_, y_, 0}, here.orientation}};
    }

    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r) {
        x_ = y_ = yaw_ = 0;  // the handlers never run at once: no lock
        std_srvs::srv::Trigger::Response res;
        res.success = true;
        res.message = "odometry reset";
        r.reply(std::move(res));
    }

    void on_activate() { have_ = false, x_ = y_ = yaw_ = v_ = w_ = 0; }  // every start, and a world that starts over

  private:
    bool have_ = false;
    diffbot_fw::WheelAngles last_;
    std::int64_t last_ns_ = 0, sent_ns_ = 0;
    double x_ = 0, y_ = 0, yaw_ = 0, v_ = 0, w_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelOdom,
    INPUTS(("hw", diffbot_fw::DriveHardware, latest), ("params", diffbot_fw::OdomParams, latest)),
    OUTPUTS(("pose", fw::PoseStamped), ("odom", fw::Odometry), ("tf", fw::TransformStamped)),
    ON(("angles", diffbot_fw::WheelAngles, trigger), &WheelOdom::on_angles, USES("hw", "params"),
       EMITS("pose", "odom", "tf")),
    SERVES(("reset", std_srvs::srv::Trigger), &WheelOdom::on_reset),
    ON_ACTIVATE(&WheelOdom::on_activate));
```

- All three outputs are `fw::Optional`: it integrates every time, but sends at most `rate` times a second. Outputs not written as `fw::Msg` take the timestamp of the triggering input.
- `on_reset` and `on_angles` never run at the same time, so the members can be changed directly. The reply is sent through an `fw::Responder`, which can also be kept and answered later. The rules for services are in [Calls](../concepts/calls.md).

`fw scaffold` already added the ROS packages of the ports' types to `CMakeLists.txt` and `package.xml` (`nav_msgs`, for `fw/Odometry`). This file also uses `std_srvs`, and a hand-written dependency is not added for you: add `find_package(std_srvs REQUIRED)` to `CMakeLists.txt` and `${std_srvs_TARGETS}` to `fw_add_blocks(LIBRARIES ...)`, and `<depend>std_srvs</depend>` to `package.xml`.

## B4.2 The ROS boundary: outputs, TF and a service

Add three blocks to `algorithms/io/diffbot_ros.cpp`. The finished file:

**`algorithms/io/diffbot_ros.cpp`**

```cpp
// The ROS boundary: what comes in from ROS nodes outside the graph, and what goes out to them. Only ports and types:
// the topics and the service's name are the graph's (topics:, service:).
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/nav.hpp"
#include "fw/ros/msgs/std.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tf.hpp"

namespace {
// a request the graph did not answer (the odometry's box is down, or too slow): the reply ROS's client gets
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ROS_INPUT(cmd_in, OUTPUTS(("cmd", fw::Twist)));             // teleop: /cmd_vel
FW_REGISTER_ROS_INPUT(goal_in, OUTPUTS(("goal", fw::PoseStamped)));     // RViz's 2D Goal Pose: /goal_pose
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", fw::Bool)));           // /estop: true stops the motors (latched)
FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", fw::Odometry, trigger)));  // /odom
FW_REGISTER_TF_OUTPUT(odom_tf, INPUTS(("base", fw::TransformStamped, trigger)));  // odom -> base_link on /tf
FW_REGISTER_ROS_SERVICE_IN(odom_reset_in, std_srvs::srv::Trigger, &reset_failed);   // /reset_odom
```

| Block | What it does |
|---|---|
| `odom_out` | Publishes `odom` on a topic |
| `odom_tf` | Sends `base` to `/tf`; `frame_id` and `child_frame_id` come from the data itself |
| `odom_reset_in` | Takes requests to a `std_srvs/srv/Trigger` service from outside and hands them to the block in the graph that serves it. When a request fails or times out in the graph, `reset_failed` decides the reply |
| `goal_in` | B5's goal, added now as well |

Open `graphs/drive.graph.yaml` and press **Build** on the canvas toolbar (`fw: Build` in the command palette needs the graph in front too). A build that went well says so (in a notification, or in older versions for a few seconds in the status bar), and the new blocks appear in the palette; its output is in **Output** › **fw build** (lines such as `-- GLOB mismatch!` are CMake noticing the new files, not an error).

## B4.3 On the graph

1. Drag `WheelOdom` into `drive` and name it `odom`. Connect `config://odom.yaml` to `odom.params` (right-click the port → **Connect a URI...**, as in B2); drag the robot node's **hardware** to `odom.hw`.
2. Connect `motors.encoders` → `odom.angles`. `motors` is inside the group `wheel_loop`, and its node shows only the ports already used outside the group, so `motors.encoders` is not on it yet: double-click `wheel_loop` to open the group's tab, and there drag `motors.encoders` to the `+` on the right side of the group's outline. Back in the graph's tab, the `wheel_loop` node now has `motors.encoders`: drag it to `odom.angles` ([Control loops: in the editor](../concepts/control-loop.md#in-the-editor)).

   ![Left, the graph's tab: wheel_loop shows motors.encoders, wired to odom.angles. Right, the group's tab: motors.encoders wired to the outline's right side](../../img/b4-group-port.png)

3. Drag `odom_reset_in` into `drive`. It asks the service name (answer `/reset_odom`), then the timeout (`1s`: the grey `2s` is only an example; an outside ROS client gives no default to go by, so this question has none), and then you name the block on the canvas: `reset`. Connect `reset.call` → `odom.reset`.
4. Drag `odom_out` outside the box and choose **New box…**. It asks the box's name (`io`; the grey text is an example), then the topic (`/odom`, already in the field), and then you name the block `ros`. Drag `odom_tf` into `io` and name it `tf`. Connect `odom.odom` → `ros.odom` and `odom.tf` → `tf.base`.
5. Click `odom`; in its details, under **Startup taps (saved in graph file)**, tick **record** for `pose`.
6. Click the frame of the box `io`. In its details, set `workers` to `1`, and under **Priority** set `scheduling` to `nice` and the value beside it to `10`: this writes `workers: 1` and `priority: { nice: 10 }`.

What the graph file gains:

```yaml
boxes:
  drive:
    blocks:
      # ...
      odom:       { algorithm: WheelOdom }
      reset:      { ros: odom_reset_in, service: { name: /reset_odom, timeout: 1s } }
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros: { ros: odom_out, topics: { odom: /odom } }
      tf:  { ros: odom_tf }
edges:
  # ...
  - config://odom.yaml       -> odom.params
  - robot://diffbot/hardware -> [motors.hw, pid.hw, kinematics.hw, odom.hw]
  - motors.encoders    -> [estimator.angles, odom.angles]
  - reset.call         -> odom.reset
  - odom.odom          -> ros.odom
  - odom.tf            -> tf.base
taps:
  # ...
  - { output: odom.pose, record: true }
```

Apart from comments, the finished graph file is the same as the example's [`graphs/drive.graph.yaml`](../../../examples/diffbot_fw/graphs/drive.graph.yaml).

**Why a separate `io` box.** Everything in one box performs best: connections inside a box pass pointers, with no copy and no serialization. The outside communication is split off here to lower its priority (`nice: 10`) so ROS publishing does not compete with the control loop for the CPU, and so `drive` keeps running if `io` crashes or hangs. The price is that `odom.odom` and `odom.tf` are serialized to cross boxes, so their types need a `.msg` form (`fw::Odometry` and `fw::TransformStamped` have one). The rules and costs of splitting are in [Boxes and the ROS boundary](../concepts/boxes-ros.md).

## B4.4 Running

Press **Run · real**, or **Run · sim** with the test world up ([B1.3](b1-robot-sim.md#b13-starting-the-test-world); without it, both boxes stop with `no simulated world within 10 s`). Open two terminals:

```bash
ros2 run teleop_twist_keyboard teleop_twist_keyboard     # drive the robot from the keyboard
```

`teleop_twist_keyboard` is not in the dev container's image: install it with `sudo apt-get update && sudo apt-get install -y ros-humble-teleop-twist-keyboard` (or add the package to `.devcontainer/Dockerfile` to keep it), or send fixed commands as in B3: `ros2 topic pub -r 10 /cmd_vel geometry_msgs/msg/Twist "{linear: {x: 0.2}, angular: {z: 0.5}}"`.

```bash
ros2 topic echo /odom --field pose.pose.position
ros2 run tf2_ros tf2_echo odom base_link
ros2 service call /reset_odom std_srvs/srv/Trigger
```

Drive a while, then call `/reset_odom`: the reply is `success=True, message='odometry reset'`, and the position on `/odom` returns to near the origin. Under the sim target, compare `/odom` with the true pose, `ros2 topic echo /fw/tap/drive/truth/pose --field pose.pose.position`: driving straight they are nearly the same; after turning on the spot many times, the odometry's heading drifts away from the truth. Wheel odometry drifts; B6 replaces it with ORB-SLAM3's pose as the feedback.

## Check

- `fw check graphs/drive.graph.yaml` and `--target sim` both print `ok (2 box(es), 11 block(s))`.
- `ros2 service call /reset_odom std_srvs/srv/Trigger` replies `success=True`.
- With the robot standing still, `ros2 run tf2_ros tf2_echo odom base_link` prints the same position as `/odom`.

## Further reading

- [Boxes and the ROS boundary](../concepts/boxes-ros.md): splitting into boxes, ROS topics, services and TF, priority
- [Calls](../concepts/calls.md): `SERVES` and `CALLS`
- [Algorithms: the class form](../concepts/algorithm-class.md#several-handlers): several handlers

---

Previous: [B3. The wheel-speed loop and the emergency stop](b3-wheel-loop.md)　Next: [B5. The controller's slot](b5-controller-slot.md)
