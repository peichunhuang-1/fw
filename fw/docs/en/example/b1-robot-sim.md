[fw documentation](../README.md) › [Example](README.md) › B1. The robot and the test world

# B1. The robot and the test world

Track B builds `diffbot_fw` from an empty folder: the control of a two-wheeled differential-drive robot, from the motors' torque all the way to reaching a goal. After this chapter the project has the robot's description and a graph that runs in the test world and reads the robot's true position.

This chapter uses these things for the first time:

- **robot.yaml**: the robot's description, listing its sensors, actuators and hardware parameters. It belongs to the robot, not to the algorithms; the simulated world and fw read the same description
- **robots:**: which robot a graph runs on
- **sim target**: the same graph runs in a simulated world. Only the blocks that touch hardware are replaced by bridges to the world; every other block is the same code
- **the test world `fw_sim_mock`**: installed with fw, needs no simulator, produces the sensors and actuators from `robot.yaml`, and has simple models of a motor and a differential base

## B1.1 Creating the project

In VS Code on your machine, run `fw: New project` from the command palette, enter the name `diffbot_fw`, then press **Reopen in Container** ([A0](a0-start.md#a03-the-two-example-projects)). Without the UI:

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work fw-humble:0.1.0 fw new diffbot_fw
code diffbot_fw
```

The folder `fw new` creates is described in [Project layout](../concepts/project.md#project-structure). The two example graphs are not used later; delete them now:

```bash
rm -r graphs/example*.graph.yaml
```

The three example blocks (`drivers/example_count`, `drivers/example_pulse`, `algorithms/example`) are deleted in B2, after the first block of our own is written: with no `.cpp` in the project at all, `fw_add_blocks()` stops the build with `no sources under drivers/, algorithms/, ...`.

## B1.2 Describing the robot

The robot's description goes into the project's `robots/diffbot/`; the folder's name is the robot's name. A real robot usually has a repository of its own, shared by several projects; in this example only one project uses it, so it lives in the project.

**`robots/diffbot/robot.yaml`**

```yaml
# diffbot: two driven wheels (left, right) and a caster. The robot's description, shared by the simulated world and
# by fw (robots: in a graph). Its folder is named as its name: under a robots root it is /robots/diffbot.
fw_robot: 1
name: diffbot
model: urdf/diffbot.urdf
sensors:
  encoders:  { kind: joint_state, joints: [left, right] }            # every physics step: the wheels' encoders
  imu:       { kind: imu,    frame: imu_link,       rate: 200 }
  cam_left:  { kind: camera, frame: cam_left_link,  rate: 20, width: 752, height: 480 }
  cam_right: { kind: camera, frame: cam_right_link, rate: 20, width: 752, height: 480 }
actuators:
  motors: { kind: joint_effort, joints: [left, right] }              # the motors' torques
truth: [base_link]
hardware:
  wheel_radius: { value: 50,  unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.3, unit: m,     doc: "between the wheels' contact points" }
  max_speed:    { value: 20,  unit: rad/s, doc: "the top speed a wheel is commanded" }
  max_torque:   { value: 1.5, unit: N*m,   doc: "the most torque a motor gives, at the wheel" }
  encoder_cpr:  { value: 4096, unit: 1,    doc: "encoder counts per wheel turn" }
```

| Section | Contents |
|---|---|
| `sensors` | What the world sends: the two wheels' encoders (`joint_state`, one message per physics step), the IMU, a stereo camera (for ORB-SLAM3 in B6) |
| `actuators` | The commands the world takes: the two motors' torques (`joint_effort`) |
| `truth` | Ground truth only the world knows, here the pose of the body `base_link`; for tests and evaluation |
| `hardware` | Hardware parameters, named and in units chosen by the robot's author. From B2 on, blocks get them through `robot://diffbot/hardware`, not from the project's parameter files |

`model` points at the robot's URDF, from which a simulator builds the robot; fw does not read it. Copy it from the example. `<fw>` is your clone of the fw repo from [A0.3](a0-start.md#a03-the-two-example-projects) (with its submodules). The project's container does not see that folder, so run this in a terminal on your machine, in the project folder; the container sees the project folder, so the file is there at once:

```bash
mkdir -p robots/diffbot/urdf
cp <fw>/examples/diffbot_fw/robots/diffbot/urdf/diffbot.urdf robots/diffbot/urdf/
```

The full format of `robot.yaml` is in [Simulation](../concepts/sim.md#the-robot-and-the-world).

## B1.3 Starting the test world

`fw_sim_mock` is the test world that comes with fw: it reads `robot.yaml`, sends data for every sensor, takes the commands of every actuator, and follows the same protocol as Isaac Sim ([Simulator protocol](../reference/sim-protocol.md)), so fw cannot tell the two apart. In the project's terminal, open another tab and run:

```bash
fw_sim_mock --robot robots/diffbot/robot.yaml:r1 \
    --motor 0.01,0.02,0.05,1.5 --encoder-cpr 4096 --diff-drive 0.05,0.3
```

| Option | Meaning |
|---|---|
| `--robot <robot.yaml>:r1` | Places one robot, instance name `r1`; its topics are under `/r1/` |
| `--motor J,B,FC,TMAX` | Motor model: inertia (kg·m²), viscous damping (N·m·s/rad), Coulomb friction (N·m), torque limit (N·m). Without it, `joint_effort` commands do not turn the wheels |
| `--encoder-cpr 4096` | Encoder counts per turn: angles in units of 2π/4096 |
| `--diff-drive 0.05,0.3` | Differential base: wheel radius 0.05 m, track 0.3 m. The wheels' rotation drives the body, and `truth/base_link` moves with it |

All the options are described in the `fw_sim_mock` section of [Simulation](../concepts/sim.md). In another terminal, check that the world is up:

```bash
fw sim world
```

```text
world 'mock': proto 1, realtime, ROS humble, epoch 0 (ROS_DOMAIN_ID 0 (not set), RMW the default)
  r1 (diffbot): encoders, imu, cam_left, cam_right, motors, truth/base_link
/clock: … per second, … x real time
```

The test world also sends the two cameras' images (flat grey), which slows it down; B1–B5 do not need the cameras, and a `/clock` rate below 1.00× does not change the results.

## B1.4 The first graph

Run `fw: New empty graph` from the command palette and name it `drive`: it writes `graphs/drive.graph.yaml`, with one empty box `main`, and opens it on the canvas. Press **Build** on the canvas toolbar once (or `colcon build` in a terminal): the canvas runs fw from the project's `install/setup.bash`, and until the first build the robot node cannot list the robot's resources (it says `install/setup.bash does not exist`; after the build, press its **Refresh**). The robot node at the top of the canvas says *no robot yet*:

1. Press **Add robot…**, choose **A robot.yaml…**, and pick `robots/diffbot/robot.yaml`. The graph file gets `robots:`, with the path relative to the graph file's folder:

   ```yaml
   robots:
     diffbot: { kind: diffbot, path: ../robots/diffbot }
   ```

   `diffbot` is the name the graph gives this robot (`robot://diffbot/...` uses it); `kind` is the `name:` of `robot.yaml`.
2. Switch **Real | Sim** on the toolbar to **Sim**. The robot node lists `diffbot`'s sensors, actuators and hardware. Until a block is bound to the world (step 3), the top of the node says the graph `has no sim target`; after that, with the world up, it shows `world mock · realtime` and `drives r1`.
3. Double-click the box's name `main` and rename it `drive`. Drag from the small dot at the left end of the robot node's `truth/base_link` row (dragging the row itself moves the node) to an empty spot in the box: this creates a block that **exists only in the world** (`targets: [sim]`), whose output is bound to the world's `truth/base_link`. The editor names the block and its output after the resource, `base_link`, and asks for the block's name at once: type `truth`. The later chapters call the output `pose`: press **Open the graph as text** (top right), change `{ base_link: truth/base_link }` to `{ pose: truth/base_link }`, save, and go back to the canvas.
4. Select `truth`, and in the **Taps** column of the details panel tick **publish** for the output `pose`: every run then publishes it on `/fw/tap/drive/truth/pose`. The details panel also says `No handlers known`: such a block has no code, so it has no handlers; that is expected.

The graph file:

**`graphs/drive.graph.yaml`**

```yaml
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
boxes:
  drive:
    blocks:
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
taps:
  - { output: truth.pose, publish: true }
```

A block that exists only in the world has no kind (`algorithm:`, `driver:` …): it has no code, its ports are its bindings, and their types are the world's message types, here `nav_msgs/msg/Odometry`. On the real target the block and its connections are removed, so on the robot this graph does nothing.

## B1.5 Running in the world

The project was built in B1.4 (**Build**, or `colcon build && source install/setup.bash`); press **Run · sim**, which is the same as:

```bash
fw launch graphs/drive.graph.yaml --target sim
```

In another terminal, look at the tap:

```bash
ros2 topic echo --once /fw/tap/drive/truth/pose --field pose.pose.position
```

```text
x: 0.0
y: 0.0
z: 0.0
```

The robot stays at the origin: no block sends the motors any torque yet. B2 reads the encoders; B3 makes the wheels turn.

## Check

- `fw check graphs/drive.graph.yaml --target sim` prints `ok (1 box(es), 1 block(s))`.
- `fw sim world` lists `r1 (diffbot)` and its six resources.
- While it runs, `/fw/tap/drive/truth/pose` has data.

## Further reading

- [Simulation](../concepts/sim.md): the robot and the world, bindings, bridges, time
- [Recording, playback and replay](../concepts/recording.md#tap): taps

---

Previous: [A0. Environment and data](a0-start.md)　Next: [B2. Motors and encoders](b2-motors.md)
