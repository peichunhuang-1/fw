[fw documentation](../README.md) › Concepts

# The editor, statistics and fw_agent

Development uses four tools: the `fw` command line, the graphical editor fw editor, fw viewer for playback and live viewing, and `fw_agent`, which runs in the background. This page describes what each of them is based on and how they connect to each other. For the editor's operations see [Development tools](../reference/tools.md#fw-editor); for the viewer see [fw viewer](recording.md#fw-viewer).

## The manifest: the blocks the tools see

The editor's palette, its type list, its port type checks, and `fw check` are all based on the **manifest**: the description of the built blocks, giving each block's kind, ports, parameter-struct fields and defaults, and the types it uses. The manifest is produced by `colcon build` and listed (as JSON) by `fw manifest`; it merges every package on `AMENT_PREFIX_PATH` that contains fw blocks, and a block name appearing in two packages is an error.

Consequently:

- A newly written block appears in the palette only after it is built and `source install/setup.bash` has run. The editor's `Build now` and the toolbar's build button do exactly this.
- Only built blocks can be placed on the canvas; there are no draft blocks. A block that does not exist yet is created with `New block…`: its ports and handlers are described in the [block editor](../reference/tools.md#the-block-editor), and fw writes a skeleton that compiles.
- Besides the types in the manifest, `fw types` lists types declared in headers under the project's `params/` and `types/` that are not built yet (marked `(not built)`), so a newly generated parameter struct or type can be selected immediately.
- A block's ports are declared in its C++ source, not in the graph file. `Edit block…` changes its registration in the block editor and leaves the handlers' bodies as they are; the canvas follows once the package is built again.

## Graph files and the canvas

The canvas and the text are two views of the same `*.graph.yaml`; after saving, they are synchronized within half a second. Every change made on a graph's canvas is made by [`fw graph edit`](../reference/commands.md), and every change in a tree tab by `fw tree edit`; a terminal or a script can call them for the same result; so the canvas changes files only where `fw` can run. Block positions on the canvas are stored separately in `<graph>.layout.json`, which does not affect execution and is best version-controlled. Real and Sim each have an arrangement of their own, in the same file: moving a node or pressing Auto layout under one leaves the other as it is, and until a graph is arranged under Sim, Sim uses Real's places. **Auto layout** rearranges all nodes with ELK's layered layout, with the robot node alone in the leftmost column and the same result every time for the same graph, and routes every edge with right-angle bends around the nodes; the routes are stored in the layout file as well. Once a node is moved by hand, its edges are routed by the canvas at right angles as it goes, with self-loops and edges running back taken round the outside of the nodes. The data view of the behavior tree editor offers the same **Auto layout** and right-angle edges. When the whole graph is in view and its text is too small, holding Alt (Option on macOS) shows a magnifier at the pointer, which draws the nodes again at nine-tenths of their own size so that their text is legible; Alt with the wheel sets its magnification, and the magnifier icon beside the zoom buttons at the bottom left keeps it shown. The magnifier takes no pointer input and does not appear at zoom levels where the text is already legible; it is available in the graph editor, the behavior tree, and the tree's data view. The Problems panel and `fw check` use the same load-time checks, so a graph without problems on the canvas also passes `fw check`.

**Run** is equivalent to `fw launch`: it runs the same checks first, then generates the launch file and starts it. Output is also written to `.fw/launch/<graph>-<hash>.log` ([Debugging](../guides/debugging.md#log-files)).

A graph cannot be modified while it runs: adding or removing blocks and changing connections require restarting the box. Each box reports the hash of the graph file it is running; when it differs from the editor's current content, the canvas shows "What is running is not this text", and running again applies the changes. Parameters are different and can be hot-reloaded ([Parameters](params.md)).

## Runtime statistics

Selecting a running block makes the details panel list its statistics. Statistics are accumulated in fixed-size counters and histograms, and reading them never delays scheduling; the default queues drop data, and one purpose of the statistics is to make such drops visible.

In a terminal, `fw stats` shows rates, counts and losses ([Commands](../reference/commands.md)).

| Subject | Content |
|---|---|
| Input ports | Values received, values dropped on queue overflow and when draining; **waiting time** (from when data could run to when it started running, the delay caused by scheduling) and **blocked time** (from arrival to when it could run, counted only for data that waited for `latest`), recorded separately |
| Output ports | Values sent; **data age** (the ROS clock when sent minus the timestamp), which includes the sensor and driver latency before the framework |
| Handlers | Calls, exceptions, execution time; `PERIOD` triggers that were merged or dropped |
| `CALLS` and `SERVES` ports | Calls sent and the count of each result, late responses; requests whose turn came only after their timeout and were not executed |
| Cross-box connections | Values sent and received, serialization time and size, losses in transit (gaps in sequence numbers), rejections by reason |
| Taps | Counts and bytes queued, recorded, published, dropped and failed |
| Health | The status and each non-ok source ([Health and error handling](health.md)) |

Latencies are shown as mean, p95 and maximum, with a resolution of about 12%. With fewer than 20 samples, p95 is the maximum, and the sample count is shown.

Data age is meaningful only in real time, with the clock and timestamps synchronized; for algorithms that overwrite timestamps, for `PERIOD` outputs, and for `lossless` replay, the numbers mean something different.

The statistics window is set by the box's `stats_window` (1 s by default), which also decides when degraded caused by exceptions recovers. [Detecting waiting time](algorithm-class.md#detecting-waiting-time) needs at least `detection_min_samples` (20 by default) samples before it judges.

## fw_agent

`fw_agent` is the control channel between running graphs and the tools. The editor's statistics, tap switches, parameter panel and crash list, `fw params`, `fw ps`, `fw stop`, `fw stats`, `fw tap`, `fw crashes`, and the viewer's live view all communicate with the boxes through it.

- **One per machine and user.** It opens only a unix socket readable and writable by that user (`/tmp/fw-$(id -u)/`, or `$XDG_RUNTIME_DIR/fw/` when `XDG_RUNTIME_DIR` is set), opens no network ports, and needs no token. Remote development connects to that machine through VS Code Remote.
- **Started on demand.** Each box at configure, and `fw params` and the editor when used, start it in the background if they cannot find it. It is not part of the launch file, so stopping one launch never stops an agent that other projects are using.
- **Exits when idle.** After 60 seconds without any connection or file write in progress, it exits.
- **Its responsibilities**: holding and writing back parameters (`.fw/pending/`, `.fw/history/`; it is the only writer of these files), recording crashes (`crashes.jsonl`, the last 50), and relaying statistics and tap switches. A restarted box reads only the parameter files, so a graph runs without the agent, only without online parameter adjustment or crash records.
- **No effect on real-time behavior.** A box handles control requests on a separate low-priority thread, and statistics are pushed once per second only while someone subscribes. When a client reads too slowly, the agent skips its statistics, without slowing other connections.
- **Several clients** changing the same parameter at once: the later write overwrites the earlier, and the other clients are notified.

Crash detection does not rely on timeouts: a box tells the agent before exiting normally, and disconnecting without doing so is a crash. A box that hangs without crashing is not covered.

Other programs on the robot that need to activate or deactivate a box do not go through `fw_agent`; they use the standard ROS 2 Lifecycle services, since every box is itself a Lifecycle Node. Commands to algorithms in the graph (for example finishing a mapping run) go through a ROS service entry point that calls a `SERVES` block in the graph ([ROS services and TF](boxes-ros.md#ros-services-and-tf)), which is part of the data flow.

## Extension settings

| Setting | Default | Meaning |
|---|---|---|
| `fw.setupScript` | `install/setup.bash` | The script that provides the fw environment; a relative path starts from the workspace root |
| `fw.baseImage` | Empty (meaning fw's release of this version, `ghcr.io/peichunhuang-1/fw-humble:<extension version>`) | When fw is not installed locally, `fw: New project` creates the project with this image. It only decides which image runs `fw new`; the generated `.devcontainer/Dockerfile` is always based on the release, and to use an fw built on this machine (`fw-humble:<version>`) instead, set `FW_IMAGE` on the host and rebuild the container ([Upgrading fw](../guides/upgrade-fw.md#the-dev-container)) |
| `fw.viewer.live.channelBudgetMB` | 16 | The maximum data kept per channel in the live view; the oldest is dropped first beyond it |
| `fw.viewer.live.totalBudgetMB` | 256 | The maximum data kept in the live view in total |
