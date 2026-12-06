[fw documentation](../README.md) › [Example](README.md) › A5. Job mode and evaluation

# A5. Job mode and evaluation

A4's graph plays the bag at the recorded speed, and frames it cannot keep up with are dropped by the queues' rules, as on the robot. Evaluating the algorithm needs something else: every frame processed, a result that does not depend on how fast the machine is, an end by itself when the data ends, and then a comparison with the ground truth. This chapter makes a graph for evaluation, computes the ATE (absolute trajectory error), and replays the run in fw viewer.

This chapter uses these things for the first time:

- **Lossless playback** and **`mode: job`**
- **Recording**: `tap_record`, `record: true`, `fw rec`
- **fw viewer**'s replay and `fw bt trace`

## A5.1 A graph for evaluation

Save a copy of the graph as `graphs/my_slam_job.graph.yaml`: copy `my_slam.graph.yaml` in the explorer and rename it, or `cp` it in the terminal. Change four places:

**`graphs/my_slam_job.graph.yaml`** (only what differs from `my_slam.graph.yaml`)

```yaml
version: 1
ros_distro: humble
mode: job              # ends by itself at the end of the bag
use_sim_time: true
boxes:
  main:
    workers: 6
    tap_record: true   # the trajectory and the ground truth for tools/ate.py (out/runs/<session>/main-*.mcap)
    ...
edges:
  - config://euroc_eval.yaml -> euroc_mcap_driver.params
  ...
taps:
  - { output: tracking.pose, record: true }
  - { output: tracking.map_to_odom, record: true }
  - { output: euroc_mcap_driver.groundtruth, record: true }
  - { trace: tracking, record: true }        # the trees, for replay (A5.4)
  - { trace: local_mapping, record: true }
```

And a second set of parameters for the driver:

**`config/euroc_eval.yaml`**

```yaml
file: bags://MH_01_easy.mcap
rate: 0           # as fast as the box can process
lossless: true    # evaluation: no frame is dropped
```

- **`lossless: true`**: after each message it sends, the driver waits until the box has processed it before sending the next (A1's `ctx.wait_idle()`), so no frame is dropped. The guarantee covers only the driver's own box, so the whole SLAM sits in the same box as the driver.
- **`rate: 0`**: no waiting for the recorded times; the speed is limited only by the processing.
- **`mode: job`**: when the data ends (the driver calls `eos()`), the end travels downstream along the `trigger` connections; each block processes what is left in its queues, calls its own `ON_EOS` and ends. When every block has ended, the box stops by itself and `fw launch` returns.
- **`tap_record: true`** with the taps' **`record: true`**: the box writes these taps to `out/runs/<time>_<graph name>/main-<run>.mcap`.
- **`trace: <block>`** taps: record the node status changes of a behavior block at each tick, for replaying the trees in A5.4. A tree's trace is recorded only with such a tap; `tap_record` alone does not record it.

The copy is a separate graph rather than a change to `my_slam` because the two serve different purposes: `my_slam` is for watching and tuning live, `my_slam_job` for evaluation. Its name ends in `_slam_job`, so the next section's `tools/ate.py` finds its session without arguments.

A4's graph has two `wake` cycles. `wake` inputs do not count towards the end of the data, so this graph can end in job mode: once the `trigger` inputs have all ended, the trees no longer wait for `loop_result` and `gba_result`. See [Behavior trees: after EOS](../concepts/behavior-tree.md#after-eos).

## A5.2 Running

```bash
fw launch graphs/my_slam_job.graph.yaml
```

When the bag has played, the blocks end in turn. The last lines in the terminal:

```text
[fw_container_main-1] orb_matcher: 3682 pairs, 68.8 matches / pair, 0.569 ms / pair (sub-pixel 0.247), max 1.597 ms
...
[fw_container_main-1] [INFO] [...] [main]: box 'main': every block has ended (EOS)
[fw_container_main-1] loop_closing: 408 keyframes (49 skipped early), detection 0.5 ms mean, 2.0 p95, 2.9 max; candidates loop 478 merge 0; loops 0 (bad 0), merges 0 (aborted 0); regions lost 0
[INFO] [fw_container_main-1]: process has finished cleanly [pid ...]
```

`fw launch` returns with exit code 0. MH_01_easy holds 184 seconds of data; in a container with 8 cores and no GPU it runs in about 2 minutes. It is faster than real time because `rate: 0` does not wait for the recorded times. All 3682 image pairs are processed; none is dropped.

## A5.3 ATE

```bash
python3 tools/ate.py
```

```text
out/runs/<session>/main-<run>.mcap (odom)
poses 3660, ground truth 36382 (1403636580.84–1403636762.74 s), paired 3638, span 0.0–181.9 s
latency sensor stamp -> pose recorded: median 0.0 ms, p95 0.0, max 0.0 (0 in lossless playback, which runs in lockstep)
ATE SE3 : rmse 0.2013 m, mean 0.1863, median 0.1598, max 0.3094
step error: median 1.4 mm, p99 12.3, max 31.9 (at 159.87 s); steps > 10 mm: 54, > 20 mm: 7
ATE Sim3: rmse 0.1573 m, mean 0.1400, median 0.1255, max 0.3711, scale 1.0301
```

- `poses`: the poses read; `paired`: those with a ground truth within `--max-dt` (10 ms by default).
- `ATE SE3`: after a rigid alignment, the RMSE of the position error is about 20 cm. Stereo with an IMU observes the scale, so SE3 is the main number; `Sim3` also estimates a scale (1.03), for reference only.
- `step error`: how each move between two consecutive frames differs from the ground truth's, to find jumps in the poses.

`tools/ate.py` reads `tracking/pose` and the ground truth from the recording, pairs them by time, aligns them with Umeyama (SE3; Sim3 for reference) and prints the RMSE of the position error. It uses only Python's standard library (zstd decompression goes through the system's libzstd) and depends on neither fw nor ROS: the recording is a standard mcap, and the CDR decoding is written in the file too.

**The same input gives the same result**. In lossless playback each frame is sent only once the box is idle, so the order of processing is decided by the data, not by the timing of threads. Run `fw launch` and `tools/ate.py` again and the numbers are exactly the same. After changing the algorithm, run them again: any difference comes from the algorithm alone. The load on the machine does not change the result either: with 16 more loops keeping the CPU busy, the run took about 6 times longer and the numbers were still exactly the same.

To run two evaluations at once on one computer, put them on different ROS domains, for example `ROS_DOMAIN_ID=1 fw launch graphs/my_slam_job.graph.yaml` in the other terminal. Two `use_sim_time` jobs on one domain each receive the `/clock` the other publishes; measured, each processed about 860 fewer image pairs, and the ATE differed from a run on its own.

## A5.4 The recording

```bash
fw rec list
fw rec show <session>
```

```text
session  <session>
graph    my_slam_job
state    done
git      … (with uncommitted changes)
fw       0.1.0, ABI 12/arm64, sim time
size     3.6 MB

recordings:
  main-<run>.mcap  box main  run <run>  3.6 MB  3m04s  done
      /fw/tap/main/euroc_mcap_driver/groundtruth       36382
      /fw/tap/main/local_mapping/_checkpoint           60
      /fw/tap/main/local_mapping/_trace                1233
      /fw/tap/main/local_mapping/_tree_info            1
      /fw/tap/main/tracking/_checkpoint                62
      /fw/tap/main/tracking/_trace                     3682
      /fw/tap/main/tracking/_tree_info                 1
      /fw/tap/main/tracking/map_to_odom                3678
      /fw/tap/main/tracking/pose                       3678

graph and trees (against the project now):
  graph/my_slam_job.graph.yaml                     same
  trees/trees/local_mapping/correct_map.tree.yaml  same
  ...
```

The length `3m04s` is the recording's time (simulated time, the data's time), not how long the run took. The recording carries the graph file, the tree files and the git commit of the run; the `graph and trees` part compares them with the project's files now, and marks `changed` once they have been edited.

The three channels starting with `_` are recorded by the trace taps:

- `_trace`: one message per tick, with the nodes whose status changed in that tick and the nodes that were ticked. tracking ticks once per image pair (3682); local_mapping ticks only when an input wakes it: a new keyframe, or a result sent back by BA or loop closing (1233).
- `_checkpoint`: the whole tree's state, at intervals (of simulated time). A replay applies the traces from the nearest checkpoint instead of rebuilding from the start; when traces are lost, it carries on from the next checkpoint.
- `_tree_info`: the tree's structure (node names, kinds, parents).

With the trace taps added, the ATE and the running time do not change.

Without a graphical interface, `fw bt trace` rebuilds a tree's state at a given time from the recording:

```bash
fw bt trace out/runs/<session>/main-*.mcap --block local_mapping --at 60
```

```text
main/local_mapping  tick 453  stamp 1403636639.463555584 (+59.700000000 s)  activate 1 of 1
tree trees/local_mapping/local_mapping.tree.yaml
NODE                                           KIND                       STATUS  RESULT   LAST TICK
ReactiveSequence                               ReactiveSequence           IDLE    SUCCESS  453        *
  receive_inputs                               SubTree                    IDLE    SUCCESS  453        *
    Sequence                                   Sequence                   IDLE    SUCCESS  453        *
      read_params                              read_params                IDLE    SUCCESS  453        *
      ForceSuccess                             ForceSuccess               IDLE    SKIPPED  453        *
        SkipUnlessUpdated                      SkipUnlessUpdated          IDLE    SKIPPED  453        *
          apply_tracking_edits                 apply_tracking_edits       IDLE    SUCCESS  451
      ...
      ForceSuccess_3                           ForceSuccess               IDLE    SUCCESS  453        *
        SkipUnlessUpdated_3                    SkipUnlessUpdated          IDLE    SUCCESS  453        *
          apply_loop_result                    apply_loop_result          IDLE    SUCCESS  453        *
      ...
  ForceSuccess                                 ForceSuccess               IDLE    SUCCESS  453        *
    Repeat                                     Repeat                     IDLE    FAILURE  453        *
      Sequence                                 Sequence                   IDLE    FAILURE  453        *
        has_new_keyframe                       has_new_keyframe           IDLE    FAILURE  453        *
        process_keyframe                       SubTree                    IDLE    SUCCESS  452
          ...
                    local_bundle_adjustment    LocalBundleAdjustment      IDLE    SUCCESS  452
          ...
                    initialize_imu             InitializeImu              IDLE    SUCCESS  31
          ...
```

- `--at 60` counts seconds (simulated time) from the tree's first trace; what is shown is the last tick not later than that, here tick 453.
- `STATUS` is the node's status at the end of the tick, `RESULT` what it returned the last time it was ticked, and `LAST TICK` that tick's number; `*` marks the nodes ticked in this tick.
- Tick 453 was woken by loop closing's result (`loop_result`): the `apply_loop_result` branch ran, `has_new_keyframe` failed, so `process_keyframe` was not ticked and its nodes keep their results from tick 452 (`local_bundle_adjustment` received the BA's result in tick 452 and returned `SUCCESS`). `initialize_imu` last ran in tick 31: once the IMU is initialized, `is_inertial_uninitialized` fails every time.

Without `--at` the last tick is shown; without `--block`, every tree in the recording.

## A5.5 Replaying in fw viewer

Click this run's session under "fw recordings" below the explorer, and the viewer opens in replay mode:

- One timeline per tree. Drag the timeline; `◀ tick` and `tick ▶` step one tick back or forward.
- `Open tree` in the title bar opens the tree file in the editor bound to this replay: the tree tab becomes read-only and colors the nodes as they were at the cursor. For example, step through `local_mapping`'s timeline one tick at a time: `local_bundle_adjustment` sends the BA problem to `ba_solver` in one tick and returns `RUNNING`; when the result comes back the tree is ticked again, and it returns `SUCCESS`. In both ticks the `receive_inputs` sub-tree runs as usual (a `ReactiveSequence` starts from its first child at every tick). In lossless playback the driver waits for the box to be idle before sending the next message, so each `RUNNING` lasts a single tick.
- Under "Panels" add `/fw/tap/main/tracking/pose`, and press `plot` on `pose.position.x` to draw it.

All of the viewer's operations are in [Recording, playback and replay: fw viewer](../concepts/recording.md#fw-viewer).

## Check

- `fw launch graphs/my_slam_job.graph.yaml` ends by itself with exit code 0.
- `python3 tools/ate.py` prints the same `ATE SE3` as this chapter.

## Further reading

- [Recording, playback and replay](../concepts/recording.md): taps, recordings, `fw rec`, the viewer, offline evaluation and job mode
- [Drivers: data that must not be lost](../concepts/driver.md#data-that-must-not-be-lost)

---

Previous: [A4. Loop closing](a4-loop-closing.md)　Next: [A6. Sub-graph and packaging](a6-subgraph-package.md)
