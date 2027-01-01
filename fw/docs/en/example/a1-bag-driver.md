[fw documentation](../README.md) › [Example](README.md) › A1. Reading a recording

# A1. Reading a recording

In track A you build a graph of your own, `graphs/my_slam.graph.yaml`, inside the finished `orb_slam3_fw`, one chapter at a time: each chapter adds a piece of the SLAM, runs it and looks at it, and in the end it is the same as the project's `graphs/slam_job.graph.yaml`. The algorithms' own code is outside the scope of this tutorial; the text only walks through the parts that concern fw, and the algorithms' design is in the `docs/` of each block's folder.

After this chapter the project is built and has a graph with only the driver in it: the driver plays a EuRoC recording into the graph at its recorded speed, and the stereo images, the IMU and the ground truth can all be seen from outside the graph.

This chapter uses these things for the first time:

- **The project's layout** and building it
- **driver**: a block that produces data on its own, running its own loop
- **Parameter structs**, `config://` and `bags://`
- **tap**: publishing data inside the graph on a ROS topic

## A1.1 Building

In `orb_slam3_fw`'s container ([A0.3](a0-start.md#a03-the-two-example-projects)), open any graph and press **Build** on the canvas toolbar; or in a terminal:

```bash
colcon build && source install/setup.bash
```

The first build takes several minutes: about twenty thousand lines of C++, the Vulkan shaders, and unpacking `ORBvoc.bin`. `CMakeLists.txt` defaults to `CMAKE_BUILD_TYPE=Release`: without optimization, tracking and local mapping are a hundred times slower.

After the build, check what the project holds:

```bash
fw packages
```

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…/install/orb_slam3_fw)
```

## A1.2 What the project holds

```text
orb_slam3_fw/
├── drivers/euroc_mcap_driver/     reads EuRoC's .mcap (this chapter)
├── algorithms/
│   ├── orb_extractor/, orb_matcher/          feature extraction and stereo matching (A2)
│   ├── imu_preintegration/                   IMU preintegration (A3)
│   ├── orb_tracking/, orb_local_mapping/     the behavior trees' leaves, one subfolder each (A3)
│   ├── ba_solver/                            BA and pose-graph optimization, computed outside the lock (A3, A4)
│   ├── orb_loop_closing/                     loop detection and correction (A4)
│   └── stereo_rig/                           the stereo calibration from camera_info (B6)
├── types/                         the map, keyframes, features, camera models, the GPU resource …
├── libs/nls/                      non-linear least squares, unrelated to fw, testable on its own
├── graphs/
│   ├── slam_job.graph.yaml                   the finished graph (A5)
│   ├── subgraphs/stereo_inertial_slam.subgraph.yaml   the whole SLAM as a sub-graph (A6)
│   └── trees/tracking/, trees/local_mapping/ behavior trees (A3)
├── config/                        each block's parameter file
├── bags/                          recordings (A0)
├── orb_vocabulary/                the ORB vocabulary file
├── tools/                         euroc_to_mcap.py, ate.py (A5)
└── tests/                         unit tests of each algorithm against ORB-SLAM3
```

What each folder is for is in [Project layout and building](../concepts/project.md). `libs/nls` is an ordinary CMake library, linked with `fw_add_blocks(LIBRARIES nls ...)`: the algorithmic core that has nothing to do with fw lives here, a block is only a thin adapter, and so the core can be tested on its own.

## A1.3 The driver: euroc_mcap_driver

A driver is a block that runs its own loop and sends data on its own initiative: reading a sensor, a file, a network. It is a single function, which the framework calls once on a thread of its own; when the function returns, the driver is done. The skeleton of `drivers/euroc_mcap_driver/euroc_mcap_driver.cpp`:

```cpp
void euroc_mcap_driver(fw::DriverContext& ctx) {
    auto p = ctx.params<EurocMcapParams>();
    // ... open the .mcap
    bool lossless = p->lossless;
    ctx.set_lossless(lossless);

    const Calibration cal = read_calibration(reader, *p);
    ctx.publish_clock(cal.stamp);
    ctx.emit("calib", cal.rig, cal.stamp);

    Pacer pacer;
    for (const auto& v : reader.readMessages(throw_on_problem, opts)) {
        p = ctx.params<EurocMcapParams>();  // rate and lossless follow hot reloads
        if (p->lossless != lossless) ctx.set_lossless(lossless = p->lossless);
        if (!pacer.wait(ctx, v.message.logTime, p->rate)) return;
        if (lossless && !ctx.wait_idle()) return;
        ctx.publish_clock(fw::Time{static_cast<std::int64_t>(v.message.logTime)});
        // ... decode the message, then for an image:
        ctx.emit(port, decode_image(m), stamp_of(m.header.stamp, v.message.logTime));
    }
    ctx.eos();
}

FW_REGISTER_DRIVER(euroc_mcap_driver,
    PARAMS(EurocMcapParams),
    OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", fw::Imu), ("groundtruth", fw::PoseStamped),
            ("calib", calib::StereoImuRig)));
```

| Call | What it does |
|---|---|
| `ctx.params<T>()` | The current parameters. Saving the parameter file replaces them at once, so the loop fetches them every time: the playback speed can be changed while running |
| `ctx.emit(port, value, stamp)` | Sends one piece of data with its timestamp. An image's timestamp is the camera's, not the moment it was read |
| `ctx.sleep_for`, `ctx.ok()` | Waiting; on a stop they return `false` at once, and the function should then return |
| `ctx.set_lossless`, `ctx.wait_idle()` | **lossless**: before each message, wait until the box has handled the previous one, so not one is dropped. Offline evaluation (A5) uses it; live playback does not, and frames that cannot be handled in time are dropped by the queues' rules |
| `ctx.publish_clock(t)` | Publishes `/clock`. The recording's time is in 2014; the graph's `use_sim_time: true` makes every block use the recording's time |
| `ctx.eos()` | End of the data. The blocks downstream are told in turn; a graph in job mode ends by itself once everything is handled (A5) |

`calib` is sent once, at the start: the two cameras' intrinsics, the extrinsics from the body to the sensors and the IMU's noise, combined in one `calib::StereoImuRig`. It is the project's own type (`types/calib/stereo_imu_rig.hpp`) with no `.msg` form, so it only travels within one box and cannot be tapped.

The full rules for drivers are in [Driver](../concepts/driver.md).

## A1.4 Parameters

`params/euroc_mcap_driver_params.hpp` declares the parameter struct; `FW_PARAMS` gives each field a default, a range, a description and a group:

```cpp
FW_PARAMS(EurocMcapParams,
    GROUP("play",
          FIELD(file, DEFAULT(std::string("bags://V1_02_medium.mcap")),
                DESC("the .mcap: bags://x.mcap (<project>/bags/x.mcap), a path relative to the project, or absolute")),
          FIELD(rate, DEFAULT(1.0), RANGE(0.0, 1000.0), DESC("playback speed (1: as recorded, 0: as fast as possible)")),
          FIELD(lossless, DEFAULT(false), DESC("wait for the box to be idle before each message: nothing is dropped"))),
    GROUP("topics", ...),
    GROUP("imu_noise", ...));
```

The values are in `config/euroc_mcap_driver.yaml`, and the graph connects them with `config://euroc_mcap_driver.yaml -> <block>.params`. `bags://x.mcap` is the project's `bags/x.mcap` ([Files and URIs](../concepts/files.md)). Change `file` to the sequence converted in A0:

```yaml
file: bags://MH_01_easy.mcap
rate: 1.0         # 0: as fast as possible
lossless: false
```

The full rules for parameters are in [Parameters](../concepts/params.md).

## A1.5 A graph of your own

Add `my_slam.graph.yaml` under `graphs/` and open it on the canvas:

1. Press **New box** and name it `main`. Drag `euroc_mcap_driver` into it from the palette on the left, keeping the default name `euroc_mcap_driver`.
2. Right-click `euroc_mcap_driver.params` → **Connect a URI...**, and choose `config://euroc_mcap_driver.yaml`.
3. Select `euroc_mcap_driver`, and in the details panel's **Startup taps (saved in graph file)** tick **publish** for `left`, `imu` and `groundtruth`. The row of `calib` has no tick box; a note beside it says why it cannot be tapped.
4. Click an empty place on the canvas, so that nothing is selected, open the **Details** bar at the top right (it reads `Graph` then), and tick `use_sim_time`.

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
taps:
  - { output: euroc_mcap_driver.left, publish: true }
  - { output: euroc_mcap_driver.imu, publish: true }
  - { output: euroc_mcap_driver.groundtruth, publish: true }
```

`calib` is not connected to anything yet: an output nobody receives is not an error, and `fw check` gives no warning for it. A2 and A3 connect it.

## A1.6 Running

Press **Run** (the same as `fw launch graphs/my_slam.graph.yaml`). In another terminal:

```bash
ros2 topic hz /fw/tap/main/euroc_mcap_driver/imu            # about 200
ros2 topic echo --once /fw/tap/main/euroc_mcap_driver/groundtruth --field pose.position
```

Select `euroc_mcap_driver` on the canvas: the details panel lists the rate and count of each output: `left` and `right` at about 20 Hz, `imu` at about 200 Hz.

**Live view.** In fw viewer's "fw recordings" panel, expand **Live** and click the running `my_slam` to open the live panel: tick `euroc_mcap_driver.left` to see the left eye's image; in `groundtruth`'s message tree, press `plot` on `pose.position.x` to plot the drone's position. The data is streamed from the box through `fw_agent` and needs no `publish` on the tap ([fw viewer](../concepts/recording.md#fw-viewer)).

**Changing the playback speed.** While it runs, change `rate` in `config/euroc_mcap_driver.yaml` to `2.0` and save: `imu` goes to about 400 Hz. The driver fetches the parameters again before each message, so no restart is needed.

After one pass the driver sends the end of the data, and the box keeps running; press **Stop** to stop it.

## Check

- `fw check graphs/my_slam.graph.yaml` prints `ok (1 box(es), 1 block(s))`.
- While running, `/fw/tap/main/euroc_mcap_driver/imu` is at about 200 Hz.

## Further reading

- [Driver](../concepts/driver.md): DriverContext, data that must not be lost, the end of the data
- [Parameters](../concepts/params.md), [Files and URIs](../concepts/files.md)
- [Recording, playback and replay](../concepts/recording.md): taps, fw viewer

---

Previous: [A0. Environment and data](a0-start.md)　Next: [A2. Feature extraction and matching](a2-features.md)
