[fw documentation](../README.md) › [Example tutorial](README.md) › 9. Options and observation

# 9. Options, taps and runtime observation

After this step, the graph sets each box's thread count, priority and crash handling, specifies which data to record, and several runtime panels have been used: statistics, parameters and the crash list.

The canvas decides a graph's **structure**. What to record is set in the details panel (9.1); a box's thread count, crash handling and the other options have no interface yet and are written in text (9.2).

> In this step's code blocks, the lines ending in `# ← new` are the ones this step adds; the others are already in the file from earlier steps and show where to paste. The comments do no harm in the file.

## 9.1 Choosing what to record in the interface

Recording has two layers, and a file is written only when both are there:

| Setting | Where | Meaning |
|---|---|---|
| `tap_record: true` | a box's option | **allows** the box to write a recording. On its own it records nothing |
| `record: true` in `taps:` | top level of the graph file | **names** the outputs, resources, behavior-tree traces and keys to record |

A recording file is created when the first piece of data to record arrives, so with `tap_record: true` and no tap with `record: true`, nothing appears under `out/runs/`.

Ticking `record` in the interface writes both, so `tap_record` need not be added by hand. With **nothing running**, select each item below and tick it in the details panel's **Taps** section:

| Select | Tick | Written to `taps:` |
|---|---|---|
| `imu` | `record` of output `imu` | `{ output: imu.imu, record: true }` |
| `wheel` | `record` of output `odom` | `{ output: wheel.odom, record: true }` |
| `gps` | `record` of output `fix` | `{ output: gps.fix, record: true }` |
| `lidar` | `record` of output `cloud` | `{ output: lidar.cloud, record: true }` |
| `ekf` | `record` and `publish` of output `status` | `{ output: ekf.status, record: true, publish: true }` |
| `grid` | `record` of `tap`; answer `5s` when asked for `period` | `{ resource: grid, period: 5s, record: true }` |
| `mission` | `record` of `trace` | `{ trace: mission, record: true }` |

The first `record` ticked in a box adds `tap_record: true` to it if it is not set; afterwards `sense`, `est` and `mission` all have that line. A trace's `checkpoint` and behavior-tree keys have no interface and are added in text in 9.2.

## 9.2 Adding the box options in text

Press the **Open the graph as text** icon at the right of the canvas tab's title bar (or run `fw: Open the graph as text` from the command palette); the graph file opens as text beside it. Make the changes below; the first line of each block is a line already in the file: select that line and paste the whole block over it.

**At the top**, after `ros_distro`:

```yaml
cores: 8   # ← new
```

**The `sense` box** (`tap_record` was added in 9.1):

```yaml
  sense:
    workers: 1   # ← new
```

**The `est` box**, and its `ekf`:

```yaml
  est:
    workers: 3          # ← new
    stop_timeout: 20s   # ← new
```

```yaml
      ekf: { algorithm: Ekf, input_timeout: { gps: 2s } }   # ← new: input_timeout
```

**The `mission` box**:

```yaml
  mission:
    workers: 2            # ← new
    on_crash: restart     # ← new
    restart_backoff: 2s   # ← new
```

**The `io` box**:

```yaml
  io:
    workers: 1               # ← new
    priority: { nice: 10 }   # ← new
```

**In `taps:`**, add `checkpoint` to the `trace` line 9.1 wrote, and add a behavior-tree key at the end:

```yaml
  - { trace: mission, record: true, checkpoint: 2s }   # ← new: checkpoint
  - { key: mission/cmd, record: true }                 # ← new
```

| Option | Effect | Explanation |
|---|---|---|
| `cores`, `workers` | This machine's core count and each box's worker threads; `fw check` warns when the total exceeds `cores` | [Splitting into boxes](../concepts/boxes-ros.md#splitting-into-boxes) |
| `stop_timeout` | How long a stopping box waits for handlers to finish | [Graph file](../reference/graph-file.md) |
| `input_timeout: { gps: 2s }` | When `gps` has no data for more than 2 seconds, the health of `ekf` becomes degraded | [Graph file](../reference/graph-file.md) |
| `on_crash: restart`, `restart_backoff` | The box restarts automatically after a crash | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |
| `priority: { nice: 10 }` | Lowers the priority of the `io` box | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |
| `checkpoint`, `key:` | How often a behavior-tree trace writes its full state, and recording one of the tree's keys | [tap](../concepts/recording.md#tap) |

The `workers` add up to 7, and `opt`'s `THREADS(2)` adds one more: 8, the same as `cores`. After saving, the canvas and the Problems panel update within half a second. Unknown keys in graph and parameter files are always errors, reported with line and column and similar names.

Afterwards `taps:` has 8 lines (their order does not matter):

```yaml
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

The finished graph is equivalent to the example project's [`graphs/nav_live.graph.yaml`](../../../examples/ekf_nav/graphs/nav_live.graph.yaml) without the `drive` box (step 11) and `sim:` and `robots:` (step 12), differing only in the order of keys.

> **Limitation** `cores`, a box's `workers`, `stop_timeout`, `on_crash` and `priority`, and a block's `input_timeout` have no interface; a trace's `checkpoint` and behavior-tree keys in `taps:` are also written in text.

## 9.3 Running and statistics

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

## 9.4 Adjusting parameters while running

A saved parameter file takes effect without a restart. You can also try a new value in a terminal without writing it back to the file yet:

```bash
fw params set config://ekf.yaml#/r_gps 2.0
```

The toolbar has two parts: the square buttons at the top do something (Run, Build, New box and so on); under the line, the rounded labels with an icon, coloured by how serious they are, are **notices**: they are there only while there is something to tell, and pressing one opens its list. Changes not yet written back show a `● N unsaved params` notice. Pressing it lists the old and new values of each file and group:

![The parameter panel: two files, each with one change not yet written back](../../img/ui-params-panel.png)

After checking files or groups, **Commit** writes the new values back to the YAML files, and **Discard** abandons them and returns the running values to the files' content. The outcome shows under the notices: a plain success (such as `✓ 1 change written`) goes by itself after a few seconds; a refused group or a note stays until its `×`. Once everything is written or discarded, the notice and its list go. For the full description, see [Adjusting parameters while running](../concepts/params.md#adjusting-parameters-while-running).

> **Limitation** The panel only handles changes already made; to propose a new value, run `fw params set` in a terminal or edit the YAML file directly.

## 9.5 Crashes and restarts

Change `config/chaos.yaml` to `crash_after_s: 12` and save. After 12 seconds `chaos` makes the `mission` box crash, the box restarts according to `on_crash: restart`, and this repeats; the other three boxes stay `active`. A `✕ N crashes` notice appears in the toolbar; pressing it lists the box, pid and time of each crash; for the cause, see the terminal output:

![The crash list: four crashes of the mission box](../../img/ui-crash-list.png)

This is one purpose of splitting into boxes: the crash of one box does not affect the others. Afterwards, change `crash_after_s` back to `0`.

## Verification

- `fw check graphs/nav.graph.yaml` reports `ok (4 box(es), 20 block(s))`.
- After running for a while and stopping, `out/runs/` has a new folder named by time and graph name, containing the `.mcap` files of the three boxes `sense`, `est` and `mission`. The `io` box sets no `tap_record` and has no tap to record, so it has no file.

## Further reading

- [Graph file](../reference/graph-file.md): every key
- [Boxes and the ROS boundary](../concepts/boxes-ros.md)
- [Debugging](../reference/debugging.md)

---

Previous: [8. The mission](08-mission.md)　Next: [10. Recording and replay](10-replay.md)
