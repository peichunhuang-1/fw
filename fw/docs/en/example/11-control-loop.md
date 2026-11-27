[fw documentation](../README.md) › [Example tutorial](README.md) › 11. Control loop

# 11. Control loop: wheel speed control

After this step, the mission's velocity command `/nav/cmd_vel` is not only published to ROS: it becomes the speeds of the two wheels and reaches the motors. Reading back the wheel speeds, computing and sending the command run one after the other every 10 ms, with the jitter measured; when commands stop or `/nav/estop` says so, the motors stop by themselves.

> In the example as it is now, `wheel_radius`, `track` and `max_speed` are no longer `DriveParams`: step 12 moves them to the robot's hardware ([12. In a simulated world](12-sim.md)). This step shows how the loop was first built.

This step uses three things not used before:

- a **device**: a block that stands for a hardware connection, the only code that calls the hardware. Here it is the motor controller `WheelBus`: it reads back the wheel speeds and is written the commands
- an **actuator**: an algorithm that writes a device, here `WheelMotors`: it keeps the commands within limits. The framework makes sure it always has a safe stop
- a **group**: some blocks that run one after the other on a thread of their own every period, here `drive_loop`

![What step 11 adds: the group drive_loop folded into one node in the box drive, the emergency stop's ROS input estop, and mission, which feeds speed](../../img/ui-canvas-stage11.png)

The picture is the editor's canvas. The node with the magenta dashed outline is the group `drive_loop`, holding the blocks `wheels`, `speed` and `motors`; the canvas folds the group into one node, titled with its period, and the ports on the node are the ones connected outside the group, written `block.port`. `speed.target` is a latest input, so it may come from `mission.cmd` outside the group; `motors.estop` is the emergency stop input, which may come from outside too, and is handled the moment it comes.

The motor controller of the example is simulated: `WheelBus` keeps the command and lets the speeds follow it with a first-order lag. For a real motor controller, only `WheelBus`'s `read` and `write` change, to read and write over the serial / CAN link; `WheelMotors`'s limits and stopping, the graph and the group stay as they are.

## 11.1 Types and parameters

**New block…**, kind `parameters`, name `DriveParams`, every field a `double`: `wheel_radius` (`0.1`), `track` (`0.5`), `max_speed` (`30`), `tau` (`0.08`), `kp` (`0.6`), `ki` (`4`).

```bash
fw scaffold DriveParams --kind params --field wheel_radius:double=0.1 --field track:double=0.5 \
    --field max_speed:double=30 --field tau:double=0.08 --field kp:double=0.6 --field ki:double=4
```

Add the ranges, as in [`params/drive_params.hpp`](../../../examples/ekf_nav/params/drive_params.hpp), and write the parameter file [`config/drive.yaml`](../../../examples/ekf_nav/config/drive.yaml).

The wheel speeds, the command sent to the motors and the fake motor controller are in one header, [`types/motors.hpp`](../../../examples/ekf_nav/types/motors.hpp): `WheelSpeeds` is the speed of the left and right wheel, `MotorCommand` the speeds and whether to brake, and `Motors` the fake controller, whose `advance()` lets the speeds follow the command with the time constant `tau`, and holds them at 0 while `braked`.

## 11.2 The motor controller: a device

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

Each call of `read` reads once and returns; it runs no loop of its own, and `ctx.now()` is the ROS time the cycle started. `write` is called the moment a command comes. The two never run at the same time, so no lock is needed. The whole file is [`devices/WheelBus/WheelBus.cpp`](../../../examples/ekf_nav/devices/WheelBus/WheelBus.cpp).

## 11.3 The speed controller

An ordinary algorithm. **New block…**, kind `algorithm`, name `SpeedPid`: inputs `speeds`: `ekf_nav/WheelSpeeds` (`trigger`) and `target`: `geometry_msgs/msg/Twist` (`latest`), parameters `ekf_nav::DriveParams`, output `cmd`: `ekf_nav/WheelSpeeds`, as a class.

```bash
fw scaffold SpeedPid --kind algorithm --class --input speeds=ekf_nav/WheelSpeeds:trigger \
    --input target=geometry_msgs/msg/Twist:latest --input params=ekf_nav::DriveParams:latest \
    --output cmd=ekf_nav/WheelSpeeds
```

Make `target` an `fw::Optional`: before the mission sends a command, the robot stands still. The output is an `fw::Msg`, keeping the wheel speeds' stamp. See [`algorithms/SpeedPid/SpeedPid.cpp`](../../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp): the wanted speed of each wheel from the differential drive's `v` and `w`, then a PI controller on the measured speeds.

## 11.4 The motors: an actuator

**New block…**, kind `algorithm`, name `WheelMotors`. It writes a device, so what it sends the device is added with "Add an output to a device"; after that the menu offers an emergency input, and after Done the watchdog is asked:

| Question | Answer |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add an input | `cmd`: `ekf_nav/WheelSpeeds` |
| Add an output to a device | `out`: `ekf_nav/MotorCommand` |
| Add an emergency input | `estop`: `std_msgs/msg/Bool` |
| How long without a command on cmd before it stops | `50ms` |

![After Done, cmd's watchdog is asked: how long without a command before it stops; empty sets none](../../img/ui-wizard-watchdog.png)

```bash
fw scaffold WheelMotors --kind algorithm --input params=ekf_nav::DriveParams:latest \
    --input cmd=ekf_nav/WheelSpeeds --output out=ekf_nav/MotorCommand:device \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=50ms
```

An actuator is just an algorithm that writes a device, always a class; the file is written in `algorithms/WheelMotors/`. The skeleton has three functions: `on_cmd` for the commands, `on_estop` for the emergency stop (returning `true` stops it), and the **required** `safe_stop`. `on_cmd` and `safe_stop` each just send a value, which the connection takes to `WheelBus`:

```cpp
void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveParams& p, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -p.max_speed, p.max_speed), std::clamp(cmd.right, -p.max_speed, p.max_speed)},
                                false};
}
bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{}, why == fw::StopReason::emergency};  // an emergency also brakes
}
```

What `safe_stop` does not use can be taken out of `SAFE_STOP(...)`'s `USES` (the example leaves out `params`). The framework calls it when the box stops, when a handler threw, after 50 ms without a command, on an emergency stop and at the end of the data, once each time it stops, and what it sends is written to `WheelBus` at once; after an emergency stop it latches until the next activate ([SAFE_STOP](../concepts/device.md#safe_stop)). The whole file is [`algorithms/WheelMotors/WheelMotors.cpp`](../../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp).

The limits are in the actuator, not the device: with another motor controller (or a simulator) only the device is swapped, and the limits and the stopping still run.

The emergency stop comes from the ROS topic `/nav/estop`, so it needs a ROS input (ROS boundary blocks are written in C++, see [step 5](05-ros.md)), added to [`algorithms/io/nav_ros.cpp`](../../../examples/ekf_nav/algorithms/io/nav_ros.cpp):

```cpp
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // step 11: /nav/estop
```

`CMakeLists.txt` and `package.xml` get `std_msgs` (`fw scaffold` added it for `WheelMotors`; the hand-written `nav_ros.cpp` uses the same one).

## 11.5 On the graph: a group

After building:

1. Press **New box**, named `drive`. Drag `WheelBus`, `SpeedPid` and `WheelMotors` into it, named `wheels`, `speed` and `motors`; then add the ROS input `estop_in`, named `estop`, its topic bound to `/nav/estop`.
2. Connect: `wheels.speeds` → `speed.speeds`, `speed.cmd` → `motors.cmd`, `motors.out` → `wheels.cmd`, `mission.cmd` → `speed.target`, `estop.stop` → `motors.estop`; the three `params` to `config://drive.yaml`.
3. Select `wheels`, `speed` and `motors` (Shift-drag a box around them, or Ctrl-click, Cmd-click on macOS, one by one), and press **New group** in the toolbar (or `New group…` from the right-click menu of one of them): name `drive_loop`, period `10ms`, the other three empty. The three blocks fold into one node, `drive_loop`, with a magenta dashed outline.

Double-click the node to open the group's tab beside it, with only its three blocks and the lines between them. The outline's left side lists the inputs the node shows outside, each with a dashed line to a member's port; a port connected outside the group is always listed (in italics). To show another port on the node, drag it to the `+` on the outline's left side (an input) or right side (an output).

![drive_loop's tab: wheels, speed and motors and the lines between them; on the outline's left side the ports the node shows, speed.target and motors.estop](../../img/ui-canvas-stage11-group.png)

When the selected blocks cannot form a group, the canvas says why at once: with only `speed` and `motors`, nothing runs every cycle (there is no device that reads); with `wheel` selected, a driver runs its own loop and cannot be in a group.

What the graph file gains:

```yaml
cores: 10
boxes:
  drive:
    workers: 1
    blocks:
      wheels:  { device: WheelBus }
      speed:   { algorithm: SpeedPid }
      motors:  { algorithm: WheelMotors }
      estop:   { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - config://drive.yaml -> [wheels.params, speed.params, motors.params]
  - mission.cmd   -> [ros.cmd, speed.target]
  - wheels.speeds -> speed.speeds
  - speed.cmd     -> motors.cmd
  - motors.out    -> wheels.cmd
  - estop.stop    -> motors.estop
groups:
  drive_loop: { period: 10ms, blocks: [wheels, speed, motors] }
```

Each cycle, `wheels` reads back the speeds first, `speed` computes, and `motors` sends the command last, which is written to `wheels` at once, all one after the other on `drive_loop`'s own thread, not the box's workers. The line `motors.out → wheels.cmd` does not order the cycle: the write happens the moment the command is sent.

The group has a thread of its own, and the box `drive` a worker (for `estop` and what goes to other boxes); together they take the threads past step 9's `cores: 8`, and `fw check` warns. The example assumes the robot's computer has 10 cores, and sets `cores` to `10`.

## Check

`fw check graphs/nav_live.graph.yaml` reports `ok (5 box(es), 23 block(s))`, with only the `ON_EOS` warning there since step 7.

Press **Run**. All five boxes show `active`.

- Click the `drive_loop` node: the details panel lists its cycles (about 100 more each second), the periods it missed, its start delays and cycle times, and the longest gap between two cycle starts; the node shows `late …` (the p95 start delay) and its overruns. When this machine is busy, the start delay grows; past 10% of the period (`jitter_warn`'s default) the terminal shows `group 'drive_loop': a cycle started … late`, at most once a second, and the node turns the warning colour.
- On a busy machine (a build running alongside, or a VM), the longest gap can exceed `motors`' watchdog (50ms): `motors` then `SAFE_STOP(watchdog)`s once, and recovers at the next command. That is what the watchdog is for; on the robot, give `drive_loop` an `rt_priority` ([Jitter and overruns](../concepts/control-loop.md#jitter-and-overruns)).

  ![drive_loop running: the details panel lists its cycles, missed periods, start delays, cycle times and longest gap](../../img/ui-run-group.png)
- Double-click `drive_loop` to open its tab, and click `motors`: the details panel lists `watchdog cmd 50ms` and `emergency estop`, and while it runs `safe stops: none`; click `wheels`: it shows `opened`, and how many writes and reads it did.
- In a terminal, run `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`: `motors` goes to error with `emergency stop on 'estop': commands are not handled until the box is activated again`; the details panel shows `latched by an emergency stop`, `safe stops` gains `emergency 1`, and the commands that come after count as `not handled` while the motors stay stopped. **Stop** and **Run** again release the latch.

  ![motors after the emergency stop: latched by an emergency stop, safe stops at emergency 1, and the commands after it counted as not handled](../../img/ui-run-estop.png)

The replay graph `nav_replay` has no `drive` box; even with one, `wheels` is not opened while the graph has an mcap driver: `motors` computes as usual, and the commands it sends are counted, not written, unless `wheels` says `actuate: true` ([Replay and job](../concepts/device.md#replay-and-job)).

## What next

Everything that runs on the robot is now in place: sensing, localisation, mapping, the mission and the control loop. But the example has no real robot: in every step so far fake drivers and a fake motor controller stood in for the hardware, so the control loop has only been controlling a formula.

[The next step](12-sim.md) puts the same graph on a rover in Isaac Sim: the sensor data comes from the world, the commands of `motors` turn the world's wheels, and the code of the EKF, the mapping, the mission and the control loop does not change. The values that belong to the robot, such as the wheel radius and the track, also move from `config/drive.yaml` into the robot's own description.

From here, consult as needed:

- [Concepts](../README.md#concepts): the complete rules of each mechanism.
- [Reference](../README.md#reference): every key of graph files, registration macros, commands and error messages.
- [Known limitations](../reference/limits.md).

## Further reading

- [Devices and actuators](../concepts/device.md): a device's writes and reads, each point `SAFE_STOP` is called at, the watchdog, the emergency latch
- [Control loops: groups](../concepts/control-loop.md): the rules of a group, jitter and overruns, realtime scheduling (`rt_priority`, `cpu`)

---

Previous: [10. Recording and replay](10-replay.md)　Next: [12. In a simulated world](12-sim.md)
