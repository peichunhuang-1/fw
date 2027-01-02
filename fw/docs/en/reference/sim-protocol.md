[fw guide](../README.md) › Reference

# Simulator protocol

The contract between fw and a simulator. The simulator side (the **world**) builds the world, places the robots and steps the physics; an fw graph launched with `--target sim` connects to that world. Neither side links the other's libraries: they exchange ROS 2 messages as this page describes, so each can be updated on its own.

> Status: protocol version `proto: 1`. The fw side implements the robot description, the world, hello / bye, realtime, reset and lockstep ([Simulation](../concepts/sim.md)). `fw_sim_mock` (`tools/fw_sim_mock.py`) is a test world written from this page.

Each of the two contracts carries a version:

| Contract | Version | On a mismatch |
|---|---|---|
| Robot description `robot.yaml` | `fw_robot: 2` (`fw_robot: 1` is read too) | The reader refuses the file and names both versions |
| Control messages (this page) | `proto: 1` | The fw box fails to start and names both versions |

A version goes up only for an incompatible change. A new optional field keeps the version; a reader ignores fields it does not know.

The ROS distribution is Humble: fw is built for Humble only. The world must use Humble's message definitions (in Isaac Sim, its bundled Humble libraries).

- `ros_distro` in a [world](#world) message is the distribution of the ROS the world actually loaded to talk to fw (its rclpy and message classes), not what its shell says. In a box's [hello](#hello) it is the one fw was built for.
- How fw_sim and `fw_sim_mock` find theirs, which another world may follow (not part of the contract):
  - They take the first folder above rclpy's native module (`rclpy._rclpy_pybind11`) whose name is a distribution's (`humble`, `iron`, `jazzy`, `kilted`, `rolling`): `/opt/ros/humble/…`, or Isaac Sim's bundled `…/humble/rclpy/…`. Without one, they take `ROS_DISTRO`.
  - They refuse to start when the folder and `ROS_DISTRO` name different distributions, when neither names one, and when the one they run on is not one they are tested with.
  - Isaac Sim's `python.sh` sets `ROS_DISTRO=jazzy` when it is not set, while the libraries it loads for fw are Humble's: fw_sim started by hand there refuses to start unless `ROS_DISTRO=humble` is set first. fw_sim's own launchers set it.
- A world on another distribution (Jazzy, say) and fw on Humble: the box fails to start with `the world runs on ROS jazzy and this fw is built for ROS humble: start the world with ROS humble's libraries`. When the two distributions do not reach each other at all, the box ends after `connect_timeout` with `no simulated world within 10 s`, whose message names this case too. Either way, start the world with Humble: in fw_sim's shell `source /opt/ros/humble/setup.bash`, in Isaac Sim its bundled Humble libraries.

## Robot description

A robot lives in its own repository, apart from any fw project. At its root is a `robot.yaml`:

```yaml
fw_robot: 1
name: rover                        # the robot's kind
model: urdf/rover.urdf             # relative to this file; .urdf or .usd
sensors:
  imu:    { kind: imu,         frame: imu_link,   rate: 200 }
  front:  { kind: camera,      frame: cam_link,   rate: 30, width: 640, height: 480 }
  depth:  { kind: depth,       frame: cam_link,   rate: 30, width: 640, height: 480 }
  lidar:  { kind: lidar,       frame: lidar_link, rate: 10 }
  joints: { kind: joint_state, joints: [fl, fr, rl, rr], rate: 500 }
  odom:   { kind: odometry,    frame: base_link,  rate: 50 }
actuators:
  wheels: { kind: joint_velocity, joints: [fl, fr, rl, rr] }
  base:   { kind: base_twist }
truth: [base_link]                 # links that give ground truth
```

- `name` is the robot's kind. It uses only `[a-z0-9_]`, the same rule as an instance's name, and it is also the name of the robot's folder under the robots root.
- The names under `sensors` and `actuators` are what an fw graph binds to. They are unique within the file and use only `[a-z0-9_]`.
- `frame` is the messages' `header.frame_id`, and the link it belongs to in the simulator. How the world maps it to an object in the simulator (a USD prim, say) is the world's business; an entry may carry fields of its own for that (`prim:`, say), which fw ignores.
- `rate` is in Hz. A `joint_state` without a `rate` is published at every physics step.
- Every other key (assets other than `model`, meshes) belongs to the world; fw does not read them.

### Versions and kinds a reader does not know

- A reader that meets a sensor or actuator `kind` it does not know skips that entry with a warning, and uses the rest of the file. A graph that binds to a skipped entry gets the usual error (the robot has no such entry). A new kind therefore no longer raises `fw_robot`.
- `fw_robot: 2` has the same format as `1`, and means that the file may have kinds an older version does not know. An older version that reads only `1` (fw 0.2, fw_sim 0.1) refuses the whole file over a kind it does not know; with `2` it says that the versions differ. A file with only the kinds in the tables below can stay at `1`, which old and new versions read.
- In `/fw_sim/world`'s `instances`, `fw_robot` is the version written in that robot's file.

### Kinds and message types

| `kind` | topic | type |
|---|---|---|
| `imu` | `/<ns>/<name>` | `sensor_msgs/msg/Imu` |
| `camera` | `/<ns>/<name>`, `/<ns>/<name>/camera_info` | `sensor_msgs/msg/Image` (`rgb8`), `sensor_msgs/msg/CameraInfo` |
| `depth` | `/<ns>/<name>`, `/<ns>/<name>/camera_info` | `sensor_msgs/msg/Image` (`32FC1`, metres), `sensor_msgs/msg/CameraInfo` |
| `lidar` | `/<ns>/<name>` | `sensor_msgs/msg/PointCloud2`; with `scan: true` on the entry, `sensor_msgs/msg/LaserScan` |
| `joint_state` | `/<ns>/<name>` | `sensor_msgs/msg/JointState` |
| `odometry` | `/<ns>/<name>` | `nav_msgs/msg/Odometry` |
| `gps` | `/<ns>/<name>` | `sensor_msgs/msg/NavSatFix` (see [GPS](#gps)) |
| `custom` | `/<ns>/<name>` | the entry's `type:`, e.g. `std_msgs/msg/Float64` |

| Actuator `kind` | topic | type |
|---|---|---|
| `joint_position` | `/<ns>/<name>/cmd` | `sensor_msgs/msg/JointState`, `name` and `position` only |
| `joint_velocity` | `/<ns>/<name>/cmd` | `sensor_msgs/msg/JointState`, `name` and `velocity` only |
| `joint_effort` | `/<ns>/<name>/cmd` | `sensor_msgs/msg/JointState`, `name` and `effort` only |
| `base_twist` | `/<ns>/<name>/cmd` | `geometry_msgs/msg/Twist` |
| `custom` | `/<ns>/<name>/cmd` | the entry's `type:` |

Each link under `truth` is published on `/<ns>/truth/<link>` as `nav_msgs/msg/Odometry`: `header.frame_id` is `world`, `child_frame_id` is the link, pose and twist are the true values, and the covariances are 0. It is published at every physics step.

### Hardware

The robot's hardware parameters, by the names its author chose (plan isaac-sim D10). fw blocks receive them through `robot://<robot>/hardware` ([Simulation](../concepts/sim.md#the-robots-hardware)); fw never writes them.

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m }
  max_wheel:    { value: 30,   unit: rad/s }
  offsets:      { value: [0, 90], unit: deg }
  mirrored:     { value: true }
```

- A name matches `[A-Za-z_][A-Za-z0-9_]*`. An entry has `value`, `unit` and an optional `doc` (text); any other key is an error.
- A value is a number, a list of numbers (one unit for the whole list; not empty, not mixed), `true` / `false`, or a string.
- A number names its unit: `m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz`, or `1` for none. A bool or a string has no unit.
- The world and `fw check` both refuse an entry that breaks a rule. No `hardware:` and `hardware: {}` are the same.

### GPS

`gps: { kind: gps, frame: gps_link, rate: 5, noise: { horizontal: 0.5, vertical: 1.0 } }`: `rate` is required; `noise` (Gaussian sigma in metres, each horizontal axis and the vertical) defaults to 0. Each message:

- `header.frame_id` is `frame`; `status.status` is `STATUS_FIX` (0), `status.service` is `SERVICE_GPS` (1).
- The position is the frame's world position (x east, y north, z up), plus the noise, around the world's `geo_origin` ([world](#world)), with R = 6378137: `lat = lat0 + deg(y / R)`, `lon = lon0 + deg(x / (R cos lat0))`, `alt = alt0 + z`.
- `position_covariance` is diag(h², h², v²), `position_covariance_type` is `COVARIANCE_TYPE_DIAGONAL_KNOWN` (2).
- The noise is seeded per (instance, sensor) and restarts at every reset, so each epoch sees the same noise at the same step (lockstep stays deterministic).

### The robots root

Robots and worlds shared by fw and `fw_sim` live under the fixed host directory `~/.local/share/fw/assets/` (robots in `~/.local/share/fw/assets/robots/<name>`, worlds in `~/.local/share/fw/assets/worlds/<name>`), managed by `fw_sim`. Each robot's folder is named as its `robot.yaml`'s `name:` (`~/.local/share/fw/assets/robots/rover/robot.yaml` has `name: rover`). Both the simulated world and fw's dev container mount the robots folder at `/robots` (the world read-only; fw writes there only in `fw robots sync`), so `/robots/<name>` is the same robot on both sides. `fw new` writes this mount automatically; older projects update with `fw robots migrate`.

### Message conventions

- Every sensor message's `header.stamp` is the simulated time it was produced at, on the same clock as `/clock`.
- A command the world receives takes effect at the next physics step and holds until the next command. Stopping when commands stop coming is the job of fw's actuators (`WATCHDOG` and `SAFE_STOP`), not of the world.
- A JointState command naming a joint that is not in the actuator's `joints` is ignored by the world, with one warning.

## Instances and namespaces

One `robot.yaml` can be placed in a world several times. Each copy is an **instance**, named by the world when it is placed, e.g. `r1`, `r2`; the name uses only `[a-z0-9_]` and is unique in the world. An instance's name is the namespace `<ns>` of all its topics.

One `fw launch` connects to one instance. Under the sim target an fw box runs in the ROS namespace `/<ns>`, so the same graph can be launched once for each instance without the launches clashing.

## Control messages

Every control message is a `std_msgs/msg/String` holding one JSON object, which always has `"proto": 1` and `"op"`. It is read as strict JSON (RFC 8259): a message with a comment, a trailing comma or `NaN` in it is not read, and when `/fw_sim/world` is not JSON a box does not start in the world, and says why. String is used so the world does not have to build fw's message packages.

| topic | direction | QoS | `op` |
|---|---|---|---|
| `/fw_sim/world` | world → fw | reliable, transient_local, depth 1 | `world` |
| `/fw_sim/hello` | fw → world | reliable, transient_local, depth 100 | `hello`, `bye` |
| `/fw_sim/control` | world → fw | reliable, volatile, depth 10 | `reset`, `start` |
| `/fw_sim/status` | fw → world | reliable, volatile, depth 100 | `ready` |
| `/fw_sim/step` | world → fw | reliable, transient_local, depth 1 | `step` (lockstep only) |
| `/fw_sim/done` | fw → world | reliable, volatile, depth 100 | `done` (lockstep only) |
| `/clock` | world → fw | `rosgraph_msgs/msg/Clock`, reliable, depth 1 | — |

### world

Published once when the world starts, and again whenever it changes (an instance is placed or removed, the mode changes):

```json
{
  "proto": 1, "op": "world",
  "ros_distro": "humble",
  "name": "warehouse",
  "mode": "realtime",
  "physics_dt": 0.002,
  "epoch": 0,
  "proto_minor": 3,
  "geo_origin": { "lat": 47.3977, "lon": 8.5456, "alt": 488.0 },
  "instances": [
    {
      "ns": "r1", "robot": "rover", "fw_robot": 1,
      "sensors":   { "imu": { "kind": "imu", "topic": "/r1/imu", "type": "sensor_msgs/msg/Imu", "rate": 200 } },
      "actuators": { "wheels": { "kind": "joint_velocity", "topic": "/r1/wheels/cmd", "type": "sensor_msgs/msg/JointState" } },
      "truth":     { "base_link": "/r1/truth/base_link" },
      "hardware":  { "wheel_radius": { "value": 60, "unit": "mm", "doc": "wheel radius, to the tread" } },
      "robot_dir": "/robots/rover",
      "robot_text": "fw_robot: 1\nname: rover\n...",
      "model_sha256": "9f86d081884c7d65..."
    }
  ]
}
```

- `mode`: `realtime` or `lockstep`; see [Time](#time). The world runs in the mode of the launch that connects (see [hello](#hello)).
- `epoch`: starts at 0 and goes up by 1 at every reset, and when the world switches to lockstep.
- `instances[].sensors` and the fields beside it list what the world actually built from `robot.yaml`. fw goes by this list.
- `proto_minor` (absent: 0) counts additions within `proto` 1; minor 1 adds `geo_origin`, `hardware` and `robot_dir`; minor 2 adds, for lockstep, `sent` in reset and `links` in ready ([reset and start](#reset-and-start)); minor 3 adds `robot_text` and `model_sha256`.
- `geo_origin`: the WGS84 point of the world frame's origin, which its gps sensors measure from (fw_sim's world file, `world.yaml`'s `geo_origin`).
- `instances[].hardware`: the robot's `hardware:` as its `robot.yaml` writes it, not converted; absent when it has none. Under the sim target fw takes the robot's hardware from here.
- `instances[].robot_dir`: the folder the world read the robot from, `/robots/<name>`; absent for a robot copied into the world from outside the robots root.
- `instances[].robot_text` and `model_sha256`: the text of `robot.yaml` as the world loaded it, and the SHA-256 (hexadecimal) of the file its `model:` names, absent when there is no such file. When the graph names the robot's own file, fw tells by these whether the two are [the same robot](../concepts/sim.md#the-same-robot-on-both-sides). For a world that does not send them (`proto_minor` 2 or less), fw reads the files in `robot_dir` as they are now; with neither, it compares `hardware` only.

### hello

Each fw box publishes it before it activates:

```json
{ "proto": 1, "op": "hello", "launch": "7f3a9c", "box": "sense", "boxes": ["sense", "est", "ctl"],
  "node": "/r1/sense", "ns": "r1", "mode": "realtime", "fw_version": "0.1.0", "ros_distro": "humble" }
```

- `launch` identifies this `fw launch`; every box of one launch has the same value. `boxes` lists all the boxes of the launch, so the world knows whose hello it is still waiting for.
- `node` is the full name of the box's ROS node.
- A box that stops normally publishes `{"op": "bye", ...}` with the same fields. A box that crashes sends no bye; the world tells by whether `node` is still in the ROS graph, and stops waiting for it once it has been gone for 3 s. hello is transient_local, so a world that opens again also receives the hellos of boxes that have since ended; it rules those out by `node` too.
- The world learns from hello which boxes take part, which it needs for reset and lockstep. It should also check `proto`, `ros_distro` and `ns`, and show the reason in its own interface when they do not match.
- **The world runs in the mode of the launch that connects**: when a hello's `mode` differs from the world's and no other launch takes part, the world switches to that mode and publishes `/fw_sim/world` again.
  - Into lockstep it starts a new epoch from step 0: the scene back where it was placed and the counts from zero, as at a reset. No box has activated yet, so it publishes no reset or start, and the boxes take the new epoch from `/fw_sim/world`.
  - Into realtime it goes on from where it is.
  - Once no launch takes part any more, the world may go back to the mode it was opened in, rather than stand in lockstep with nobody to step it. It goes back as soon as the last box that takes part leaves, without a delay: the next lockstep launch then always switches the mode, and so starts from step 0 however soon it comes. fw_sim does this.
  - When a box ends without a bye and its launch is started again at once, the new hello carries the same `node` with another `launch`: the earlier box is gone, and the world stops waiting for it. In lockstep, fw_sim resets once all boxes of the new launch are there, so this run starts from step 0 too.
  - While a launch in the other mode takes part, the world refuses the hello and shows why in its own interface.
  - Only a hello whose `node` is in the ROS graph counts (an old hello does not change the mode). A node can show up in the graph a little after its hello, so the world waits up to 3 s for it.
- After its hello, a box waits until `/fw_sim/world`'s `mode` is the graph's, then counts from that message's `epoch`.

Before it activates, an fw box checks:

| Case | Result |
|---|---|
| No `/fw_sim/world` within `connect_timeout` (default 10 s) | Fails to start: the world is not open, or `ROS_DOMAIN_ID` or the RMW differ, or the world runs on another ROS distribution |
| `proto` or `ros_distro` differ | Fails to start, naming both values; for `ros_distro`, also the distribution to start the world with |
| The instance the graph names does not exist | Fails to start, listing the instances there are |
| The graph names no instance and the world has more than one robot of this kind | Fails to start, listing the instances to choose from |
| The graph's `robot.yaml` and the one the world loaded are not [the same robot](../concepts/sim.md#the-same-robot-on-both-sides) | Fails to start, listing each difference with both values |
| A sensor or actuator the graph binds to is not in the instance, or is of another kind | Fails to start |
| Within 5 s of its hello, `/fw_sim/world`'s `mode` has not become the graph's | Fails to start: a launch in the other mode is connected to the world |
| realtime: `/clock` has not moved within 5 s of activating | Fails to start: the world is paused, or does not publish `/clock` |
| lockstep: no step within 5 s of activating | Fails to start: the world is not running in lockstep |

### reset and start

When the world starts over (the scene is reset, time goes back to its start):

1. The world pauses the physics and publishes `{"proto": 1, "op": "reset", "epoch": e}`, where `e` is the new epoch. Under lockstep, reset also carries `"sent": {"/r1/imu": 600, ...}`: the messages the world published on each topic in the epoch that ends, counted as step's `sent` is.
2. Each box that takes part stops (deactivates): it finishes the data it has received, and its actuators run `SAFE_STOP(deactivate)` as usual, writing their stop values to their devices. Then it publishes `{"proto": 1, "op": "ready", "launch": ..., "box": ..., "epoch": e}`. Under lockstep it first waits until everything in reset's `sent` has arrived (at most its step timeout), and ready also carries:
   - `"cmds": {"/r1/wheels/cmd": 61}`: the commands the box sent the world in the epoch that ends, counted as done's `cmds` are, its stop values included;
   - `"links"`, as in done: what the box has sent and received on its links to other boxes. When more arrives on them it publishes ready again, as it does done.
3. The world waits until every box that takes part is ready. The timeout is the world's choice, 10 s suggested; on a timeout it names the boxes that did not answer. Under lockstep it also waits, within the same timeout, until nothing of the epoch that ends is on its way: the commands in ready's `cmds` have all arrived, so that the stop values act in the epoch they belong to instead of being counted and applied in the next one; and on each cross-box link the receiver's count is at least the sender's, so that no box takes a message of the old epoch for one of the new. Then it resets the scene and the clock, updates `epoch` in `/fw_sim/world`, and publishes `{"proto": 1, "op": "start", "epoch": e}`.
4. Each box activates again when start arrives, and every state is reset by the usual activate rules ([Lifecycle](../concepts/basics.md#lifecycle)). In lockstep, the world then publishes step 0 of the new epoch.

- Between reset and start the world publishes no sensor data, and `/clock` may go back.
- fw ignores a start or step whose epoch is lower than the current one.
- If `/clock` goes back without a reset, fw handles it as any jump back in time, with a warning, but does not promise consistent state.
- A world that does not send `sent` in reset (`proto_minor` 1 or lower), and every world in realtime, leaves its late data to the box, which drops it by its time stamps ([Simulation](../concepts/sim.md#when-the-world-starts-over)). A box that does not send `links` in ready (fw 0.2) is not waited for on them.

## Time

The world is the only source of time. Under the sim target fw always has `use_sim_time: true`.

### realtime

The world runs at its own pace and **publishes `/clock` at every physics step**, without waiting for fw. fw's `PERIOD`, groups and watchdogs all move with `/clock`, so the interval of `/clock` must be no longer than the graph's shortest period. If `/clock` is published only at each render frame (60 Hz, say), a 2 ms group actually runs at 60 Hz.

While the world is paused `/clock` does not move, and neither does fw's timing (`PERIOD`, groups, `WATCHDOG`, `input_timeout`), so a pause trips nothing.

### lockstep

Before each step, the world waits for fw to finish the previous one. Each step goes like this:

When it opens, and at the start of every epoch after a reset, the world publishes `/clock` = its start time and the step for step 0, then waits. **Step 0 carries no sensor data** (its `sent` is empty): it lets the boxes activate and subscribe before any data flows, so none of it is lost. Sensor data starts with step 1. Before it publishes step 1, the world waits until each of its data topics' publishers has DDS-matched every subscription it knows of: as many as the boxes' done of step 0 name the topic in `ins`, and as many as the ROS graph shows (its matched subscription count is at least the larger; at most `step_timeout`, then it steps on and says so): the graph can know a box's subscription before DDS matched it, and data sent before that is lost. The world has all the done messages only once hello has come from every box in each launch's `boxes`. step is transient_local, so a box that activates later still gets the current step.

In lockstep, the world publishes its sensor topics and subscribes to its command topics **reliable**, keeping at least as many messages as a topic carries in one step (depth 10 suggested). A lost message would otherwise leave a step waiting until a timeout.

In realtime too, the world publishes its sensor and truth topics **reliable**: fw's bridges subscribe to them reliable (depth 10), and a reliable subscriber gets nothing from a best_effort publisher. Commands are published reliable by fw.

1. The world steps the physics to time `t`, publishes this step's sensor data, then publishes `/clock` = `t`, and last:

   ```json
   { "proto": 1, "op": "step", "epoch": 0, "k": 1500, "t_ns": 3000000000,
     "sent": { "/r1/imu": 600, "/r1/joints": 1500 } }
   ```

   `sent` is the number of messages published on each topic since this epoch began. A topic not listed has sent none.

2. Each fw box that is active publishes done once all of these hold:
   - for each sim topic it subscribes to, everything in `sent` has arrived. A box counts from the first step it sees in an epoch: one that activates in the middle of an epoch did not receive what came before, and it does not wait for it;
   - then, with its time at `t`: every `PERIOD` and group cycle due at or before `t` has run, and all its work and its tap queue are empty. After a reset the box activates again on the old epoch's time; what it saw before does not count, and `PERIOD` starts from the new epoch's first step;
   - before its first done, the box's subscription to each of the world's sensor topics has DDS-matched the world's publisher (not only seen it in the ROS graph), and the world's subscriptions to `/fw_sim/done` and to the box's command topics, and the box's connections to other boxes, have matched (at most `step_timeout` in all). All of them are volatile: a message sent before DDS matched its subscriber is lost. A lost first message between boxes, or a lost command, holds the step until a timeout; a lost done holds the world at its step for good. A box that knows the world's publishers does not necessarily know its subscriptions yet: DDS announces the two apart.

   ```json
   { "proto": 1, "op": "done", "launch": "7f3a9c", "box": "ctl", "epoch": 0, "k": 1500,
     "links": { "/_fw/sense/imu/out>ctl": [600, 600] },
     "cmds": { "/r1/wheels/cmd": 750 },
     "next_ns": 3002000000 }
   ```

   - `links`: `[sent so far, received so far]` for each cross-box link this box is on, named `<topic>><receiving box>`. The sending end reports one per receiving box with the sent count, the receiving end the received count, each with `null` for the other half.
   - `cmds`: the number of messages this box has sent on each command topic to the world since this epoch began, that is since its ready; also those it sent before it saw the epoch's first step.
   - `next_ns`: when this box next has something due (the earliest of `PERIOD`, group cycles, watchdogs and `input_timeout`), or `null` when nothing is.
   - `ins` (only in the done of the first step the box sees in an epoch): the world's topics the box subscribes to, `["/r1/imu", "/r1/joints"]`, its subscriptions already DDS-matched with the world's publishers.
   - `lost` (only when something was lost): `{ topic: n }`, the messages of `sent` that had not arrived after the box's step timeout (the graph's `sim: step_timeout`, default 2 s). The box waited that long, then went on without them, warned, and counts them as arrived from then on. The run is no longer deterministic; the world should say so.

3. The world steps again only once all of these hold:
   - every box that takes part has reported done for step `k`;
   - for every cross-box link, the count the receiver reports received is at least the count the sender reports sent. If it is lower, data is still on its way: the world waits for the next done, which the box sends again after it has received and handled the new data;
   - for each command topic, the number the world has received is at least `cmds`.

   If a link or a command topic is still short after the world's own timeout (2 s suggested), the world steps anyway, reports what was lost, and from then on counts the shortfall as arrived, so later steps do not wait for it again.

The world may skip steps it need not wait on. If no sensor data is due between `t` and a later `t'`, and `t'` is earlier than every box's `next_ns`, the world may step the physics straight to `t'` and then publish step, with no `/clock` in between.

lockstep guarantees that every step's data is handled before time moves on, so the result does not depend on how fast anything runs. Within a group the order is fixed. Outside groups, where several workers handle links in parallel and read `latest` inputs, the order within one step can still differ. Parts that must reproduce bit for bit belong in a group, or in a box with `workers: 1`.

## Connection

- The two sides need not be on one machine, only in one DDS domain: the same `ROS_DOMAIN_ID` and RMW.
- When both run in containers on one machine, run the containers with `--network host` and `--ipc=host`.
- Across subnets, where multicast does not pass, give each side the other's address as a unicast peer of Cyclone DDS (`CYCLONEDDS_URI`, under `Discovery/Peers`; see Cyclone DDS's documentation). With Fast DDS, use its Discovery Server, with the same `ROS_DISCOVERY_SERVER` on both sides.
- Images and point clouds go over DDS, at the same bandwidth cost as for any ROS node.
