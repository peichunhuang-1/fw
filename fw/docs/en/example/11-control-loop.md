[fw documentation](../README.md) › [Example tutorial](README.md) › 11. Control loop

# 11. Control loop: wheel speed control

After this step, the velocity command the mission sends on `/nav/cmd_vel` is not only published to ROS: it becomes the speeds of the two wheels, sent to the motors. Reading the wheel speeds back, computing and sending the commands run one after the other every 10 ms, with the jitter measured; when the commands pause or `/nav/estop` says so, the motors stop by themselves.

This step uses three things the earlier ones did not:

- a **sampler**: a source that takes one sample a period, here the encoder that reads the wheel speeds
- an **effector**: a block that moves hardware, here the motors. The framework guarantees it always has a safe stop
- a **group**: some blocks run one after the other on their own thread, once per period, here `drive_loop`

![What step 11 adds: the group drive_loop folded into one node in the box drive, the shared resource motor_bus, the emergency stop's ROS input estop, and mission, which feeds speed](../../img/ui-canvas-stage11.png)

The figure is the editor's canvas. The dashed magenta node is the group `drive_loop`, which holds the three blocks `encoder`, `speed` and `motors`: the canvas folds a group into one node, with its period in its title, and its ports are the ones that connect outside it, written `block.port`. `speed.target` is a latest input, so it may come from `mission.cmd` outside the group; `motors.estop` is the emergency input, which may also come from outside, and is handled as soon as it comes.

The motors of the example are simulated: a shared resource `Motors` that keeps the command and lets the speeds follow it with a first-order lag. With a real motor controller, `Motors` is the serial / CAN link, and `encoder` and `motors` read and write it; neither the graph nor the group changes.

## 11.1 Types and parameters

**New block…**, kind `parameters`, name `DriveParams`, all fields `double`: `wheel_radius` (`0.1`), `track` (`0.5`), `max_speed` (`30`), `tau` (`0.08`), `kp` (`0.6`), `ki` (`4`).

```bash
fw scaffold DriveParams --kind params --field wheel_radius:double=0.1 --field track:double=0.5 \
    --field max_speed:double=30 --field tau:double=0.08 --field kp:double=0.6 --field ki:double=4
```

Add the ranges, as in [`params/drive_params.hpp`](../../../examples/ekf_nav/params/drive_params.hpp), and create the parameter file [`config/drive.yaml`](../../../examples/ekf_nav/config/drive.yaml).

The simulated motor controller and the wheel speeds are two types in one header, [`types/motors.hpp`](../../../examples/ekf_nav/types/motors.hpp): `WheelSpeeds` holds the left and right speeds, `Motors` is the shared resource, and `advance()` lets the speeds follow the command with time constant `tau`, holding them at 0 while `braked`.

## 11.2 The encoder: a sampler

**New block…**, kind `sampler`, name `wheel_encoder`:

| Question | Answer |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add a resource | `motors`: `ekf_nav/Motors`, `write` |
| Add an output | `speeds`: `ekf_nav/WheelSpeeds` |
| How often it samples outside a group | Empty (it goes in a group, whose period applies) |
| as | a function |

```bash
fw scaffold wheel_encoder --kind sampler --input params=ekf_nav::DriveParams:latest \
    --resource motors=ekf_nav/Motors:write --output speeds=ekf_nav/WheelSpeeds
```

The file is written in `samplers/wheel_encoder/`. A sampler takes one sample each time it is called and returns; it runs no loop of its own:

```cpp
void wheel_encoder(fw::SampleContext& ctx, const ekf_nav::DriveParams& p, fw::Write<ekf_nav::Motors> motors) {
    motors->advance(ctx.now().ns, p.tau);  // the simulation: on the hardware this is the read over the serial link
    ctx.emit("speeds", motors->speed, ctx.now());
}
```

`ctx.now()` is the ROS time this period started. The whole file is [`samplers/wheel_encoder/wheel_encoder.cpp`](../../../examples/ekf_nav/samplers/wheel_encoder/wheel_encoder.cpp).

## 11.3 The speed controller

An ordinary algorithm. **New block…**, kind `algorithm`, name `SpeedPid`: input `speeds`: `ekf_nav/WheelSpeeds` (`trigger`), `target`: `geometry_msgs/msg/Twist` (`latest`), parameters `ekf_nav::DriveParams`, output `cmd`: `ekf_nav/WheelSpeeds`, as a class.

```bash
fw scaffold SpeedPid --kind algorithm --class --input speeds=ekf_nav/WheelSpeeds:trigger \
    --input target=geometry_msgs/msg/Twist:latest --input params=ekf_nav::DriveParams:latest \
    --output cmd=ekf_nav/WheelSpeeds
```

Make `target` an `fw::Optional`: before the mission sends a command, it stands still. The output is an `fw::Msg`, keeping the wheel speeds' stamp. See [`algorithms/SpeedPid/SpeedPid.cpp`](../../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp): the wanted wheel speeds of a differential drive from `v` and `w`, then a PI controller on the measured speeds.

## 11.4 The motors: an effector

**New block…**, kind `effector`, name `WheelMotors`:

| Question | Answer |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add a resource | `motors`: `ekf_nav/Motors`, `write` |
| Add an input | `cmd`: `ekf_nav/WheelSpeeds` |
| Add an emergency input | `estop`: `std_msgs/msg/Bool` |
| How long without a command on cmd before it stops | `50ms` |

![WheelMotors's port menu: an effector also offers Add an emergency input](../../img/ui-wizard-effector.png)

![After Done, cmd's watchdog is asked: how long without a command before it stops; empty sets none](../../img/ui-wizard-watchdog.png)

```bash
fw scaffold WheelMotors --kind effector --input params=ekf_nav::DriveParams:latest \
    --input cmd=ekf_nav/WheelSpeeds --emergency estop=std_msgs/msg/Bool --watchdog cmd=50ms \
    --resource motors=ekf_nav/Motors:write
```

An effector is always a class, written in `effectors/WheelMotors/`. The skeleton has three functions: `on_cmd` for the commands, `on_estop` for the emergency stop (`true` stops it), and the **required** `safe_stop`:

```cpp
void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveParams& p, fw::Write<ekf_nav::Motors> motors) {
    motors->command = {std::clamp(cmd.left, -p.max_speed, p.max_speed), std::clamp(cmd.right, -p.max_speed, p.max_speed)};
    motors->braked = false;
}
bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
void safe_stop(fw::StopReason why, fw::Write<ekf_nav::Motors> motors) {
    motors->command = {};
    motors->braked = why == fw::StopReason::emergency;  // an emergency also brakes
}
```

What `safe_stop` does not use can be taken out of `SAFE_STOP(...)`'s `USES` (the example leaves out `params`). The framework calls it when the box stops, when a handler throws, after 50 ms without a command, on an emergency stop and at the end of the data, once each time it stops; an emergency stop latches until the next activate ([SAFE_STOP](../concepts/effector.md#safe_stop)). The whole file is [`effectors/WheelMotors/WheelMotors.cpp`](../../../examples/ekf_nav/effectors/WheelMotors/WheelMotors.cpp).

The emergency stop comes from the ROS topic `/nav/estop`, through a ROS input (ROS boundary blocks are written in C++, see [step 5](05-ros.md)), added to [`algorithms/io/nav_ros.cpp`](../../../examples/ekf_nav/algorithms/io/nav_ros.cpp):

```cpp
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // step 11: /nav/estop
```

`CMakeLists.txt` and `package.xml` get `std_msgs` (`fw scaffold` added it for `WheelMotors`; the hand-written `nav_ros.cpp` uses the same).

## 11.5 On the graph: a group

After building:

1. Press **New box**, name `drive`. Drag `wheel_encoder`, `SpeedPid` and `WheelMotors` into it, named `encoder`, `speed` and `motors`; add the shared resource `motor_bus` (type `ekf_nav/Motors`) to the box, and the ROS input `estop_in`, named `estop`, with its topic bound to `/nav/estop`.
2. Wire: `motor_bus` → `encoder.motors` and `motors.motors`, `encoder.speeds` → `speed.speeds`, `speed.cmd` → `motors.cmd`, `mission.cmd` → `speed.target`, `estop.stop` → `motors.estop`; the three `params` to `config://drive.yaml`.
3. Select `encoder`, `speed` and `motors` (drag with Shift held to select an area, or click each with Ctrl, Cmd on macOS), and press **New group** in the toolbar (or right-click one of them, `New group…`): name `drive_loop`, period `10ms`, the other three empty. The three blocks fold into one dashed magenta node, `drive_loop`.

Double-click the node: the group's tab opens beside the graph, with only its three blocks and the lines between them. `encoder` has the sampler's magenta strip, `motors` the effector's cyan. The outline's left side lists the inputs the node shows, each with a dashed line to its block's port; a port connected outside the group is always listed (in italics). To show another port on the node, wire it to the `+` on the outline's left side (an input) or right side (an output).

![drive_loop's tab: encoder, speed and motors and the lines between them; on the outline's left side the ports the node shows, speed.target, motors.estop, motors.motors and encoder.motors](../../img/ui-canvas-stage11-group.png)

When the selected blocks cannot form a group, the canvas says why at once: with only `speed` and `motors`, there is no sampler; with `wheel`, a driver runs its own loop and cannot go in a group.

What the graph file gains:

```yaml
cores: 10
boxes:
  drive:
    workers: 1
    resources:
      motor_bus: { type: ekf_nav/Motors }
    blocks:
      encoder: { sampler: wheel_encoder }
      speed:   { algorithm: SpeedPid }
      motors:  { effector: WheelMotors }
      estop:   { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - config://drive.yaml -> [encoder.params, speed.params, motors.params]
  - mission.cmd   -> [ros.cmd, speed.target]
  - motor_bus     -> [encoder.motors, motors.motors]
  - encoder.speeds -> speed.speeds
  - speed.cmd     -> motors.cmd
  - estop.stop    -> motors.estop
groups:
  drive_loop: { period: 10ms, blocks: [encoder, speed, motors] }
```

Each cycle, `encoder` samples first, `speed` computes next and `motors` sends last, all one after the other on `drive_loop`'s own thread, not through the box's workers. Only the group's blocks use `motor_bus`, so they never wait for one another.

The group has a thread of its own, and the box `drive` a worker (for `estop` and what goes to other boxes); together they take the threads past step 9's `cores: 8`, and `fw check` warns. The example assumes the robot's computer has 10 cores and sets `cores` to `10`.

## Check

`fw check graphs/nav_live.graph.yaml` reports `ok (5 box(es), 23 block(s))`, with only the `ON_EOS` warning there since step 7.

Press **Run**. All five boxes show `active`.

- Click the `drive_loop` node: the details panel lists its cycles (about 100 more each second), the periods it missed, and its start delays and cycle times; the node shows `late …` (the p95 start delay) and its overruns. When this machine is busy, the start delay grows; past 10% of the period (`jitter_warn`'s default) the terminal shows `group 'drive_loop': a cycle started … late`, at most once a second, and the node turns the warning colour.

  ![drive_loop running: the details panel lists its cycles, missed periods, start delays and cycle times](../../img/ui-run-group.png)
- Double-click `drive_loop` to open its tab, and click `motors`: the details panel lists `watchdog cmd 50ms` and `emergency estop`, and while it runs `drives` and `safe stops: none`.
- In a terminal, run `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`: `motors` goes to error with `emergency stop on 'estop': commands are not handled until the box is activated again`; the details panel shows `latched by an emergency stop`, `safe stops` gains `emergency 1`, and the commands that come after count as `not handled` while the motors stay stopped. **Stop** and **Run** again release the latch.

  ![motors after the emergency stop: latched by an emergency stop, safe stops at emergency 1, and the commands after it counted as not handled](../../img/ui-run-estop.png)

The replay graph `nav_replay` has no `drive` box; even with one, effectors do not drive while the graph has an mcap driver, unless it says `actuate: true` ([Replay and job](../concepts/effector.md#replay-and-job)).

## What next

The project is now complete and identical to [`fw/examples/ekf_nav/`](../../../examples/ekf_nav/) (the example project's live graph is named `nav_live.graph.yaml`, and `step1.graph.yaml` from the end of step 5 is included as well). From here, consult as needed:

- [Concepts](../README.md#concepts): the complete rules of each mechanism.
- [Reference](../README.md#reference): every key of graph files, registration macros, commands and error messages.
- [Known limitations](../reference/limits.md).

## Further reading

- [Effector](../concepts/effector.md): each point `SAFE_STOP` is called at, the watchdog, the emergency latch
- [Control loops: samplers and groups](../concepts/control-loop.md): the rules of a group, jitter and overruns, realtime scheduling (`rt_priority`, `cpu`)

---

Previous: [10. Recording and replay](10-replay.md)　[Back to the example tutorial](README.md)
