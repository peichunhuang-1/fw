[fw documentation](../README.md) › [Example](README.md) › A3. Tracking and local mapping

# A3. Tracking and local mapping

This chapter connects the core of the SLAM after A2's matching: IMU preintegration, tracking and local mapping. After it, the graph sends the body's pose, which you can watch live in the viewer.

In ORB-SLAM3, tracking and local mapping are a thread each; the threads talk through shared map objects and a set of flags (`mbStopRequested`, `mbAbortBA`, `mbAcceptKeyFrames` …), and every object has a mutex of its own. `orb_slam3_fw` rewrites each of the two as a **behavior tree**: the `if`s and `while`s of the original functions become the tree's nodes, and each step becomes a leaf; the talk between threads becomes messages on ports and **shared resources**.

This chapter uses these things for the first time:

- **Behavior trees**: tree blocks, tree files, leaves (BT algorithms), keys, sub-trees
- **The `versioned` policy of shared resources**: readers never wait for writers
- **Computing outside the lock**: long optimizations do not hold the resources
- **`wake` inputs** and **`fs` plugins** (`orb_vocabulary://`)
- **`on_error`**: what to do when a block goes to error

## A3.1 IMU preintegration

Stereo-inertial tracking needs the IMU preintegrated between each frame and the one before. ORB-SLAM3 does it inside tracking (`PreintegrateIMU`); here it moves into a block before tracking, `ImuPreintegration`, so the frames tracking receives already carry their preintegration.

**`algorithms/imu_preintegration/imu_preintegration.cpp`** (excerpt)

```cpp
FW_REGISTER_ALGORITHM_CLASS(ImuPreintegration,
    INPUTS(("calib", calib::StereoImuRig, latest)),
    OUTPUTS(("frame_imu", orb::StereoFrame)),
    ON(("imu", fw::Imu, trigger, QUEUE(2000, drop_oldest)), &ImuPreintegration::on_imu, EMITS("frame_imu"),
       MAX_WAIT(fw::unbounded)),
    ON(("frame", orb::StereoFrame, trigger, QUEUE(16, drop_oldest)), &ImuPreintegration::on_frame, USES("calib"),
       EMITS("frame_imu")),
    ...);
```

The two `trigger` inputs have a handler each, and the handlers of one block never run at the same time, so the members they share (the waiting frames, the IMU samples) need no lock. A2's `sync` is not used here: a frame can only be integrated once an IMU sample after it has arrived, so what pairs them is not close timestamps but a judgement the block makes itself.

- The queue of `imu` is 2000 deep: the IMU runs at 200 Hz, and while image processing lags, the samples wait in the queue; they must not be dropped.
- `MAX_WAIT(fw::unbounded)`: a sample waiting long in the queue is normal (it waits for the next frame), so no warning ([Detecting waiting time](../concepts/algorithm-class.md#detecting-waiting-time)).
- Health: when the IMU stalls (too many frames waiting for a sample) or the samples have a gap, it reports `error`. In both cases the preintegration is wrong, and so is the trajectory after it.

On the graph this block gets `on_error: stop_box`: on `error` the whole box stops, rather than running on with a wrong preintegration ([on_error](../concepts/health.md#on_error-after-entering-error)).

## A3.2 The tracking behavior tree

In the canvas's palette, the group "tree" lists the tree files under the project's `graphs/`. Double-click `trees/tracking/tracking.tree.yaml` to open it in a tree tab.

The top half of a tree file is the tree's interface, the bottom half the tree itself:

**`graphs/trees/tracking/tracking.tree.yaml`** (excerpt)

```yaml
version: 1
inputs:
  frame:  { type: orb/StereoFrame, mode: trigger, queue: { depth: 8, policy: drop_oldest } }
  calib:  { type: calib/StereoImuRig }              # latest
  params: { type: OrbTrackingParams }               # latest
  mapper: { type: tracking/MapperStatus }           # latest; local_mapping
  vocabulary: { type: map/Vocabulary }              # latest
outputs:
  pose:        { type: fw/PoseStamped }             # body in odom (continuous), per tracked frame
  map_to_odom: { type: fw/TransformStamped }
  tracking:    { type: tracking/Status }            # per frame: state, inliers, map / keyframe counts
  atlas_edits: { type: tracking/AtlasEdits }        # tracking's atlas changes -> local_mapping
  mapper_cmd:  { type: tracking/MapperCommand }     # interrupt BA
resources:
  atlas:      { type: map/Atlas }
  tracker:    { type: tracking/Tracker }
blackboard:
  state:    { type: tracking/State, init: NO_IMAGES_YET }   # Tracking::mState
  inertial: { type: fw/bool, init: false }
root:
  Sequence:
    children:
      - sync_atlas: {}
      - apply_pending_reset: { state: "{state}", atlas_edits: "{atlas_edits}" }
      - make_frame: { frame: "{frame}", calib: "{calib}", params: "{params}", inertial: "{inertial}",
                      atlas_edits: "{atlas_edits}" }
      - apply_mapper_update: { mapper: "{mapper}", state: "{state}" }
      - IfThenElse:
          children:
            - frame_discontinuity: { state: "{state}", mapper: "{mapper}" }
            - handle_discontinuity: { state: "{state}", mapper: "{mapper}", atlas_edits: "{atlas_edits}" }
            - SubTree: { tree: trees/tracking/track_frame.tree.yaml, name: track_frame, ... }
```

- **`inputs`, `outputs` and `resources`** are the tree block's ports on the graph. `frame` is `trigger`: each frame ticks the whole tree once, which is one `Track()` of the original. The other inputs are `latest` and only update their value.
- **Keys**: the data inside a tree lives on keys. The tree's inputs and outputs are keys themselves, and `blackboard:` declares internal ones. `state` is the original's `mState`, kept from frame to frame.
- Each port of a **leaf** is connected to a key: `"{state}"` means the key `state`.
- **`SubTree`** refers to another tree file. `track_frame.tree.yaml` is the body of the original `Track()` (initialization, tracking by the motion model or the reference keyframe, relocalization, the local map, whether to insert a keyframe), and it refers in turn to sub-trees such as `initialize`, `estimate_pose` and `track`. A tree file that grows too long is cut up this way; a sub-tree's `inputs` and `outputs` are its interface.

In the tree tab's control view you can expand the sub-trees and see all of `Track()`; the data view shows which nodes read and write each key. The tree tab is described in the [editor reference](../reference/tools.md#fw-editor).

## A3.3 Leaves

Each leaf of the tree is a BT algorithm, in `algorithms/orb_tracking/`, one subfolder each. The shortest is `sync_atlas`, at the start of every frame:

**`algorithms/orb_tracking/sync_atlas/sync_atlas.cpp`** (excerpt)

```cpp
fw::bt::Status sync_atlas(fw::Read<map::Atlas> atlas, fw::Write<tracking::Tracker> tracker) {
    tracking::Tracker& t = *tracker;
    const std::uint64_t applied = atlas->tracking_seq;
    t.pending.erase(std::remove_if(t.pending.begin(), t.pending.end(),
                                   [applied](const auto& e) { return e->seq <= applied; }),
                    t.pending.end());
    t.view = *atlas;
    for (const auto& e : t.pending) orb_tracking::applyToView(t, *e);
    return fw::bt::Status::SUCCESS;
}

FW_REGISTER_BT_ACTION(sync_atlas, RESOURCES(("atlas", map::Atlas, read), ("tracker", tracking::Tracker, write)));
```

A leaf differs from an ordinary algorithm in a few ways:

- It is called by the tree's tick, not triggered by data, and it returns `SUCCESS` or `FAILURE` (a stateful one may also return `RUNNING`).
- Its inputs can only be `latest` or `inout`. `inout` reads and rewrites one key, like the `("state", tracking::State, inout)` of many leaves.
- A check that only reads is registered with `FW_REGISTER_BT_CONDITION` (such as `frame_discontinuity`); one that acts, with `FW_REGISTER_BT_ACTION`.

The full rules are in [Behavior trees: BT algorithms](../concepts/behavior-tree.md#bt-algorithms). A new leaf can be created with `New block…` in the tree tab's palette, or with `fw scaffold <name> --kind bt_action|bt_stateful|bt_condition`.

### Where the original's members went

The `Tracking` class has over a hundred members. The rewrite puts them in three places by what they are:

| In | What | For example |
|---|---|---|
| A key of the tree | Small values passed between leaves, which the tree's logic tests | `state`, `inertial`, this frame's `pose` |
| The resource `tracker` | Large objects only tracking uses, kept from frame to frame | The last frame, the motion model, the local map, the IMU's state |
| The resource `atlas` | The map shared with local mapping | Keyframes, map points, the BoW index |

`tracker` has a single user, tracking, and it is a resource rather than keys because the value of a key must be copyable, while these objects are large and the leaves only need a reference to them.

## A3.4 Two trees sharing a map: versioned

Both tracking and local mapping use `atlas`. With the default lock policy, `writer_pref`, tracking would wait through every write of local mapping (writing back a local BA, handling a keyframe); tracking runs at 20 Hz and cannot afford it.

So `atlas` is declared `policy: versioned`:

- **Readers never wait**; they get the newest complete version. Tracking reads it only once per frame, in `sync_atlas`; every other leaf of the frame uses that copy in `tracker.view`.
- **Writers change a copy** and publish it when done. `map::Atlas` is a copy-on-write type: keyframes and map points are stored in the tiles of an `fw::TiledMap`, and a write copies only the tiles it changes, so the copy is cheap.

**Tracking does not write `atlas`.** The changes tracking makes (new keyframes, new map points, resets) go to local mapping as `atlas_edits`, and local mapping writes them; until it has, `sync_atlas` applies tracking's own changes to tracking's `view`. So the map has a single writer, and the two trees never wait for each other.

The full rules of `versioned` and how to write a COW type are in [Shared resources: versioned and copy-on-write types](../concepts/resources.md#versioned-and-copy-on-write-types) and [Tiled maps](../concepts/tiled-map.md).

## A3.5 Local mapping and computing outside the lock

Double-click `trees/local_mapping/local_mapping.tree.yaml`. Its inputs have three sources of ticks:

```yaml
inputs:
  atlas_edits: { type: tracking/AtlasEdits, mode: trigger, queue: { depth: 16, policy: drop_oldest } }
  mapper_cmd:  { type: tracking/MapperCommand, mode: trigger, queue: { depth: 8, policy: drop_oldest } }
  ba_result:   { type: ba/Result, mode: wake, queue: { depth: 2, policy: drop_oldest } }
  loop_result: { type: loop_closing/LoopResult, mode: wake, queue: { depth: 16, policy: drop_oldest } }
  gba_result:  { type: ba/Result, mode: wake, queue: { depth: 2, policy: drop_oldest } }
  ...
```

`wake` ticks once per message like `trigger`; the difference is that it is not part of the data flow: it takes feedback (the results of computations the tree itself sent off), it does not count under the rules for cycles, and it does not affect the end of the data. `loop_result` and `gba_result` are for A4's loop closing and stay unconnected in this chapter.

The tree's root is a `ReactiveSequence`: every tick starts again from its first child, so new `atlas_edits` are always taken in first, even while later processing is stopped at `RUNNING`.

**Computing outside the lock.** A behavior block holds all the resources it uses for each tick, until the tick ends. A local BA takes about 20–60 ms, and the BA of the IMU initialization up to a second; computed inside a tick, local mapping would take no new keyframe all that time, and A4's loop closing could not write `atlas` either. So the optimization is split in three:

```text
local_mapping (tick N, holding atlas)    ba_solver (holding no resource)   local_mapping (tick N+k, holding atlas)
  ON_START: build the problem (a copy) ─ba_problem─►  solve  ─ba_result─►  ON_RUNNING: write back by id
            return RUNNING                                                           return SUCCESS
```

`local_bundle_adjustment` is a stateful leaf:

**`algorithms/orb_local_mapping/local_bundle_adjustment/local_bundle_adjustment.cpp`** (excerpt)

```cpp
class LocalBundleAdjustment {
public:
    Status start(const bool& inertial, fw::Optional<const tracking::Status&> tracking, fw::Write<map::Atlas> atlas,
                 fw::Write<local_mapping::LocalMapper> mapper, fw::Optional<ba::Problem>& ba_problem,
                 fw::Optional<tracking::MapperStatus>& status) {
        ...
        p->seq = m.next_seq++;
        m.pending.waiting = local_mapping::Waiting::local_ba;
        m.pending.seq = p->seq;
        ba_problem = std::move(*p);          // a copy: no pointer into the atlas
        return Status::RUNNING;
    }

    Status running(fw::Optional<const ba::Result&> ba_result, fw::Write<map::Atlas> atlas,
                   fw::Write<local_mapping::LocalMapper> mapper) {
        local_mapping::LocalMapper& m = *mapper;
        if (!ba_result.has_value() || ba_result->seq != m.pending.seq) return Status::RUNNING;
        if (... && ba_result->ok) orb_local_mapping::applyLocalBA(*atlas, m.pending.map, *ba_result);
        m.pending = local_mapping::PendingOptimization{};
        return Status::SUCCESS;
    }

    void halted() {}
};

FW_REGISTER_BT_ACTION_CLASS(LocalBundleAdjustment,
    INPUTS(("inertial", bool, latest), ("tracking", tracking::Status, latest), ("ba_result", ba::Result, latest)),
    RESOURCES(("atlas", map::Atlas, write), ("local_mapper", local_mapping::LocalMapper, write)),
    OUTPUTS(("ba_problem", ba::Problem), ("mapper", tracking::MapperStatus)),
    ON_START(&LocalBundleAdjustment::start, USES("inertial", "tracking", "atlas", "local_mapper"),
             EMITS("ba_problem", "mapper")),
    ON_RUNNING(&LocalBundleAdjustment::running, USES("ba_result", "atlas", "local_mapper")),
    ON_HALTED(&LocalBundleAdjustment::halted));
```

- `ON_START` builds a **copy** of the optimization problem from the map (poses, points, observations), sends it on `ba_problem` and returns `RUNNING`; the tick ends and the lock is released.
- `BaSolver`, which solves the problem, is an ordinary algorithm that declares no resource:

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(BaSolver,
      OUTPUTS(("result", ba::Result)),
      ON(("problem", ba::Problem, trigger, QUEUE(2, drop_oldest)), &BaSolver::on_problem, EMITS("result")));
  ```

- The result comes back to the tree on the `wake` input `ba_result`, the tree ticks again, and `ON_RUNNING` writes it back by id. Meanwhile tracking may have added keyframes, or reset the map, so only the ids that are in the problem and still on their original map are written back.
- Each problem carries a sequence number, `seq`. A result that arrives after the leaf was halted does not match it and is dropped.

The general pattern is in [Shared resources: long computations outside the lock](../concepts/resources.md#long-computations-computing-outside-the-lock).

## A3.6 The vocabulary: an fs plugin

Tracking's relocalization and local mapping's BoW both need the ORB vocabulary (about a million words; loading takes seconds). It is read only, and is provided by a **plugin that reads files**:

```cpp
FW_REGISTER_FS_PLUGIN(OrbVocabularyPlugin, PREFIX("orb_vocabulary"),
    OUTPUTS(("vocabulary", map::Vocabulary, GUARANTEED)),
    ON_CONFIGURE(&OrbVocabularyPlugin::on_configure),
    ONE_INSTANCE);
```

On the graph it is written `orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]`, used like `config://`. `ONE_INSTANCE` lets the readers in one box share one copy. How to write a plugin is in [Files and URIs: plugins that read files](../concepts/files.md#file-reading-plugins).

## A3.7 On the graph

On the canvas:

1. From the palette's algorithm group, drag in `ImuPreintegration` and `BaSolver`; from the tree group, drag in the two tree files, and name the instances `tracking` and `local_mapping`.
2. From the resource group, drag in the three resources `map/Atlas`, `tracking/Tracker` and `local_mapping/LocalMapper`. Select `atlas` and set `policy` to `versioned` in the details panel.
3. Select `imu_preintegration` and set `on_error` to `stop_box`.
4. Connect as in the graph file below. `config://orb_tracking.yaml` goes to the `params` of both trees.

The finished graph file:

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    workers: 6
    resources:
      gpu:          { type: gpu/Device }
      atlas:        { type: map/Atlas, policy: versioned }   # written by local mapping; tracking reads it without waiting
      tracker:      { type: tracking/Tracker }               # the tracking tree's own state
      local_mapper: { type: local_mapping/LocalMapper }      # the local mapping tree's own state
    blocks:
      euroc_mcap_driver:  { driver: euroc_mcap_driver }
      orb_extractor:      { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
      orb_matcher:        { algorithm: OrbMatcher }
      imu_preintegration: { algorithm: ImuPreintegration, on_error: stop_box }   # IMU stalled or a gap: the run is no good
      tracking:           { tree: trees/tracking/tracking.tree.yaml }
      local_mapping:      { tree: trees/local_mapping/local_mapping.tree.yaml }
      ba_solver:          { algorithm: BaSolver }                                # no resource: the optimizations outside the lock
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - euroc_mcap_driver.left -> orb_extractor.left
  - euroc_mcap_driver.right -> orb_extractor.right
  - euroc_mcap_driver.calib -> [orb_matcher.calib, imu_preintegration.calib, tracking.calib]
  - euroc_mcap_driver.imu -> imu_preintegration.imu
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - orb_matcher.stereo -> imu_preintegration.frame
  - imu_preintegration.frame_imu -> tracking.frame
  # tracking <-> local mapping
  - tracking.atlas_edits -> local_mapping.atlas_edits
  - tracking.mapper_cmd -> local_mapping.mapper_cmd
  - tracking.tracking -> local_mapping.tracking
  - local_mapping.mapper -> tracking.mapper
  # local BA / IMU initialization outside the lock
  - local_mapping.ba_problem -> ba_solver.problem
  - ba_solver.result -> local_mapping.ba_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
  - { output: tracking.pose, publish: true }
```

`workers: 6`: a box has 2 threads by default. This graph has two trees, an extractor and a matcher, and a block that solves BAs; with 2 threads the extraction would wait for tracking and local mapping to give a thread back, and the images would be dropped in the queues.

The graph has two cycles: `tracking` and `local_mapping` send each other data (`atlas_edits` and `mapper`), and so do `local_mapping` and `ba_solver`. In the first, `mapper` is a `latest` input; in the second, `ba_result` is a `wake` input. Neither makes ticks go round, and `fw check` accepts them ([Cycles and feedback](../concepts/feedback.md)).

```bash
fw check graphs/my_slam.graph.yaml
```

`local_mapping`'s `loop_keyframe`, `gba_problem` and `gba_continue` are not connected yet, nor are the two `wake` inputs `loop_result` and `gba_result`; A4 connects them. An output nobody receives and a `wake` input with no data are not errors.

On a machine with fewer than 10 cores, `fw check` also warns `box 'main' needs 10 threads (...) more than the N cores of this machine`: the 6 workers plus the blocks' own threads (the extractor's `THREADS`, the driver's loop). It is only a reminder; with fewer cores it still runs, only slower.

## A3.8 Running

Press **Run**.

- Double-click `tracking` to open its tree tab: the nodes are coloured by the result of the latest tick. At first it is the branch of `stereo_initialization`; after that, mostly `track_with_motion_model` and `track_local_map`.
- Select `tracking`: the details panel shows the time of each frame's tick; select `ba_solver` to see the time of each local BA. While `local_bundle_adjustment` waits for a BA's result, `local_mapping`'s root is `RUNNING`, and `local_mapping`'s title on the canvas shows how long it has been `RUNNING`.
- In fw viewer's **Live**, add `tracking.pose` and `euroc_mcap_driver.groundtruth` and press `plot` on the `position.x` of both: the two curves advance together. Their origins and orientations differ: tracking takes the first frame as its origin, the ground truth the Vicon system's frame. They can only be compared after A5's alignment.

At start-up the terminal prints the health of two blocks: the number of words `orb_vocabulary://ORBvoc.bin` loaded, and the error of `orb_matcher`'s fit of the camera model to `plumb_bob`, with the stereo baseline (about 110 mm on MH_01).

## Check

- `fw check graphs/my_slam.graph.yaml` prints `ok (1 box(es), 7 block(s))` (and the warning about cores, depending on the machine).
- While running, `/fw/tap/main/tracking/pose` has data.

## Further reading

- [Behavior trees](../concepts/behavior-tree.md): tree files, keys, BT algorithms, how behavior blocks behave
- [Shared resources](../concepts/resources.md): `versioned`, computing outside the lock
- [Tiled maps: fw::TiledMap](../concepts/tiled-map.md)
- [Cycles and feedback](../concepts/feedback.md): `wake`, the rules for cycles
- The algorithms' design: in `orb_slam3_fw`, `algorithms/orb_tracking/docs/DESIGN.md`, `algorithms/orb_local_mapping/docs/DESIGN.md`, `types/map/docs/DESIGN.md`

---

Previous: [A2. Feature extraction and matching](a2-features.md)　Next: [A4. Loop closing](a4-loop-closing.md)
