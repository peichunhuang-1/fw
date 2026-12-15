[fw documentation](../README.md) › [Example](README.md) › B2. Motors and encoders

# B2. Motors and encoders

After this chapter the graph has a device `Motors` that stands for the two motors and their encoders and reads the two wheels' angles every 2 ms. Under the real target it is a model of motors on a bench; under the sim target the test world's encoders and motors take its place. Both send data of the same type.

This chapter uses these things for the first time:

- **Types of your own** and **TypeAdapters**: the two wheels' angles, speeds and torques are the project's own types, sent as `sensor_msgs/msg/JointState` between boxes and to and from the world
- **device**: the block that stands for a physical connection, the only code that calls the hardware: it reads the encoders and writes the motors
- **`FW_HARDWARE` and `robot://`**: numbers that belong to the robot, such as the wheel radius and the torque limit, come into a block as one bundle from `robot.yaml`
- **Bindings** (`sim:`): which port of a device stands for which resource of the world under the sim target

## B2.1 The wheels' types

The three quantities of the left and right wheels are a type each. They have only two fields, but declaring them apart lets the type check of connections tell angles, speeds and torques apart; a wrong connection is reported by `fw check` after a build.

**`types/wheels.hpp`**

```cpp
#pragma once
// The two wheels' quantities, left and right. WheelAngles is what the motors device reads (the encoders), WheelTorques
// what it is written (the motors), and WheelSpeeds what the wheel loop passes along: a measured speed or a setpoint.
// Each crosses boxes, taps and the simulated world as a sensor_msgs/msg/JointState (types/wheels_ros.hpp): angles
// as positions, speeds as velocities, torques as efforts, so the device binds to the robot's encoders and motors.

#include "fw/fw.hpp"

namespace diffbot_fw {

struct WheelAngles {
    double left = 0;   // rad, as the encoder counts it from where it started
    double right = 0;
};

struct WheelSpeeds {
    double left = 0;   // rad/s
    double right = 0;
};

struct WheelTorques {
    double left = 0;   // N*m at the wheel
    double right = 0;
};

}  // namespace diffbot_fw

#include "types/wheels_ros.hpp"
FW_REGISTER_TYPE(diffbot_fw::WheelAngles, "diffbot_fw/WheelAngles", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(diffbot_fw::WheelSpeeds, "diffbot_fw/WheelSpeeds", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(diffbot_fw::WheelTorques, "diffbot_fw/WheelTorques", sensor_msgs::msg::JointState)
```

The third argument of `FW_REGISTER_TYPE` is the type's **`.msg` form**. A type that only travels inside one box does not need one; these three cross boxes, can be tapped, and are exchanged with the world (the world's encoders send a `JointState`, its motors take a `JointState`), so they do. The conversion is an `rclcpp::TypeAdapter`; each of the three types maps to one field of `JointState`:

**`types/wheels_ros.hpp`**

```cpp
#pragma once
// The TypeAdapters of diffbot_fw/WheelAngles, WheelSpeeds and WheelTorques: each crosses to the world (and between
// boxes) as a sensor_msgs/msg/JointState of the joints left and right (robots/diffbot/robot.yaml).
// types/wheels.hpp includes this after the structs, before their FW_REGISTER_TYPE.
//
// WheelAngles <-> position: the encoders (joint_state). WheelSpeeds <-> velocity. WheelTorques <-> effort: the motors
// (joint_effort).
// header.stamp is not set here: fw writes the envelope's stamp into it when sent, and reads it back when received.

#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <rclcpp/type_adapter.hpp>
#include <sensor_msgs/msg/joint_state.hpp>

namespace diffbot_fw::joints {
// A TypeAdapter is static (it cannot read the graph), so the joints' names are here: they are robot.yaml's.
inline const char* const kLeft = "left";
inline const char* const kRight = "right";

inline void to_ros(double left, double right, std::vector<double> sensor_msgs::msg::JointState::*field,
                   sensor_msgs::msg::JointState& dst) {
    dst.name = {kLeft, kRight};
    dst.position.clear();
    dst.velocity.clear();
    dst.effort.clear();
    dst.*field = {left, right};
}

// The values of left and right in one of the message's fields; a message without either joint, or whose field
// does not have a value for each name, throws std::invalid_argument
inline void from_ros(const sensor_msgs::msg::JointState& src, std::vector<double> sensor_msgs::msg::JointState::*field,
                     const char* what, double& left, double& right) {
    const auto& v = src.*field;
    if (v.size() != src.name.size())
        throw std::invalid_argument("JointState: " + std::to_string(src.name.size()) + " names and " +
                                    std::to_string(v.size()) + " " + what);
    bool got_l = false, got_r = false;
    for (std::size_t i = 0; i < src.name.size(); ++i) {
        if (src.name[i] == kLeft) left = v[i], got_l = true;
        else if (src.name[i] == kRight) right = v[i], got_r = true;
    }
    if (!got_l || !got_r) throw std::invalid_argument(std::string("JointState: no joint ") + (got_l ? kRight : kLeft));
}
}  // namespace diffbot_fw::joints

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelAngles, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelAngles;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::position, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::position, "positions", dst.left, dst.right);
    }
};

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelSpeeds, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelSpeeds;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::velocity, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::velocity, "velocities", dst.left, dst.right);
    }
};

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelTorques, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelTorques;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::effort, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::effort, "efforts", dst.left, dst.right);
    }
};
```

- The conversion only handles the contents; fw writes `header.stamp` from the data's timestamp and reads it back.
- When a `JointState` from the world lacks one of the wheels, `convert_to_custom` throws; fw drops the message and records why, rather than taking 0 for a measurement.

For a single type, `fw scaffold <Name> --kind type --field ... --to sensor_msgs/msg/JointState` writes the struct, an adapter skeleton and `FW_REGISTER_TYPE` at once; the three types here share their conversion functions, so they are written by hand. The two files use `sensor_msgs`: add `find_package(sensor_msgs REQUIRED)` to `CMakeLists.txt` and `fw::ros ${sensor_msgs_TARGETS}` to `fw_add_blocks(LIBRARIES ...)`, and add `<depend>sensor_msgs</depend>` to `package.xml`. (When the `fw scaffold` of the next section uses a ROS type, it adds them itself.) The rules for TypeAdapters are in [Data types](../concepts/types.md#typeadapter).

## B2.2 Hardware parameters and the motor model's parameters

**The robot's dimensions.** The wheel radius, the track, the top speed and the torque limit belong to the robot: they change with the robot, so they are not in the project's parameter files. They are declared as an `FW_HARDWARE` struct, and their values come in through the robot node's **hardware** port. **New block…**, kind `hardware`, name `DriveHardware`, every field a `double` with its unit:

```bash
fw scaffold DriveHardware --kind hardware --field wheel_radius:double:m --field track:double:m \
    --field max_speed:double:rad/s --field max_torque:double:N*m
```

The generated `params/drive_hardware.hpp` can be used as it is; the example adds a `DESC` to each field (and, for the parameter structs, `RANGE`s and comments; none of this changes the results of this tutorial):

```cpp
FW_HARDWARE(diffbot_fw::DriveHardware,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m"), DESC("between the wheels' contact points")),
            FIELD(max_speed, UNIT("rad/s"), DESC("the top speed a wheel is commanded")),
            FIELD(max_torque, UNIT("N*m"), DESC("the most torque a motor gives, at the wheel")))
```

The fields of `FW_HARDWARE` have no defaults. fw looks each one up by name in the robot's `hardware:` and converts the unit: `wheel_radius` in `robot.yaml` is `50 mm`, and the block receives `0.05` (the field's unit is `m`). A missing entry or an incompatible unit is an error of `fw check`.

**The motor model.** This example has no real motors: under the real target the device uses a model in place of a motor controller, and the model's parameters are an ordinary parameter struct:

```bash
fw scaffold BenchParams --kind params --field inertia:double=0.01 --field damping:double=0.02 \
    --field friction:double=0.05 --field encoder_cpr:int=4096
```

**`config/bench.yaml`**

```yaml
# The bench's motor model (real target only: in the world, the world's motors). The test world's --motor 0.01,0.02,0.05
# and --encoder-cpr 4096 are the same motors.
inertia: 0.01
damping: 0.02
friction: 0.05
encoder_cpr: 4096
```

The model itself (`BenchMotors`: the integration of inertia, damping and friction, and the angle read as whole counts) has nothing to do with fw; copy it from the example, in a terminal on your machine as in [B1.2](b1-robot-sim.md#b12-describing-the-robot) (`<fw>` is your clone of fw):

```bash
mkdir -p devices/Motors
cp <fw>/examples/diffbot_fw/devices/Motors/bench_motors.hpp devices/Motors/
```

It is the same model as the test world's `--motor`, so gains tuned under the real target hold in the test world too.

## B2.3 The device: Motors

**New block…**, kind `device`, name `Motors`:

| Question | Answer |
|---|---|
| Add parameters | `diffbot_fw::BenchParams`, and another one, `hw`: `diffbot_fw::DriveHardware` |
| Add an output (what it reads) | `encoders`: `diffbot_fw/WheelAngles` |
| Add an input (what it writes) | `torque`: `diffbot_fw/WheelTorques` |
| How often it reads outside a group | Leave it empty (B3 puts it in a group, whose period decides) |

```bash
fw scaffold Motors --kind device --input params=diffbot_fw::BenchParams:latest \
    --input hw=diffbot_fw::DriveHardware:latest --input torque=diffbot_fw/WheelTorques \
    --output encoders=diffbot_fw/WheelAngles
```

It needs the types of B2.1 and the two structs of B2.2 written first: a type fw cannot find is written into the skeleton as `TODO_…` (`TODO_diffbot_fw_WheelAngles`), which does not build, and `fw scaffold` warns of it (`warning: fw cannot name diffbot_fw/WheelAngles`). The skeleton is in `devices/Motors/Motors.cpp`, with `open` / `close` (opening and closing the connection), `read` (one read) and a function that writes the torques. The model needs no connection, so `open` / `close` go, and `read` takes the parameters:

**`devices/Motors/Motors.cpp`**

```cpp
// Motors: the device of the two motors and their encoders, the only block that talks to them. In the group wheel_loop
// it is read first each cycle (the encoders' angles); what WheelPid sends it (the torques) is written at once.
//
// Under the sim target the framework swaps it for a bridge to the robot's encoders (joint_state) and motors
// (joint_effort): graphs bind it with sim: { encoders: encoders, torque: motors }. Under the real target this example
// has no hardware, so the controller is the bench's model (bench_motors.hpp); a real robot's device would open its
// serial link in ON_CONFIGURE, read the encoders in read() and send the torques in write().
#include "devices/Motors/bench_motors.hpp"
#include "fw/fw.hpp"
#include "params/bench_params.hpp"
#include "params/drive_hardware.hpp"
#include "types/wheels.hpp"

namespace {
class Motors {
  public:
    void read(fw::ReadContext& ctx, const diffbot_fw::BenchParams& p, const diffbot_fw::DriveHardware& hw) {
        bench_.advance(ctx.now().ns, p, hw.max_torque);
        ctx.emit("encoders", bench_.encoders(p.encoder_cpr), ctx.now());
    }
    void write(const diffbot_fw::WheelTorques& t) { bench_.command(t); }

  private:
    diffbot_fw::BenchMotors bench_;
};
}  // namespace

FW_REGISTER_DEVICE(Motors,
    INPUTS(("params", diffbot_fw::BenchParams, latest), ("hw", diffbot_fw::DriveHardware, latest)),
    OUTPUTS(("encoders", diffbot_fw::WheelAngles)),
    ON_READ(&Motors::read, USES("params", "hw")),
    ON(("torque", diffbot_fw::WheelTorques, trigger), &Motors::write));
```

- Each call of `read` reads one sample and returns; it does not run a loop of its own. `ctx.now()` is the ROS time of this read, and is also the data's timestamp.
- `write` is called when a torque arrives, right away on the sender's thread, without a queue. `read` and `write` never run at the same time, so the members need no lock.
- For real motors, only this file changes: `ON_CONFIGURE` opens the serial or CAN link, `read` reads the encoders, `write` sends the torques. Neither the graph nor any other block changes.

The project now has a block of its own, so the three example blocks from `fw new` can go:

```bash
rm -r drivers/example_count drivers/example_pulse algorithms/example
```

Press **Build** on the canvas toolbar (open any graph, such as `graphs/drive.graph.yaml`), or `fw: Build` in the command palette with a graph in front, or run `colcon build` in a terminal. The full rules for devices are in [Devices and actuators](../concepts/device.md#devices).

## B2.4 On the graph

Open `graphs/drive.graph.yaml` and switch to **Real**:

1. Drag `Motors` into the box `drive` and name it `motors`.
2. Connect `config://bench.yaml` to `motors.params` (right-click the port → **Connect a URI...**).
3. Drag from the robot node's **hardware** port to `motors.hw`. This port only connects to inputs of an `FW_HARDWARE` type; dragged onto another input it does not drop, and the reason is shown next to the pointer.
4. Select `motors`, and in the details panel's **Startup taps (saved in graph file)** tick **publish** for `encoders`.

`fw check` now reports `device 'motors' (Motors) has no period`: a device outside a group needs the graph to say how often it is read. The canvas has no field for it: press the **Open the graph as text** icon on the tab's title bar (`fw: Open the graph as text` in the command palette) and add `period: 2ms` to `motors`. When B3 puts it in a group, this goes away again.

Now `fw check` has a single error left, marked `sim target:`:

```text
error: sim target: device 'motors' would open its hardware under the sim target; bind its ports to the world (sim: { <port>: <resource> }), or give it targets: [real]
```

A device stands for hardware; running in a world, it must not open the real hardware, so under the sim target it has to be bound to the world (a driver without bindings only gets a warning: it may be reading a file). Switch to **Sim**, drag from `motors.encoders` to the robot node's sensor `encoders`, then from the robot node's actuator `motors` to `motors.torque`. The graph file:

**`graphs/drive.graph.yaml`**

```yaml
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
boxes:
  drive:
    blocks:
      truth:  { sim: { pose: truth/base_link }, targets: [sim] }
      motors: { device: Motors, period: 2ms, sim: { encoders: encoders, torque: motors } }
edges:
  - config://bench.yaml      -> motors.params
  - robot://diffbot/hardware -> motors.hw
taps:
  - { output: truth.pose, publish: true }
  - { output: motors.encoders, publish: true }
```

Under the sim target `motors` is replaced by a bridge (`fw/sim/Device`): its `encoders` are the world's `/r1/encoders`, and what is sent to `torque` is published on `/r1/motors/cmd`, both converted by the TypeAdapters of B2.1. `motors.params` and `motors.hw` are not used under the sim target. Select `motors`: the details panel's **Sim binding** lists each binding.

## B2.5 Running

**Run · real**, then look at the encoders:

```bash
ros2 topic echo --once /fw/tap/drive/motors/encoders --field position
```

```text
array('d', [0.0, 0.0])
---
```

No block writes a torque yet, so the wheels stand still. With the test world still up ([B1.3](b1-robot-sim.md#b13-starting-the-test-world); if you stopped it, the robot node under **Sim** says `no world running`: start it again as there), press **Stop**, switch to **Sim** and press **Run · sim**: the result is the same, only the data comes from the world. Select `motors`: the details panel counts the writes (0) and the reads, and its `encoders` row shows the rate: about 500 /s under the real target; under the sim target the device reads at the world's pace, 500 /s times the `/clock` rate the robot node shows (about 250 /s at `0.50×`).

## Check

- `fw check graphs/drive.graph.yaml` and `fw check graphs/drive.graph.yaml --target sim` both print `ok (1 box(es), 2 block(s))`, with one warning, `input 'motors.torque' is not connected`: no block writes a torque yet; B3 connects one.
- Under both targets `/fw/tap/drive/motors/encoders` has data, with both positions at 0.

## Further reading

- [Devices and actuators](../concepts/device.md)
- [Data types](../concepts/types.md#typeadapter): TypeAdapters
- [Simulation](../concepts/sim.md#binding-blocks-to-the-world): binding blocks to the world, hardware parameters

---

Previous: [B1. The robot and the test world](b1-robot-sim.md)　Next: [B3. The wheel-speed loop and the emergency stop](b3-wheel-loop.md)
