[fw documentation](../README.md) › [Example tutorial](README.md) › 12. Control loop

# 12. Control loop: wheel speed control

After this step, the mission's velocity command `/nav/cmd_vel` is not only published to ROS: it becomes the speeds of the two wheels and reaches the motors. Reading back the wheel speeds, computing and sending the command run one after the other every 10 ms, with the jitter measured; when commands stop or `/nav/estop` says so, the motors stop by themselves. The same control loop drives a fake motor controller under real, and the four wheels of the world's rover under sim ([step 11](11-sim.md)).

This step uses things not used before:

- a **device**: a block that stands for a hardware connection, the only code that calls the hardware. Here it is the motor controller `WheelBus`: it reads back the wheel speeds and is written the commands
- an **actuator**: an algorithm that writes a device, here `WheelMotors`: it keeps the commands within limits. The framework makes sure it always has a safe stop
- a **group**: some blocks that run one after the other on a thread of their own every period, here `drive_loop`
- **hardware parameters**: the wheel radius, the track and the top speed belong to the robot, not to the algorithm. They are written only in `robot.yaml`, and a block takes them whole through one input of a `FW_HARDWARE` type, from `robot://rover/hardware`
- **TypeAdapters**: how the project's own types (`WheelSpeeds`, `MotorCommand`) cross as the world's message (`JointState`)

![The group drive_loop folded into one node in the box drive, the emergency stop's ROS input estop, and mission, which feeds speed](../../img/ui-canvas-stage11.png)

The picture is the editor's canvas. The node with the magenta dashed outline is the group `drive_loop`, holding the blocks `wheels`, `speed` and `motors`; the canvas folds the group into one node, titled with its period, and the ports on the node are the ones connected outside the group, written `block.port`. `speed.target` is a latest input, so it may come from `mission.cmd` outside the group; `motors.estop` is the emergency stop input, which may come from outside too, and is handled the moment it comes.

Under real the motor controller is simulated: `WheelBus` keeps the command and lets the speeds follow it with a first-order lag. For a real motor controller, only `WheelBus`'s `read` and `write` change, to read and write over the serial / CAN link; `WheelMotors`'s limits and stopping, the graph and the group stay as they are.

The step does three things in turn: the types, the parameters and three blocks (12.1–12.4); the graph, run under real first (12.5–12.6); and last, `wheels` bound to the world (12.7–12.8). The code of each section is what the files hold at that point; the example project's files are as they are at the end of the step.

## 12.1 Types and parameters

**The controller's parameters.** **New block…**, kind `parameters`, name `DriveParams`, every field a `double`: `tau` (`0.08`, the time constant a motor follows its command with), `kp` (`0.6`), `ki` (`4`).

```bash
fw scaffold DriveParams --kind params --field tau:double=0.08 --field kp:double=0.6 --field ki:double=4
```

Give `FW_PARAMS` in `params/drive_params.hpp` the ranges:

```cpp
FW_PARAMS(ekf_nav::DriveParams,
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
```

and write its parameter file (when it is connected to a `params` port on the canvas later, **Create** can also write it, to be edited after):

**`config/drive.yaml`**

```yaml
tau: 0.08
kp: 0.6
ki: 4.0
```

**The robot's dimensions.** The wheel radius, the track and the top speed are numbers the controller needs too, but they are the robot's values: with another robot they should change with the robot, not by editing the controller's parameter file. So they are not in `DriveParams` but in a `FW_HARDWARE` struct, whose values the robot node's **hardware** port sends (the `rover` added in step 11, whose `robot.yaml` has `wheel_radius`, `track` and `max_wheel`).

Add `drive_geometry.hpp` in `params/`. `New block…` has no such kind yet, so write it by hand:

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

- the fields have **the algorithm's own names and units**. `max_speed` need not become `max_wheel` for the rover; a field named differently is mapped in the graph (12.5).
- every number has a `UNIT`. fw converts by it: the rover's `60 mm` arrives as `0.06`.
- there is no `DEFAULT` or `RANGE` (a compile error). The values always come from the robot; the project has no "default wheel radius".

Once it is saved, **New block…**'s list of types has `ekf_nav::DriveGeometry` (under `ekf_nav (not built)` before a build), for 12.3 and 12.4.

**The wheel speeds and the command.** The wheel speeds, the command sent to the motors and the fake motor controller are in one header. Add `types/motors.hpp`:

```cpp
#pragma once
// Motors (step 12): what the wheels measure and are told, and the fake motor controller behind the device
// WheelBus.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

// Wheel speeds in rad/s, left and right: measured (what WheelBus reads) or wanted (the speed controller)
struct WheelSpeeds {
    double left = 0.0;
    double right = 0.0;
};

// What WheelMotors sends the device: the wheel speeds, and whether to brake
struct MotorCommand {
    WheelSpeeds speed;
    bool brake = false;
};

// The fake motor controller: each wheel follows its command as a first-order lag with time constant tau; braked
// holds both at 0 until a command comes. On the robot this is the controller at the end of the serial link.
struct Motors {
    WheelSpeeds command;
    WheelSpeeds speed;
    bool braked = false;
    std::int64_t last_ns = 0;  // ROS time of the last advance

    void advance(std::int64_t now_ns, double tau) {
        const double dt = last_ns == 0 ? 0.0 : std::clamp((now_ns - last_ns) * 1e-9, 0.0, 0.1);
        last_ns = now_ns;
        const double k = tau > 0 ? 1.0 - std::exp(-dt / tau) : 1.0;
        const WheelSpeeds want = braked ? WheelSpeeds{} : command;
        speed.left += (want.left - speed.left) * k;
        speed.right += (want.right - speed.right) * k;
    }
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds")
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand")
```

`WheelSpeeds` is the speed of the left and right wheel, `MotorCommand` the speeds and whether to brake, and `Motors` the fake controller, whose `advance()` lets the speeds follow the command with the time constant `tau`, and holds them at 0 while `braked`.

Both `FW_REGISTER_TYPE`s have two arguments for now: the two types go only within the box `drive`, cross no box and are not exchanged with the world yet. When 12.7 writes their TypeAdapters, fw adds each adapter's `#include` and the third argument here; the example project's [`types/motors.hpp`](../../../examples/ekf_nav/types/motors.hpp) is as it is after that, so do not write it as that one now.

## 12.2 The motor controller: a device

**New block…**, kind `device`, name `WheelBus`:

| Question | Answer |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add an output (what it reads) | `speeds`: `ekf_nav/WheelSpeeds` |
| Add an input (what it writes) | `cmd`: `ekf_nav/MotorCommand` |
| How often it reads outside a group | Empty (it goes in a group, which sets the period) |

```bash
fw scaffold WheelBus --kind device --input params=ekf_nav::DriveParams:latest \
    --input cmd=ekf_nav/MotorCommand --output speeds=ekf_nav/WheelSpeeds
```

A device is always a class; the file is written in `devices/WheelBus/`. The skeleton has `open` / `close` (the connection), `read` (once a cycle) and a function per channel it writes. The simulated controller opens no connection, so the example takes `open` / `close` out and lets `read` use the parameters:

```cpp
class WheelBus {
  public:
    void read(fw::ReadContext& ctx, const ekf_nav::DriveParams& p) {
        motors_.advance(ctx.now().ns, p.tau);  // the simulation: on the hardware this is the read over the serial link
        ctx.emit("speeds", motors_.speed, ctx.now());
    }
    void write(const ekf_nav::MotorCommand& c) {
        motors_.command = c.speed;
        motors_.braked = c.brake;
    }

  private:
    ekf_nav::Motors motors_;
};
```

Each call of `read` reads once and returns; it runs no loop of its own, and `ctx.now()` is the ROS time the cycle started. `write` is called the moment a command comes. The two never run at the same time, so no lock is needed. Replace the file with the example's [`devices/WheelBus/WheelBus.cpp`](../../../examples/ekf_nav/devices/WheelBus/WheelBus.cpp) (it does not change after this step).

## 12.3 The speed controller

An ordinary algorithm. **New block…**, kind `algorithm`, name `SpeedPid`: inputs `speeds`: `ekf_nav/WheelSpeeds` (`trigger`), `target`: `geometry_msgs/msg/Twist` (`latest`) and `hw`: `ekf_nav::DriveGeometry` (`latest`), parameters `ekf_nav::DriveParams`, output `cmd`: `ekf_nav/WheelSpeeds`, as a class.

```bash
fw scaffold SpeedPid --kind algorithm --class --input speeds=ekf_nav/WheelSpeeds:trigger \
    --input target=geometry_msgs/msg/Twist:latest --input hw=ekf_nav::DriveGeometry:latest \
    --input params=ekf_nav::DriveParams:latest --output cmd=ekf_nav/WheelSpeeds
```

Make `target` an `fw::Optional`: before the mission sends a command, the robot stands still. The output is an `fw::Msg`, keeping the wheel speeds' stamp. The wanted speed of each wheel comes from the differential drive's `v` and `w`, then a PI controller works on the measured speeds; the dimensions are read from `hw`, the gains from `p`:

```cpp
    void operator()(const fw::Msg<ekf_nav::WheelSpeeds>& speeds, fw::Optional<const geometry_msgs::msg::Twist&> target,
                    const ekf_nav::DriveGeometry& hw, const ekf_nav::DriveParams& p, fw::Msg<ekf_nav::WheelSpeeds>& cmd) {
        const double v = target ? target->linear.x : 0.0, w = target ? target->angular.z : 0.0;
        const double want_l = (v - w * hw.track / 2) / hw.wheel_radius, want_r = (v + w * hw.track / 2) / hw.wheel_radius;
        ...
    }
    void on_activate() { int_l_ = int_r_ = 0, last_ns_ = 0; }
```

`hw` is a `latest` input like the parameters: sent once at configure, and never changed after. The inner `wheel()` limits the integral and the output by `hw.max_speed`. `ON_ACTIVATE` clears the integrals, so every start, and a world that starts over ([11.9](11-sim.md#119-when-the-world-starts-over)), begins from 0. Replace the file with the example's [`algorithms/SpeedPid/SpeedPid.cpp`](../../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp) (it does not change after this step).

## 12.4 The motors: an actuator

**New block…**, kind `algorithm`, name `WheelMotors`. It writes a device, so what it sends the device is added with "Add an output to a device"; after that the menu offers an emergency input. After Done, each of the two inputs is asked how it is used, then the watchdog:

| Question | Answer |
|---|---|
| Add an input | `cmd`: `ekf_nav/WheelSpeeds` |
| Add an input | `hw`: `ekf_nav::DriveGeometry` |
| Add an output to a device | `out`: `ekf_nav/MotorCommand` |
| Add an emergency input | `estop`: `std_msgs/msg/Bool` |
| How cmd is used | `trigger` |
| How hw is used | `latest` |
| How long without a command on cmd before it stops | `50ms` |

![After Done, cmd's watchdog is asked: how long without a command before it stops; empty sets none](../../img/ui-wizard-watchdog.png)

```bash
fw scaffold WheelMotors --kind algorithm --input hw=ekf_nav::DriveGeometry:latest \
    --input cmd=ekf_nav/WheelSpeeds --output out=ekf_nav/MotorCommand:device \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=50ms
```

An actuator is just an algorithm that writes a device, always a class; the file is written in `algorithms/WheelMotors/`. The skeleton has three functions: `on_cmd` for the commands, `on_estop` for the emergency stop (returning `true` stops it), and the **required** `safe_stop`. `on_cmd` and `safe_stop` each just send a value, which the connection takes to `WheelBus`:

```cpp
void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveGeometry& hw, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -hw.max_speed, hw.max_speed), std::clamp(cmd.right, -hw.max_speed, hw.max_speed)},
                                false};
}
bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{}, why == fw::StopReason::emergency};  // an emergency also brakes
}
```

What `safe_stop` does not use can be taken out of `SAFE_STOP(...)`'s `USES` (the example leaves out `hw`). The framework calls it when the box stops, when a handler threw, after 50 ms without a command, on an emergency stop and at the end of the data, once each time it stops, and what it sends is written to `WheelBus` at once; after an emergency stop it latches until the next activate ([SAFE_STOP](../concepts/device.md#safe_stop)). Replace the file with the example's [`algorithms/WheelMotors/WheelMotors.cpp`](../../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp) (it does not change after this step).

The limits are in the actuator, not the device: with another motor controller (or a simulator) only the device is swapped, and the limits and the stopping still run.

The emergency stop comes from the ROS topic `/nav/estop`, so it needs a ROS input (ROS boundary blocks are written in C++, see [step 5](05-ros.md)). Add the message's header and the registration to [`algorithms/io/nav_ros.cpp`](../../../examples/ekf_nav/algorithms/io/nav_ros.cpp):

```cpp
#include <std_msgs/msg/bool.hpp>
...
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // /nav/estop
```

`CMakeLists.txt` and `package.xml` need `std_msgs`: `fw scaffold` added it for `WheelMotors`, and the hand-written `nav_ros.cpp` uses the same one.

Press **Build**.

## 12.5 On the graph: a group and the hardware

With the canvas under **Real**:

1. Press **New box**, named `drive`. Drag `WheelBus`, `SpeedPid` and `WheelMotors` into it, named `wheels`, `speed` and `motors`; then add the ROS input `estop_in`, named `estop`, its topic bound to `/nav/estop`.
2. Connect: `wheels.speeds` → `speed.speeds`, `speed.cmd` → `motors.cmd`, `motors.out` → `wheels.cmd`, `mission.cmd` → `speed.target`, `estop.stop` → `motors.estop`; `wheels.params` and `speed.params` to `config://drive.yaml` (right-click → **Connect a URI...**).
3. Drag from the robot node's **hardware** port to `speed.hw`, and again to `motors.hw`. The port goes only to an input of a `FW_HARDWARE` type; dragging it to another input, or a `config://` file to `hw`, is refused, with the reason by the pointer. The same once the blocks are in a group: a `FW_HARDWARE` input is always on the group's node (`speed.hw` on `drive_loop`, say), and you drag to it there.

`fw check` now lists these (besides the `ON_EOS` warning there since step 7), taken in turn below:

```text
warning: the boxes need 10 threads together, more than the 8 cores of the target machine
error: device 'wheels' (WheelBus) has no period: its source declares no PERIOD; write period: (e.g. period: 10ms) or put it in a group
error: speed.hw: ekf_nav::DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
error: motors.hw: ekf_nav::DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
error: sim target: device 'wheels' would open its hardware under the sim target; bind its ports to the world (sim: { <port>: <resource> }), or give it targets: [real]
```

**Mapping the hardware's names.** fw looks for the robot's entry of each field's name: `wheel_radius` and `track` are there, `max_speed` is not, since the rover calls it `max_wheel`. fw does not guess; you say it. Open the problem list with the error count under the toolbar (`… errors`): under the problem of `speed.hw` is a button, **Map max_speed to max_wheel**, `max_wheel` being the name nearest it among the rover's entries in a unit that fits. Press it, and the same under the problem of `motors.hw`. The two blocks have `hardware:` now:

```yaml
      speed: { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
```

The keys of `hardware:` are the block's fields, the values the robot's entries; an entry of the field's own name needs none. The two errors are gone. To see the mapping or change it, select `speed`: under **Hardware from rover** in the details panel each field has a row, its choices the entries in a unit that fits, with the value each gives in the field's unit (`wheel_radius = 0.06 m (60 mm)`, say); choosing the entry of the field's own name takes the field out of `hardware:`. Under both targets the values come from `/robots/rover/robot.yaml`: the `hw` that `speed` gets is `{wheel_radius: 0.06, track: 0.34, max_speed: 30}`, so the fake motor controller under real has the rover's dimensions too.

**The group.** Select `wheels`, `speed` and `motors` (Shift-drag a box around them, or Ctrl-click, Cmd-click on macOS, one by one), and press **New group** in the toolbar (or `New group…` from the right-click menu of one of them): name `drive_loop`, period `10ms`, the other three empty. The three blocks fold into one node, `drive_loop`, with a magenta dashed outline. The error that `wheels` has no period goes with it: when a device reads, its group says.

Double-click the node to open the group's tab beside it, with only its three blocks and the lines between them. The outline's left side lists the inputs the node shows outside, each with a dashed line to a member's port; a port connected outside the group is always listed (in italics). To show another port on the node, drag it to the `+` on the outline's left side (an input) or right side (an output).

![drive_loop's tab: wheels, speed and motors and the lines between them; on the outline's left side the ports the node shows, speed.target and motors.estop](../../img/ui-canvas-stage11-group.png)

When the selected blocks cannot form a group, the canvas says why at once: with only `speed` and `motors`, nothing runs every cycle (there is no device that reads); with `wheel` selected, a driver runs its own loop and cannot be in a group.

**The cores.** The group has a thread of its own, and the box `drive` a worker (for `estop` and what goes to other boxes); together they take the threads past step 9's `cores: 8`, which is the first warning. The example assumes the robot's computer has 10 cores: at the top of the graph file, set `cores` to `10`.

What the graph file gains:

```yaml
cores: 10
boxes:
  drive:
    workers: 1
    blocks:
      wheels: { device: WheelBus }
      speed: { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
      estop: { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - mission.cmd -> speed.target
  - wheels.speeds -> speed.speeds
  - speed.cmd -> motors.cmd
  - motors.out -> wheels.cmd
  - estop.stop -> motors.estop
  - config://drive.yaml -> wheels.params
  - config://drive.yaml -> speed.params
  - robot://rover/hardware -> speed.hw
  - robot://rover/hardware -> motors.hw
groups:
  drive_loop: { period: 10ms, blocks: [wheels, speed, motors] }
```

Each cycle, `wheels` reads back the speeds first, `speed` computes, and `motors` sends the command last, which is written to `wheels` at once, all one after the other on `drive_loop`'s own thread, not the box's workers. The line `motors.out → wheels.cmd` does not order the cycle: the write happens the moment the command is sent.

Only the last one is left now, starting `sim target:`. Since step 11 the graph has a sim target, and `fw check` checks both targets; this one is the sim target's only, and **Run · real** checks the real target only, so it runs as before. The control loop is checked under real first (12.6), and this is taken up after (12.7).

## 12.6 Running under real

`fw check --target real graphs/nav.graph.yaml` reports `ok (5 box(es), 24 block(s))`, with only the `ON_EOS` warning there since step 7.

Switch to **Real** and press **Run · real**. All five boxes show `active`.

- Click the `drive_loop` node: the details panel lists its cycles (about 100 more each second), the periods it missed, its start delays and cycle times, and the longest gap between two cycle starts; the node shows `late …` (the p95 start delay) and its overruns. When this machine is busy, the start delay grows; past 10% of the period (`jitter_warn`'s default) the terminal shows `group 'drive_loop': a cycle started … late`, at most once a second, and the node turns the warning colour.
- On a busy machine (a build running alongside, or a VM), the longest gap can exceed `motors`' watchdog (50ms): `motors` then `SAFE_STOP(watchdog)`s once, and recovers at the next command. That is what the watchdog is for; on the robot, give `drive_loop` an `rt_priority` ([Jitter and overruns](../concepts/control-loop.md#jitter-and-overruns)).

  ![drive_loop running: the details panel lists its cycles, missed periods, start delays, cycle times and longest gap](../../img/ui-run-group.png)
- Double-click `drive_loop` to open its tab, and click `motors`: the details panel lists `watchdog cmd 50ms` and `emergency estop`, and while it runs `safe stops: none`; click `wheels`: it shows `opened`, and how many writes and reads it did.
- In a terminal, run `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`: `motors` goes to error with `emergency stop on 'estop': commands are not handled until the box is activated again`; the details panel shows `latched by an emergency stop`, `safe stops` gains `emergency 1`, and the commands that come after count as `not handled` while the motors stay stopped. **Stop** and **Run** again release the latch.

  ![motors after the emergency stop: latched by an emergency stop, safe stops at emergency 1, and the commands after it counted as not handled](../../img/ui-run-estop.png)

## 12.7 The wheels in the world: TypeAdapters

Switch to **Sim**. The `drive_loop` node gains two pins: the input `wheels.cmd` and the output `wheels.speeds`. A device must be bound in the world (every output and every written input of it, or in the world it would quietly have no data), so under Sim these ports are always on the group's node, and cannot be hidden; their bindings are drawn from there to the robot node. A group's tab has no robot node: bind on the graph's own tab.

Drag from `drive_loop`'s `wheels.speeds` to the robot node's `joints`: the line is refused with

```text
wheels.speeds is ekf_nav/WheelSpeeds, which has no .msg form, and joints is sensor_msgs/msg/JointState; to bind it, register ekf_nav::WheelSpeeds with sensor_msgs/msg/JointState and a TypeAdapter
```

and a button beside it, **Write a TypeAdapter…**. `WheelSpeeds` is the project's own struct (two `double`s, left and right), and the world sends a `JointState` (four joints' names and speeds). fw needs to know how the two convert, and that is a TypeAdapter ([TypeAdapter](../concepts/types.md#typeadapter)).

### 12.7.1 WheelSpeeds' adapter

Click **Write a TypeAdapter…**. The editor runs

```bash
fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState
```

which:

- writes `types/wheel_speeds_ros.hpp`: a `rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState>` whose two conversions are `TODO`, with both sides' fields as comments (`WheelSpeeds`'s `left` and `right`, `JointState`'s `header`, `name`, `position`, `velocity`, `effort`);
- in `types/motors.hpp`, puts `#include "types/wheel_speeds_ros.hpp"` on the line before `FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, …)`, and gives that `sensor_msgs::msg::JointState` as its third argument. 12.1's form (on one line, starting it) is the one fw knows; for a header written otherwise, fw leaves it as it is, opens it, and says the two things to change there by hand;
- adds `sensor_msgs` to `CMakeLists.txt` and `package.xml` when needed;
- opens the new file.

`FW_REGISTER_TYPE`'s third argument is the type's **`.msg` form**: it crosses boxes, is recorded and is exchanged with the world as that message. A type has one `.msg` form, shared by the robot and the world.

`WheelSpeeds` is two sides, and the rover has four wheels, so how they correspond is a choice:

- the joints are the rover's `fl`, `fr`, `rl` and `rr` (`robot.yaml`'s `joints:`). A TypeAdapter is static and cannot read the graph or the robot, so they are constants in the adapter;
- going out, the left speed goes to `fl` and `rl`, the right to `fr` and `rr`;
- coming back, each side is the mean of its two wheels;
- a missing joint, or a `velocity` count other than `name`'s, throws `std::invalid_argument`. That message does not come in, and is counted `malformed` in the stats.

Replace `types/wheel_speeds_ros.hpp`'s content with:

```cpp
#pragma once
// The TypeAdapter of ekf_nav/WheelSpeeds: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::WheelSpeeds declared, and does not include its header.

#include <array>
#include <stdexcept>
#include <string>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

// ekf_nav/WheelSpeeds <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/WheelSpeeds crosses boxes and the sim bridges as this message.
// The four wheels' velocities (rad/s): left to fl and rl, right to fr and rr; back, the mean of each side. A message
// without one of the joints, or without their velocities, throws std::invalid_argument.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
namespace ekf_nav::wheel_joints {
// The wheels' joints, in the order a JointState of the robot names them: the left ones are fl and rl, the right ones
// fr and rr. A TypeAdapter is static (it cannot read the graph's parameters), so they are here: they must be the
// joints of the robot's wheels (robot.yaml's joints: and wheels:).
inline const std::array<std::string, 4> kNames = {"fl", "fr", "rl", "rr"};
inline constexpr std::array<bool, 4> kLeft = {true, false, true, false};

// A message of the four wheels' velocities (rad/s): left to fl and rl, right to fr and rr
inline void to_ros(double left, double right, sensor_msgs::msg::JointState& dst) {
    dst.name.assign(kNames.begin(), kNames.end());
    dst.velocity.resize(kNames.size());
    for (std::size_t i = 0; i < kNames.size(); ++i) dst.velocity[i] = kLeft[i] ? left : right;
    dst.position.clear();
    dst.effort.clear();
}

// The mean velocity of each side; throws std::invalid_argument when a joint is missing or has no velocity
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
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::WheelSpeeds;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        ekf_nav::wheel_joints::to_ros(src.left, src.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.left, dst.right);
    }
};
```

Over the skeleton it has two more headers, `<array>` and `<string>`, and two helpers in `ekf_nav::wheel_joints`, which the two `TODO`s became calls to. The helpers are in a namespace because `MotorCommand`'s adapter uses the same joints. `header.stamp` is left alone: fw writes the message's stamp into it when sending, and reads it back when receiving.

### 12.7.2 MotorCommand's adapter

Drag from the robot node's actuator `wheels` to `drive_loop`'s `wheels.cmd`: refused the same way, and again **Write a TypeAdapter…**. fw writes `types/motor_command_ros.hpp`, and changes `MotorCommand`'s registration in `types/motors.hpp` in the same way. `MotorCommand` is the speeds and whether to brake, and a `JointState` has no brake, so a brake sends 0 on all four, and what comes back is never a brake. Replace its content with:

```cpp
#pragma once
// The TypeAdapter of ekf_nav/MotorCommand: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::MotorCommand declared, and does not include its header.

#include <stdexcept>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

#include "types/wheel_speeds_ros.hpp"

// ekf_nav/MotorCommand <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/MotorCommand crosses boxes and the sim bridges as this message.
// To the world: the wheels' velocities, and 0 on all four when braked. From it (a JointState has no brake): the
// velocities, not braked. The joints are wheel_speeds_ros.hpp's.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
template <>
struct rclcpp::TypeAdapter<ekf_nav::MotorCommand, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::MotorCommand;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        if (src.brake) ekf_nav::wheel_joints::to_ros(0.0, 0.0, dst);
        else ekf_nav::wheel_joints::to_ros(src.speed.left, src.speed.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.speed.left, dst.speed.right);
        dst.brake = false;
    }
};
```

It includes `types/wheel_speeds_ros.hpp`, for its `to_ros` and `from_ros`.

### 12.7.3 Building and binding

`types/motors.hpp` now ends as fw changed it:

```cpp
}  // namespace ekf_nav

#include "types/wheel_speeds_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState)
#include "types/motor_command_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand", sensor_msgs::msg::JointState)
```

The `#include`s come after the struct definitions: an adapter needs `WheelSpeeds` and `MotorCommand` declared, and does not include this header itself.

Press **Build**. Drag `wheels.speeds` → `joints` and `wheels` → `wheels.cmd` again: this time they stand, two green dashed lines from `drive_loop`'s pins to the robot node:

```yaml
      wheels: { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

`fw check graphs/nav.graph.yaml` reports `ok (5 box(es), 24 block(s))`, with no error under either target and only the `ON_EOS` warning there since step 7.

Under the sim target `wheels` is swapped for the device bridge (`fw/sim/Device`). It is still a device, and stays in `drive_loop`: at the start of each cycle it is read first, sending the newest `/r1/joints` that came since the last read; what `motors` writes to it goes to `/r1/wheels/cmd` at once. `SpeedPid` and `WheelMotors` run as they are, and `SAFE_STOP`'s stop value is just one more write to the device, so when the box stops, the watchdog fires or `/nav/estop` says so, the world's rover stops just the same.

## 12.8 Running in the world

With the world running ([11.1](11-sim.md#111-getting-the-world-ready)), switch to **Sim**: the robot node says `drives r1`, and the dots by `joints` and `wheels` are filled too. Press **Run · sim**. The bridges' topics are relative to the rover's namespace (`/r1/joints`, `/r1/wheels/cmd`); `/nav/estop` is as written. Once all five boxes are `active`:

- The mission starts its patrol, and `mission.cmd`, through `speed`, `motors` and `wheels`, drives the world's rover. `ros2 topic echo /r1/truth/base_link --field pose.pose.position` shows its true position moving, and `/nav/pose` follows.
- Click `drive_loop`: the cycle count goes up as before. It keeps the world's `/clock`, so it stops while the world is paused, and a pause never fires the watchdog.
- In a terminal, `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`: as under real, `motors` latches and brakes, and the world's rover has all four wheels at zero and stops.

Click **Stop**: `motors` runs `SAFE_STOP(deactivate)`, the stop value goes to the world, and the rover stops. ↺ **Reset** in fw_sim does the same: each box deactivates first (`motors` sends its stop value), activates again when the world starts over, `SpeedPid` clears its integrals in `ON_ACTIVATE`, and the rover patrols again from its start.

In lockstep ([11.10](11-sim.md#1110-lockstep-optional)), `drive_loop` is a group: its three members run in a fixed order every step, and need nothing more.

The replay graph `nav_replay` has no `drive` box; even with one, `wheels` is not opened while the graph has an mcap driver: `motors` computes as usual, and the commands it sends are counted, not written, unless `wheels` says `actuate: true` ([Replay and job](../concepts/device.md#replay-and-job)).

## Troubleshooting

| what you see | why, and what to do |
|---|---|
| the build says `types/wheel_speeds_ros.hpp: No such file or directory`, or `'sensor_msgs' was not declared in this scope` (in `types/motors.hpp`) | `motors.hpp` was written as the example project's: the adapters' `#include`s and `FW_REGISTER_TYPE`'s third arguments come in 12.7. Write it as 12.1 does |
| the build says `'Bool' is not a member of 'std_msgs::msg'` (in `nav_ros.cpp`) | `#include <std_msgs/msg/bool.hpp>` is missing (12.4) |
| a scaffolded block has `TODO_ekf_nav__DriveGeometry` | an older fw does not see a `FW_HARDWARE` type before a build: make it `ekf_nav::DriveGeometry` and `#include "params/drive_geometry.hpp"`; or press **Build** first, delete the block's folder and run **New block…** again |
| after **Write a TypeAdapter…**, `types/motors.hpp` is opened, with an `#include` and a third argument to add by hand | an older fw, or a `FW_REGISTER_TYPE` not on one line as in 12.1: put the `#include` on the line before it (after the namespace closes), and give it the third argument (12.7.3) |
| the group is made already, and to give it the hardware `speed.hw` is not on the group's node; in the group's tab, dragging `hw` to the outline's `+` is refused (`drag from the robot's hardware port`) | the editor is older than this step (a base image built before 2026-11-30): build the base image again, then **Rebuild Container**, and a `FW_HARDWARE` input is always on the group's node, to drag to from the robot node. Without that: select the block in the group's tab and press **Take out** in the details; on the graph's tab draw the line from the robot node to its `hw`, then drag the block back onto the group's node to put it in the group again |
| `… has no 'max_speed' (closest: max_wheel)` | the field is named otherwise than the robot's entry: press **Map max_speed to max_wheel** under that problem in the problem list, or choose `max_wheel` under **Hardware** in the block's details (12.5) |
| that problem has no **Map max_speed to max_wheel**, and the details no **Hardware** | the editor is older than this step (a base image built before 2026-11-30): build the base image again, then **Rebuild Container**. Without that: open the graph in a text editor (**Reopen Editor With… → Text Editor** at the tab's top right) and give the block `hardware: { max_speed: max_wheel }` |
| `sim target: device 'wheels' would open its hardware …` | `wheels` is not bound to the world yet (12.7). Only **Run · sim** is affected |
| no `wheels.speeds` to drag from on the canvas | under **Sim**, on the graph's own tab: its pin is on the `drive_loop` node; a group's tab has no robot node |
| after switching to **Sim**, the `drive_loop` node has no pins `wheels.cmd` and `wheels.speeds` | the editor is older than this step (a base image built before 2026-11-29): build the base image again, then **Rebuild Container**. Without that: double-click `drive_loop` to open its tab, drag `wheels.speeds` to the `+` on the outline's right side and `wheels.cmd` to the `+` on its left, and they are on the node; back on the graph's tab, draw the lines as 12.7 does. Such an fw does not change `types/motors.hpp` for you either: change it by hand as **Write a TypeAdapter…** says, to 12.7.3's form |
| `wheels.speeds` will not go to `joints`, even after a build | the type has no `.msg` form yet: see whether its `FW_REGISTER_TYPE` in `types/motors.hpp` has the third argument `sensor_msgs::msg::JointState` (12.7.3) |
| `wheels.speeds` goes to `joints` at once, and then `fw check` says `sim target: 'wheels.speeds' has the in-process type 'ekf_nav/WheelSpeeds' (no .msg form) …` (and the same of `wheels.cmd`) | the binding was written before the type had a `.msg` form: a `sim:` written by hand, or an editor older than this step (a base image built before the evening of 2026-11-29) that let a line from the group node's pin through. Nothing to draw again: from the project's root, run the `fw scaffold … --kind adapter --to sensor_msgs/msg/JointState` the message ends with (what **Write a TypeAdapter…** runs; once for each type), fill in the conversions as 12.7.1–12.7.3 do, and **Build**: the errors go |
| `wheels`' stats show `malformed` | a `JointState` from the world lacks one of `fl`, `fr`, `rl`, `rr`: the adapter's joints must be the rover's `joints:` |
| `motors` now and then `SAFE_STOP(watchdog)` | the machine is too busy, and `drive_loop`'s cycles are more than 50 ms apart: on the robot, give `drive_loop` an `rt_priority` |

## Check

- `fw check graphs/nav.graph.yaml` reports `ok (5 box(es), 24 block(s))`, with no error under either target.
- **Run · real**: `drive_loop` at about 100 cycles a second; `/nav/estop` latches `motors`, and Stop then Run releases it.
- **Run · sim**: the rover moves in the world, and `/nav/estop` stops it; after a Reset it patrols again from its start.

## What next

The project is now complete and identical to [`fw/examples/ekf_nav/`](../../../examples/ekf_nav/) (the example project's live graph is named `nav_live.graph.yaml`, and `step1.graph.yaml` from the end of step 5 is included as well). From here, consult as needed:

- [Concepts](../README.md#concepts): the complete rules of each mechanism.
- [Reference](../README.md#reference): every key of graph files, registration macros, commands and error messages.
- [Known limitations](../reference/limits.md).

## Further reading

- [Devices and actuators](../concepts/device.md): a device's writes and reads, each point `SAFE_STOP` is called at, the watchdog, the emergency latch
- [Control loops: groups](../concepts/control-loop.md): the rules of a group, jitter and overruns, realtime scheduling (`rt_priority`, `cpu`)
- [Parameters: hardware from the robot](../concepts/params.md#hardware-from-the-robot): `FW_HARDWARE`
- [TypeAdapter](../concepts/types.md#typeadapter)

---

Previous: [11. In a simulated world](11-sim.md)　[Back to the example tutorial](README.md)
