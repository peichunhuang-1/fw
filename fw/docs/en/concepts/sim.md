[fw documentation](../README.md) › Concepts

# Simulation

One graph runs both on the robot and in a simulated world. Only the blocks that touch hardware (devices and drivers) are swapped: under the **sim target** the framework replaces each of them with a **bridge** to the world, with the same ports. Every other block, including actuators with their `SAFE_STOP` and `WATCHDOG`, runs as it is in both targets.

The world is a separate program: a simulator such as Isaac Sim with the robot placed in it. It speaks the [simulator protocol](../reference/sim-protocol.md). For tests without a simulator, `tools/fw_sim_mock.py` is a world that speaks the same protocol.

> Status: the realtime and lockstep modes, and a reset of the world. One launch drives one robot of the world. Launching one graph twice, for two robots, is not supported yet, because fw's own topics (`/fw/...`) would clash.

## The robot and the world

A robot is described by a `robot.yaml` in its own repository: its sensors, its actuators and the links that give ground truth ([Robot description](../reference/sim-protocol.md#robot-description)). The graph names it at the top:

```yaml
sim: { robot: ../../rover, instance: r1 }   # robot.yaml, or its folder, relative to the graph file
sim: { robot: rover }                       # or the name only: the world tells the boxes what it has
```

With the name only, `fw check` checks only the ports a binding names. The resources and their types are checked when a box connects to the world, and the editor's world node lists what the world has built.

| Key | Meaning |
|---|---|
| `robot` | Required. The `robot.yaml` (or the folder that holds it), relative to the graph file |
| `instance` | The world's name for the robot, when the world has several of its kind; `fw launch --instance` overrides it |
| `mode` | `realtime` (default) or `lockstep` ([Lockstep](#lockstep)) |
| `step_timeout` | lockstep: how long a box waits for a step's data before it goes on without it; 2s by default |

The file is read with the graph, so `fw check` checks the bindings without a world.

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
- Every output and every written input of the block must be bound. An unbound one is an error that names it, because in the world it would silently have no data.
- A block's parameters (its `latest` inputs) are not used by the bridge. Their connections are dropped under the sim target.
- `targets: [sim]` makes a block exist only in the world, and `targets: [real]` only on the robot. Under the other target, the block and its connections are removed. A block only in the world names no kind: its ports are its bindings, with the world's message types.

Under the real target, `sim:` is not used.

### Types

A bound port carries the world's messages, so its type's `.msg` form must be the resource's message type. A `JointState` port binds a `joint_state` sensor as it is. A native type binds through its `.msg` form: register it with that message and a `TypeAdapter` ([TypeAdapter](types.md#typeadapter)). `fw scaffold <type> --kind adapter --to <msg>` writes the adapter. A type without a `.msg` form cannot be bound. `fw check` names what is missing:

```text
error: sim target: 'wheels.cmd' has the type 'drive/MotorCommand' (.msg form drive_msgs/msg/MotorCommand) and the world's 'wheels' is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with that message (FW_REGISTER_TYPE(drive::MotorCommand, "drive/MotorCommand", sensor_msgs::msg::JointState) and a rclcpp::TypeAdapter, §4.5)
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

`fw check` checks the sim target as well when the graph has `sim:`, and marks what only that target finds with `sim target:`. `--target sim` checks only that one. The launch file written for such a graph has the launch arguments `target` and `instance` (`ros2 launch <file> target:=real` runs it on the robot).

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
3. When the world says start, the box activates again, and every state is reset by the usual activate rules ([Lifecycle](basics.md#lifecycle)). A device's bridge sends nothing it received before the reset. The world's data from before the reset that arrives after it (stamped at or after the time the box stopped) is dropped on each input until the new epoch's first message, and counted as `old_epoch` in the statistics.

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

## Time

The world is the only clock. `PERIOD`, groups, `WATCHDOG` and `input_timeout` all run on its `/clock`, so the world must publish `/clock` at least as often as the graph's shortest period. While the world is paused nothing is timed, so a pause trips no watchdog. When the clock goes back (the world starts over), groups start their periods again from the new time, and `WATCHDOG` and `input_timeout` count from it.

## In the editor

The graph tab's title bar (the buttons at the tab's top right) has a **Real | Sim** switch: the button shows the current target, and a click changes to the other. It chooses which target the canvas shows, and how **Run** runs (`fw launch --target sim` under Sim). A graph without `sim:` has **Sim…** instead: pick the robot's `robot.yaml`, and the editor writes `sim: { robot: <relative path> }` at the top of the graph file and switches to Sim.

Under Sim:

- A **world** node on the right lists the robot's sensors and actuators, once `fw check` has read its `robot.yaml`. Its **Open robot…** picks another `robot.yaml`.
- Each binding is a dotted green line: from an output into a sensor, or from an actuator to a device's written input. A block with `sim:` is marked **sim**: under this target it is swapped for a bridge.
- Dragging a device's or driver's port onto a resource of the world writes its `sim:`. Deleting the line takes the binding out, and `sim:` goes with the last one. A line whose direction or type does not fit is not drawn, and the hint says why:

  ```text
  imu.imu is sensor_msgs/msg/Imu, and joints is sensor_msgs/msg/JointState
  ```

  For a native type without a `.msg` form or a TypeAdapter, the hint also names the C++ type to register. When the type is one of the project's and has no `.msg` form yet, the hint offers **Write a TypeAdapter…**. That runs `fw scaffold --kind adapter` to the resource's message, opens the new file and the type's header, and says what to change in the header by hand. After you fill it in and build, the port binds.
- The world node shows the running world (looked at with `fw sim world` every 15 s, and at once with **Look again**): its name, mode, `/clock` rate, and whether the graph may run in it. A dot by each bound resource is filled when the world publishes (or subscribes to) its topic. When the world has several robots of the graph's kind, **instance** picks one (`sim: instance:`).
- With a device or driver selected, the details have **Sim binding**: a choice for each port that may be bound, listing only the resources that fit.
- Dragging a sensor of the world onto empty canvas makes a block only in the world (`targets: [sim]`), with one output bound to it: ground truth, say. **New block…** does the same with **from the world (sim only)**, which lists the sensors and truth links of the world (or of the robot.yaml when no world runs).
- A block only in the other target is shown faint.
- In a graph with `sim:`, each block has a small toggle on its type line showing where it exists: **real+sim**, **real** or **sim**. A click moves it to the next state and writes its `targets:` (both takes `targets:` out). A block only in the world has no toggle, since it has no kind to run as on the robot.

The world node's place is kept in the layout file, like every other node's.
