[fw documentation](../README.md) › Concepts

# Simulation

One graph runs both on the robot and in a simulated world. Only the blocks that touch hardware (devices and drivers) are swapped: under the **sim target** the framework replaces each of them with a **bridge** to the world, with the same ports. Every other block, including actuators with their `SAFE_STOP` and `WATCHDOG`, runs as it is in both targets.

The world is a separate program: a simulator such as Isaac Sim with the robot placed in it. It speaks the [simulator protocol](../reference/sim-protocol.md). For tests without a simulator, `fw_sim_mock` (installed with fw; its source is `tools/fw_sim_mock.py`) is a world that speaks the same protocol.

`fw_sim_mock` places robots from their `robot.yaml`, moves them with a kinematic model, and sends synthetic sensor data (a camera's images are a synthetic pattern). These options bring it closer to real motors:

```bash
fw_sim_mock --robot robots/diffbot/robot.yaml:r1 --mode lockstep \
    --motor 0.01,0.02,0.05,1.5 --encoder-cpr 4096 --diff-drive 0.05,0.3
```

| Option | Meaning |
|---|---|
| `--motor J,B,FC,TMAX` | `joint_effort` joints are motors: each holds the last torque it was sent (limited to `TMAX` N·m) and turns the inertia `J` (kg·m²) against viscous damping `B` (N·m·s/rad) and Coulomb friction `FC` (N·m); at rest it does not move while the torque does not overcome the friction. Without it, a torque command adds effort × dt to the joint's speed once |
| `--encoder-cpr N` | `joint_state` is an encoder's: positions in whole counts of `N` per turn, and no velocity (the robot's side estimates it) |
| `--diff-drive RADIUS,TRACK` | The left and right wheels' speeds (`left`, `right`, or `fl`/`rl` and `fr`/`rr`) move the base, instead of `base_twist` |
| `--dt`, `--rtf`, `--reset-after`, `--duration` | The physics step (0.002 s by default), realtime's speed relative to wall time, a reset once that many seconds after start, exit after that many seconds |

`fw_sim_mock --help` lists every option; while it runs it reads `reset`, `pause`, `resume`, `status` and `quit` from stdin.

> Status: the realtime and lockstep modes, and a reset of the world. One launch drives one robot of the world. Launching one graph twice, for two robots, is not supported yet, because fw's own topics (`/fw/...`) would clash.

## The robot and the world

A robot is described by a `robot.yaml` in its own repository: its sensors, its actuators and the links that give ground truth ([Robot description](../reference/sim-protocol.md#robot-description)). The graph names it at the top, in `robots:`, by the graph's own name for it; the same entry serves both targets. `sim:` holds the world's settings:

```yaml
robots:
  rover: { kind: rover, path: /robots/rover, instance: r1 }   # kind: robot.yaml's name; path: its folder (or none: the name only)
sim: { mode: lockstep }
```

| Key | Meaning |
|---|---|
| `kind` | Required. The `name:` of the robot's `robot.yaml` |
| `path` | The robot's folder (or its `robot.yaml`), relative to the graph file or absolute. Under the robots root it is `/robots/<kind>`, and the folder must be named as the kind |
| `instance` | The world's instance (and the namespace of its topics) under the sim target, when the world has several of its kind; `fw launch --instance` overrides it. Without it, the world's only instance of that kind |

With a `path`, the `robot.yaml` is read with the graph, so `fw check` checks the bindings without a world. With the name only (no `path`), `fw check` checks only the ports a binding names; the resources and their types are checked when a box connects to the world, and the editor's world node lists what the world has built.

| Key of `sim:` | Meaning |
|---|---|
| `mode` | `realtime` (default) or `lockstep` ([Lockstep](#lockstep)) |
| `step_timeout` | lockstep: how long a box waits for a step's data before it goes on without it; 2s by default |

Under **Sim**, the editor writes these two from the robot node: its **mode** choice and, in lockstep, its **step timeout**. Choosing `realtime` again takes `mode` out. If that leaves `sim:` empty, it goes too when a block is bound to the world; otherwise `sim: {}` stays, so that the graph keeps its sim target.

A graph has a sim target when it has `sim:` or a block bound to the world (a block's `sim:`); a graph with `robots:` and neither has none. A graph has one robot for now; a second gives "multi-robot is not supported yet".

`sim:` no longer names the robot: its old keys `robot` and `instance` are errors, and the message says what to write in `robots:` instead. The editor's **Add robot…** writes the robot into `robots:` and takes the old keys out.

A robot's names use only `a-z`, `0-9` and `_`: the keys of `robots:`, `kind`, `instance`, and the `name:` of its `robot.yaml`.

The robots root: shared robots and worlds live under the fixed host directory `~/.local/share/fw/assets/` (`robots/` and `worlds/`), managed by `fw_sim`. Projects created by `fw new` automatically ensure these folders exist and mount `~/.local/share/fw/assets/robots` at `/robots` in the dev container; older projects can update with `fw robots migrate` and Rebuild Container. fw writes to this folder only when you sync a robot.

### The same robot on both sides

A graph can use the project's own robot (`path: ../robots/rover`), while the world uses the shared one of that name. When the two are not alike, the topics still connect and the behavior is wrong: another rate, frame or joint name, for example. So a box compares them when it connects to the world, and does not start when they are not the same robot; it lists each difference.

There is one rule, whatever the field, and fields fw does not know count too: read as data, the two `robot.yaml` are the same, and so is the content of the file `model:` names.

| Difference | Does it count? |
|---|---|
| Comments, indentation, `{ }` or line by line, `200` and `200.0` | No |
| The order of the fields on one level | No |
| A field on another level, one more, one less, or another value | Yes |
| The order of a list: `[fl, fr]` and `[fr, fl]` | Yes |

The meshes a URDF names are not compared; a sync copies them along. A robot that is meant to be another one gets another `name:`. A graph that names only a `kind`, without a `path`, has nothing to compare: the world says what the robot is.

To make the two the same:

- On the canvas, under Sim, the robot node says whether its robot is the shared one. Select it: **Shared robot** in the details panel lists each difference, with **Update the shared robot…** (project to shared) and **Take the shared robot…** (shared to project).
- The commands are `fw robots diff` and `fw robots sync` ([Commands](../reference/commands.md)).

When the files changed after the world loaded the robot, reload the robot in fw sim; the error says so. For a graph with a sim target, `fw check` warns of a different robot before you launch.

## The robot's hardware

A robot's hardware parameters (wheel radius, track, a motor's top speed) belong to the robot, not to an algorithm. They are written once, in its `robot.yaml`'s `hardware:`, by the names and units its author chose ([Robot description](../reference/sim-protocol.md#hardware)). A block receives all of them in one port, a `FW_HARDWARE` structure ([Parameters](params.md#hardware-from-the-robot)), and fw fills that structure in field by field when the graph is loaded.

1. The robot (`/robots/rover/robot.yaml`):
   ```yaml
   hardware:
     wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
     track:        { value: 0.34, unit: m }
     max_wheel:    { value: 30,   unit: rad/s }
   ```
2. The block's structure, in the algorithm's own names and units (`params/drive_geometry.hpp`):
   ```cpp
   struct DriveGeometry { double wheel_radius = 0; double track = 0; double max_speed = 0; };
   FW_HARDWARE(ekf_nav::DriveGeometry,
               FIELD(wheel_radius, UNIT("m")), FIELD(track, UNIT("m")), FIELD(max_speed, UNIT("rad/s")))
   ```
   It is a `latest` input like parameters: `INPUTS(("hw", ekf_nav::DriveGeometry, latest), ...)`.
3. The graph: one connection, and the fields whose names differ:
   ```yaml
   robots:
     rover: { kind: rover, path: /robots/rover }
   boxes:
     drive:
       blocks:
         speed:  { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }   # field: the robot's entry
         motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
   edges:
     - robot://rover/hardware -> [speed.hw, motors.hw]
   ```
4. What the block gets: each field takes the entry the block's `hardware:` names, or else the entry of the field's own name, converted to the field's `UNIT` (60 mm → 0.06). The values are then read as a `config://` file's would be: `hw.wheel_radius == 0.06`, `hw.track == 0.34`, `hw.max_speed == 30`. They are sent once, at configure, and never change.
5. Where they come from: under the real target, the robot's `robot.yaml` (`path`; a robot named only has none, which is an error there). Under the sim target, what the world sent (`instances[].hardware`); with a `path` too, both sides must be [the same robot](#the-same-robot-on-both-sides).

These are errors, in `fw check` and at start:

- A `FW_HARDWARE` port takes only `robot://<robot>/hardware`: a `config://` file, another block's output or no connection at all are refused.
- Every field finds its entry. One that is missing is named, with the robot's closest names.
- Units are the same or convert (`mm` to `m`, `rpm` to `rad/s`); another dimension is refused.
- `robot://` is read-only: a connection into it and `fw params set robot://...` are refused.
- A `FW_HARDWARE` field has no `DEFAULT` or `RANGE`, and a number names its `UNIT` (compile errors).

What fw cannot tell: a hardware value declared as an ordinary parameter (a `wheel_radius` in a `FW_PARAMS` structure, fed from `config://`) or written as a constant in the code. Keep the robot's values in its `robot.yaml`; review catches the rest.

## Binding blocks to the world

A device or driver says which of its ports are which of the robot's resources:

```yaml
boxes:
  ctl:
    blocks:
      wheels: { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      imu:    { driver: ImuSerial, sim: { imu: imu } }
      truth:  { sim: { pose: truth/base_link }, targets: [sim] }
```

- The key of `sim:` is a port of the block, and the value is a resource of the robot: a sensor (`imu`; a camera's `front/camera_info`), an actuator (`wheels`) or a ground-truth link (`truth/base_link`).
- An output binds a sensor, and a written input of a device binds an actuator.
- An actuator has one writer. Two blocks bound to the same actuator are an error, whether they are in one box or two, written by hand or placed by sub-graphs, because they would fight over the same joints. The other blocks send their commands to the block that writes it. A sensor may be read by any number of blocks.
- Every output and every written input of the block must be bound. An unbound one is an error that names it, because in the world it would silently have no data.
- A block's parameters (its `latest` inputs) are not used by the bridge. Their connections are dropped under the sim target.
- `targets: [sim]` makes a block exist only in the world, and `targets: [real]` only on the robot. Under the other target, the block and its connections are removed. A block only in the world names no kind: its ports are its bindings, with the world's message types. When every input a port feeds wants the same fw type, and that type's `.msg` form is the world's message type (`fw::Image` for `sensor_msgs/msg/Image`, for example), the port takes that type instead, so it connects straight to inputs of fw's native types; when the inputs want different types, the port keeps the world's message type and `fw check` names the mismatched connection.

Under the real target, `sim:` is not used.

### Types

A bound port carries the world's messages, so its type's `.msg` form must be the resource's message type. A `JointState` port binds a `joint_state` sensor as it is. A native type binds through its `.msg` form: register it with that message and a `TypeAdapter` ([TypeAdapter](types.md#typeadapter)). `fw scaffold <type> --kind adapter --to <msg>` writes the adapter. A type without a `.msg` form cannot be bound. `fw check` names what is missing:

```text
error: sim target: 'wheels.cmd' has the type 'drive/MotorCommand' (.msg form drive_msgs/msg/MotorCommand) and the world's 'wheels' is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with that message (FW_REGISTER_TYPE(drive::MotorCommand, "drive/MotorCommand", sensor_msgs::msg::JointState) and a rclcpp::TypeAdapter)
```

A type has one `.msg` form, which the real device and the world share. Choose it to be the world's message when the device is to be simulated.

## What the bridges do

| Bridge | Replaces | Reads | Writes |
|---|---|---|---|
| `fw/sim/Device` | a device | When it is read (each cycle of its group, or at its period outside one), sends the newest world message of each output that arrived since the last read | Publishes what it is written to the actuator's command topic, at once, on the writer's thread |
| `fw/sim/Source` | a driver, or a block only in the world | Sends each world message when it arrives | |

- The bridge of a device is still a device. It stays in its group, a cycle reads it before the members run, and only actuators may write it ([Devices and actuators](device.md)).
- The hardware is not opened: the swapped block's functions (its `ON_CONFIGURE`, reads and writes) are never called.
- A command and a `SAFE_STOP` stop value are both ordinary values written to the device, so both reach the world. The world holds a command until the next one. Stopping when commands stop is the actuator's `WATCHDOG`, as on the robot.
- A message with a header is stamped with its `header.stamp`, which is simulated time. 0 is a time like any other (the world starts at 0, and again after a reset); it is not replaced by the time of receipt.
- During a replay or a job, a bridge, like a device, is not opened unless `actuate: true`.

Under the sim target, a device without `sim:` is an error, since it would open its hardware. A driver without `sim:` is a warning, because it may read a file or a network rather than hardware.

## Running

```text
fw check rover.graph.yaml                       # the real target and, for a graph with sim:, the sim target
fw launch rover.graph.yaml --target sim [--instance r1]
fw sim world rover.graph.yaml                   # starts nothing: the world, its /clock, and whether the graph may run in it
```

`fw check` checks the sim target as well when the graph has `sim:`, and marks what only one of the targets finds with `real target:` or `sim target:`. A graph whose sensors exist only in the world (`targets: [sim]`), for example, has nothing feeding the blocks that read them under the real target, and those messages are marked `real target:`. `fw check --json` adds no prefix and gives each diagnostic's `targets` instead. `--target sim` checks only that one. The launch file written for such a graph has the launch arguments `target` and `instance` (`ros2 launch <file> target:=real` runs it on the robot).

Under the sim target each box:

1. Waits up to 10 s for the world (`/fw_sim/world`). It does not start if there is none, if the protocol version or ROS distribution differ, or if the world's mode is not the graph's.
2. Settles which robot it drives: the one `instance` names, or else the world's only one of the graph's kind. If there are several, it does not start, and the message lists them.
3. Checks that every resource the graph binds is in that robot, and of the kind its `robot.yaml` says.
4. Runs in the robot's namespace (`/r1/ctl`), with `use_sim_time`. The bridges' topics are relative to it, so they are `/r1/joints`, `/r1/wheels/cmd`. Other topics of the graph are as written.
5. Says hello to the world before it activates, and bye when it stops.
6. Once active, does not keep running if the world's `/clock` has not moved for 5 s: the world is paused, or does not publish it.

```text
error: box 'ctl' cannot start in the simulated world: the world has several rover: r1, r2; name one (sim: instance: in the graph, or fw launch --instance)
```

## When the world starts over

A world can start over (a reset): the scene goes back to its start, and so does its clock. Every box of the graph then goes through the same steps without being restarted:

1. It stops, as a deactivate does. Actuators run `SAFE_STOP(deactivate)`, so their stop values reach the world, and the data already received is finished.
2. It tells the world it is ready. The world waits for every box, then resets the scene and the clock.
3. When the world says start, the box activates again, and every state is reset by the usual activate rules ([Lifecycle](basics.md#lifecycle)). A device's bridge sends nothing it received before the reset. The world's data from before the reset that arrives after it (stamped at or after the time the box stopped) is dropped on each input until the new epoch's first message, for at most 1 s, and counted as `old_epoch` in the statistics. In [lockstep](#lockstep) none arrives after it: the world starts over once everything it, and each box, had sent has arrived.

```text
[fw:ctl] the simulated world starts over (epoch 1): stopping
[fw:ctl] the simulated world started again (epoch 1)
```

Each reset begins a new epoch. A reset or start of an earlier epoch is ignored. A block keeps its member variables across a reset (it is deactivated and activated, not rebuilt); a block whose state should start over with the world resets it in `ON_ACTIVATE`.

## Lockstep

In the realtime mode the world runs at its own pace, and how much the graph gets done in a step depends on how fast the machine is. With `mode: lockstep` the world and the graph take turns: the world steps only once every box has handled the step, so a run gives the same results however fast or slow anything is.

For each step, a box:

1. Waits until all the sensor data the world sent for the step has arrived.
2. Moves its own time to the step's. Only now does what is due by then run (`PERIOD`, group cycles, device reads), so it sees that data.
3. Waits until everything has run and its work is done, then tells the world. Data that crosses to another box, and commands to the world, are counted on the way, so the world also waits until they have arrived.

`fw check` and the world need nothing else: the graph's `sim: { mode: lockstep }` and the world's mode must match. Connections between boxes are made reliable under lockstep, since a step waits until everything sent across has arrived.

- Within a group the order is fixed. Outside groups, several workers may handle one step's data in parallel, and blocks reading `latest` inputs may then see them in another order. Parts that must reproduce bit for bit belong in a group, or in a box with `workers: 1`. When a lockstep graph has such blocks, `fw check` gives a note for each box, listing those `latest` inputs.
- Data that never arrives (a world that drops a message) holds the step for `step_timeout`. The box then goes on without it and warns; the run is no longer deterministic:

  ```text
  [fw:ctl] warning: lockstep: step 840: 1 message(s) on /r1/joints did not arrive within 2000 ms; going on without them (this run is not deterministic)
  ```

- A box started in the middle of a run counts from the first step it sees.
- The world and the boxes wait for each other only, not for a node that listens from outside the graph. A run recorded with a tool such as `ros2 bag record` now and then (about one start in 100) lacks the first few messages of a box: the tool had not connected to it yet. For a record from the first message on, use fw's own recording ([Recordings](recording.md#recordings)): it is written inside the boxes and connects to nothing. Or reset the world once the tool has received its first message, and compare from the new epoch on.

## Time

The world is the only clock. `PERIOD`, groups, `WATCHDOG` and `input_timeout` all run on its `/clock`, so the world must publish `/clock` at least as often as the graph's shortest period. While the world is paused nothing is timed, so a pause trips no watchdog. When the clock goes back (the world starts over), groups start their periods again from the new time, and `WATCHDOG` and `input_timeout` count from it.

## In the editor

Every graph has the two targets **Real | Sim**. The switch is beside **Run** on the canvas toolbar (the lit one is the current target), and the tab's title bar (top right) has it too. It chooses which target the canvas shows, and how **Run** runs: the button reads **Run · real** or **Run · sim**, and Sim is `fw launch --target sim`. Problems and the marks on the canvas list the current target's messages (and those both targets find); what only the other target finds is not listed but counted on that side of the switch, such as **Real ⚠2**, whose tooltip says to switch to see them. A graph with no robot yet can switch to Sim too; it has no world to run in, and `fw check` says the robot is missing.

Under Sim:

- The robot node lists the robot's sensors and actuators, once `fw check` has read its `robot.yaml`.
- Each binding is a dotted green line: from an output into a sensor, or from an actuator to a device's written input. A block with `sim:` is marked **sim**: under this target it is swapped for a bridge.
- Dragging a device's or driver's port onto a resource of the world writes its `sim:`. Deleting the line takes the binding out, and `sim:` goes with the last one. A line whose direction or type does not fit is not drawn, and the hint says why:

  ```text
  imu.imu is sensor_msgs/msg/Imu, and joints is sensor_msgs/msg/JointState
  ```

  For a native type without a `.msg` form or a TypeAdapter, the hint also names the C++ type to register. When the type is one of the project's and has no `.msg` form yet, the hint offers **Write a TypeAdapter…**. That runs `fw scaffold --kind adapter` to the resource's message, which includes it in the type's header and gives the type's `FW_REGISTER_TYPE` the message as its third argument, and opens the new file. When that `FW_REGISTER_TYPE` is not on one line, the header is left as it is: it is opened too, with what to change there by hand. After you fill it in and build, drag the line again and the port binds.
- A group folded into one node shows, under Sim, every port of its devices that the world binds (each output and written input), and cannot hide them: the bindings are drawn to the world from there, and from there they are made. A group's tab has no robot node.
- The world node shows the running world (looked at with `fw sim world` every 15 s, and at once with **Look again**): its name, mode, `/clock` rate, and whether the graph may run in it. A dot by each bound resource is filled when the world publishes (or subscribes to) its topic. When the world has several robots of the graph's kind, **instance** picks one (`sim: instance:`).
- With a device or driver selected, the details have **Sim binding**: a choice for each port that may be bound, listing only the resources that fit.
- Dragging a sensor of the world onto empty canvas makes a block only in the world (`targets: [sim]`), with one output bound to it: ground truth, say. Dropped on such a block instead, it gives the block another output, and so does **Add an output…** under **Sim binding** in the block's details. **New block…** does the same with **from the world (sim only)**, which lists the sensors and truth links of the world (or of the robot.yaml when no world runs). Every graph offers it: one with no robot yet asks for the robot first, then lists its sensors.
- A block only in the other target is shown faint.
- The robot's hardware: with `robots:` the robot node is on the canvas under both targets (under Real with its hardware only). Its **hardware** port is the whole of the robot's hardware: dragging it to a block's `FW_HARDWARE` input writes `robot://<robot>/hardware -> block.port`; for a block in a group, that input is always on the group's node, to drag to there. Fields the robot names otherwise are mapped in the block's `hardware:`: select the block, and under **Hardware** in the details panel each field has a choice of the entries in a unit that fits, with the value each gives; when the robot has no entry of a field's name, its problem in the problem list has **Map <field> to <entry>**, which writes the nearest in one click. A line from it to another input, or into a `FW_HARDWARE` input from anything else, is refused with the reason.
- The robot node's **New struct…** writes a `FW_HARDWARE` struct, finished in the [block editor](../reference/tools.md#the-block-editor): **From robot.yaml** lists the robot's entries, to add one by one or all at once, each field in its name and unit (of the same name, the block needs no `hardware:`), and you can add fields of your own. **New block…**'s kind **hardware** opens the same page.
- Every graph's canvas has the robot node; with no robot yet it says `No robot configured (required for Sim)`. Its **Add robot…** button (**Change robot…** once there is one; also **fw: Add robot… / Change robot…** in the command palette) lists the project's own robots (`robots/<name>/`, each with whether it is the shared one), robots under `/robots/<kind>` (managed by `fw_sim`), the running world's robots, and a `robot.yaml` from anywhere, writing the one picked into `robots:`. The list shows at once; the running world's robots are added at its bottom when the world answers (a few seconds, while the list is busy), and the entry you are on stays highlighted. Changing the robot keeps its name in the graph (the `robot://<name>/` lines still hold) and changes its kind, folder and instance; the old `robot` and `instance` of `sim:` are taken out (an instance written there stays the robot's). A robot of the running world is named as the world's instance, with its folder when this side has it too, and the canvas switches to Sim.
- New projects mount the host's fixed `~/.local/share/fw/assets/robots` at `/robots` automatically. When an older container has no `/robots` mount and the graph's robot is under `/robots` (or has `robot://` lines and no folder), the robot node says **not mounted** with an **Update .devcontainer…** button, its hardware port says not mounted, and the editor warns once; the action runs `fw robots migrate` and offers Rebuild Container. `fw check` gives an error.
- In a graph (not in a sub-graph), each block has a small toggle on its type line showing where it exists: **real+sim**, **real** or **sim**. A click moves it to the next state and writes its `targets:` (both takes `targets:` out). A block not in the target shown is drawn dashed and faint, all but its toggle, which stays clear so it can be clicked back. A block only in the world shows a fixed **sim** that does not click: it has no kind to run as on the robot. On the canvas its ports connect to an input whose type decodes from their message (`sensor_msgs/msg/Image` to `fw::Image`, for example), by the same rule as `fw check`. Its bindings are its ports, so deleting its last binding line deletes the block too, with its connections and taps (undo brings them back). To make such a block, drag one of the sensors from the robot node to an empty spot on the canvas, or use New block's from the world (sim only): either creates the block and binds the sensor in one step. While the graph file has an error that keeps `fw check` from reading it, the robot node keeps the resources and binding lines of the last check that read it. The toolbar's Run says which target it runs (**Run · real** or **Run · sim**).

The world node's place is kept in the layout file, like every other node's; Real and Sim each have an arrangement of their own.
