[fw documentation](../README.md) › [Example](README.md) › 11. In a simulated world

# 11. In a simulated world

Up to step 10 the example has no real robot: every sensor is a fake driver (`imu_fake`, `wheel_fake`, `gps_fake`, `lidar_fake`) that computes a robot driving a circle in code. This step puts **the same** `graphs/nav.graph.yaml` (the example project calls it `nav_live.graph.yaml`) on a rover in an Isaac Sim world: the sensor data comes from the world. Not one line of the EKF, the mapping or the mission changes.

When it is done the graph has two **targets**:

| target | where it runs | the blocks that touch hardware |
|---|---|---|
| **real** | on the robot (this example has none, so it is steps 1–10 as they were) | run as they are: the fake drivers |
| **sim** | on the rover of the simulated world | swapped for a **bridge** to the world, with exactly the same ports: the data comes from the rover's sensors |

Only the blocks that touch hardware are swapped (in this step drivers; the next step adds a device). Every other block is the same code under both targets, so what is tested in the world is what later goes on the robot. The complete rules are in [Simulation](../concepts/sim.md).

This step uses things no earlier step did:

- **the robot**: which robot the graph runs on (`robots:`). A robot is described by the `robot.yaml` of its own repository: its sensors, its actuators and its hardware parameters.
- **bindings**: which port of a driver is which resource of the world (the block's `sim:`).

The rover does not move yet in this step: no block of the graph drives its wheels. The control loop of [the next step](12-control-loop.md) is built for the real and the sim targets at once, which is why the world is connected first.

## 11.1 Getting the world ready

The world is another program: fw_sim, a VS Code extension that runs Isaac Sim in docker. Installing and setting it up is in the fw_sim repository's `docs/quickstart.md`; this lists only what this step needs:

1. An NVIDIA GPU, docker and the NVIDIA Container Toolkit. The first time, the Isaac Sim image of about 10 GB is pulled (**Pull the image** in the World view).
2. **The robots root.** Every robot repository is a folder inside one folder of the host, each named as its `robot.yaml`'s `name:`. The example rover is fw_sim's `examples/rover/`, so the simplest robots root is `<the fw_sim checkout>/examples`. In the fw_sim window run **fw sim: Set the robots root…** and pick that folder. The world mounts it read-only at `/robots`; fw mounts the same folder too (11.2).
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
| `wheels` | actuator | `sensor_msgs/msg/JointState` | the four wheels' speed commands (rad/s), held until the next; used in step 12 |
| `base` | actuator | `geometry_msgs/msg/Twist` | the body's velocity directly, not used here |
| `truth/base_link` | ground truth | `nav_msgs/msg/Odometry` | the body's true pose, only the world has it |

`robot.yaml` also has a `hardware:` section, the hardware parameters the rover's author wrote, in names and units of their choosing:

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m,     doc: "between the wheels' contact points" }
  max_wheel:    { value: 30,   unit: rad/s, doc: "the motors' top speed" }
```

This step does not use them; step 12's control loop takes the wheel radius, the track and the top speed from here.

**Both sides on one ROS domain.** fw_sim's `fwSim.rosDomainId`, left empty, takes the host's `ROS_DOMAIN_ID` (0 when there is none); the project's dev container is 0 as well, so with neither set they find each other. For another domain (another ROS program on the same network, say), set `fwSim.rosDomainId` in fw_sim, and in the project add `"containerEnv": { "ROS_DOMAIN_ID": "77" }` to `.devcontainer/devcontainer.json`, then Rebuild Container. The project's container runs with `--network=host` (`fw new` writes it), so nothing else is needed when the world is on the same computer.

Check: in the project's terminal, `fw sim world` (no graph) lists the world, its rover and the rate of `/clock`:

```text
world 'fw_sim': proto 1, realtime, ROS humble, epoch 0 (…)
  r1 (rover): imu, joints, odom, gps, lidar, front, wheels, base, truth/base_link
/clock: … per second, 1.00 x real time
```

When it finds no world, it is nearly always a different `ROS_DOMAIN_ID` or RMW on the two sides, or a world not yet *running*.

## 11.2 Mounting the robots root

fw reads the rover's `robot.yaml` to know what it has, so the project's container mounts the same robots root.

Every graph's canvas has a **robot node**. With no robot yet it says *no robot yet*, with **Add robot…** and **robots root: not set** below.

1. Click **robots root: not set** (or **fw: Set robots root…** in the command palette) and give the folder **on the host**: 11.1's `<the fw_sim checkout>/examples`. It may start with `~`.
2. The editor runs `fw robots root <host folder>`: it writes a read-only mount (`source=<host folder>,target=/robots`) into `.devcontainer/devcontainer.json` and offers Rebuild Container. Take it.
3. After the rebuild the container has `/robots/rover/robot.yaml`, and the button reads **robots root: <host folder>**.

On the command line: `fw robots root ~/code/fw_sim/examples`, then **Dev Containers: Rebuild Container**.

The robots root has no default: fw cannot know where your robot repositories are. When the graph's robot is under `/robots` and the container does not mount it, the robot node says **not mounted** with **Set robots root…**, the editor warns once, and `fw check` gives an error.

## 11.3 Adding the robot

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

## 11.4 Switching to Sim

Beside **Run** on the canvas toolbar is **Real | Sim** (the tab's title bar has the same switch at the top right); the lit one is the current target. Click **Sim**:

- The Run button reads **Run · sim**, which is `fw launch --target sim`.
- Besides the hardware, the robot node lists the rover's sensors (`imu`, `joints`, `odom`, `gps`, `lidar`, `front`, the truth `base_link`) and actuators (`wheels`, `base`).
- With a world running, the top of the robot node shows the world's name, its mode, the rate of `/clock`, and whether this graph can run in it (`drives r1`, or why not). It asks `fw sim world` every 15 seconds; **Look again** asks now.
- Each block's type row gets a small switch reading **real+sim** (11.6).

Nothing is bound yet, so `fw check` gives warnings for the sim target, each starting `sim target:`: `imu`, `wheel`, `gps` and `lidar` are drivers, and without `sim:` that is a **warning**: a driver may read a file or the network, not necessarily hardware, so fw only says so. Here they are fake sensors, though, and run in the world they would feed the EKF a made-up track that has nothing to do with what the rover does, so bind them all. (A device without `sim:` is an error; step 12 meets one.)

## 11.5 Binding the sensors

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

**GPS.** `gps_fake` and the rover's `gps` both give a WGS84 `NavSatFix`, so `gps` is bound like the other sensors, and step 4's `GpsLocal` turns it into the metres the EKF reads. `GpsLocal`'s origin is the mean of the first fixes, found again each time the box starts, so in the world the EKF's origin is where the rover started, and nothing needs to know the world's `geo_origin`.
## 11.6 Which blocks under which target

In a graph with `sim:`, each block's type row has a switch: **real+sim**, **real** or **sim**. A click goes to the next and writes the block's `targets:`.

Every block of this example stays **real+sim**: present under both targets, so no line downstream changes; under sim the bound resource takes the block's place. Switched to **real** (`targets: [real]`), `imu` and its lines would be gone under sim, and the EKF would get no IMU. A block not in the current target is drawn faint with a dashed frame.

**A block only in the world.** For data only the world has, such as the rover's true pose, drag the robot node's `base_link` (truth) onto empty canvas, or use **New block… → from the world (sim only)**. It is a `targets: [sim]` block with no kind; its ports are its bindings:

```yaml
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
```

Its switch always reads **sim** and cannot be clicked: it has no code to run on a robot. The example has no such block; to compare the EKF with the truth, add one, record `truth.pose` under `taps:`, and lay it over `ekf.pose` in the fw viewer afterwards ([step 10](10-replay.md)).

## 11.7 What the graph gained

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
```

With one rover in the world fw finds it alone, and no instance is written. With several robots of one kind, the robot node's **instance** list picks the one this graph drives, written as `robots: rover: { …, instance: r1 }`; `fw launch --instance r2` overrides it at launch. The example's graph has `instance: r1` in its `robots:` entry.

Both targets can now be checked with no world: `/robots/rover/robot.yaml` tells fw what the rover has.

```bash
fw check graphs/nav.graph.yaml                  # real, and sim
fw check graphs/nav.graph.yaml --target sim     # sim only
```

It reports `ok (4 box(es), 20 block(s))`, with only the `ON_EOS` warning there since step 7.

## 11.8 Running in the world

With the world running (11.1) and the editor under **Sim**, the robot node says `drives r1`, and the dot by each bound resource is filled (the world publishes or subscribes its topic). In a terminal:

```bash
fw sim world graphs/nav.graph.yaml
```

starts nothing; it lists the world, `/clock`, whether this graph can run in it (`graphs/nav.graph.yaml can run in it, driving r1`), and whether the world serves each bound topic.

Click **Run · sim** (on the command line `fw launch graphs/nav.graph.yaml --target sim`). Each box in turn:

1. waits up to 10 seconds for the world; with another protocol version, ROS version or mode than the graph's it does not start;
2. decides which rover it drives (here the only one, `r1`), checks that every bound resource is there, and compares the hardware the world sends with `/robots/rover/robot.yaml` entry by entry, refusing to start when they differ;
3. runs in the rover's namespace on the world's clock (`use_sim_time`). The bridges' topics are relative to that namespace (`/r1/imu`, `/r1/gps`); the graph's other topics are as written (`/nav/pose`, `/nav/cmd_vel`).

Once all four boxes are `active`:

- Click `ekf`: the IMU, wheel and GPS update counts all go up. `/nav/pose` starts from the mean of the rover's first GPS fixes, so it is off the world's frame by the rover's starting position, with the noise of those fixes as the error.
- The rover stays where it is: the mission publishes `/nav/cmd_vel` as before, but no block turns it into wheel speeds yet, so `/nav/pose` only wanders near the start with the GPS noise. `ros2 topic echo /r1/truth/base_link --field pose.pose.position` shows the rover's true position unchanged.
- The lidar's clouds go into `deskew`, `match` and `paint` as before. fw_sim's default scene is empty, so the map has next to nothing on it; to place obstacles, see `add_box` in fw_sim's guide.

Click **Stop**: each box says bye to the world.

## 11.9 When the world starts over

Click ↺ **Reset** in fw_sim's World title bar: the rover goes back to its start, at rest, and the world's time starts again from 0. The graph is not restarted; each box in turn:

1. stops, as a deactivate does, and what has arrived is handled;
2. tells the world it is ready. The world waits for every box before it resets the scene and the clock;
3. activates again when the world says start.

The terminal shows:

```text
[fw:sense] the simulated world starts over (epoch 1): stopping
[fw:sense] the simulated world started again (epoch 1)
```

A block is the same object before and after a reset (deactivated and activated again, not rebuilt), so its members are kept. Every stateful block of the example resets in `ON_ACTIVATE`: `GpsLocal` finds its origin again, `Ekf` starts over from the new origin with the first IMU message's heading, and `Keyframer` and `Battery` likewise. A block of your own with state that should start over with the world resets it in `ON_ACTIVATE` too, or after a reset it goes on from its old state. World data from before the reset that arrives after it is dropped (counted `old_epoch`).

## 11.10 Lockstep (optional)

So far it was realtime: the world runs at its own pace, and how much the graph does within a step depends on how fast the computer is, so each run differs a little. In lockstep the world and the graph take turns: the world steps only when every box has handled the step, and a scene gives the same result every time.

1. With the editor on **Sim**, choose `lockstep` in the robot node's **mode**. The graph file gets a new line right after the `robots:` entry:

   ```yaml
   sim: { mode: lockstep }
   ```

   The world runs in the mode of the graph that connects: when the boxes connect, it switches to lockstep and starts over from step 0 (as at a reset). When the world is open and running realtime, the robot node says so below the mode first. While another, realtime, launch is connected to the world, the boxes do not start.
2. Beside the mode is now **step timeout: 2s**: when the world drops a message, a box waits this long in each step, then goes on without it and warns, and that run is no longer deterministic. Click it to change it, to `500ms` for example; empty is the default, 2s. The line becomes `sim: { mode: lockstep, step_timeout: 500ms }`.
3. `fw check` now gives some boxes a note: with several workers handling one step's data in parallel, a block reading `latest` inputs may see them in another order. What must reproduce bit for bit gets `workers: 1` on its box (step 12's group is another way). The `sense` box is `workers: 1` already.

To go back to realtime, choose `realtime` in the mode: `mode` goes from the graph file. A `step_timeout` you wrote stays, for the next time you choose lockstep; without one, the whole `sim:` line goes.

Once the lockstep boxes have ended, the world stays in lockstep at that step, so `fw sim world` seeing a still `/clock` is as it should be; when a realtime graph connects next, the world switches back to realtime.

## Troubleshooting

| what you see | why, and what to do |
|---|---|
| `fw sim world` finds no world | another `ROS_DOMAIN_ID` or RMW on the two sides, or the world not yet *running* |
| the robot node says **not mounted** | the container does not mount the robots root: **Set robots root…**, then Rebuild Container (11.2) |
| no `rover` in the `Add robot…` list | the robots root is a level off: `rover/robot.yaml` must be right under it, its folder named as its `name:` |
| a binding line is refused | the types differ. The hint says what each side is |
| `the world has several rover: r1, r2` | the world has more than one: pick one in the robot node's **instance**, or `fw launch --instance` |
| a box will not start: the hardware differs | the world's `hardware` is not `/robots/rover/robot.yaml`'s: the two sides mount different rovers, or robot.yaml changed and the world was not Reloaded |
| it stops 5 seconds after starting: `/clock` still | the world is paused: resume it in fw_sim |

## Check

- `fw check graphs/nav.graph.yaml` reports `ok`, with no error under either target.
- Switch the editor between Real and Sim: under Real the robot node has the hardware only; under Sim it lists the rover's sensors and actuators, and the four drivers are joined to them by green dashed lines.
- With the world running, **Run · sim**: four boxes `active`, `ekf`'s update counts going up, `/nav/pose` published.
- Reset in fw_sim: the boxes stop and start again by themselves.
- Back to **Real**, **Run · real**: the fake sensors run it as in step 10.

## What next

The sensors come from the world now, but the rover does not move. [The next step](12-control-loop.md) turns the mission's velocity command into wheel speeds: a control loop at a fixed rate, blocks that move hardware, and the wheel radius and the like taken straight from the rover's `robot.yaml`.

## Further reading

- [Simulation](../concepts/sim.md): the complete rules of bindings, bridges, hardware, resets and lockstep
- [The simulator protocol](../reference/sim-protocol.md): `robot.yaml`'s format, and the messages between the world and fw

---

Previous: [10. Recording and replay](10-replay.md)　Next: [12. Control loop](12-control-loop.md)
