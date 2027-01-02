[fw documentation](../README.md) › Guides

# Debugging

## Where to start

| Symptom | Check first |
|---|---|
| The graph does not start | The output of `fw check <graph>`, or the errors at the start of `fw launch` |
| A block is not found | Whether you rebuilt and ran `source install/setup.bash`; list every known block with `fw manifest` |
| A block is never called | [A handler never runs](#a-handler-never-runs) |
| Data goes missing | `fw stats`: lost and dropped; [Data goes missing](#data-goes-missing) |
| Internal values are wrong | [A value looks wrong](#a-value-looks-wrong) |
| SCHED_FIFO or "late" warnings | [Realtime warnings](#realtime-warnings) |
| Abnormal health status | `ros2 topic echo /diagnostics` |
| Changing a parameter has no effect | Whether the parameter is used only in `ON_CONFIGURE`; whether `fw params diff` shows pending changes |
| `ON_EOS` is never called | Whether the upstream really ends. Ctrl-C is not an end of data |
| A job does not end | Whether a driver does not call `ctx.eos()`, or the graph has ROS inputs |
| Stopping takes long after Ctrl-C | Whether a driver is blocked in a read without a timeout |
| The canvas says "Box … did not start" or "ended with exit code …" | What follows the colon is that box's error. The other boxes run on without its data, and in lockstep the world waits for it at every step. Fix it, press Stop, then Run again |
| A process disappears | `fw crashes`, the exit code, the crash log, gdb (see below) |
| A tree produces no output | Whether a required input of a leaf never has a value; `missing_input` in the statistics |
| A tree's root stays RUNNING | Whether new data causes ticks ([Tree files](../concepts/behavior-tree.md#tree-files)) |
| A graph, tree or recording tab stays on "Loading…", or says it could not be drawn | Close the tab and open it again, or press **Draw again**; the file is not changed. If it comes back, the Output panel has the error: channel `fw`, or `fw viewer` for a recording |
| A project was deleted and made again at the same path, and VS Code shows no files in its container | That is the old project's container, which still mounts the deleted folder; the files are all there on the host. Run **Dev Containers: Rebuild Container** in that window. fw-host's `fw: New project…` finds such an old container when it creates a project and asks whether to remove it |
| The editor itself misbehaves | The `fw` channel of the Output panel; the Console of `Developer: Toggle Developer Tools` |

## A handler never runs

Work down the list; each step rules out one cause.

1. **Ask `fw check`.** Run `fw check --explain <graph>`. These warnings each name a handler that cannot run:
   - `input 'b.x' is not connected; its handler is never triggered by it`: connect the trigger input, or remove it from the block.
   - `latest input 'b.x' is not connected and has no INIT; handler 'on_y' will never run`: a handler runs only once each `latest` input it uses has a value. Connect it, give it an `INIT`, or make it optional ([latest ports](../concepts/algorithm-function.md#latest-ports)).
   - `sync input 'b.x' is not connected; its group could never align`: every input of a `sync` group must be connected ([sync](../concepts/algorithm-function.md#sync)).

   `fw explain <code>` explains a code in more depth, and `fw explain --list` lists them; [Error messages](../reference/errors.md) covers the compiler's and the loader's messages.
2. **Look at the counts while it runs.** Click the block on the canvas: its details panel shows each port's rate and count. If the trigger input's count stays at 0, the problem is upstream: click the block feeding it and check its output count, and so on back to the source.
3. **Check the box's state.** The box's header shows its lifecycle state. Data that reaches a box that is not `active` is turned away; the box's report at the end of the input says `turned away (box not active, wrong type or malformed)`.
4. **For `sync` inputs, check the stamps.** A group forms only when the stamps of all its inputs line up. If they never do, the run warns once: `sync block 'b': items are being dropped and no group of 'left', 'right' has formed yet; check that the stamps of these ports line up`. A ROS input with `stamp: header` drops messages whose `header.stamp` is 0, and says `received header.stamp 0 and dropped it`; set `stamp: header_or_receive` on that input.
5. **For a block in a group, check the group.** A group's blocks run on the group's cycle; the group's details panel shows its cycles and late starts ([Control loops](../concepts/control-loop.md#jitter-and-overruns)).

## Data goes missing

- When an input ends, its box reports what it lost: `box 'b' lost N of its message(s) (received M): ...`. Each cause is named:
  - `dropped by full input queues (b.x 12)`: that input's queue is too short for the rate it receives. Raise it in the graph file, `queue: { x: 8 }` on the block ([Graph file](../reference/graph-file.md)), or in the block with `QUEUE` ([Queues](../concepts/algorithm-function.md#queues)). The default depth is 1.
  - `dropped at the ROS boundary (waiting for a worker; more workers would take them)`: raise the box's `workers`.
  - `lost on the way (sequence gaps, or not arrived within eos_timeout)`: a cross-box connection lost messages, or the end came before they arrived.
- While it runs, the details panel shows each input's drop count.
- A feedback loop with queue depth 1 drops by design: `fw check` warns `R5: trigger input 'b.x' is on a cycle with queue depth 1; feedback events may be dropped`.

## A value looks wrong

1. Tap the output. In the block's details panel, tick **publish** under its taps, or run `fw tap --output <block>.<port> --publish on`, then read it: `ros2 topic echo /fw/tap/<box>/<block>/<port>` ([tap](../concepts/recording.md#tap)).
2. To see it over time, tick **record** instead (the box needs `tap_record: true`; the switch writes it). Each run then leaves a recording under `out/runs/`: open it in fw viewer and plot the port ([fw viewer](../concepts/recording.md#fw-viewer)).
3. Inside a block, `printf` and `fflush(stdout)`; the output is in the run's log (below).

## Realtime warnings

- `cannot use realtime scheduling (SCHED_FIFO 80): Operation not permitted; grant it with ...`: the container is not allowed realtime priority, and the group runs with normal scheduling. `fw new` writes `"--cap-add=SYS_NICE"` and `"--ulimit=rtprio=99"` into `runArgs` in `.devcontainer/devcontainer.json`; if they are missing, add them and run `Dev Containers: Rebuild Container`.
- `a cycle started 0.4 ms late, more than 10% of its period of 2 ms`: the group's thread was not scheduled in time. Expect it without realtime priority, or on a loaded machine. The threshold is the group's `jitter_warn`, 10% by default ([Jitter and overruns](../concepts/control-loop.md#jitter-and-overruns)).

## The build fails or a block is missing

- `no sources under drivers/, algorithms/, ...`: the project has no `.cpp` of a block at all; `fw_add_blocks()` needs at least one.
- `-- GLOB mismatch!` in the build's output is CMake noticing new files, not an error.
- A block is not in `fw manifest`: build, then `source install/setup.bash` in that terminal. The canvas's **Build** builds, and the palette shows the new blocks once it is done.
- A block of an installed package is missing: `fw packages` lists each package with its `abi=`, and one built on another fw ABI with `! ABI mismatch: ...`. Rebuild that package on this fw, or install its release for this fw.

## Log files

| Content | Location |
|---|---|
| Output of Run from the canvas | `<project>/.fw/launch/<graph>-<hash>.log`; the five runs before it are `<graph>-<hash>.1.log` (the latest of them) to `.5.log` |
| The launch file generated at run time | `<project>/.fw/launch/<the graph's folder in the project>/<graph>.launch.py`, for example `.fw/launch/graphs/nav_live.launch.py` (those generated by `fw launch --no-run` and "Export the launch file" are next to the graph file) |
| ROS launch logs | `~/.ros/log/` |
| The log of `fw_agent` | `/tmp/fw-$(id -u)/agent.log` (in `$XDG_RUNTIME_DIR/fw/` when `XDG_RUNTIME_DIR` is set) |
| The crash log (the last 50 entries) | `crashes.jsonl` in the same folder |
| colcon build logs | `<project>/log/latest_build/<project>/stdout_stderr.log` |

Rebuilding the container clears `/tmp` and `~/.ros`, while `.fw/` in the project is kept.

## Using gdb

1. Make sure the development container has ptrace permission: `runArgs` in `.devcontainer/devcontainer.json` must include `"--cap-add=SYS_PTRACE"`; after changing it, run `Dev Containers: Rebuild Container`. Without it, gdb reports `ptrace: Inappropriate ioctl for device`.
2. Build with debug symbols, and install gdb:

   ```bash
   sudo apt-get update && sudo apt-get install -y gdb
   colcon build --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo && source install/setup.bash
   ```

3. Each box has two processes: the outer one supervises and restarts, and the inner one, which actually runs the blocks, has the `--child` argument. Attach to the inner one:

   ```bash
   sudo gdb -q -p "$(pgrep -f -- '--child.*--box est' | head -1)" -ex 'handle SIGPIPE nostop' -ex continue
   ```

Do not start `fw_container` directly under gdb: the outer process forks the inner one, which stays in the background after gdb exits. The framework in the base image is a Release build, so inside the framework only function names are visible, without line numbers.

## Reporting problems

When reporting a problem with the framework, include: the steps to reproduce it and the graph file; the output of `fw check <graph>`; the output of `fw launch` (or `.fw/launch/*.log`) and its exit code; on a crash, `crashes.jsonl` and gdb's `bt`; and the environment (`docker image inspect ghcr.io/peichunhuang-1/fw-humble:<version> --format '{{.Architecture}} {{.Created}}'`, and whether the host is macOS or Linux). For editor problems, also include the contents of the `fw` channel of the Output panel and of the Developer Tools Console.
