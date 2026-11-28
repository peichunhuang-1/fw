[fw documentation](../README.md) › [Example](README.md) › 12. In a simulated world

# 12. In a simulated world

Up to step 11 the example has no real robot: every sensor is a fake driver (`imu_fake`, `wheel_fake`, `gps_fake`, `lidar_fake`), and the motor controller is a formula inside `WheelBus`. This step puts **the same** `nav_live.graph.yaml` on a rover in an Isaac Sim world. The sensor data comes from the world, and the commands of `motors` turn the world's four wheels. Not one line of the EKF, the mapping, the mission or the control loop changes.

When it is done the graph has two **targets**:

| target | where it runs | the blocks that touch hardware |
|---|---|---|
| **real** | on the robot (this example has none, so it is steps 1–11 as they were) | run as they are: the fake drivers, `WheelBus` |
| **sim** | on the rover of the simulated world | swapped for a **bridge** to the world, with exactly the same ports: the data comes from the rover's sensors, the commands go to its actuators |

Only drivers and devices are swapped. Every other block, the actuator `motors` with its `SAFE_STOP` and `WATCHDOG` included, is the same code under both targets. So the control loop tested in the world is the one that later goes on the robot. The complete rules are in [Simulation](../concepts/sim.md).

This step uses things no earlier step did:

- **the robot**: which robot the graph runs on (`robots:`). A robot is described by the `robot.yaml` of its own repository: its sensors, its actuators and its hardware parameters.
- **hardware parameters**: the wheel radius, the track and the top speed belong to the robot, not to the algorithm. They are written only in `robot.yaml`, and a block takes them whole through one input of a `FW_HARDWARE` type, from `robot://rover/hardware`.
- **bindings**: which port of a driver or device is which resource of the world (the block's `sim:`).
- **TypeAdapters**: how the project's own types (`WheelSpeeds`, `MotorCommand`) cross as the world's message (`JointState`).

This step is longer than the others, because it touches three places at once: the world (another program), the project's code (hardware parameters and TypeAdapters), and the graph. Do it in order; each section ends with something you can check.

## 12.1 Getting the world ready

The world is another program: fw_sim, a VS Code extension that runs Isaac Sim in docker. Installing and setting it up is in the fw_sim repository's `docs/quickstart.md`; this lists only what this step needs:

1. An NVIDIA GPU, docker and the NVIDIA Container Toolkit. The first time, the Isaac Sim image of about 10 GB is pulled (**Pull the image** in the World view).
2. **The robots root.** Every robot repository is a folder inside one folder of the host, each named as its `robot.yaml`'s `name:`. The example rover is fw_sim's `examples/rover/`, so the simplest robots root is `<the fw_sim checkout>/examples`. In the fw_sim window run **fw sim: Set the robots root…** and pick that folder. The world mounts it read-only at `/robots`; fw mounts the same folder too (12.2).
3. Click ▶ **Start** in the World view's title bar. The first start compiles shaders and takes several minutes; later ones about 30 seconds. It is ready when it says *running* and the status bar shows `sim 1.00×`.
4. In **Robots** click **+**, pick `examples/rover`, and keep the default instance name `r1`. The instance name is its ROS namespace: the rover's topics are `/r1/imu`, `/r1/joints`, `/r1/wheels/cmd`, …. Each resource says whether it is built yet; fw binds only built ones.

The rover has these resources (`examples/rover/robot.yaml`); the bindings below use these names:

| name | what | message type | notes |
|---|---|---|---|
| `imu` | sensor | `sensor_msgs/msg/Imu` | 200 Hz, no noise |
| `joints` | sensor | `sensor_msgs/msg/JointState` | once a physics step, the four wheels `fl`, `fr`, `rl`, `rr` |
| `odom` | sensor | `nav_msgs/msg/Odometry` | 50 Hz, its origin where the rover first appeared |
| `gps` | sensor | `sensor_msgs/msg/NavSatFix` | 5 Hz, WGS84 degrees, 0.5 m horizontal noise |
| `lidar` | sensor | `sensor_msgs/msg/PointCloud2` | 10 Hz, 360 points a turn |
| `front` | sensor | `sensor_msgs/msg/Image` | a camera, not used here |
| `wheels` | actuator | `sensor_msgs/msg/JointState` | the four wheels' speed commands (rad/s), held until the next |
| `base` | actuator | `geometry_msgs/msg/Twist` | the body's velocity directly, not used here |
| `truth/base_link` | ground truth | `nav_msgs/msg/Odometry` | the body's true pose, only the world has it |

`robot.yaml` also has a `hardware:` section, the hardware parameters as the rover's author wrote them, in the author's names and units:

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m,     doc: "between the wheels' contact points" }
  max_wheel:    { value: 30,   unit: rad/s, doc: "the motors' top speed" }
```

They are not step 11's `config/drive.yaml` values (a 0.1 m wheel radius, a 0.5 m track). Run as it is, `SpeedPid` would turn velocity commands into wheel speeds with the wrong radius, and the rover would drive at 0.6 times the command. Section 12.4 deals with that.

**Both sides on one ROS domain.** fw_sim's `fwSim.rosDomainId`, left empty, takes the host's `ROS_DOMAIN_ID` (0 when there is none); the project's dev container is 0 as well, so with neither set they find each other. For another domain (another ROS program on the same network, say), set `fwSim.rosDomainId` in fw_sim, and in the project add `"containerEnv": { "ROS_DOMAIN_ID": "77" }` to `.devcontainer/devcontainer.json`, then Rebuild Container. The project's container runs with `--network=host` (`fw new` writes it), so nothing else is needed when the world is on the same computer.

Check: in the project's terminal, `fw sim world` (no graph) lists the world, its rover and the rate of `/clock`:

```text
world 'fw_sim': proto 1, realtime, ROS humble, epoch 0 (…)
  r1 (rover): imu, joints, odom, gps, lidar, front, wheels, base, truth/base_link
/clock: … per second, 1.00 x real time
```

When it finds no world, it is nearly always a different `ROS_DOMAIN_ID` or RMW on the two sides, or a world not yet *running*.

## 12.2 Mounting the robots root

fw reads the rover's `robot.yaml` to know what it has, so the project's container mounts the same robots root.

Every graph's canvas has a **robot node**. With no robot yet it says *no robot yet*, with **Add robot…** and **robots root: not set** below.

1. Click **robots root: not set** (or **fw: Set robots root…** in the command palette) and give the folder **on the host**: 12.1's `<the fw_sim checkout>/examples`. It may start with `~`.
2. The editor runs `fw robots root <host folder>`: it writes a read-only mount (`source=<host folder>,target=/robots`) into `.devcontainer/devcontainer.json` and offers Rebuild Container. Take it.
3. After the rebuild the container has `/robots/rover/robot.yaml`, and the button reads **robots root: <host folder>**.

On the command line: `fw robots root ~/code/fw_sim/examples`, then **Dev Containers: Rebuild Container**.

The robots root has no default: fw cannot know where your robot repositories are. When the graph's robot is under `/robots` and the container does not mount it, the robot node says **not mounted** with **Set robots root…**, the editor warns once, and `fw check` gives an error.

## 12.3 Adding the robot

Click **Add robot…** on the robot node. The list has:

- the robots of the robots root (here `rover`, with `/robots/rover` beside it);
- with a world running, the world's instances (`r1 (rover)`, with how many resources it has). The list opens at once, and the world's entries are added when `fw sim world` answers, a second or two later;
- **A robot.yaml…**: a robot outside the robots root;
- **Set robots root…**.

Pick `rover`. The graph gets:

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }
```

`rover` is the name the graph gives this robot (`robot://rover/...` uses it); `kind` is the `robot.yaml`'s `name:`; `path` is its folder. The robot node's title becomes `rover`, and it lists the **hardware** port with its three entries: `wheel_radius 60 mm`, `track 0.34 m`, `max_wheel 30 rad/s`.

To use another robot later, the same button reads **Change robot…**. The robot's name in the graph, `rover`, stays; only `kind`, `path` and `instance` change, so the lines from `robot://rover/hardware` all still hold.

> Picking the world's entry (`r1 (rover)`) works too: the robot is then named as the instance, `r1`, its folder is written when this side has it, and the canvas switches to Sim. This example picks from the robots root, so the name is `rover`.

## 12.4 The hardware parameters go to the robot

Step 11 put the wheel radius, the track and the top speed in `DriveParams`, with their values in the project's `config/drive.yaml`. They are the robot's values: with another robot they should change with the robot, not by editing the controller's parameter file. This section moves them into a `FW_HARDWARE` struct, whose values the robot node's **hardware** port sends.

### 12.4.1 The hardware struct

Add [`drive_geometry.hpp`](../../../examples/ekf_nav/params/drive_geometry.hpp) to `params/`. `New block…` has no kind for it yet, so write it by hand:

```cpp
#pragma once
#include "fw/fw.hpp"

namespace ekf_nav {

struct DriveGeometry {
    double wheel_radius = 0;  // m
    double track = 0;         // m between the wheels
    double max_speed = 0;     // rad/s at a wheel
};

}  // namespace ekf_nav

FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m"), DESC("between the wheels' contact points")),
            FIELD(max_speed, UNIT("rad/s"), DESC("the motors' top speed at a wheel")))
```

It is much like `FW_PARAMS`, except that:

- the fields have **the algorithm's own names and units**. `max_speed` is `SpeedPid`'s own name, and need not become `max_wheel` for the rover; a field named differently is mapped in the graph (12.4.4).
- every number has a `UNIT`. fw converts by it: the rover's `60 mm` arrives as `0.06`.
- there is no `DEFAULT` or `RANGE` (a compile error). The values always come from the robot; the project has no "default wheel radius".

### 12.4.2 Three fields out of DriveParams

[`params/drive_params.hpp`](../../../examples/ekf_nav/params/drive_params.hpp) keeps the motors' lag and the controller's gains only:

```cpp
struct DriveParams {
    double tau = 0.08;  // s: how fast a motor follows its command
    double kp = 0.6;
    double ki = 4.0;
};

FW_PARAMS(ekf_nav::DriveParams,
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
```

Delete the lines `wheel_radius`, `track` and `max_speed` from [`config/drive.yaml`](../../../examples/ekf_nav/config/drive.yaml) too.

### 12.4.3 Two blocks read DriveGeometry

`SpeedPid` gets an input `hw` and its handler a parameter; what read `p.track`, `p.wheel_radius` and `p.max_speed` reads `hw`:

```cpp
#include "params/drive_geometry.hpp"
...
    void operator()(const fw::Msg<ekf_nav::WheelSpeeds>& speeds, fw::Optional<const geometry_msgs::msg::Twist&> target,
                    const ekf_nav::DriveGeometry& hw, const ekf_nav::DriveParams& p, fw::Msg<ekf_nav::WheelSpeeds>& cmd) {
        const double v = target ? target->linear.x : 0.0, w = target ? target->angular.z : 0.0;
        const double want_l = (v - w * hw.track / 2) / hw.wheel_radius, want_r = (v + w * hw.track / 2) / hw.wheel_radius;
        ...
    }
...
FW_REGISTER_ALGORITHM_CLASS(SpeedPid,
    INPUTS(("speeds", ekf_nav::WheelSpeeds, trigger), ("target", geometry_msgs::msg::Twist, latest),
           ("hw", ekf_nav::DriveGeometry, latest), ("params", ekf_nav::DriveParams, latest)),
    OUTPUTS(("cmd", ekf_nav::WheelSpeeds)), ON_ACTIVATE(&SpeedPid::on_activate));
```

`hw` is a `latest` input like the parameters: sent once at configure, and never changed after. The inner `wheel()` takes `hw` as well and limits by `hw.max_speed`. All of it: [`algorithms/SpeedPid/SpeedPid.cpp`](../../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp).

`WheelMotors` uses only `max_speed`, so its `params` becomes `hw` altogether:

```cpp
#include "params/drive_geometry.hpp"
...
    void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveGeometry& hw, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -hw.max_speed, hw.max_speed), std::clamp(cmd.right, -hw.max_speed, hw.max_speed)},
                                    false};
    }
...
FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("hw", ekf_nav::DriveGeometry, latest)),
    OUTPUTS(("out", ekf_nav::MotorCommand)),
    ON(("cmd", ekf_nav::WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("hw"), EMITS("out")),
    ...
```

All of it: [`algorithms/WheelMotors/WheelMotors.cpp`](../../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp). `WheelBus` uses only `tau` and does not change.

Click **Build**.

### 12.4.4 Connecting the hardware port

After the build `motors` has no `params` port, so the line from `config://drive.yaml` to `motors.params` has nothing at its end and `fw check` reports it: select it and press Delete.

Then drag from the robot node's **hardware** port to `speed.hw`, and again to `motors.hw`. The graph gets:

```yaml
  - robot://rover/hardware -> [speed.hw, motors.hw]
```

The port goes only to an input of a `FW_HARDWARE` type; dragging it to another input, or a `config://` file to `hw`, is refused, with the reason by the pointer.

`fw check` now says:

```text
error: … DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
```

fw looks for the robot's entry of each field's name: `wheel_radius` and `track` are there, `max_speed` is not, since the rover calls it `max_wheel`. fw does not guess; you say it. The canvas cannot edit this mapping yet, so open the graph in a text editor (**Reopen Editor With… → Text Editor** at the tab's top right, or **Open With…** in the explorer) and add `hardware:` to both blocks:

```yaml
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
```

The keys of `hardware:` are the block's fields, the values the robot's entries. Save and go back to the canvas: `fw check` no longer reports it.

Under the real target the values come from `/robots/rover/robot.yaml`: the `hw` that `speed` gets is `{wheel_radius: 0.06, track: 0.34, max_speed: 30}`. From this step on, the fake robot under real has the rover's dimensions too.

## 12.5 Switching to Sim

Beside **Run** on the canvas toolbar is **Real | Sim** (the tab's title bar has the same switch at the top right); the lit one is the current target. Click **Sim**:

- The Run button reads **Run · sim**, which is `fw launch --target sim`.
- Besides the hardware, the robot node lists the rover's sensors (`imu`, `joints`, `odom`, `gps`, `lidar`, `front`, the truth `base_link`) and actuators (`wheels`, `base`).
- With a world running, the top of the robot node shows the world's name, its mode, the rate of `/clock`, and whether this graph can run in it (`drives r1`, or why not). It asks `fw sim world` every 15 seconds; **Look again** asks now.
- Each block's type row gets a small switch reading **real+sim** (12.8).

Nothing is bound yet, so `fw check` gives errors for the sim target, each starting `sim target:`:

- `wheels` is a device, and without `sim:` that is an **error**: run in the world, it would open a motor controller that is not there.
- `imu`, `wheel`, `gps` and `lidar` are drivers, and without `sim:` that is a **warning**: a driver may read a file or the network, not necessarily hardware, so fw only says so. Here they are fake sensors, though, and run in the world they would feed the EKF a made-up track that has nothing to do with what the rover does, so bind them all.

## 12.6 Binding the sensors

Drag from a block's output to a sensor on the robot node, and the block's `sim:` is written:

| from | to | writes |
|---|---|---|
| `imu.imu` | `imu` | `imu: { driver: imu_fake, sim: { imu: imu } }` |
| `wheel.odom` | `odom` | `wheel: { driver: wheel_fake, sim: { odom: odom } }` |
| `gps.fix` | `gps` | `gps: { driver: gps_fake, sim: { fix: gps } }` |
| `lidar.cloud` | `lidar` | `lidar: { driver: lidar_fake, sim: { cloud: lidar } }` |

The keys of `sim:` are the block's ports, the values the robot's resources. A bound line is drawn green and dashed, and the block is marked **sim**: under the sim target it becomes a bridge.

Without a line: select the block, and the details panel's **Sim binding** has a list for each port that can be bound, offering only the resources of a fitting type. Deleting a green line removes the binding.

**The types are the same.** A bound port carries the world's message, so the port's type must be the resource's message type. The four fake drivers were written with real sensors' messages from the start (steps 3, 4 and 6), so they all fit as they are. A line whose types do not fit is refused, with the reason, for example `imu.imu` dragged to `joints`:

```text
imu.imu is sensor_msgs/msg/Imu, and joints is sensor_msgs/msg/JointState
```

**What happens under the sim target.** A driver bound with `sim:` is swapped for a bridge (`fw/sim/Source`) under the sim target, which sends the world's messages from the same port as they arrive. None of the driver's own functions is called: `imu_fake` does not run, and parameter lines such as `config://sensors/imu.yaml -> imu.params` are taken out under sim. Downstream (`ekf.imu`) sees the same port, so the EKF does not know, and need not know, where the data came from.

**GPS.** `gps_fake` and the rover's `gps` both give a WGS84 `NavSatFix`, so `gps` is bound like the other sensors, and step 4's `GpsLocal` turns it into the metres the EKF reads. `GpsLocal`'s origin is the mean of the first fixes, found again each time the box starts, so in the world the EKF's origin is where the rover started, and nothing needs to know the world's `fwSim.geoOrigin`.

## 12.7 Binding the wheels: TypeAdapters

What remains is `wheels` (`WheelBus`): its read output `speeds` binds to the rover's `joints`, and its write input `cmd` to the actuator `wheels`. Every output and every write input of a device must be bound, or in the world it would quietly have no data.

Try dragging from `wheels.speeds` to `joints`: the line is refused with

```text
wheels.speeds is ekf_nav/WheelSpeeds, and joints is sensor_msgs/msg/JointState
```

and a button beside it, **Write a TypeAdapter…**. `WheelSpeeds` is the project's own struct (two `double`s, left and right), and the world sends a `JointState` (four joints' names and speeds). fw needs to know how the two convert, and that is a TypeAdapter ([TypeAdapter](../concepts/types.md#typeadapter)).

### 12.7.1 Writing the adapter

Click **Write a TypeAdapter…**. The editor runs

```bash
fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState
```

which:

- writes `types/wheel_speeds_ros.hpp`: a `rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState>` whose two conversions are `TODO`, with both sides' fields as comments (`WheelSpeeds`'s `left` and `right`, `JointState`'s `header`, `name`, `position`, `velocity`, `effort`);
- adds `sensor_msgs` to `CMakeLists.txt` and `package.xml` when needed;
- opens the new file and the type's header `types/motors.hpp`, and says the two things to change in the header by hand:

  ```text
  Fill in its two conversions; in types/motors.hpp, after the struct: #include "types/wheel_speeds_ros.hpp"  and  FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState). Build, and ekf_nav/WheelSpeeds binds to sensor_msgs/msg/JointState.
  ```

`FW_REGISTER_TYPE`'s third argument is the type's **`.msg` form**: it crosses boxes, is recorded and is exchanged with the world as that message. A type has one `.msg` form, shared by the robot and the world.

### 12.7.2 Filling in the conversions

`WheelSpeeds` has two sides and the rover four wheels, so you decide how they map. The example ([`types/wheel_speeds_ros.hpp`](../../../examples/ekf_nav/types/wheel_speeds_ros.hpp)):

- The joints are the rover's `fl`, `fr`, `rl`, `rr` (`robot.yaml`'s `joints:`). A TypeAdapter is static and reads neither the graph nor the robot, so they are constants in the adapter.
- Sent, the left speed goes to `fl` and `rl`, the right to `fr` and `rr`.
- Read back, each side is the mean of its two wheels.
- A missing joint, or a `velocity` count other than `name`'s, throws `std::invalid_argument`. That message is not delivered, and is counted `malformed`.

```cpp
namespace ekf_nav::wheel_joints {
inline const std::array<std::string, 4> kNames = {"fl", "fr", "rl", "rr"};
inline constexpr std::array<bool, 4> kLeft = {true, false, true, false};

inline void to_ros(double left, double right, sensor_msgs::msg::JointState& dst) {
    dst.name.assign(kNames.begin(), kNames.end());
    dst.velocity.resize(kNames.size());
    for (std::size_t i = 0; i < kNames.size(); ++i) dst.velocity[i] = kLeft[i] ? left : right;
    dst.position.clear();
    dst.effort.clear();
}

inline void from_ros(const sensor_msgs::msg::JointState& src, double& left, double& right) {
    if (src.velocity.size() != src.name.size())
        throw std::invalid_argument("JointState: " + std::to_string(src.name.size()) + " names and " +
                                    std::to_string(src.velocity.size()) + " velocities");
    double sum[2] = {0, 0};
    for (std::size_t j = 0; j < kNames.size(); ++j) {
        std::size_t i = 0;
        while (i < src.name.size() && src.name[i] != kNames[j]) ++i;
        if (i == src.name.size()) throw std::invalid_argument("JointState: no joint " + kNames[j]);
        sum[kLeft[j] ? 0 : 1] += src.velocity[i];
    }
    left = sum[0] / 2;
    right = sum[1] / 2;
}
}  // namespace ekf_nav::wheel_joints

template <>
struct rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState> {
    ...
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        ekf_nav::wheel_joints::to_ros(src.left, src.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.left, dst.right);
    }
};
```

The two helpers are in a namespace because `MotorCommand`'s adapter uses the same joints. `header.stamp` is not set: fw writes the message's stamp into it when sending, and reads it back when receiving.

### 12.7.3 MotorCommand

Next drag from the robot node's actuator `wheels` to `wheels.cmd`. It is refused the same way; click **Write a TypeAdapter…** again, and `types/motor_command_ros.hpp` is written. `MotorCommand` is wheel speeds plus a brake, and `JointState` has no brake, so ([`types/motor_command_ros.hpp`](../../../examples/ekf_nav/types/motor_command_ros.hpp)):

```cpp
#include "types/wheel_speeds_ros.hpp"
...
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        if (src.brake) ekf_nav::wheel_joints::to_ros(0.0, 0.0, dst);  // a brake: 0 on all four
        else ekf_nav::wheel_joints::to_ros(src.speed.left, src.speed.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.speed.left, dst.speed.right);
        dst.brake = false;
    }
```

### 12.7.4 Registering and building

The end of `types/motors.hpp` becomes:

```cpp
}  // namespace ekf_nav

// Across boxes and to the simulated world, both are the wheels' sensor_msgs/JointState (their TypeAdapters)
#include "types/wheel_speeds_ros.hpp"
#include "types/motor_command_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand", sensor_msgs::msg::JointState)
```

The `#include`s come after the structs: an adapter needs `WheelSpeeds` declared, and does not include this header itself.

Click **Build**. Drag `wheels.speeds` → `joints` and `wheels` → `wheels.cmd` again; this time they hold:

```yaml
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

Under the sim target `wheels` is swapped for the device bridge (`fw/sim/Device`). It is still a device and stays in `drive_loop`: at the start of each cycle it is read first, and sends the latest `/r1/joints` received since the last read; what `motors` writes to it is published to `/r1/wheels/cmd` at once. `SpeedPid` and `WheelMotors` run as they are, and `SAFE_STOP`'s stop value is just another value written to the device, so when the box stops, the watchdog fires or `/nav/estop` says so, the world's rover stops as well.

## 12.8 Which blocks under which target

In a graph with `sim:`, each block's type row has a switch: **real+sim**, **real** or **sim**. A click goes to the next and writes the block's `targets:`.

Every block of this example stays **real+sim**: present under both targets, so no line downstream changes; under sim the bound resource takes the block's place. Switched to **real** (`targets: [real]`), `imu` and its lines would be gone under sim, and the EKF would get no IMU. A block not in the current target is drawn faint with a dashed frame.

**A block only in the world.** For data only the world has, such as the rover's true pose, drag the robot node's `base_link` (truth) onto empty canvas, or use **New block… → from the world (sim only)**. It is a `targets: [sim]` block with no kind; its ports are its bindings:

```yaml
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
```

Its switch always reads **sim** and cannot be clicked: it has no code to run on a robot. The example has no such block; to compare the EKF with the truth, add one, record `truth.pose` under `taps:`, and lay it over `ekf.pose` in the fw viewer afterwards ([step 10](10-replay.md)).

## 12.9 What the graph gained

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # the rover's repository, under the robots root (fw robots root)
boxes:
  sense:
    blocks:
      imu:   { driver: imu_fake, sim: { imu: imu } }
      wheel: { driver: wheel_fake, sim: { odom: odom } }
      gps:   { driver: gps_fake, sim: { fix: gps } }
      gps_local: { algorithm: GpsLocal }
      lidar: { driver: lidar_fake, sim: { cloud: lidar } }
  ...
  drive:
    blocks:
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
      estop:   { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - config://drive.yaml         -> [wheels.params, speed.params]   # motors.params is gone
  - robot://rover/hardware      -> [speed.hw, motors.hw]
  ...
```

With one rover in the world fw finds it alone, and no instance is written. With several robots of one kind, the robot node's **instance** list picks the one this graph drives, written as `robots: rover: { …, instance: r1 }`; `fw launch --instance r2` overrides it at launch. The example's graph has `instance: r1` in its `robots:` entry.

Both targets can now be checked with no world: `/robots/rover/robot.yaml` tells fw what the rover has.

```bash
fw check graphs/nav_live.graph.yaml                  # real, and sim
fw check graphs/nav_live.graph.yaml --target sim     # sim only
```

It reports `ok (5 box(es), 23 block(s))`, with only the `ON_EOS` warning there since step 7.

## 12.10 Running in the world

With the world running (12.1) and the editor under **Sim**, the robot node says `drives r1`, and the dot by each bound resource is filled (the world publishes or subscribes its topic). In a terminal:

```bash
fw sim world graphs/nav_live.graph.yaml
```

starts nothing; it lists the world, `/clock`, whether this graph can run in it (`graphs/nav_live.graph.yaml can run in it, driving r1`), and whether the world serves each bound topic.

Click **Run · sim** (on the command line `fw launch graphs/nav_live.graph.yaml --target sim`). Each box in turn:

1. waits up to 10 seconds for the world; with another protocol version, ROS version or mode than the graph's it does not start;
2. decides which rover it drives (here the only one, `r1`), checks that every bound resource is there, and compares the hardware the world sends with `/robots/rover/robot.yaml` entry by entry, refusing to start when they differ;
3. runs in the rover's namespace on the world's clock (`use_sim_time`). The bridges' topics are relative to that namespace (`/r1/joints`, `/r1/wheels/cmd`); the graph's other topics are as written (`/nav/pose`, `/nav/estop`).

Once all five boxes are `active`:

- The mission starts its patrol, and `mission.cmd`, through `speed`, `motors` and `wheels`, drives the world's rover. `ros2 topic echo /r1/truth/base_link --field pose.pose.position` shows its true position moving.
- Click `drive_loop`: the cycle count goes up as before. It keeps the world's `/clock`, so it stops while the world is paused, and a pause never fires the watchdog.
- Click `ekf`: the IMU, wheel and GPS update counts all go up. `/nav/pose` starts from the mean of the rover's first GPS fixes, so it is off the world's frame by the rover's starting position, with the noise of those fixes as the error.
- The lidar's clouds go into `deskew`, `match` and `paint` as before. fw_sim's default scene is empty, so the map has next to nothing on it; to place obstacles, see `add_box` in fw_sim's guide.
- In a terminal, `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`: as in step 11, `motors` latches and brakes, and the world's rover has all four wheels at zero and stops.

Click **Stop**: `motors` runs `SAFE_STOP(deactivate)`, the stop value goes to the world, and the rover stops; each box says bye to the world.

## 12.11 When the world starts over

Click ↺ **Reset** in fw_sim's World title bar: the rover goes back to its start, at rest, and the world's time starts again from 0. The graph is not restarted; each box in turn:

1. stops, as a deactivate does: `motors` runs `SAFE_STOP(deactivate)`, and what has arrived is handled;
2. tells the world it is ready. The world waits for every box before it resets the scene and the clock;
3. activates again when the world says start.

The terminal shows:

```text
[fw:drive] the simulated world starts over (epoch 1): stopping
[fw:drive] the simulated world started again (epoch 1)
```

A block is the same object before and after a reset (deactivated and activated again, not rebuilt), so its members are kept. Every stateful block of the example resets in `ON_ACTIVATE`: `SpeedPid` clears its integrals, `GpsLocal` finds its origin again, `Ekf` starts over from the new origin with the first IMU message's heading, and `Keyframer` and `Battery` likewise. A block of your own with state that should start over with the world resets it in `ON_ACTIVATE` too, or after a reset it goes on from its old state. World data from before the reset that arrives after it is dropped (counted `old_epoch`).

## 12.12 Lockstep (optional)

So far it was realtime: the world runs at its own pace, and how much the graph does within a step depends on how fast the computer is, so each run differs a little. In lockstep the world and the graph take turns: the world steps only when every box has handled the step, and a scene gives the same result every time.

1. Add `sim: { mode: lockstep }` at the graph's top level. The world runs in the mode of the graph that connects: when the boxes connect, it switches to lockstep and starts over from step 0 (as at a reset). While another, realtime, launch is connected to the world, the boxes do not start.
2. `fw check` now gives some boxes a note: outside a group, with several workers handling one step's data in parallel, a block reading `latest` inputs may see them in another order. What must reproduce bit for bit goes in a group, or its box gets `workers: 1`. `drive_loop` is a group, and the `sense` box is `workers: 1` already.

Once the lockstep boxes have ended, the world stays in lockstep at that step, so `fw sim world` seeing a still `/clock` is as it should be; when a realtime graph connects next, the world switches back to realtime.

## Troubleshooting

| what you see | why, and what to do |
|---|---|
| `fw sim world` finds no world | another `ROS_DOMAIN_ID` or RMW on the two sides, or the world not yet *running* |
| the robot node says **not mounted** | the container does not mount the robots root: **Set robots root…**, then Rebuild Container (12.2) |
| no `rover` in the `Add robot…` list | the robots root is a level off: `rover/robot.yaml` must be right under it, its folder named as its `name:` |
| `… has no 'max_speed' (closest: max_wheel)` | the field is named otherwise than the robot's: give the block `hardware: { max_speed: max_wheel }` (12.4.4) |
| a binding line is refused | the types differ. The hint says what each side is; for the project's own type, **Write a TypeAdapter…** (12.7) |
| `the world has several rover: r1, r2` | the world has more than one: pick one in the robot node's **instance**, or `fw launch --instance` |
| a box will not start: the hardware differs | the world's `hardware` is not `/robots/rover/robot.yaml`'s: the two sides mount different rovers, or robot.yaml changed and the world was not Reloaded |
| it stops 5 seconds after starting: `/clock` still | the world is paused: resume it in fw_sim |
| `wheels`' stats show `malformed` | a `JointState` from the world lacks one of `fl`, `fr`, `rl`, `rr`: the adapter's joints must be the rover's `joints:` |
| the rover drives at 60 % of the command | `SpeedPid` does not have the rover's wheel radius: it still reads `config/drive.yaml`'s old values (12.4) |

## Check

- `fw check graphs/nav_live.graph.yaml` reports `ok`, with no error under either target.
- Switch the editor between Real and Sim: under Real the robot node has the hardware only; under Sim it lists the rover's sensors and actuators, and the five drivers and the device are joined to them by green dashed lines.
- With the world running, **Run · sim**: five boxes `active`, the rover moving in the world, `/nav/pose` published, `/nav/estop` stopping it.
- Reset in fw_sim: the boxes stop and start again by themselves, and the rover patrols again from its start.
- Back to **Real**, **Run · real**: the fake sensors run it as in step 11, with the rover's dimensions in the control loop.

## What next

The project is now complete and identical to [`fw/examples/ekf_nav/`](../../../examples/ekf_nav/) (the example project's live graph is named `nav_live.graph.yaml`, and `step1.graph.yaml` from the end of step 5 is included as well). From here, consult as needed:

- [Concepts](../README.md#concepts): the complete rules of each mechanism.
- [Reference](../README.md#reference): every key of graph files, registration macros, commands and error messages.
- [Known limitations](../reference/limits.md).

## Further reading

- [Simulation](../concepts/sim.md): the complete rules of bindings, bridges, hardware, resets and lockstep
- [The simulator protocol](../reference/sim-protocol.md): `robot.yaml`'s format, and the messages between the world and fw
- [Parameters: hardware from the robot](../concepts/params.md#hardware-from-the-robot): `FW_HARDWARE`
- [TypeAdapter](../concepts/types.md#typeadapter)

---

Previous: [11. Control loop](11-control-loop.md)　[Back to the example tutorial](README.md)
