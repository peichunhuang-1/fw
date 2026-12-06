[fw documentation](../README.md) › [Example](README.md) › A2. Feature extraction and matching

# A2. Feature extraction and matching

After this chapter, ORB features are extracted from every stereo pair in `my_slam` and matched between the left and right eye, which gives each feature a depth. Extraction runs on the GPU (on the CPU when there is none), and the two blocks share one GPU.

This chapter uses these things for the first time:

- **Types of your own**: C++ types that only travel within a box, passed by pointer, never copied
- **The class form of algorithms** and **`sync`**: two inputs paired by their timestamps before they are handled
- **Queues**: which message is dropped when the handling falls behind
- **Shared resources**: the GPU is a resource of the box, read by several blocks
- **Parallel computing**: `fw::parallel_for`

## A2.1 The type

Features are an `orb::Features` (`types/orb/features.hpp`): keypoints, descriptors, and the image pyramid built during extraction.

```cpp
struct Features {
  std::vector<cv::KeyPoint> keypoints;
  cv::Mat descriptors;               // N x 32 CV_8U, keypoint order (cv::ORB bit layout)
  int width = 0, height = 0;
  std::vector<float> scale_factors;
  std::vector<cv::Mat> pyramid;                     // CPU extraction
  std::shared_ptr<const gpu::Pyramid> gpu_pyramid;  // GPU extraction: a GPU buffer, no CPU copy
  std::int64_t extract_start_ns = 0;
};
FW_REGISTER_TYPE(orb::Features, "orb/Features")
```

`FW_REGISTER_TYPE` gives the type an ID (`orb/Features`), which the type check of connections compares. There is no third argument (a `.msg` form): this is an in-process type, holding OpenCV matrices and a pointer to a GPU buffer, and it only travels within one box. Connections inside a box pass pointers: the matcher receives the very `Features` object the extractor sent, with no copy and no serialization ([Ownership of data and zero copy](../concepts/basics.md#data-ownership-and-zero-copy)). That is why the pyramid on the GPU can be handed straight to the matcher's shader. The rules for types are in [Data types](../concepts/types.md).

## A2.2 Extraction: OrbStereoExtractor

`algorithms/orb_extractor/orb_extractor.cpp` registers two blocks: the monocular `OrbExtractor` and the stereo `OrbStereoExtractor`. Here we use the stereo one:

```cpp
FW_REGISTER_ALGORITHM_CLASS(OrbStereoExtractor,
    INPUTS(("params", OrbExtractorParams, latest)),
    RESOURCES(("gpu", gpu::Device, read)),
    OUTPUTS(("left_features", orb::Features), ("right_features", orb::Features)),
    ON_SYNC((("left", fw::Image), ("right", fw::Image)), &OrbStereoExtractor::on_pair, USES("params", "gpu"),
            EMITS("left_features", "right_features")),
    OPTIONS(SYNC_SLOP(1ms), THREADS(2)));   // one thread per eye
```

- **`ON_SYNC`**: `left` and `right` are a set of `sync` inputs; two messages whose timestamps are within `SYNC_SLOP(1ms)` of each other make a pair, and `on_pair` is called once for it. EuRoC's two cameras are triggered together and have equal timestamps.
- **`RESOURCES(("gpu", gpu::Device, read))`**: the GPU is a shared resource of the box; `read` means several blocks may use it at once. Vulkan only requires a queue to be used by one thread at a time, which `gpu::Context::submit` locks for itself; declared `write`, the whole handler (its CPU part included) would lock the device.
- **`THREADS(2)`**: this block uses at most two threads at once, for the `parallel_for` below.

The handler:

```cpp
void on_pair(fw::Context& ctx, const fw::Image& left, const fw::Image& right, const OrbExtractorParams& params,
             fw::Read<::gpu::Device> device, orb::Features& left_features, orb::Features& right_features) {
    const ::gpu::Device& dev = *device;
    const fw::Image* images[2] = {&left, &right};
    orb::Features* out[2] = {&left_features, &right_features};
    fw::parallel_for(ctx, 0, 2, [&](std::size_t e) { eye[e].extract(ctx, *images[e], params, dev, *out[e]); }, 1);
    // ... the worse eye's health, reported when it changes
    ctx.report(h, msg);
}
```

- The order of the parameters: the two `sync` inputs, then the `USES` in order (`params`, `gpu`), then the `EMITS` in order. An `fw::Context&` may come first ([The order of a handler's parameters](../concepts/algorithm-class.md#parameter-order-of-handlers)).
- The resource comes as an `fw::Read<T>`: while it is held, other blocks may read it too, but not write.
- `fw::parallel_for` gives the two eyes to the box's workers in parallel, using no more threads than `THREADS` ([Context and parallel computing](../concepts/algorithm-function.md#context-and-parallel-computation)).
- When the GPU cannot be used (`backend: auto`), extraction runs on the CPU, and `ctx.report(fw::Health::degraded, ...)` says why: the block's dot on the canvas turns to the warning colour.

The algorithm itself (FAST, the quadtree distribution, orientation, BRIEF descriptors, and how they are written in Vulkan) is in `algorithms/orb_extractor/docs/ALGORITHM.md`.

## A2.3 Matching: OrbMatcher

```cpp
FW_REGISTER_ALGORITHM_CLASS(OrbMatcher,
    INPUTS(("calib", calib::StereoImuRig, latest), ("params", OrbMatcherParams, latest)),
    OUTPUTS(("match", orb::Match), ("stereo", orb::StereoFrame)),
    RESOURCES(("gpu", gpu::Device, read)),
    ON_SYNC((("left", orb::Features), ("right", orb::Features)), &OrbMatcher::on_pair, USES("calib", "params", "gpu"),
            EMITS("match", "stereo")),
    ON_EOS(&OrbMatcher::on_eos),
    OPTIONS(SYNC_SLOP(1ms)));
```

The matcher takes the two eyes' features through `sync` too. `calib` is the stereo calibration the driver sends once at the start, and it is `latest`: each call reads the newest one. The output `stereo` (`orb::StereoFrame`) holds both eyes' features and the matches, without the pyramids, for A3's tracking. `ON_EOS` is called once at the end of the data; here it prints statistics of the whole run.

## A2.4 On the graph

Open `graphs/my_slam.graph.yaml`:

1. **The resource.** The palette's group `resource` on the left lists the types that can be shared resources. Drag `gpu/Device` into `main` and rename it `gpu`.
2. Drag `OrbStereoExtractor` and `OrbMatcher` into `main`, named `orb_extractor` and `orb_matcher`.
3. Connect: `euroc_mcap_driver.left` → `orb_extractor.left`, `euroc_mcap_driver.right` → `orb_extractor.right`, `orb_extractor.left_features` → `orb_matcher.left`, `orb_extractor.right_features` → `orb_matcher.right`, `euroc_mcap_driver.calib` → `orb_matcher.calib`; then drag from the handle at the right of the resource `gpu`'s title bar to `orb_extractor.gpu` and `orb_matcher.gpu`. Read or write is not drawn on the graph; the blocks' declarations decide it.
4. Parameters: `config://orb_extractor.yaml` to `orb_extractor.params`, `config://orb_matcher.yaml` to `orb_matcher.params`.
5. Remove A1's taps of `left` and `imu`.

**Queues.** Extracting a pair of images takes time; in live playback the images come faster than they are handled, and `orb_extractor`'s inputs queue up. Every `trigger` and `sync` input has a queue, by default 1 deep, dropping the oldest when full: the newest image is always the one handled. Here each eye gets 3, so a short delay does not drop frames; the two `sync` inputs must drop together, or the eyes would keep different frames that cannot pair. In the graph file, change `orb_extractor` to:

```yaml
      orb_extractor: { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
```

The graph file:

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    resources:
      gpu: { type: gpu/Device }
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
      # both eyes in one block, the images as a sync pair: a frame is dropped for both eyes or for none
      orb_extractor:     { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
      orb_matcher:       { algorithm: OrbMatcher }
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - euroc_mcap_driver.left -> orb_extractor.left
  - euroc_mcap_driver.right -> orb_extractor.right
  - euroc_mcap_driver.calib -> orb_matcher.calib
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
```

The rules for queues, `sync` and resources are in [Algorithms: the function form](../concepts/algorithm-function.md#queues) and [Shared resources](../concepts/resources.md).

## A2.5 Running

Press **Run**. Select `orb_extractor`; the details panel shows:

- The rate of `on_pair` (about 20 Hz) and the distribution of its run time.
- Each input's queue: how many messages were received, handled and dropped. Once the run time exceeds 50 ms, the drops start to grow.
- The health: `ok` with a Vulkan GPU. Without one (for example Docker on macOS) the CPU implementation is used, and the health is `degraded` with the message `GPU failed, using the CPU: gpu/Device: no Vulkan GPU with a compute queue`; both extract the same features, the CPU more slowly.

Select `orb_matcher`: the rate of its `on_pair` is the same as `orb_extractor`'s. When the data has played through (about 3 minutes), `orb_matcher`'s `ON_EOS` prints the statistics of the whole run in the terminal.

`orb::Features` is an in-process type and cannot be tapped; to look at the features themselves, read the statistics in the details panel, or have a block send a message type as well (an image with the keypoints drawn on it, for example).

## Check

- `fw check graphs/my_slam.graph.yaml` prints `ok (1 box(es), 3 block(s))`.
- While running, `orb_matcher`'s `on_pair` is at about 20 Hz.

## Further reading

- [Algorithms: the class form](../concepts/algorithm-class.md): `ON_SYNC`, the order of a handler's parameters
- [Algorithms: the function form](../concepts/algorithm-function.md): queues, `sync`, Context and parallel computing
- [Shared resources](../concepts/resources.md): declaring and using them, locks
- [Data types](../concepts/types.md): in-process types

---

Previous: [A1. Reading a recording](a1-bag-driver.md)　Next: [A3. Tracking and local mapping](a3-tracking-mapping.md)
