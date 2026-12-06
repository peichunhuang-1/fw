[fw documentation](../README.md) › [Example](README.md) › A4. Loop closing

# A4. Loop closing

When the drone returns to a place it has been, loop closing recognizes the place, corrects the drift accumulated since, and then runs a global BA once more. This chapter connects it to A3's graph and completes the whole SLAM.

In ORB-SLAM3, loop closing is a third thread that changes the map directly when it corrects: it asks local mapping to stop (`RequestStop`), waits until it has stopped, takes `mMutexMapUpdate`, corrects, and lets it go again (`Release`); the global BA is a fourth thread, which a new loop can abort. In fw all of these handshakes become messages on ports.

This chapter uses these things for the first time:

- **The rules for cycles**: which cycles are allowed when blocks send each other data
- **Computing in steps**: a computation that takes seconds and must be stoppable half way

## A4.1 A single writer

In A3, tracking only reads `atlas`, and sends its changes to local mapping as `atlas_edits`, for local mapping to write. Loop closing follows the same pattern:

```text
local_mapping ──loop_keyframe──► loop_closing (reads atlas, detects) ──loop_result (wake)──► local_mapping (corrects)
```

- `loop_closing` is an ordinary algorithm class, not a behavior tree: one round of it is only "take a keyframe, detect, send the result"; there is nothing to wait for. The state of detection (how many times in a row the same place was seen, the candidate keyframes) is its members.
- It takes `atlas` as `read`. `atlas` is `versioned`, so detection waits for no one and blocks no one.
- When a loop is detected, everything the correction needs (the matching keyframe, the corrected pose, the matched map points) goes into `loop_result` back to local mapping; local mapping's sub-tree `correct_map` applies it once the keyframe at hand is done.

**`algorithms/orb_loop_closing/loop_closing/loop_closing.cpp`** (excerpt)

```cpp
FW_REGISTER_ALGORITHM_CLASS(LoopClosing,
    RESOURCES(("atlas", map::Atlas, read)),
    INPUTS(("params", OrbLoopClosingParams, latest)),
    OUTPUTS(("result", loop_closing::LoopResult)),
    ON(("keyframe", loop_closing::LoopKeyFrame, trigger, QUEUE(16, drop_oldest)), &LoopClosing::on_keyframe,
       USES("params", "atlas"), EMITS("result")));
```

So the original's stop handshake is no longer needed: `atlas` has a single writer, so no write lock waits for another; local mapping itself decides when to stop new work and when to correct.

| Original | `orb_slam3_fw` |
|---|---|
| The loop-closing thread takes `mMutexMapUpdate` and changes the map directly | `loop_result` goes to local mapping, and its leaves make the changes |
| `RequestStop` → wait for `isStopped` → correct → `Release` | With a correction pending, `stop_requested` holds: no new keyframe or local BA is started, and once the work at hand is done the correction branch runs, followed by `release_stop` |
| When the global-BA thread ends: `RequestStop`, write back, `Release` | The global BA's result is kept, and local mapping writes it back the next time it is idle |

## A4.2 Cycles

The graph now has three cycles, all through `local_mapping`:

| Cycle | The input of `local_mapping` it returns to |
|---|---|
| `local_mapping → ba_solver → local_mapping` | `ba_result` (`wake`) |
| `local_mapping → loop_closing → local_mapping` | `loop_result` (`wake`) |
| `local_mapping → gba_solver → local_mapping` | `gba_result` (`wake`) |

Data going round a cycle triggers each block it passes; if every input on a cycle were `trigger`, one message could go round forever, and the end of the data could never be decided (each block would be waiting for the one before it on the cycle to end). So `fw check` requires every cycle to have at least one connection into a `latest` port (rule R1). A tree's `wake` input counts as `latest` for this rule and for the end of the data, but it still ticks when data arrives: it is for receiving feedback. Once the tree's `trigger` inputs have all ended, the tree no longer waits for data on its `wake` inputs.

The full rules are in [Cycles and feedback](../concepts/feedback.md).

## A4.3 The global BA: iterating in steps

The global BA after a correction takes seconds. When the next loop comes, the original aborts the global BA in progress: g2o checks the flag `mbStopGBA` between iterations.

The handlers of one fw block never run at the same time, and there is no way to interrupt a call, so a "stop" message could not be received before the solver had finished. Instead, each call does a single iteration, and local mapping decides whether to go on:

```text
local_mapping                                  gba_solver
  start_global_ba ──gba_problem{seq}──►          build the problem, 1 iteration ──gba_result{seq, partial}──►
  step_global_ba  ──gba_continue{seq}──►         1 more iteration               ──partial──►
  ...
                                                 the last one                   ──gba_result{seq, final}──►
  step_global_ba: keep the result; correct_map's apply_global_ba writes it back
```

**`algorithms/ba_solver/gba_solver.cpp`** (excerpt)

```cpp
FW_REGISTER_ALGORITHM_CLASS(GbaSolver,
    OUTPUTS(("result", ba::Result)),
    ON(("problem", ba::Problem, trigger, QUEUE(2, drop_oldest)), &GbaSolver::on_problem, EMITS("result")),
    ON(("continue", ba::Continue, trigger, QUEUE(2, drop_oldest)), &GbaSolver::on_continue, EMITS("result")));
```

- The problem stays in `GbaSolver`'s members, keeping the LM state (λ, the last cost) across calls; done in steps, the result is the same as done in one go.
- An abort takes effect at the next iteration, as in the original. When a new loop comes, local mapping stops sending `continue`; a `continue` whose `seq` does not match is ignored.
- `gba_solver` and A3's `ba_solver` are two blocks: the global BA takes seconds, and in the same block it would hold up local BAs.

The two ways of writing long computations (outside the lock, and in steps) are described in general in [Shared resources: long computations outside the lock](../concepts/resources.md#long-computations-computing-outside-the-lock).

## A4.4 On the graph

On the canvas:

1. From the algorithm group, drag in `LoopClosing` and `GbaSolver`.
2. Connect `atlas -> loop_closing.atlas` and `config://orb_loop_closing.yaml -> loop_closing.params`.
3. Connect the three outputs of `local_mapping` left open in A3, and the two `wake` inputs.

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
      gba_solver:         { algorithm: GbaSolver }                               # loop closing's global BA, in steps
      loop_closing:       { algorithm: LoopClosing }                             # reads the atlas; its changes go to local mapping
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - config://orb_loop_closing.yaml -> loop_closing.params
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
  # global BA, one iteration per step
  - local_mapping.gba_problem -> gba_solver.problem
  - local_mapping.gba_continue -> gba_solver.continue
  - gba_solver.result -> local_mapping.gba_result
  # loop closing
  - local_mapping.loop_keyframe -> loop_closing.keyframe
  - loop_closing.result -> local_mapping.loop_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas, loop_closing.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
  - { output: tracking.pose, publish: true }
```

```bash
fw check graphs/my_slam.graph.yaml
```

Try changing the `mode` of `local_mapping.loop_result` in the tree file to `trigger` for a moment, and run `fw check` again:

```text
error: R1: cycle without a latest connection (would trigger forever): local_mapping.tick(loop_result) -> loop_closing.on_keyframe -> local_mapping.tick(loop_result); make one connection on the cycle latest
```

Change it back to `wake`.

## A4.5 Running

Press **Run** and let the data play through (about 3 minutes for MH_01_easy).

- Select `loop_closing`: the details panel shows the detection time of each keyframe.
- At the end of the data, `loop_closing` prints statistics of the whole run in the terminal. On MH_01_easy (A5's lossless playback) they are:

  ```text
  loop_closing: 408 keyframes (49 skipped early), detection 0.5 ms mean, 2.0 p95, 2.9 max; candidates loop 478 merge 0; loops 0 (bad 0), merges 0 (aborted 0); regions lost 0
  ```

  Each of the 408 keyframes is checked once, in 0.5 ms on average, so a queue 16 deep is plenty. BoW finds 478 candidates, but none passes the geometric checks after it (the same place seen three times in a row, RANSAC, and the projection after optimization), so this sequence gets no correction. With another sequence (`V1_02_medium`, for example) the numbers differ.
- `debug: true` in `config/orb_loop_closing.yaml` prints every step of every detection in the terminal, to see which check a candidate stops at.
- When a loop is detected, local mapping stops new work, corrects the map, and then runs the global BA in the background; tracking's pose follows the map after the correction, without waiting.

## Check

- `fw check graphs/my_slam.graph.yaml` prints `ok (1 box(es), 9 block(s))`.
- Everything after the driver is now the whole SLAM, the same as the contents of the project's sub-graph `graphs/subgraphs/stereo_inertial_slam.subgraph.yaml` (A6 extracts it into a sub-graph).

## Further reading

- [Cycles and feedback](../concepts/feedback.md)
- [Shared resources: long computations outside the lock](../concepts/resources.md#long-computations-computing-outside-the-lock)
- The algorithm's design: `orb_slam3_fw`'s `algorithms/orb_loop_closing/docs/DESIGN.md`. Its section on testing map merging with `frame_gate` shows how dropping two seconds of images makes tracking start a second map, which loop closing then merges; the graph for it is `graphs/slam_merge_job.graph.yaml`, which reads easily after A6

---

Previous: [A3. Tracking and local mapping](a3-tracking-mapping.md)　Next: [A5. Job mode and evaluation](a5-job-evaluation.md)
