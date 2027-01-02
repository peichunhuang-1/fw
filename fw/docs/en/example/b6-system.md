[fw documentation](../README.md) › [Example](README.md) › B6. Putting the system together

# B6. Putting the system together

This chapter joins the two tracks: the two-wheeled robot's controller takes ORB-SLAM3's pose as its feedback. ORB-SLAM3 is not copied in; it is placed in the robot's graph as **a sub-graph of an installed package**: `orb_slam3_fw` was packaged as a `.deb` in A6, and here it is only referred to.

This chapter uses these things for the first time:

- **`pkg://` sub-graphs**: placing a sub-graph another package installs
- **`systems/`**: where graphs that combine several packages go; they are not installed with the project
- **Blocks that exist only in the world, connected to fw's native types**

B5 must be done first, and `orb_slam3_fw` must be installed (A6's `.deb`, or built in the same workspace and then `source install/setup.bash`). `fw packages` should list it:

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…)
```

The version is the one in your `orb_slam3_fw`'s `package.xml`: `v0.0.1` as `fw new` wrote it in A1; the example's `.deb` says `v0.2.0`.

Actually driving to a goal in Isaac Sim needs a machine that runs Isaac Sim (an NVIDIA GPU). The test world's images are synthetic patterns that ORB cannot track: in the test world this chapter only gets as far as `fw check`.

## B6.1 Why systems/

The root graphs in `graphs/` are installed at build time, and a launch file is generated for each (`ros2 launch diffbot_fw diffbot.launch.py`). Generating it reads the graph, and the graph's `pkg://orb_slam3_fw/...` must be found; so if this graph were in `graphs/`, `orb_slam3_fw` would become a dependency for **building** `diffbot_fw`: whoever has not installed ORB-SLAM3 could not build the two-wheeled robot's control.

Graphs that combine several packages therefore go in `systems/`: they are not installed, no launch file is generated for them at build time, and they run from the source only, with `fw launch systems/<name>.graph.yaml` or the editor's Run. A project made by `fw new` already has this folder ([Project layout](../concepts/project.md#project-structure)).

`orb_slam3_fw` is therefore not a dependency of `diffbot_fw`, and `package.xml` does not name it. Were this graph put in `graphs/`, `fw check` would warn that `package.xml` does not name `orb_slam3_fw` (`package_depend`), and `fw pack` would refuse to pack, since the installed graph would use it ([A .deb's dependencies](../concepts/versioning.md#a-debs-dependencies)).

## B6.2 The graph

Copy `graphs/diffbot.graph.yaml` to `systems/diffbot_slam.graph.yaml` (in the Explorer: **Copy** on `graphs/diffbot.graph.yaml`, **Paste** on `systems`, which keeps the name `diffbot.graph.yaml`, then **Rename...** the copy), open it on the canvas, and switch to **Sim**. The canvas places the nodes afresh and keeps their places in `systems/diffbot_slam.graph.layout.json` ([Project layout](../concepts/project.md#project-structure)).

1. **Paths.** The graph moved from `graphs/` to `systems/`, so two relative paths need a look: `robots:`'s `path: ../robots/diffbot` is relative to the graph file's folder, which is one level down in both places, so it stays; a sub-graph's `subgraph: subgraphs/controller.subgraph.yaml` is always relative to the project's `graphs/`, so it stays too.
2. **ORB-SLAM3.** Press **New box** and name it `slam` (the new box appears below the others; **Fit View** shows it). Double-click `workers` in the header of `slam` and enter `6` (feature extraction, tracking and local mapping run at once): this writes `workers: 6`, and once the box has blocks its header shows its threads. The palette on the left of the canvas lists the blocks and sub-graphs of each installed package in a group named after the package: in the group `orb_slam3_fw`, drag `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` into `slam` and name it `slam`. The instance is written:

   ```yaml
   slam: { subgraph: pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml }
   ```

   The node lists its ports: the inputs `left`, `right` (`fw/Image`), `imu` and `calib`, and the outputs `pose`, `map_to_odom` and `status` (after the `config` pin every instance has, used in B6.3).

   ![The palette's group orb_slam3_fw with the pkg:// sub-graph; the instance slam in the box slam, and in the text with workers: 6](../../img/b6-pkg-subgraph.png)
3. **Sensors.** Drag the robot node's `imu` to an empty spot in the box `slam` to create a block that exists only in the world. It first asks the name of the block's output (keep `imu`), and then you name the block `imu` (it starts as `imu_1`).

   ![Dropping the robot node's imu: the prompt for the block's output name](../../img/b6-imu-output.png)

   The stereo camera needs one block with four outputs (the two eyes' images and `camera_info`s). Drag the robot node's `cam_left` to an empty spot in `slam`, answer `left` for the output's name, and name the block `cameras`. Then drag `cam_right`, `cam_left/camera_info` and `cam_right/camera_info` onto `cameras` itself and name these outputs `right`, `left_info` and `right_info` (or choose them in **Add an output…** under **Sim binding** in its details). The block is written:

   ```yaml
         cameras: { sim: { left: cam_left, right: cam_right, left_info: cam_left/camera_info,
                           right_info: cam_right/camera_info }, targets: [sim] }
   ```

4. **The cameras' calibration.** The sub-graph's `calib` is the calibration of the stereo pair and the IMU (`calib/StereoImuRig`). `orb_slam3_fw`'s `StereoRig` makes it from the two `camera_info`s and a parameter file (the extrinsics between the eyes and from the camera to the IMU, and the IMU's noise). From the palette's group `orb_slam3_fw`, drag `StereoRig` into `slam` and name it `rig`.
5. Connect: `cameras.left` → `slam.left`, `cameras.right` → `slam.right`, `imu.imu` → `slam.imu`, `cameras.left_info` → `rig.left_info`, `cameras.right_info` → `rig.right_info`, `rig.calib` → `slam.calib`; and `config://stereo_rig.yaml` to `rig.params` (right-click the port → **Connect a URI...**; the file is written in B6.3).
6. **Feedback.** Delete `odom.pose` → `controller.pose` and connect `slam.pose` → `controller.pose` instead. The odometry still publishes `/odom`; its `odom → base_link` no longer goes to `/tf` (delete `tf` and `odom.tf` → `tf.base`), so that two sources do not compete for the same frame.
7. Click `slam`, and in its details, under **Startup taps (saved in graph file)**, tick **record** for `pose`, to compare it later with `odom.pose` and `truth.pose`. This writes the tap `slam.pose` and `tap_record: true` on the box `slam`, which recording needs. Without `tap_record`, `fw check` says `tap: output 'slam.pose': recording needs tap_record: true, and box 'slam' does not set it`.

The port types of `cameras` and `imu`: a block that exists only in the world takes the world's message types by default (`sensor_msgs/msg/Image`), but every input they feed here wants fw's native type `fw::Image`, whose `.msg` form is exactly `sensor_msgs/msg/Image`; so the ports take `fw::Image` and connect directly ([Simulation](../concepts/sim.md#binding-blocks-to-the-world)). On a real robot these would be the camera's and the IMU's drivers, bound the same way.

## B6.3 Parameters

An installed sub-graph reads **its own package's** files: the four files `orb_slam3_fw`'s sub-graph reads, such as `config://orb_extractor.yaml`, and the vocabulary `orb_vocabulary://ORBvoc.bin` are the ones installed with `orb_slam3_fw` in `share/orb_slam3_fw/`; `diffbot_fw` does not provide them ([Graph file: URIs in a sub-graph](../reference/graph-file.md)).

These defaults are read-only. To change their values for this robot, right-click `slam`'s `config` pin (the first pin on the node, in italics) and choose **Create or Open Config Overrides…**: the editor writes `config/slam.yaml`, listing every config file the sub-graph reads with its defaults (all commented out), and connects `config://slam.yaml -> slam.config`. Uncomment and change the values you want to change; the values left out keep their defaults. This robot needs two, for the run in Isaac Sim: `nfeatures` (with the installed 500 per eye, tracking never gets the more than 500 keypoints it needs to start) and `init_min_accel` (ORB-SLAM3 starts its map only once the body moves, and here the controller waits for the SLAM's pose before it moves):

```yaml
orb_extractor.yaml:
  nfeatures: 1200
orb_tracking.yaml:
  init_min_accel: 0.0
```

While running, you can also try a value with `fw params set slam:'config://orb_extractor.yaml#/nfeatures' 1000`, and `fw params commit` writes it to `config/slam.yaml` ([Parameters](../concepts/params.md#adjusting-parameters-while-running)). The overrides file's format is in [Graph file: an instance's config pin](../reference/graph-file.md).

`StereoRig`'s parameter file `config/stereo_rig.yaml`, which B6.2 step 5 connected to `rig.params`, holds this robot's extrinsics and IMU noise. Write it in the project's `config/` (in the Explorer, **New File...** on `config`):

**`config/stereo_rig.yaml`**

```yaml
# The diffbot's stereo pair and IMU for ORB-SLAM3 (orb_slam3_fw's stereo_rig block): where each sits on base_link
# (robots/diffbot/urdf/diffbot.urdf), and the IMU's noise. Camera frames look along z (x right, y down): from
# base_link (x forward, z up) that is roll -90, yaw -90.
body_frame: base_link
imu_frame: imu_link
left_x: 0.18
left_y: 0.055
left_z: 0.15
left_roll: -90.0
left_yaw: -90.0
right_x: 0.18
right_y: -0.055
right_z: 0.15
right_roll: -90.0
right_yaw: -90.0
imu_z: 0.13
```

Connected but missing, the file stops `fw check`: `error: …/config/stereo_rig.yaml: cannot be read`. Not connected, `rig.params` gives no word at all: every field of `StereoRig`'s parameters has a default, so the block runs on them, with both eyes and the IMU at `base_link` and no baseline. Check that the edge is there.

## B6.4 Check

```bash
fw check systems/diffbot_slam.graph.yaml --target sim
```

```text
note: lockstep: box 'slam' reads latest inputs … outside a group with several workers, so within a step it may read the value before or after it is written, and two runs can differ; …
systems/diffbot_slam.graph.yaml: ok (4 box(es), 22 block(s))
```

The note is expected. The graph keeps B3's `sim: { mode: lockstep }`, and `slam` runs its blocks at once on 6 workers, so two lockstep runs of ORB-SLAM3 need not be the same to the bit; B3's `drive` kept `workers: 1` for that, which would make the SLAM too slow here. The wheel loop is a group, and stays repeatable.

22 blocks: B5's 12, without `tf`, plus `cameras`, `imu`, `rig` and the 8 that `slam` expands into. This graph is for simulation only: with `--target real` there are no `cameras` and `imu`, and `fw check` reports that `slam__orb_extractor`'s `sync` inputs `left` and `right` are not connected.

The `subgraphs` of `fw check --json` lists two instances: `controller` (this project's sub-graph) and `slam` (`pkg://orb_slam3_fw/...`). The finished graph is the same as the example's [`systems/diffbot_slam.graph.yaml`](../../../examples/diffbot_fw/systems/diffbot_slam.graph.yaml).

In Isaac Sim: place `diffbot` (shared robots root `~/.local/share/fw/assets/robots`, see [Simulation](../concepts/sim.md#the-robot-and-the-world)), **Run · sim**, and send a goal:

```bash
ros2 topic pub --once /goal_pose geometry_msgs/msg/PoseStamped \
    "{header: {frame_id: odom}, pose: {position: {x: 1.0}, orientation: {w: 1.0}}}"
```

Once ORB-SLAM3 has initialized (at the first stereo frame), `slam.pose` starts coming, and the controller drives to the goal with it as feedback. The goal's frame is ORB-SLAM3's `odom`: like the wheel odometry's, its origin is where the robot started. Comparing the recorded `slam.pose`, `odom.pose` and `truth.pose` shows the wheel odometry's drift and the SLAM's correction.

> **Not verified** This section has not been run in Isaac Sim; `fw check` passes in a `fw-humble:0.3.0` container with the two projects built together.

## Further reading

- [Graph file](../reference/graph-file.md): `pkg://` sub-graphs, trees in an installed package's sub-graph
- [Project layout and building](../concepts/project.md): `systems/`
- [Versions and ABI](../concepts/versioning.md): the states in `fw packages`, a `.deb`'s version pin

---

Previous: [B5. The controller's slot](b5-controller-slot.md)　Back to: [Example](README.md)
