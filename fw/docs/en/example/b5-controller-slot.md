[fw documentation](../README.md) › [Example](README.md) › B5. The controller's slot

# B5. The controller's slot

After this chapter the robot goes to the position given on `/goal_pose`. The controller that gives the velocity commands is a **sub-graph**: its interface is "the pose and the goal in, a velocity command out", and inside it, for now, is the simplest proportional controller. Later it can be replaced by path planning and following (what nav2 does, written as fw blocks); as long as the interface is the same, the graph that places it does not change by a line.

This chapter uses these things for the first time:

- **Sub-graphs**: a set of blocks saved as a `*.subgraph.yaml`, connected to the outside through an interface (`ports:`), placeable more than once
- **Extract to Subgraph**: turning the blocks selected on the canvas into a sub-graph
- **Reporting health**: `ctx.report`

## B5.1 GoToGoal

At every pose, `GoToGoal` turns toward the goal and drives at it: the turn rate in proportion to the heading error, the forward speed in proportion to the distance and multiplied by the cosine of the heading error, so it turns on the spot when the goal is behind it. Within `tolerance` it stops.

```bash
fw scaffold GoToGoalParams --kind params --field k_distance:double=0.8 --field k_heading:double=2.5 \
    --field max_speed:double=0.5 --field max_turn:double=2 --field tolerance:double=0.05
fw scaffold GoToGoal --kind algorithm --class --input pose=fw/PoseStamped:trigger \
    --input goal=fw/PoseStamped:latest --input params=diffbot_fw::GoToGoalParams:latest --output cmd=fw/Twist
```

Write `config/go_to_goal.yaml` yourself: `fw scaffold` writes no config file. The skeleton gives the trigger input `pose` a handler of its own, `on_pose` in an `ON(...)`. With one trigger input, the class can instead be called as a whole, `operator()`, with every input in `INPUTS` ([Algorithm: class form](../concepts/algorithm-class.md#a-single-handler)): replace the skeleton with the listing below.

**`config/go_to_goal.yaml`**

```yaml
k_distance: 0.8
k_heading: 2.5
max_speed: 0.5
max_turn: 2.0
tolerance: 0.05
```

**`algorithms/GoToGoal/GoToGoal.cpp`**

```cpp
// GoToGoal: the simple controller of graphs/subgraphs/controller.subgraph.yaml. At every pose it turns toward the
// goal and drives at it: the turn rate in proportion to the heading error, the forward speed in proportion to the
// distance and reduced by cos(heading error), so that it turns in place when the goal is behind it. Within
// `tolerance` it stops. Without a goal yet it stands still.
//
// The pose and the goal must be in the same frame (odom with wheel odometry, the map with ORB-SLAM3's pose): a goal
// in another frame is refused (it stands still, and its health says why) rather than steered to by mistake.
#include <algorithm>
#include <cmath>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "params/go_to_goal_params.hpp"

namespace {
double yaw_of(const fw::Quaternion& q) {
    return std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
}

class GoToGoal {
  public:
    void operator()(fw::Context& ctx, const fw::PoseStamped& pose, fw::Optional<const fw::PoseStamped&> goal,
                    const diffbot_fw::GoToGoalParams& p, fw::Twist& cmd) {
        cmd = {};
        if (!goal) return;
        const bool same_frame = goal->frame_id.empty() || goal->frame_id == pose.frame_id;
        if (same_frame != frames_ok_) {  // health says so once, when it changes
            frames_ok_ = same_frame;
            if (same_frame) ctx.report(fw::Health::ok, "");
            else ctx.report(fw::Health::degraded, "goal in frame '" + goal->frame_id + "', pose in '" + pose.frame_id +
                                                      "': standing still");
        }
        if (!same_frame) return;
        const double dx = goal->pose.position.x - pose.pose.position.x;
        const double dy = goal->pose.position.y - pose.pose.position.y;
        const double distance = std::hypot(dx, dy);
        if (distance < p.tolerance) return;
        const double err = std::remainder(std::atan2(dy, dx) - yaw_of(pose.pose.orientation), 2 * M_PI);
        cmd.linear.x = std::clamp(p.k_distance * distance * std::max(0.0, std::cos(err)), 0.0, p.max_speed);
        cmd.angular.z = std::clamp(p.k_heading * err, -p.max_turn, p.max_turn);
    }

  private:
    bool frames_ok_ = true;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(GoToGoal,
    INPUTS(("pose", fw::PoseStamped, trigger), ("goal", fw::PoseStamped, latest),
           ("params", diffbot_fw::GoToGoalParams, latest)),
    OUTPUTS(("cmd", fw::Twist)));
```

- `goal` is `latest`: the controller runs at the pace of the poses, and the goal is just the newest one. Until there is a goal it is empty, and the command is to stand still.
- When the pose and the goal are in different frames, it does not guess how to convert: it stands still and sets its health to `degraded` with the reason, through `ctx.report`. The dot at the block's top right on the canvas and `/diagnostics` both show it ([Health and error handling](../concepts/health.md)).
- `fw::Context&` may be the first parameter of any handler.

Open a graph (`graphs/drive.graph.yaml`) and press **Build** on the canvas toolbar (`fw: Build` in the command palette needs the graph in front too); `GoToGoal` then appears in the palette.

## B5.2 A new graph

Copy `graphs/drive.graph.yaml` to `graphs/diffbot.graph.yaml` and open it on the canvas:

1. Delete `cmd` (the `/cmd_vel` input): the controller gives the commands now.
2. Press **New box** and name it `control` (the new box is placed below the others: **Fit View** shows it). Drag `GoToGoal` into it and name it `go`. Drag `goal_in` in too: it asks the topic first (replace the `/goal` in the field with `/goal_pose`), and then you name the block `goal`.
3. Connect: `odom.pose` → `go.pose`, `goal.goal` → `go.goal`, `go.cmd` → `kinematics.cmd`; `config://go_to_goal.yaml` to `go.params` (right-click the port → **Connect a URI...**, as in B2).
4. Open the graph as text and add `workers: 1` to the box `control`.

The timestamp of `/goal_pose`: the message RViz's **2D Goal Pose** sends has a `header.stamp`, but one sent by hand with `ros2 topic pub` has 0. In the graph file, write `goal`'s topic in the form below; `header_or_receive` takes the time of arrival when the stamp is 0:

```yaml
      goal: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }
```

## B5.3 Extracting a sub-graph

Select `go`, right-click → **Extract to Subgraph…**. Answer `controller` for the name (the field holds `go`) and `go to a goal pose; pose and goal in, a velocity command out` for the description (the grey text is an example). The editor writes `graphs/subgraphs/controller.subgraph.yaml` and replaces `go` on the graph with an instance, `controller`.

![Right-click go: Extract to Subgraph…](../../img/b5-extract-subgraph.png)

Now turn on the recording of the controller's command: click `controller`, and in its details, under **Startup taps (saved in graph file)**, tick **record** for `cmd`. This writes the tap `controller.cmd` and `tap_record: true` on the box `control`, which recording needs. Do it after extracting: Extract to Subgraph drops the taps of the blocks it moves, and a tap ticked on `go.cmd` before it is gone without a word. The graph now has:

```yaml
  control:
    workers: 1
    tap_record: true
    blocks:
      goal: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }
      controller: { subgraph: subgraphs/controller.subgraph.yaml }
edges:
  - config://go_to_goal.yaml -> controller.params
  - odom.pose -> controller.pose
  - goal.goal -> controller.goal
  - controller.cmd -> kinematics.cmd
taps:
  # ... the taps of drive.graph.yaml, as they were
  - { output: controller.cmd, record: true }
```

Every connection that crossed the edge of the selection becomes a port of the sub-graph, the parameter file included. But the parameters are this implementation's own business: another controller has entirely different ones, and they do not belong in the slot's interface. So move the parameter file's connection into the sub-graph: delete `config://go_to_goal.yaml -> controller.params` from the graph and change the sub-graph file to:

**`graphs/subgraphs/controller.subgraph.yaml`**

```yaml
# The controller's slot: from where the robot is (pose) and where it should go (goal) to a velocity command (cmd).
# The interface is the contract; what is inside can be replaced by another sub-graph with the same ports (a planner
# with a costmap, a path follower: fw blocks, not ROS topics), and the graphs that place it do not change.
#   inputs:  pose  fw/PoseStamped, at the feedback's rate (wheel odometry, or ORB-SLAM3's pose)
#            goal  fw/PoseStamped, in the pose's frame
#   outputs: cmd   fw/Twist: linear.x in m/s, angular.z in rad/s
# This one is the simplest: GoToGoal (algorithms/GoToGoal), a proportional controller.
version: 1
description: go to a goal pose; pose and goal in, a velocity command out
blocks:
  go: { algorithm: GoToGoal }
edges:
  - config://go_to_goal.yaml -> go.params
ports:
  inputs:
    pose: { to: go.pose }
    goal: { to: go.goal }
  outputs:
    cmd: { from: go.cmd }
```

- `ports:` is the slot's contract: each port under `inputs` goes to one or more inputs inside, each port under `outputs` comes from one output inside. The types are those of the ports inside.
- A `config://` in a sub-graph resolves in the `config/` of **the project that places it**. A sub-graph has no `boxes`, `robots`, `sim` or `taps`: it runs in the box of its instance.
- When loaded, a sub-graph expands into an ordinary graph: the inner block `go` of the instance `controller` becomes `controller__go` in the box `control`. Every check, the scheduling and the run are the same as for the same graph written by hand. A tap is written `controller.cmd` (the instance's port) or `controller/go.cmd` (the inner block).

The instance node on the canvas lists the three ports, after a `config` pin that every instance has (for a file that overrides the sub-graph's parameters, not used here); double-click it to open the sub-graph. The full rules of sub-graph files are in the sub-graph section of [Graph file](../reference/graph-file.md). Apart from comments, the finished graph is the same as the example's [`graphs/diffbot.graph.yaml`](../../../examples/diffbot_fw/graphs/diffbot.graph.yaml), but for the world-only block `lidar` in `io`, kept there for later work: this tutorial does not use it.

## B5.4 Running

Choose **Sim** on the canvas toolbar and, with the test world up ([B1.3](b1-robot-sim.md#b13-starting-the-test-world); without it, every box stops with `no simulated world within 10 s`), press **Run · sim**. Then send a goal:

```bash
ros2 topic pub --once /goal_pose geometry_msgs/msg/PoseStamped \
    "{header: {frame_id: odom}, pose: {position: {x: 1.0, y: 0.5}, orientation: {w: 1.0}}}"
ros2 topic echo /fw/tap/drive/truth/pose --field pose.pose.position
```

The robot first turns toward the goal on the spot, then drives, and after about 4 seconds (simulated time) stops about 5 cm from the goal. Send it again with the goal's `frame_id` set to `map`: the dot at the top right of the `controller` node on the canvas turns `degraded` (point at it for the message, `goal in frame 'map', pose in 'odom': standing still`), and the robot does not move. `/diagnostics` names the inner block: `fw/control/controller__go`.

**Replacing the implementation.** This is what the slot is for: write another `graphs/subgraphs/planner.subgraph.yaml`, say with three blocks for a costmap, global planning and path following; as long as its ports are again `pose` and `goal` in and `cmd` out, point the instance's `subgraph:` at it and nothing else in the graph changes.

## Check

- `fw check graphs/diffbot.graph.yaml --target sim` prints `ok (3 box(es), 12 block(s))` (the instance expands into its inner blocks).
- After the goal `(1.0, 0.5)` is sent, `truth` stops within 0.12 m of it.
- The `subgraphs` of `fw check --json graphs/diffbot.graph.yaml` lists the instance `controller` and its three ports.

## Further reading

- [Graph file](../reference/graph-file.md): sub-graph instances, `ports:`, `pkg://`
- [Health and error handling](../concepts/health.md)

---

Previous: [B4. Odometry and ROS](b4-odom-ros.md)　Next: [B6. Putting the system together](b6-system.md)
