[fw documentation](../README.md) › Concepts

# Simulation

One graph runs both on the robot and in a simulated world. Only the blocks that touch hardware (devices and drivers) are swapped: under the **sim target** the framework replaces each of them with a **bridge** to the world, with the same ports. Every other block, including actuators with their `SAFE_STOP` and `WATCHDOG`, runs as it is in both targets.

The world is a separate program: a simulator such as Isaac Sim with the robot placed in it. It speaks the [simulator protocol](../reference/sim-protocol.md). For tests without a simulator, `tools/fw_sim_mock.py` is a world that speaks the same protocol.

> Status: the realtime mode and a reset of the world. The lockstep mode is not supported yet. One launch drives one robot of the world. Launching one graph twice, for two robots, is not supported yet, because fw's own topics (`/fw/...`) would clash.

## The robot and the world

A robot is described by a `robot.yaml` in its own repository: its sensors, its actuators and the links that give ground truth ([Robot description](../reference/sim-protocol.md#robot-description)). The graph names it at the top:

```yaml
sim: { robot: ../../rover, instance: r1 }   # robot.yaml, or its folder, relative to the graph file
```

| Key | Meaning |
|---|---|
| `robot` | Required. The `robot.yaml` (or the folder that holds it), relative to the graph file |
| `instance` | The world's name for the robot, when the world has several of its kind; `fw launch --instance` overrides it |
| `mode` | `realtime` (default) or `lockstep` (not supported yet) |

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

A bound port carries the world's messages, so its type's `.msg` form must be the resource's message type. A `JointState` port binds a `joint_state` sensor as it is. A native type binds through its `.msg` form: register it with that message and a `TypeAdapter` ([TypeAdapter](types.md#typeadapter)). A type without a `.msg` form cannot be bound. `fw check` names what is missing:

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
- A message with a header is stamped with its `header.stamp`, which is simulated time.
- During a replay or a job, a bridge, like a device, is not opened unless `actuate: true`.

Under the sim target, a device without `sim:` is an error, since it would open its hardware. A driver without `sim:` is a warning, because it may read a file or a network rather than hardware.

## Running

```text
fw check rover.graph.yaml                       # the real target and, for a graph with sim:, the sim target
fw launch rover.graph.yaml --target sim [--instance r1]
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
3. When the world says start, the box activates again, and every state is reset by the usual activate rules ([Lifecycle](basics.md#lifecycle)). A device's bridge sends nothing it received before the reset.

```text
[fw:ctl] the simulated world starts over (epoch 1): stopping
[fw:ctl] the simulated world started again (epoch 1)
```

Each reset begins a new epoch. A reset or start of an earlier epoch is ignored.

## Time

The world is the only clock. `PERIOD`, groups, `WATCHDOG` and `input_timeout` all run on its `/clock`, so the world must publish `/clock` at least as often as the graph's shortest period. While the world is paused nothing is timed, so a pause trips no watchdog. When the clock goes back (the world starts over), groups start their periods again from the new time, and `WATCHDOG` and `input_timeout` count from it.

## In the editor

Not yet: binding ports to the world's resources on the canvas, a world node, and a real / sim switch are planned.
