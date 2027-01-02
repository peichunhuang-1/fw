[fw documentation](../README.md) › Concepts

# Health and error handling

Every block is always in one of three health states: **ok**, **degraded** (still working, but with an anomaly) and **error** (its output can no longer be trusted). The framework only detects and reports; whether an anomaly counts as a failure, and how a failure is handled, is decided by the developer in code and in the graph file. The framework never decides that a block is broken because of how many exceptions it threw, and never retries automatically.

This page adds detail to the "Error handling" section of [Basic concepts](basics.md#error-handling). For the handling of a whole process crashing (`on_crash`), see [Priority and crash handling](boxes-ros.md#priority-and-crash-handling).

## Sources of status

A block's status may come from several sources at once. The block's status is the worst of them, and each source clears only the anomalies it recorded itself:

| Source | When it records | Becomes | When it recovers |
|---|---|---|---|
| `exceptions` | A handler throws; that execution is skipped | degraded | After one full statistics window (`stats_window`, 1 s by default) without another exception |
| `input` | A `trigger` or `sync` port receives no data for longer than `input_timeout` | degraded | When the port receives data |
| `report` | A handler calls `ctx.report(fw::Health::degraded or error, "reason")` | The given status | When `ctx.report(fw::Health::ok, ...)` is called again |
| `driver` | A driver returns without calling `ctx.eos()`, or throws | error | After it runs again |
| `lifecycle` | `ON_DEACTIVATE` or `ON_CLEANUP` throws, or an `on_error: restart` rebuild fails | error | When the next `ON_CONFIGURE` succeeds |
| `ros` | Incompatible QoS at the ROS boundary, a timestamp of 0, an external service not yet available | degraded or error | When the problem disappears |
| `ticks` | The `trigger` or `wake` queue of a behavior block overflows ([Behavior of a behavior block](behavior-tree.md#behavior-of-a-behavior-block)) | degraded | At the next activate |

The statistics list a block's status, with each non-ok source and its message; when the status changes, a line is written to the log:

```text
[WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[INFO] [est]: block 'ekf' reports ok (input)
```

An exception thrown by a handler counts only as degraded. If an exception means the block can no longer be used, catch it in the handler and call `ctx.report(fw::Health::error, "reason")`.

## Deciding by the number of exceptions

One bad image is no reason to restart a block; the tenth within two seconds may be. `ctx.exceptions()` gives a handler the count that the framework keeps anyway, so that the block needs no `try` and no counter of its own:

```cpp
void Detector::on_image(fw::Context& ctx, const fw::Image& image, fw::Optional<Boxes>& boxes) {
    if (ctx.exceptions().recent >= 10)
        return ctx.report(fw::Health::error, "10 exceptions in the last moments");   // on_error acts on it
    boxes = detect(image);   // may throw: this image is skipped and counted
}
```

| | Counts |
|---|---|
| `total` | Since this instance of the block was made. A new instance (`on_error: restart`, or configuring again) begins at 0 |
| `recent` | Those of the statistics window now running and the one before it. It is 0 once the `exceptions` source is ok again |

Both are of the whole block: of all its handlers, and in a behavior tree of all its leaves. The exception that a handler is about to throw is not in them yet. `fw::ReadContext` and `fw::PluginContext` have the same function.

Which of the three to use:

- **Nothing**: a data item that cannot be processed is skipped, and the block is degraded for as long as that goes on. This is enough for most blocks.
- **`ctx.report`** in a `catch`: this exception alone already says what state the block is in, such as a device that is gone.
- **`ctx.exceptions()`**: a single exception is harmless and only their number matters.

## input_timeout

`input_timeout` watches inputs that should keep arriving, and can be set only on `trigger` and `sync` ports:

```yaml
blocks:
  ekf: { algorithm: Ekf, input_timeout: { gps: 2s } }
```

Timing starts at activate and restarts with every value received. Time follows the box's ROS clock, so pausing or slowing a replay causes no false reports. Once the port receives the end of its data (EOS), or the block itself has ended, timing stops, and a timeout already recorded is also cleared, because a normal end of the upstream is not an anomaly.

When another box crashes and is not restarted, a port receiving its data that has an `input_timeout` becomes degraded after the timeout; this is one way to learn that an upstream has disappeared.

## Publishing: /diagnostics

Each box publishes the health of its blocks to the ROS standard `/diagnostics` (`diagnostic_msgs/DiagnosticArray`), one entry per block, with ok, degraded and error mapped to OK, WARN and ERROR, and each non-ok source attached. It publishes immediately when a status changes, and once per second otherwise. Tools such as `rqt_robot_monitor` can display it directly:

```bash
ros2 topic echo /diagnostics
```

While running, the canvas of fw editor also colors blocks by status, and the details panel lists each source's message.

## on_error: after entering error

The `on_error` of each block instance in the graph file decides what happens when it enters **error**. degraded does not trigger it.

```yaml
imu:      { driver: imu, on_error: restart, restart_backoff: 2s }
tracking: { algorithm: tracking, on_error: stop_box }
export:   { algorithm: map_export }                    # on_error: report (the default)
```

| Value | Behavior |
|---|---|
| `report` | The default. Only reports |
| `stop_box` | The whole box stops normally (deactivate, after the data already in the box is processed) and stays inactive, with box status error. The process does not exit and can be activated again from outside through ROS 2 Lifecycle. Under `mode: job` it exits with code 4 |
| `restart` | Rebuilds this block within the same process; see below |

`stop_box` is the normal procedure for known problems and is separate from crashes: crashes are handled by `on_crash`, and the process is restarted.

When a single block is selected on the canvas, the `on_error` menu in the details panel sets this value directly. Choosing `restart` asks for `restart_backoff`, and then shows `max_restarts` and `restart_window`. Changing back to `report` removes the `on_error` key, and changing to `report` or `stop_box` also removes `restart_backoff`, `max_restarts` and `restart_window`. `restart` cannot be chosen for ROS boundary blocks or for blocks that declare `OPTIONS(RESTART_PROCESS)`.

### restart

`restart` requires `restart_backoff` as well; the framework does not decide how long to wait. `max_restarts` and `restart_window` are optional and mean the same as for a box's `on_crash`; without them there is no limit, but there is a backoff between restarts. Beyond the limit, restarting stops and the block stays in error. Restarts take place only while the box is active.

- **driver**: after the backoff, the driver function runs again on a new thread.
- **algorithm**: the block first stops taking new data (data keeps queuing); after the backoff it waits for the current handler to finish, then calls the old instance's `ON_DEACTIVATE` and `ON_CLEANUP` and destroys it, constructs a new instance, calls `ON_CONFIGURE` and `ON_ACTIVATE`, and resumes taking data. A failed initialization of the new instance counts as a failed restart and is retried after the backoff.

A restart keeps **what the framework holds**: input queues, `latest` values, statistics (with the number and times of restarts added), and call requests not yet taken. **The block's own member variables start over.** Late call responses to requests sent by the old instance are not given to the new instance.

If the current handler has not finished within `stop_timeout`, the framework abandons this restart and makes no further attempts, and the block stays in error; only restarting the whole box helps then.

ROS boundary blocks, and blocks that declare `OPTIONS(RESTART_PROCESS)`, cannot set `restart`; doing so is a load error. The former have no instance to rebuild; the latter use global or static state the framework cannot clear, so rebuilding within the same process would not be clean.

## Stopping

When a box receives a stop request (Ctrl-C, the end of `fw launch`, an external deactivate request through Lifecycle), it **stops normally** in the following order:

1. Stop the sources of data: drivers, timers, and ROS service entry points accepting new requests.
2. Process the data already in the box.
3. Call each block's `ON_DEACTIVATE`.

All of this together must not exceed the box's `stop_timeout` (5 s by default). Boxes with long-running handlers (such as global optimization) should raise it; the `est` box of `ekf_nav` sets 20 s. When it is exceeded, the box's process exits with code 3, because threads cannot be terminated forcibly; this is the only way of stopping that loses data already in the box, and it is abnormal. Items in the tap queue that could not be recorded in time are dropped and counted, but they are observation records, not data in the box.

When a stopped box is activated again (deactivate → activate), blocks' internal state and `latest` values are kept. Kept state may be stale, for example a filter's last time; time-sensitive algorithms should reset themselves in `ON_ACTIVATE`. Configuring again after cleanup, by contrast, is a clean restart: all block instances, resources, queues and `latest` values are created anew.

For the exit codes of `fw launch`, see [Offline evaluation and job mode](recording.md#offline-evaluation-and-job-mode).
