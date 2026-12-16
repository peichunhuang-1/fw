[fw documentation](../README.md) › [Example](README.md) › A6. Sub-graph and packaging

# A6. Sub-graph and packaging

Up to A5 the SLAM is part of the `my_slam` graph and runs only in this project. This chapter extracts the whole SLAM after the driver into a **sub-graph**: two images, the IMU and the calibration in, the pose out. Another project (B6's robot, for example) that installs this package refers to it with `pkg://` and places it in its own graph like a block, without knowing that inside are eight blocks (two of them behavior trees) and four resources.

This chapter uses these things for the first time:

- **Sub-graphs**: the interface (`ports:`), private resources, how an instance expands
- **Extract to Subgraph**: turning the blocks selected on the canvas into a sub-graph
- **`fw pack`** and **`fw packages`**: packaging as a `.deb`, listing the installed packages

## A6.1 Extracting the sub-graph

Open `my_slam_job.graph.yaml`. On the canvas select the eight blocks other than `euroc_mcap_driver` (resources and URIs in the selection make no difference), right-click → **Extract to Subgraph…**. Answer `my_stereo_inertial_slam` for the name, and `ORB-SLAM3 stereo-inertial; stereo images, IMU and calibration in, the body's pose out` for the description.

The editor writes `graphs/subgraphs/my_stereo_inertial_slam.subgraph.yaml` and replaces the eight blocks on the graph with one instance. Each connection that crosses the selection's border becomes a port of the sub-graph:

| The connection | Becomes |
|---|---|
| `euroc_mcap_driver.left`, `.right`, `.imu`, `.calib` into the SLAM | Input ports. `calib` goes to three blocks and becomes three ports |
| `config://…`, `orb_vocabulary://…` into the SLAM | Input ports; the parent graph connects the URIs to the instance |
| The box's resources `gpu`, `atlas`, `tracker`, `local_mapper` | Resource ports; the resources themselves stay in the parent graph's box |

The connections inside the selection move into the sub-graph. The taps on the extracted blocks (the two trees' trace taps too) are deleted with them: `tracking.pose` went only to a tap, and no connection leaves the selection from it, so the sub-graph has no outputs yet.

That is the mechanical result. As an interface for others to use, change four things:

1. **Make the resources the sub-graph's own**. Move the four resources' declarations from the parent graph into the sub-graph's `resources:`, and delete `ports.resources` and the matching connections in the parent graph. The map is this SLAM's own state: with two instances (one SLAM per camera, say), each instance should have its own `atlas` rather than share one.
2. **Move the parameter files and the vocabulary into the sub-graph**. Delete these input ports and write the `config://…` and `orb_vocabulary://…` connections inside the sub-graph. Placed in this project, a `config://` in the sub-graph reads the project's `config/`; placed by another project that installed this package, it reads the `config/` installed with the package (the read-only defaults; the placing project changes their values with an overrides file on the instance's `config` pin), and the vocabulary is installed with it by an `install()` in `CMakeLists.txt` ([Graph file: URIs in a sub-graph](../reference/graph-file.md)). Users do not wire each one.
3. **Merge the three `calib` ports into one**: `calib: { to: [orb_matcher.calib, imu_preintegration.calib, tracking.calib] }`.
4. **Add the outputs**: `pose`, `map_to_odom`, and each frame's tracking state `status`.

The finished sub-graph file (the comment at the top describes the interface, for the people who use the sub-graph):

**`graphs/subgraphs/my_stereo_inertial_slam.subgraph.yaml`**

```yaml
# ORB-SLAM3, stereo-inertial: from two images, the IMU and the rig's calibration to the body's pose. Everything after
# the sensors' driver, with the atlas and the trees' state as private resources of each instance.
#   inputs:  left, right  fw/Image (mono8 or rgb8), the stereo pair; one stamp per pair
#            imu          the IMU's samples
#            calib        calib/StereoImuRig: the cameras' models, the rig's extrinsics and the IMU's noise
#   outputs: pose         fw/PoseStamped: the body in the continuous odom frame (for control feedback)
#            map_to_odom  fw/TransformStamped: the map (the atlas's world) to odom, with each pose
#            status       tracking/Status: the tracking state of each frame (ok, lost, a new map, ...)
# A box that places it needs workers: 6 or so (the extractors, tracking and local mapping run at once).
version: 1
description: ORB-SLAM3 stereo-inertial; stereo images, IMU and calibration in, the body's pose out
resources:
  gpu:          { type: gpu/Device }
  atlas:        { type: map/Atlas, policy: versioned }
  tracker:      { type: tracking/Tracker }
  local_mapper: { type: local_mapping/LocalMapper }
blocks:
  orb_extractor:      { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
  orb_matcher:        { algorithm: OrbMatcher }
  imu_preintegration: { algorithm: ImuPreintegration, on_error: stop_box }
  tracking:           { tree: trees/tracking/tracking.tree.yaml }
  local_mapping:      { tree: trees/local_mapping/local_mapping.tree.yaml }
  ba_solver:          { algorithm: BaSolver }
  gba_solver:         { algorithm: GbaSolver }
  loop_closing:       { algorithm: LoopClosing }
edges:
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - config://orb_loop_closing.yaml -> loop_closing.params
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - orb_matcher.stereo -> imu_preintegration.frame
  - imu_preintegration.frame_imu -> tracking.frame
  - tracking.atlas_edits -> local_mapping.atlas_edits
  - tracking.mapper_cmd -> local_mapping.mapper_cmd
  - tracking.tracking -> local_mapping.tracking
  - local_mapping.mapper -> tracking.mapper
  - local_mapping.ba_problem -> ba_solver.problem
  - ba_solver.result -> local_mapping.ba_result
  - local_mapping.gba_problem -> gba_solver.problem
  - local_mapping.gba_continue -> gba_solver.continue
  - gba_solver.result -> local_mapping.gba_result
  - local_mapping.loop_keyframe -> loop_closing.keyframe
  - loop_closing.result -> local_mapping.loop_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas, loop_closing.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
ports:
  inputs:
    left:  { to: orb_extractor.left }
    right: { to: orb_extractor.right }
    imu:   { to: imu_preintegration.imu }
    calib: { to: [orb_matcher.calib, imu_preintegration.calib, tracking.calib] }
  outputs:
    pose:        { from: tracking.pose }
    map_to_odom: { from: tracking.map_to_odom }
    status:      { from: tracking.tracking }
```

Only the driver and one instance are left in the parent graph. Rename the instance to `slam`, and rewrite the taps on the instance's ports:

**`graphs/my_slam_job.graph.yaml`**

```yaml
version: 1
ros_distro: humble
mode: job
use_sim_time: true
boxes:
  main:
    workers: 6
    tap_record: true
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
      slam:              { subgraph: subgraphs/my_stereo_inertial_slam.subgraph.yaml }
edges:
  - config://euroc_eval.yaml -> euroc_mcap_driver.params
  - euroc_mcap_driver.left -> slam.left
  - euroc_mcap_driver.right -> slam.right
  - euroc_mcap_driver.imu -> slam.imu
  - euroc_mcap_driver.calib -> slam.calib
taps:
  - { output: slam.pose, record: true }
  - { output: slam.map_to_odom, record: true }
  - { output: euroc_mcap_driver.groundtruth, record: true }
```

When loaded, the sub-graph expands into an ordinary graph: the instance `slam`'s `tracking` becomes `slam__tracking` in the box. All checks, scheduling and running are the same as for A5's hand-written graph; the tap's topic becomes `/fw/tap/main/slam__tracking/pose`.

```bash
fw check graphs/my_slam_job.graph.yaml
fw launch graphs/my_slam_job.graph.yaml && python3 tools/ate.py
```

`fw check` still counts 9 blocks (the eight expanded ones plus the driver); `tools/ate.py` recognizes the tracking inside the instance, and the ATE is the same as A5's.

Apart from the instance's name and the comments, this sub-graph is the same as the project's `graphs/subgraphs/stereo_inertial_slam.subgraph.yaml`, and the parent graph the same as `graphs/slam_job.graph.yaml`. The following steps use the project's versions; the files starting with `my_` can be deleted.

The full rules of sub-graph files are in the sub-graph section of [Graph files](../reference/graph-file.md).

## A6.2 What the installed package holds

`colcon build` has already installed the sub-graph to `install/orb_slam3_fw/share/orb_slam3_fw/graphs/subgraphs/` and written it into the package's manifest:

```bash
fw packages
```

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…/install/orb_slam3_fw)
```

Other projects place it as `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` (B6). The palette on the left of the canvas lists an installed package's blocks and sub-graphs in a group named after the package; drag one into a box to place it. "fw Library" in the explorer lists them too, under Installed Packages.

**Probes: what whoever places it may want to record**. Someone who installs the package sees the sub-graph read-only, and does not know which of its 79 blocks matter. Offer them by name: open `stereo_inertial_slam.subgraph.yaml`, select a block, and in its details press **+ probe** on an output (or the trace of a behavior block), naming a new probe or choosing one; or select several blocks, right-click, **Make Probe from Selection…**, which takes all their outputs. With nothing selected, the details list the probes, to rename or remove one or take a tap out. They are written in the file's `probes:`:

```yaml
probes:
  tracking: [tracking.pose, tracking.tracking, tracking]   # the pose, the tracking state, the tracking tree's trace
  imu:      [imu_preintegration.frame_imu]
```

Whoever places it turns one on in the instance's details (**Probes**, record / publish), which writes `{ probe: slam/tracking, record: true }` in their graph's `taps:` ([Graph file: a sub-graph's probes](../reference/graph-file.md)). Opening the instance (double-click) shows the sub-graph read-only with what that instance runs, while the graph runs: each inner block's rates and health, and taps of any inner output, switched for the run or written in the placing graph's `taps:` as `slam/<block>.<port>`. Double-clicking a behavior block there (`tracking`) opens its installed tree in the tree editor, read-only and bound to `slam__tracking`, the block that runs it: which node is running, which failed, and each key's value. A key's tap is switched for the run, or under **in graph** written in the placing graph as `{ key: slam/tracking/<key>, record: true }`. A tree stuck in `initialize` shows here which condition keeps failing.

## A6.3 Packaging as a .deb

Building in the same workspace is how development goes. To hand the package to a machine without the source code (the robot itself, a colleague), package it as a `.deb`:

```bash
fw pack -o out/
```

```text
fw pack: configuring orb_slam3_fw (Release, prefix=/opt/ros/humble)...
fw pack: building orb_slam3_fw...
fw pack: staging install to /opt/ros/humble...
package: /…/out/ros-humble-orb-slam3-fw_0.0.1_arm64.deb
Depends: fw-humble (>= 0.2.0), fw-humble (<< 0.3~), libc6 (>= 2.35), …, ros-humble-mcap-vendor, …
```

In a container with 8 cores it takes about 10 minutes: a Release build of the whole project from scratch.

- `fw pack` builds from scratch in Release in a temporary folder (unrelated to the current `build/`), installs to `/opt/ros/humble`, and packages it as `ros-humble-orb-slam3-fw_<version>_<arch>.deb`. The version comes from `package.xml`. It runs as many compile jobs as there are CPU cores; when memory runs out and the compiler is killed (`Killed signal terminated program cc1plus`), lower it with `CMAKE_BUILD_PARALLEL_LEVEL=4 fw pack -o out/`.
- The contents are the blocks' libraries, the types' headers, the sub-graphs, the tree files, the root graphs with their launch files, the defaults in `config/`, and the types' documentation.
- While `package.xml`'s `maintainer` or `license` is still the template's `TODO`, `fw pack` refuses to package.
- The package depends on the **exact version** of the fw it was built with: on a machine with another fw version, `apt-get install` refuses at once, rather than installing and failing at load time ([Versions and the ABI](../concepts/versioning.md#a-debs-dependencies)).
- `package.xml`'s dependencies become apt package names through `rosdep` (`eigen` is `libeigen3-dev`). While rosdep has not been initialized, `fw pack` stops before building: run `sudo rosdep init` (once per machine) and `rosdep update` first.
- When a file under `graphs/` uses another installed package, through `pkg://` or a block type, and `package.xml` does not name it, `fw pack` stops before building ([.deb dependencies](../concepts/versioning.md#a-debs-dependencies)). This sub-graph uses only `orb_slam3_fw`'s own blocks.

Install it in another container (or machine):

```bash
sudo apt-get update      # a new container's apt package lists are empty
sudo apt-get install ./out/ros-humble-orb-slam3-fw_0.0.1_arm64.deb
source /opt/ros/humble/setup.bash
fw packages
```

```text
AMENT_PREFIX_PATH search order (2 prefixes, highest priority first):
  1. /opt/fw
  2. /opt/ros/humble

Discovered fw packages (2):
  fw                  v0.2.0     abi=ok         blocks=2   types=2   subgraphs=0  trees=0  docs=no  (/opt/fw)
  orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (/opt/ros/humble)
```

The same contents as in A6.2, now from `/opt/ros/humble` instead of the workspace's `install/`.

The installed root graphs come with launch files and run without the source code: `ros2 launch orb_slam3_fw slam_job.launch.py`. The installed folder is read-only, so the files written while running (recordings, `data://` data) go to a separate runtime folder, `~/.local/share/fw/orb_slam3_fw` by default.

## Check

- `fw check graphs/my_slam_job.graph.yaml` prints `ok (1 box(es), 9 block(s))`.
- `fw pack -o out/` produces the `.deb`; after installing it, `fw packages` lists `orb_slam3_fw` under `/opt/ros/humble`.

Track A ends here. B6 places this sub-graph in the two-wheeled robot's graph.

## Further reading

- [Graph files](../reference/graph-file.md): the rules of sub-graph files, how instances expand
- [Versions and the ABI](../concepts/versioning.md): the states in `fw packages`, how a `.deb` is bound to a version
- [Commands](../reference/commands.md): `fw pack`'s options

---

Previous: [A5. Job mode and evaluation](a5-job-evaluation.md)　Next: [B6. Putting the system together](b6-system.md) (after B5)
