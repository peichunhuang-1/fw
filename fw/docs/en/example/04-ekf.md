[fw documentation](../README.md) › [Example tutorial](README.md) › 4. Localization

# 4. Localization: wheel speed, GPS and the EKF

After this step, the graph has three fake sensors and an EKF fusing them, and the estimated position can be seen circling with the robot.

The work is ordered so that what is depended on comes first: two drivers → the EKF's state type → the EKF's parameters → the EKF's status message → the EKF itself → placing them on the graph.

## 4.1 Wheel speed and GPS

The two drivers are built like `imu_fake`, and they share the parameter struct `ekf_nav::FakeParams`. The answers to **New block…**:

| | `wheel_fake` | `gps_fake` |
|---|---|---|
| Kind | `driver` | `driver` |
| Add parameters | `ekf_nav::FakeParams` | `ekf_nav::FakeParams` |
| Add an output | `odom`, `nav_msgs/msg/Odometry` | `fix`, `sensor_msgs/msg/NavSatFix` |
| Period | `20ms` | `200ms` |

`ekf_nav::FakeParams` is now used by the built `imu_fake`, so it is listed in the "ekf_nav" group of the list, no longer marked `(not built)`.

```bash
fw scaffold wheel_fake --kind driver --input params=ekf_nav::FakeParams --output odom=nav_msgs/msg/Odometry --period 20ms
fw scaffold gps_fake --kind driver --input params=ekf_nav::FakeParams --output fix=sensor_msgs/msg/NavSatFix --period 200ms
```

`wheel_fake` uses `nav_msgs`, which `fw scaffold` adds to `CMakeLists.txt` and `package.xml`. The bodies are written like `imu_fake`, only sending different messages; replace the contents of the two files with the example project's versions:

- [`drivers/wheel_fake/wheel_fake.cpp`](../../../examples/ekf_nav/drivers/wheel_fake/wheel_fake.cpp): sends linear and angular velocity with each value; output `STREAM(200)`.
- [`drivers/gps_fake/gps_fake.cpp`](../../../examples/ekf_nav/drivers/gps_fake/gps_fake.cpp): a fix as a real receiver gives it, WGS84 degrees of the fake circle around the site `site_lat` / `site_lon`, with status `STATUS_FIX` and service `SERVICE_GPS` (the same formula as the simulated world's gps: [Simulation](../concepts/sim.md)). It moves `ctx.params<...>()` into the loop and re-reads it on every sample, so a saved parameter file takes effect immediately ([Hot reload](../concepts/params.md#hot-reload)); when `dropout_every` is greater than 0, it drops out for 3 seconds periodically.

Then create two parameter files (when connecting them to the `params` ports on the canvas later, you can also generate them with **Create** and edit them):

**`config/sensors/wheel.yaml`**

```yaml
rate: 50
```

**`config/sensors/gps.yaml`**

```yaml
rate: 5
dropout_every: 120   # a 3 s outage every 2 minutes
```

### GPS in local metres: GpsLocal

The EKF works in metres, a fix is in degrees. `GpsLocal` turns each fix into metres east (in `latitude`) and north (in `longitude`) of a local origin. The origin is in no parameter file: it is the mean of the first fixes. Once found it is sent on the output `origin`, which writes it to `state://gps_origin` (a file that keeps one value across runs, see [Files and URIs](../concepts/files.md)); at the next start, until GPS finds the origin again, it reads that one back on the input `saved` and uses it, so two runs share the local frame. With neither, it sends nothing.

| Question | Answer |
|---|---|
| What kind of block | `parameters`, name `GpsLocalParams`: `fixes` (`int`, `5`), `min_status` (`int`, `0`) |
| What kind of block | `algorithm`, a class, name `GpsLocal`: inputs `fix` (`sensor_msgs/msg/NavSatFix`, trigger) and `saved` (the same type, latest), outputs `local` and `origin` (both `sensor_msgs/msg/NavSatFix`), parameters `ekf_nav::GpsLocalParams` |

```bash
fw scaffold GpsLocalParams --kind params --field fixes:int=5 --field min_status:int=0
fw scaffold GpsLocal --kind algorithm --class --input fix=sensor_msgs/msg/NavSatFix:trigger \
    --input params=ekf_nav::GpsLocalParams:latest --input saved=sensor_msgs/msg/NavSatFix:latest \
    --output local=sensor_msgs/msg/NavSatFix --output origin=sensor_msgs/msg/NavSatFix
```

In `params/gps_local_params.hpp`, add the ranges and descriptions: `min_status` is a `NavSatStatus` status (-1 no fix, 0 fix, 1 SBAS, 2 GBAS).

```cpp
FW_PARAMS(ekf_nav::GpsLocalParams,
          FIELD(fixes, DEFAULT(5), RANGE(1, 1000), DESC("fixes averaged into the origin")),
          FIELD(min_status, DEFAULT(0), RANGE(-1, 2), DESC("the lowest NavSatStatus status a fix may have")))
```

Replace the body with [`algorithms/GpsLocal/GpsLocal.cpp`](../../../examples/ekf_nav/algorithms/GpsLocal/GpsLocal.cpp): `ON_ACTIVATE` clears the origin this run is to find, the first `fixes` fixes of status `min_status` or better are averaged into it and sent once on `origin`, and each later fix is sent as metres from it; until then it uses the origin read on `saved`. `saved` is a `fw::Optional`, so it runs when that is not connected too (finding the origin anew at every start). A fix with `status.service` 0, as `gps_fake` wrote before it gave degrees, is refused with an error that says so. Its file:

**`config/gps_local.yaml`**

```yaml
fixes: 5
min_status: 0
```

## 4.2 The state type EkfState

The EKF sends its state to other blocks, which requires a data type. **New block…**:

| Question | Answer |
|---|---|
| What kind of block | `type` |
| The new type's C++ name | `EkfState` |
| Add a field ×4 | `x`, `y`, `yaw`, `v`, all `double`, default `0` |

```bash
fw scaffold EkfState --kind type --field x:double=0 --field y:double=0 --field yaw:double=0 --field v:double=0
```

The interface writes `types/ekf_state.hpp`; the type ID is `ekf_nav/EkfState` (`<package>/<name>`). The state also needs a covariance and an update count; the interface cannot generate these two fields, so add them in the file:

**`types/ekf_state.hpp`**

```cpp
#pragma once
// EkfState: written by fw scaffold. It is a port's or a resource's type as ekf_nav/EkfState.

#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

struct EkfState {
    double x = 0.0;
    double y = 0.0;
    double yaw = 0.0;
    double v = 0.0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // of x, y, yaw
    std::uint64_t updates = 0;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::EkfState, "ekf_nav/EkfState")
```

This is an **in-process type**: any C++ type works, and it is passed by pointer within a box, but it has no serialized form and therefore cannot cross process boxes. For the kinds of types and how to choose, see [Data types](../concepts/types.md).

## 4.3 The EKF's parameters

**New block…**, kind `parameters`, name `EkfParams`, fields `q_pos`, `q_yaw`, `r_odom`, `r_gps` (`double`, none with a default) and `corr_gain` (`double`, `0.2`):

```bash
fw scaffold EkfParams --kind params --field q_pos:double --field q_yaw:double --field r_odom:double \
    --field r_gps:double --field corr_gain:double=0.2
```

Add ranges in `params/ekf_params.hpp`:

```cpp
FW_PARAMS(ekf_nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
```

and create its parameter file:

**`config/ekf.yaml`**

```yaml
# EKF noise
q_pos: 0.01
q_yaw: 0.001
r_odom: 0.05
r_gps: 1.0
corr_gain: 0.2
```

## 4.4 The status message EkfStatus

The EKF also sends a summary for tools on ROS. Data that crosses process boxes or goes through ROS must be a `.msg` type, so this summary is defined as the project's own message. The interface has no operation for this; it is written entirely by hand.

**`msg/EkfStatus.msg`**

```text
float64 x
float64 y
float64 yaw
float64 cov_trace
uint64 updates
uint64 gps_updates
uint64 corrections
```

In `CMakeLists.txt`, add the message generation and pass its library to `fw_add_blocks`. The lines added are those marked `# new`:

```cmake
find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rosidl_default_generators REQUIRED)                                        # new

rosidl_generate_interfaces(${PROJECT_NAME}                                              # new
  msg/EkfStatus.msg)                                                                    # new
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)   # new

fw_add_blocks(LIBRARIES fw::ros ${own_msgs_target} ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS})   # ${own_msgs_target} is new

ament_package()
```

In `package.xml`, add after `<buildtool_depend>ament_cmake</buildtool_depend>`:

```xml
  <buildtool_depend>rosidl_default_generators</buildtool_depend>
  <exec_depend>rosidl_default_runtime</exec_depend>
  <member_of_group>rosidl_interface_packages</member_of_group>
```

Build once (**Build** or `colcon build`) to generate the message header `<ekf_nav/msg/ekf_status.hpp>`. For the rules of custom messages, see [Custom messages](../concepts/types.md#custom-messages).

> **Note** When you later remove a `.msg` from `rosidl_generate_interfaces`, delete `build/` and `install/` before building; otherwise old generated files remain, and Python tools such as `ros2 topic echo` fail when loading this package's messages.

## 4.5 Creating Ekf through the questions

**New block…**:

| Question | Answer |
|---|---|
| What kind of block | `algorithm` |
| The new algorithm's name | `Ekf` |
| Add parameters | `ekf_nav::EkfParams` |
| Add an input ×3 | `imu`: `sensor_msgs/msg/Imu`; `odom`: `nav_msgs/msg/Odometry`; `gps`: `sensor_msgs/msg/NavSatFix` |
| Add an output | `state`: `ekf_nav/EkfState` |
| Add an output | `pose`: `geometry_msgs/msg/PoseWithCovarianceStamped` |
| Add an output | `status`: `ekf_nav/msg/EkfStatus` |
| Done | |
| The role of each input | `trigger` for all three |

After the build in the previous section, `ekf_nav/msg/EkfStatus` is listed among the ROS messages of the list, like the messages of other packages; before building, it is not in the list. The last row, "Other…", is always shown and is for entering a type ID not in the list (no spaces; `:` only as the `::` of a C++ name); `fw scaffold` recognizes every ID of the form `<package>/msg/<Name>` and writes the correct C++ name and header.

With two or more inputs, the questions ask for each input's role in turn: `trigger` (the handler runs when data arrives), `latest` (the newest value is read when other inputs trigger) or `sync` (matched by timestamp with the other sync inputs). The data of the three sensors arrives and is processed independently, so all three are `trigger`. With several trigger sources, a block is always written as a class, with one handler per source.

![After all ports are added: they are listed to the right of Done](../../img/ui-wizard-ekf-ports.png)

![After pressing Done, the role of each input is asked in turn](../../img/ui-wizard-role.png)

```bash
fw scaffold Ekf --kind algorithm --class --input params=ekf_nav::EkfParams:latest \
    --input imu=sensor_msgs/msg/Imu:trigger --input odom=nav_msgs/msg/Odometry:trigger \
    --input gps=sensor_msgs/msg/NavSatFix:trigger --output state=ekf_nav/EkfState \
    --output pose=geometry_msgs/msg/PoseWithCovarianceStamped --output status=ekf_nav/msg/EkfStatus
```

The interface writes `algorithms/Ekf/Ekf.cpp` (and adds `geometry_msgs` to CMake). The second half of the skeleton:

```cpp
namespace {
class Ekf {
  public:
    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.
    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.
    void on_imu(const sensor_msgs::msg::Imu& imu, const ekf_nav::EkfParams& params, fw::Optional<ekf_nav::EkfState>& state, fw::Optional<geometry_msgs::msg::PoseWithCovarianceStamped>& pose, fw::Optional<ekf_nav::msg::EkfStatus>& status) {
        // TODO: the handler's work
    }
    // on_odom, on_gps: the same
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", geometry_msgs::msg::PoseWithCovarianceStamped), ("status", ekf_nav::msg::EkfStatus)),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), EMITS("state", "pose", "status")),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params"), EMITS("state", "pose", "status")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger), &Ekf::on_gps, USES("params"), EMITS("state", "pose", "status")));
```

Each `ON(...)` binds one trigger port to one handler; `USES` lists the `latest` ports it reads, and `EMITS` the outputs it may send. A handler's parameters are, in order: the triggering input, `USES`, `EMITS`.

## 4.6 Writing the body

In the skeleton, every handler can send all three outputs, but this EKF is designed differently: the three sensor handlers only update internal state, and a separate handler that runs every 20 ms sends the outputs. These changes are made directly in the registration macro and the class. Change the file to:

**`algorithms/Ekf/Ekf.cpp`**

```cpp
#include <algorithm>
#include <cmath>

#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "params/ekf_params.hpp"
#include "types/ekf_state.hpp"

namespace {
using ekf_nav::msg::EkfStatus;
using geometry_msgs::msg::PoseWithCovarianceStamped;

class Ekf {
  public:
    void on_activate() {  // every start: the local origin, heading as the first IMU message says
        s_ = ekf_nav::EkfState{};
        last_t_ = 0;
        have_yaw_ = false;
        gps_ = 0;
    }
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const ekf_nav::EkfParams& p) {
        if (!have_yaw_) {
            const auto& q = m->orientation;
            s_.yaw = std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
            have_yaw_ = true;
        }
        const double t = static_cast<double>(m.stamp().ns) * 1e-9;
        if (last_t_ > 0 && t > last_t_) {
            const double dt = std::min(t - last_t_, 0.1);
            s_.yaw += m->angular_velocity.z * dt;
            s_.x += s_.v * std::cos(s_.yaw) * dt;
            s_.y += s_.v * std::sin(s_.yaw) * dt;
            s_.cov[0] += p.q_pos * dt;
            s_.cov[4] += p.q_pos * dt;
            s_.cov[8] += p.q_yaw * dt;
        }
        last_t_ = t;
    }
    void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p) {
        const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
        s_.v += k * (o.twist.twist.linear.x - s_.v);
        ++s_.updates;
    }
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const ekf_nav::EkfParams& p) {
        for (int i : {0, 1}) {
            const double z = i == 0 ? f.latitude : f.longitude;
            double& xi = i == 0 ? s_.x : s_.y;
            double& c = s_.cov[i * 4];
            const double k = c / (c + p.r_gps);
            xi += k * (z - xi);
            c *= (1 - k);
        }
        ++gps_;
        ++s_.updates;
    }
    void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status) {
        state = s_;
        pose.header.frame_id = "map";
        pose.pose.pose.position.x = s_.x;
        pose.pose.pose.position.y = s_.y;
        pose.pose.pose.orientation.z = std::sin(s_.yaw / 2);
        pose.pose.pose.orientation.w = std::cos(s_.yaw / 2);
        pose.pose.covariance[0] = s_.cov[0];
        pose.pose.covariance[7] = s_.cov[4];
        pose.pose.covariance[35] = s_.cov[8];
        status.x = s_.x;
        status.y = s_.y;
        status.yaw = s_.yaw;
        status.cov_trace = s_.cov[0] + s_.cov[4] + s_.cov[8];
        status.updates = s_.updates;
        status.gps_updates = gps_;
    }

  private:
    ekf_nav::EkfState s_;
    double last_t_ = 0;
    bool have_yaw_ = false;
    std::uint64_t gps_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_ACTIVATE(&Ekf::on_activate),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")));
```

Compared with the skeleton, the handwritten additions and the sections explaining them:

| Change | Explanation |
|---|---|
| `EMITS` removed from the three `ON`s, and the output parameters from their handlers | [Several handlers](../concepts/algorithm-class.md#several-handlers) |
| `ON_PERIOD(20ms, ...)`: sends the three outputs periodically | [ON_PERIOD](../concepts/algorithm-class.md#on_period) |
| `ON_ACTIVATE`: the initial state at every start, the local origin (and, in a simulated world, every time the world starts over) | [Lifecycle callbacks and end of data](../concepts/algorithm-class.md#lifecycle-callbacks-and-end-of-data) |
| The parameter of `on_imu` changed to `fw::Msg<T>`, to read the timestamp | [Parameter order and forms](../concepts/algorithm-function.md#parameter-order-and-forms) |
| `QUEUE(16, drop_oldest)` on `gps` | [Queues](../concepts/algorithm-function.md#queues) |
| `MAX_WAIT(fw::unbounded)` on `imu` | [Detecting waiting time](../concepts/algorithm-class.md#detecting-waiting-time) |

The handlers of one block never run at the same time, so the member `s_` needs no lock ([Threads and reentrancy](../concepts/basics.md#threads-and-reentrancy)).

> **Limitation** The questions cannot yet express the following, which you add to the generated file yourself: a periodic handler (`ON_PERIOD`) on a block that already has trigger inputs, `SERVES` and `CALLS`, `ON_CONFIGURE` and `ON_EOS`, `QUEUE` and `MAX_WAIT` on inputs, and `STREAM` on outputs. After a block is created, the interface cannot add ports to it either; changing ports means changing the registration macro, and after rebuilding, the canvas updates accordingly.

Save, then press **Build**.

## 4.7 Placing them on the graph

Open `graphs/nav.graph.yaml`:

1. Drag `wheel_fake` and `gps_fake` into `sense` and name them `wheel` and `gps`; drag `GpsLocal` there too, named `gps_local`.
2. Drag `Ekf` to empty space outside the boxes. The interface lists the existing boxes and "New box…"; choose "New box…", enter `est`, and name the block `ekf`. If the view is zoomed in so far that there is no space outside the boxes, zoom out with the scroll wheel first.
3. Right-click `wheel.params`, `gps.params`, `gps_local.params` and `ekf.params` → **Connect a URI...**, and connect `config://sensors/wheel.yaml`, `config://sensors/gps.yaml`, `config://gps_local.yaml` and `config://ekf.yaml` respectively. The interface lists the graph's URIs first (for connecting the same URI to a second port; those already read come first, a `state://` that is only written is there too, and an input is not offered `out://`), then the project's files that are there but on no line of the graph yet: `config/`'s yaml files and `state/`'s state files (marked `a file of the project, not on the graph yet`: the parameter files written above, or a URI that left the graph with a block you deleted), and "New URI…" last, its box filled with `config://`. These four files were written above, so pick them from the list; for one not written yet choose "New URI…" and type it.
4. Draw four connections: `imu.imu` → `ekf.imu`, `wheel.odom` → `ekf.odom`, `gps.fix` → `gps_local.fix`, `gps_local.local` → `ekf.gps`. When the types of the two ends differ, the port turns red and shows both types, and releasing creates no connection.
5. Connect the origin to `state://`: on `gps_local.saved`, **Connect a URI...** → "New URI…", and type `state://gps_origin`; on the output `gps_local.origin`, **Connect a URI...** and pick the same `state://gps_origin` from the list.
6. Press **Auto layout**.

The connections from `sense` to `est` cross process boxes and are drawn dashed: the data is serialized there and carried over ROS 2. The outputs of the three sensors are all `.msg` types, so they can cross boxes.

![The canvas after this step: the URI nodes of the four parameter files at the top left; dashed lines are cross-box connections](../../img/ui-canvas-stage4.png)

The graph file is now:

**`graphs/nav.graph.yaml`**

```yaml
version: 1
ros_distro: "humble"
boxes:
  sense:
    blocks:
      imu: { driver: imu_fake }
      wheel: { driver: wheel_fake }
      gps: { driver: gps_fake }
      gps_local: { algorithm: GpsLocal }
  est:
    blocks:
      ekf: { algorithm: Ekf }
edges:
  - config://sensors/imu.yaml -> imu.params
  - config://sensors/wheel.yaml -> wheel.params
  - config://sensors/gps.yaml -> gps.params
  - config://gps_local.yaml -> gps_local.params
  - state://gps_origin -> gps_local.saved
  - gps_local.origin -> state://gps_origin
  - config://ekf.yaml -> ekf.params
  - imu.imu -> ekf.imu
  - wheel.odom -> ekf.odom
  - gps.fix -> gps_local.fix
  - gps_local.local -> ekf.gps
```

## Verification

Press **Run**. Both boxes show `active`. Select `ekf`: the details panel lists the rates of the three inputs (about 200, 50 and 5 Hz), the execution time of each handler, and 50 Hz for each of the three outputs.

To view an output's content, check **publish** below the output `status` in the details panel. This is a **tap**: it also publishes an output inside the graph as a ROS topic, without changing the graph file or restarting. Then in a terminal:

```text
$ ros2 topic echo --once /fw/tap/est/ekf/status
x: 7.7897743645764885
y: 6.18571137756813
yaw: 2.256484427548233
cov_trace: 1.1271287895380568
updates: 339
gps_updates: 20
corrections: 0
---
```

`x` and `y` lie on the circle of radius 10 and advance over time. The local frame starts where the robot was at its first fixes, on the circle's east point, so the circle's centre is at about $(-10, 0)$. Without the canvas, add the following two lines at the end of the graph file and run `fw launch`; the effect is the same:

```yaml
taps:
  - { output: ekf.status, publish: true }
```

Connections within a box are not ROS topics and do not appear in `ros2 topic list`; the three cross-box connections do appear, under `/fw/sense/...`. For taps, see [tap](../concepts/recording.md#tap).

## Further reading

- [Triggers](../concepts/basics.md#triggers), [Data ownership and zero copy](../concepts/basics.md#data-ownership-and-zero-copy)
- [Algorithm: class form](../concepts/algorithm-class.md)
- [Data types](../concepts/types.md)

---

Previous: [3. A first driver](03-first-driver.md)　Next: [5. Connecting to ROS](05-ros.md)
