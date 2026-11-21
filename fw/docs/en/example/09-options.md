[fw documentation](../README.md) › [Example tutorial](README.md) › 9. Options and observation

# 9. Options, taps and runtime observation

After this step, the graph sets each box's thread count, priority and crash handling, specifies which data to record, and several runtime panels have been used: statistics, parameters and the crash list.

The canvas decides a graph's **structure**; the **options** of each block, box and resource are filled in text mode.

## 9.1 Adding options in text mode

Press the button at the top right of the canvas to switch to text, and add the following. The names on the `reset` and `ros` lines and the options of the two resources were written in earlier steps and are listed here as well:

```yaml
cores: 8
boxes:
  sense:
    workers: 1
    tap_record: true
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks:
      ekf:   { algorithm: Ekf, input_timeout: { gps: 2s } }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
    resources:
      grid:  { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
taps:
  - { output: imu.imu, record: true }
  - { output: wheel.odom, record: true }
  - { output: gps.fix, record: true }
  - { output: lidar.cloud, record: true }
  - { output: ekf.status, record: true, publish: true }
  - { resource: grid, period: 5s, record: true }
  - { trace: mission, record: true, checkpoint: 2s }
  - { key: mission/cmd, record: true }
```

| Option | Effect | Explanation |
|---|---|---|
| `cores`, `workers` | This machine's core count and each box's worker threads; `fw check` warns when the total exceeds `cores` | [Splitting into boxes](../concepts/boxes-ros.md#splitting-into-boxes) |
| `stop_timeout` | How long a stopping box waits for handlers to finish | [Graph file](../reference/graph-file.md) |
| `input_timeout: { gps: 2s }` | When `gps` has no data for more than 2 seconds, the health of `ekf` becomes degraded | [Graph file](../reference/graph-file.md) |
| `on_crash: restart`, `restart_backoff` | The box restarts automatically after a crash | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |
| `priority: { nice: 10 }` | Lowers the priority of the `io` box | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |
| `tap_record: true` and `taps:` | The box writes a recording, and the outputs, resources, behavior-tree traces and keys to record | [tap](../concepts/recording.md#tap) |

After saving, the canvas and the Problems panel update within half a second. Unknown keys in graph and parameter files are always errors, reported with line and column and similar names. The finished graph is equivalent to the example project's [`graphs/nav_live.graph.yaml`](../../../examples/ekf_nav/graphs/nav_live.graph.yaml), differing only in the order of keys.

> **Limitation** `input_timeout`, a box's `workers` and `on_crash`, a resource's `policy` and `store`, and `cores` have no corresponding interface. `taps:` can be set in the details panel when nothing runs: select a block or resource and check `record` or `publish` for an output, a resource or a behavior tree's trace, and the item is written to the graph file's `taps:`. Turning on `record` also adds `tap_record: true` to the box if the box does not set it. A resource tap asks for its `period`. `checkpoint` and behavior tree keys are still written in text.

## 9.2 Running and statistics

Return to the canvas and press **Run**. The titles of the four boxes show `active` in turn, and the toolbar shows the thread budget as `8 / 8 cores`. Select `ekf`: the details panel lists the rate of each input and output and the mean and maximum execution time of each handler, and the lower half of the panel lists each handler's trigger source, `USES` and `EMITS`:

![The nav graph running, with the details panel of ekf; each output has the two switches record and publish](../../img/ui-run-details.png)

The `record` and `publish` below each output are the tap switches: items already listed in the graph file's `taps:` are checked by default, and the others can be turned on temporarily while running. The terminal also shows each box's log, for example the GPS timeout set by `input_timeout` (`dropout_every` in `config/sensors/gps.yaml` makes the GPS drop out for 3 seconds every two minutes):

```text
[fw_container_est-1] [WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[fw_container_est-1] [INFO] [est]: block 'ekf' reports ok (input)
```

Changing the graph file while it runs does not affect the running graph; the canvas indicates "What is running is not this text", and running again applies the changes.

`fw check` raises several warnings about `ON_EOS` for this graph:

```text
warning: 'ekf' (Ekf): ON_EOS is never called: ekf (ends) waits for ekf.on_reset waits for reset.call (calls), which never ends. To finish at the end of the data, run a graph without it (mode: job), or do the work in ON_DEACTIVATE
```

This is expected: the service the EKF provides is connected to a ROS service entry point that never ends, so this live graph has no end of data. The offline evaluation in the next step uses `ON_EOS`.

## 9.3 Adjusting parameters while running

A saved parameter file takes effect without a restart. You can also try a new value in a terminal without writing it back to the file yet:

```bash
fw params set config://ekf.yaml#/r_gps 2.0
```

Changes not yet written back make the toolbar show `N unsaved params`. Pressing it lists the old and new values of each file and group:

![The parameter panel: two files, each with one change not yet written back](../../img/ui-params-panel.png)

After checking files or groups, **Commit** writes the new values back to the YAML files, and **Discard** abandons them and returns the running values to the files' content. For the full description, see [Adjusting parameters while running](../concepts/params.md#adjusting-parameters-while-running).

> **Limitation** The panel only handles changes already made; to propose a new value, run `fw params set` in a terminal or edit the YAML file directly.

## 9.4 Crashes and restarts

Change `config/chaos.yaml` to `crash_after_s: 12` and save. After 12 seconds `chaos` makes the `mission` box crash, the box restarts according to `on_crash: restart`, and this repeats; the other three boxes stay `active`. The toolbar shows `N crashes`, listing the box, pid and time of each crash; for the cause, see the terminal output:

![The crash list: four crashes of the mission box](../../img/ui-crash-list.png)

This is one purpose of splitting into boxes: the crash of one box does not affect the others. Afterwards, change `crash_after_s` back to `0`.

## Verification

- `fw check graphs/nav.graph.yaml` reports `ok (4 box(es), 19 block(s))`.
- After running for a while and stopping, `out/runs/` has a new folder named by time and graph name, containing the `.mcap` files of the three boxes `sense`, `est` and `mission`.

## Further reading

- [Graph file](../reference/graph-file.md): every key
- [Boxes and the ROS boundary](../concepts/boxes-ros.md)
- [Debugging](../reference/debugging.md)

---

Previous: [8. The mission](08-mission.md)　Next: [10. Recording and replay](10-replay.md)
