[fw documentation](../README.md) › [Example tutorial](README.md) › 5. Connecting to ROS

# 5. Connecting to ROS: topics and services

After this step, the EKF's results are published on the ROS topics `/nav/pose` and `/nav/status`, and the EKF can be reset through the ROS service `/nav/reset`. External communication is in a process box of its own, `io`.

Ports inside the graph are not ROS topics. To communicate with ROS nodes outside the graph, place **ROS boundary** blocks in the graph: one side of such a block is ports inside the graph, the other ROS topics, services or TF. The code declares only ports and types; topic and service names are written in the graph.

## 5.1 The ROS boundary blocks

`New block…` has no ROS boundary kind, so this file is written by hand. It can be placed in any subfolder under `algorithms/`:

**`algorithms/io/nav_ros.cpp`**

```cpp
// The ROS boundary: ports and types only, names are in the graph
#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros_io.hpp"

namespace {
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger)));
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
```

- `nav_ros_out` publishes each of its two inputs as a topic.
- `nav_reset_in` receives external requests to a `std_srvs/srv/Trigger` service and hands them to the block in the graph that provides the service. When a request fails or times out inside the graph, `reset_failed` decides the reply.

The file uses `std_srvs`, and handwritten files do not get their dependencies added automatically. Add `find_package(std_srvs REQUIRED)` to `CMakeLists.txt` and `${std_srvs_TARGETS}` to `fw_add_blocks(LIBRARIES ...)`; add `<depend>std_srvs</depend>` to `package.xml`.

## 5.2 Giving Ekf a reset service

A block provides a service with `SERVES`. Add three pieces to `algorithms/Ekf/Ekf.cpp`:

```cpp
#include <std_srvs/srv/trigger.hpp>          // with the other includes
```

```cpp
    // in class Ekf, after on_period
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r) {
        s_ = ekf_nav::EkfState{};  // back to the local origin; the heading from the next IMU message
        have_yaw_ = false;
        std_srvs::srv::Trigger::Response res;
        res.success = true;
        res.message = "ekf reset";
        r.reply(std::move(res));
    }
```

```cpp
    // the last two lines of the registration
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
```

Like the other handlers, `on_reset` never runs at the same time as them, so it can modify `s_` directly. For the rules of services and calls, see [Call connections](../concepts/calls.md).

Press **Build**. `ekf` on the canvas gains a `reset` port, and the `ros` group of the palette gains `nav_ros_out` and `nav_reset_in`.

## 5.3 Placing them on the graph

When a ROS boundary block is dropped, the interface first asks for its external names and writes the answers into the graph file. A topic block asks for each port's topic in turn, with the input box prefilled with `/<port name>`; a service block asks for the service name, and the side receiving external requests also asks for `timeout`, which has no default. Pressing Esc at any question cancels adding the block.

1. Drag `nav_reset_in` into `est` and name it `reset`; answer `/nav/reset` for the service name and `2s` for the timeout.
2. Drag `nav_ros_out` outside the boxes, choose "New box…", enter `io`, and name it `ros`; answer `/nav/pose` and `/nav/status` for the topics of its two ports.
3. Draw connections: `ekf.pose` → `ros.pose`, `ekf.status` → `ros.status`, `reset.call` → `ekf.reset`.

The graph file gains:

```yaml
boxes:
  est:
    blocks:
      ekf: { algorithm: Ekf }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status } }
edges:
  # ...
  - ekf.pose -> ros.pose
  - ekf.status -> ros.status
  - reset.call -> ekf.reset
```

When a name is missing, `fw check` reports it, for example:

```text
ROS output port 'ros.pose' is not bound to a topic (ros["pose"].topic)
ros_service_in 'reset' needs a timeout (service.timeout): external ROS clients have no default to follow, so the framework does not choose one (§4.7)
```

These names are changed in the interface later: select `ros` or `reset`, and the top of the details panel lists each of its topics (or its service's `name` and `timeout`), with **Change…** to ask again; right-click the block → **ROS topics...** does the same. When the code later gives a ROS boundary block a new port (steps 6 and 8), the new port's topic shows in red as `not set` in the panel: press **Set…** beside it, or double-click the block, and the interface asks for the ones not named yet.

**Why a separate `io` box.** Performance is best with all blocks in one box. External communication is separated here so that its priority can later be lowered, keeping it from competing with core computation for CPU (step 9). `ekf.pose` and `ekf.status` are both `.msg` types and can therefore cross boxes; `ekf.state` is an in-process type and must stay in `est`. For the rules and costs of splitting, see [Boxes and the ROS boundary](../concepts/boxes-ros.md).

## Verification

Press **Run**; all three boxes show `active`. In a terminal:

```text
$ ros2 topic hz /nav/pose
average rate: 49.972
$ ros2 topic echo --once /nav/status
x: 3.0042123860397156
y: 9.489202982497014
yaw: 2.8170988282520337
cov_trace: 1.1034361007829685
updates: 633
gps_updates: 48
corrections: 0
---
$ ros2 service call /nav/reset std_srvs/srv/Trigger
response:
std_srvs.srv.Trigger_Response(success=True, message='ekf reset')
```

The tap used for observation in the previous step is no longer needed; if you added `taps:` to the graph file, it can be removed.

The graph at this point is the same as the example project's [`graphs/step1.graph.yaml`](../../../examples/ekf_nav/graphs/step1.graph.yaml) (the example's `nav_ros_out` has two more ports, added later).

## Further reading

- [ROS topics](../concepts/boxes-ros.md#ros-topics): QoS, subscribing to external topics, timestamp conversion
- [ROS services and TF](../concepts/boxes-ros.md#ros-services-and-tf)
- [Call connections](../concepts/calls.md)

---

Previous: [4. Localization](04-ekf.md)　Next: [6. Lidar and the map](06-mapping.md)
