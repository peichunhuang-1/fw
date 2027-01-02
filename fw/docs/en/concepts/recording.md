[fw documentation](../README.md) › Concepts

# Recording, playback and replay

## tap

Connections within a box are not ROS topics, so external tools cannot observe their data. A **tap** brings data out of the graph: it publishes it as a ROS topic, records it to an mcap file, or streams it to fw viewer. A tap serializes only while it is on and costs nothing otherwise.

Taps are written in `taps:` at the top level of the graph file. The settings of `nav_live.graph.yaml`:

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

| Key | Meaning |
|---|---|
| `output: instance.port` | Observes an output |
| `resource: name`, `period: 5s` | Observes a resource periodically; `period` is required |
| `trace: <behavior block>` | The state changes of a behavior tree on every tick. `checkpoint` is the interval of complete states (3 s by default); shorter intervals make seeking during playback faster and files larger |
| `key: <block>/<key>` | One key of a behavior tree, one record per write. Keys inside a subtree are written `mission/patrol/goal` |
| `publish: true` | Publishes to `/fw/tap/<box>/<block>/<port>`; a tree's trace to `.../bt/trace`, `.../bt/tree_info` and `.../bt/checkpoint`, a key to `.../key/<key>` (in a recording they are still `_trace` and so on, and `_key/<key>`) |
| `record: true` | Records to the recording of the owning box; that box must set `tap_record: true` |

A tapped type must have a `.msg` form or declare a `VIEW` ([VIEW](types.md#view)). Basic types such as `fw/int32` and `fw/float64` and ordinary in-process types cannot be tapped; to observe such values, view the statistics in the editor or have the block output a message type as well. `grid` above is an in-process type, and what is recorded is the `GridSummary` its `VIEW` produces.

Published taps can be observed directly with ROS tools:

```bash
ros2 topic echo --once /fw/tap/est/ekf/status
```

`/fw/tap/<box>/...` are taps, carrying the original type; `/_fw/<box>/...` are the cross-box connections themselves, carrying the framework's envelope, and `ros2 topic list` leaves them out ([Names of topics and services](boxes-ros.md#names-of-topics-and-services)). Do not confuse the two.

Serialization, recording and publishing of taps take place on each box's own background thread; when a handler sends an output, only a reference to the message is put in the box's tap queue. The queue depth is the box's `tap_queue` (256 by default); the queue stores references, but it keeps large objects such as images in memory. When the queue is full, items are dropped and counted as `dropped` in the tap statistics, with one warning in the log. Items in the queue count as unfinished work: a `lossless` driver and job mode both wait until they are recorded. When stopping, the box waits for the queue to drain within what remains of `stop_timeout`; items not processed in time are dropped and counted.

While a tap is on, the tap queue also holds the message, so a downstream block receiving by value is no longer its only holder, and large data may be copied instead of handed over ([Data ownership and zero copy](basics.md#data-ownership-and-zero-copy)).

## Recordings

Each `fw launch` is one **session**. Every box with `tap_record: true` writes one file:

```text
out/runs/<time>_<graph name>/<box>-<run>.mcap
```

Recordings are self-describing: each file includes the graph file, tree files, relevant manifests and run information (git commit and so on) as they were at recording time, so the mcap file alone suffices to interpret and play it back completely on another computer. The content is standard mcap (`ros2msg` schema, CDR encoding).

While recording, a file is named `.mcap.partial` and is renamed to `.mcap` only on a normal exit. The recorder writes data to disk at least once per second, so even if the process is killed, only about the last second is lost; the remaining `.partial` file is repaired with `fw rec recover`.

When the disk is full, the messages that do not fit are lost, but the box keeps running: the first failure is logged, and later ones are added to the failure count in the tap's statistics. Recording continues once there is space again, and the file stays intact.

The data is compressed with zstd. A large message (768 KB or more, such as a camera image) that would shrink by less than a fifth is stored as it is, to save CPU.

Sessions are managed with `fw rec` and specified by full name or a unique prefix:

```bash
fw rec list                               # every session: time, graph, boxes, length, size, state
fw rec list --since 2d --graph nav_live
fw rec show 20261114-0843                 # its files and channels; whether its graph and tree files differ from the project now
fw rec topics bags/drive.mcap             # the topics of any mcap file (it need not be a session): type and number of messages
fw rec mv 20261114-0843 tuned_r_gps       # renames it (in the same place)
fw rec note 20261114-0843 "tuned r_gps"   # appends to the session's notes.md
fw rec recover 20261114-0843              # repairs an interrupted .mcap.partial into a .mcap
fw rec rm 20261114-0843 --yes             # without --yes, only lists what would be removed
fw rec prune --keep 20 --yes              # or --older-than 7d
```

Recordings are written under the runtime folder's `out/runs/`: the project itself for `fw launch` and the editor's Run; `~/.local/share/fw/<package>` when an installed package runs with `ros2 launch`; `FW_RUNTIME_DIR` when it is set ([Files and URIs](files.md)). `fw rec` looks in the project, `FW_RUNTIME_DIR` and `~/.local/share/fw/<the project's package name>` in that order, so the `fw rec show <session>` suggested at the end of a run finds the session from the project folder; a session not in the project has an extra `IN` column in `fw rec list` saying where it is. `--all` also lists every package's recordings under `~/.local/share/fw/` (not `assets/`, the shared robots and worlds, which is why no package may be named `assets`), and `--runtime-dir <dir>` looks only in the given folder. Before renaming, `fw rec mv` writes the graph and start time the old name told into the session's `session.yaml`, so the `--graph` filter and the time stay right after the rename. A session still being recorded cannot be renamed or removed.

A session's state is `done`, `recording` (still being written) or `interrupted` (the process did not exit normally). After running `nav_live.graph.yaml` for about 50 seconds, `fw rec show` outputs the following (excerpt):

```text
session  20261114-005113_nav_live
in       /workspaces/ekf_nav/out/runs/20261114-005113_nav_live
graph    nav_live
state    done
size     11.4 MB

recordings:
  est-675c571a.mcap  box est  run 675c571a1be6967d  174.6 KB  49.8s  done
      /fw/tap/est/ekf/status                           2489
      /fw/tap/est/grid                                 9
  mission-2e7d909a.mcap  box mission  run 2e7d909a55f30898  179.3 KB  49.8s  done
      /fw/tap/mission/mission/_checkpoint              25
      /fw/tap/mission/mission/_key/cmd                 2490
      /fw/tap/mission/mission/_trace                   2490
      /fw/tap/mission/mission/_tree_info               1
  sense-ae97286b.mcap  box sense  run ae97286bd7d0efd4  11.1 MB  49.8s  done
      /fw/tap/sense/gps/fix                            233
      /fw/tap/sense/imu/imu                            8200
      /fw/tap/sense/lidar/cloud                        487
      /fw/tap/sense/wheel/odom                         2364
```

Without a graphical interface, `fw bt trace` reconstructs the state of a behavior tree at a given moment from a recording. Below is the mission tree 10 seconds after starting: the robot is heading for the first waypoint, and the charging subtree has not run yet.

```text
$ fw bt trace out/runs/<session>/mission-*.mcap --block mission --at 10
mission/mission  tick 501  stamp 1794617483.798280840 (+9.998812713 s)  activate 1 of 1  root RUNNING since tick 1
tree trees/mission.tree.yaml
NODE                          KIND                  STATUS   RESULT   LAST TICK
Fallback                      Fallback              RUNNING  RUNNING  501        *
  ReactiveSequence            ReactiveSequence      RUNNING  RUNNING  501        *
    battery_ok                battery_ok            IDLE     SUCCESS  501        *
    patrol                    SubTree               RUNNING  RUNNING  501        *
      Sequence                Sequence              RUNNING  RUNNING  501        *
        next_goal             next_goal             SUCCESS  SUCCESS  1
        RetryUntilSuccessful  RetryUntilSuccessful  RUNNING  RUNNING  501        *
          Timeout             Timeout               RUNNING  RUNNING  501        *
            GoTo              GoTo                  RUNNING  RUNNING  501        *
  dock                        SubTree               IDLE     -        -
    Sequence                  Sequence              IDLE     -        -
      Sleep                   Sleep                 IDLE     -        -
      Charge                  Charge                IDLE     -        -
```

## fw viewer

fw viewer is a separate VS Code extension for playing back recordings and viewing running graphs. It only reads data and never modifies graph files; playback alone requires no Docker, ROS or fw editor.

**Playback.** Selecting an `.mcap` file in the Explorer opens it in the viewer. "fw recordings" below the Explorer lists the sessions in `out/runs/`; selecting a session puts all of its files into one playback.

When `fw` is found (the window's `PATH`, or the project's setup script, `fw.setupScript`), the list is what `fw rec list` finds: besides the project, the recordings in `FW_RUNTIME_DIR` and `~/.local/share/fw/<package>`, grouped by place, with each group's full path beside its name; with one place only there are no groups. Each session shows its graph, boxes, length, size, state and the first line of its notes. The context menu has **Rename…** (`fw rec mv`), **Add Note…** (`fw rec note`), **Recover** (only for one that ended abnormally, `fw rec recover`), **Delete** (`fw rec rm`; several can be selected, and they are removed for good once confirmed, not moved to the trash), **Reveal in File Manager** and **Copy Path**; recordings outside a session can be renamed and deleted too. **Remove Old Recordings…**, in the view's title menu and in a place's context menu, is `fw rec prune`: it asks how many to keep or how old they may be, lists what would go, and removes it once confirmed. A session still being recorded cannot be renamed or deleted. Without `fw`, only each workspace folder's `out/` is listed, to open but not to manage.

| Action | How |
|---|---|
| Moving in time | Drag the timeline; `◀ tick` / `tick ▶` step one tick; `⇤ root` / `root ⇥` jump to the previous or next completion of the root; playback speed 0.25×–8×. The ← and → keys step, and the space bar plays |
| Behavior trees | One timeline per behavior block. `Open tree` in the title bar opens the tree file in the editor and binds it to this playback (requires fw editor) |
| Data | Choose topics in the "Panels" row to add panels: message tree, image (`Image`, `CompressedImage`), 3D (`PointCloud2`). `plot` on a numeric field of the message tree draws a curve. An image is zoomed with the wheel and panned by dragging; a double click shows it whole again |
| Layout | Kept on this machine by default; "Save layout" writes it to `graphs/<graph name>.viewer.json`, which can be version-controlled |

Gaps marked on the timeline mean the trace was interrupted (the tap was turned on during the run, or the queue dropped data); it resumes at the next checkpoint.

With fw editor installed, the instance drop-down of the tree tab gains "replay \<session\> · mission/mission". When selected, the tree tab becomes read-only and colors nodes according to the moment under the cursor; the data view shows each key's value at that time (requires a key tap recording that key). When the tree file in the recording differs from the project's current one, the tab says so and can open the version in the recording.

**Live view.** While a graph runs, expanding **Live** under "fw recordings" lists the running graphs and the session folder each records to; selecting one opens the live panel. Once a graph ends, its recordings appear in the list by themselves. While a graph runs, the editor's toolbar shows the folder it records to as well (`● <session>`), which opens it in the file manager; the dot is red when a running box records (`tap_record: true`), gray when none does: the folder then stays empty and is removed when the run ends. It works like playback, with data streamed from each box through `fw_agent`:

- The traces of all behavior trees are streamed as soon as it opens. Other items are checked in the list at the top, or turned on automatically when a topic's panel is opened; they need not be written in `taps:` beforehand, and the graph file is not modified. Resources require an existing tap with a `period`.
- The cursor follows the newest data by default. Dragging, stepping or playing stops following; `back to live` returns.
- Panels keep only the most recent data (16 MB per channel, 256 MB in total, adjustable in the settings). For long-term storage use `tap_record`.
- Streams nobody is watching are closed automatically: one opened for a panel stops when the last panel of its topic closes; one checked in the list keeps streaming until unchecked; closing the live panel stops them all.
- The panel is updated about every 500 ms. While its tab is in the background it is not updated; data is still kept, and the panel is brought up to date as soon as the tab is shown again. When the window holds so much that an update takes long, updates are spaced further apart, keeping the live view within a fifth of a core.

**Remote connections.** Used over Remote SSH or Dev Containers, the viewer runs on the remote side: files are read, decoded and streamed there, and only what the panels draw crosses the connection to this machine. To stay smooth over a slow connection:

- Each image, 3D and message panel has one frame in transit at a time. Cursor moves before the previous frame is drawn are not queued; once it is drawn, the frame at the cursor's current position is sent, so a slow connection lowers the update rate without delay building up.
- An uncompressed `Image` is reduced to the panel's size in CSS pixels before it is sent (each k × k pixels averaged; on a high-density screen about half its device pixels a side); the panel shows the original and the sent size. When zoomed in, the original size is sent. The image's own channels are sent, one byte each: 3 bytes a pixel for `rgb8` and `bgr8`, and 1 byte for `mono8`, `mono16`, `16UC1` and `32FC1`, scaled to 8-bit grey; they are made RGBA for drawing on this machine. A `CompressedImage` is sent as it is.
- The points a 3D panel is sent follow its size in CSS pixels (at least 100,000 points and at most 2,000,000), sampled evenly above that. Positions are sent as 16-bit steps over the cloud's extent, 8 bytes a point; when the extent exceeds 655 m and the steps would be larger than 1 cm, the original floating-point values are sent. Points whose positions are not finite numbers are not sent.
- While playing, the cursor is counted on by this machine, and the remote side's position only corrects it: when the connection stalls for a moment the cursor and the time go on instead of stopping and jumping, and the panels catch up once it is back. After 2 s without a message from the remote side the cursor waits.
- In the live view, curves send only the points that are new; points that leave the window are removed on this machine.

**Foxglove and Lichtblick.** Recordings are standard mcap, which [Foxglove](https://foxglove.dev) and [Lichtblick](https://github.com/lichtblick-suite/lichtblick) open directly; they suit panels the viewer lacks (maps, TF). They have no behavior-tree panel. fw opens no network ports; to observe live with these tools, run `foxglove_bridge` in the container yourself and set the taps to watch to `publish: true`.

## Replay

Replacing the sensors with a recording lets the same data run repeatedly without hardware. mcap files are read by a special kind of driver that only declares ports and types:

**`drivers/sense_bag/sense_bag.cpp`**

```cpp
#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four fake sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
```

The graph specifies the file and the channel in the file for each port:

```yaml
use_sim_time: true
boxes:
  est:
    blocks:
      bag: { driver: sense_bag, file: bags://drive.mcap,
             topics: { imu: /fw/tap/sense/imu/imu, odom: /fw/tap/sense/wheel/odom,
                       fix: /fw/tap/sense/gps/fix, cloud: /fw/tap/sense/lidar/cloud } }
edges:
  - config://play.yaml -> bag.params
  - bag.imu   -> ekf.imu
  - bag.odom  -> ekf.odom
  - bag.fix   -> ekf.gps
  - bag.cloud -> deskew.cloud
```

In the editor, `file:` and `topics:` are chosen from lists. Dropped into a box, the driver asks in turn:

1. **Which recording it plays**: the files in `bags/`, and the recordings in `out/runs/` (one chosen there is copied into `bags/`); `Browse…` takes a file from elsewhere, `Several files…` more than one, and `Not yet` leaves it for later.
2. **Which topic each output plays**: only the file's topics of the output's type that can be replayed are listed. A single one is taken without asking; when there is none, the output is named.

`use_sim_time: true` is written along when the graph does not have it yet. To change them later, press `Change…` in the driver's details panel, or right-click it and choose `Recording and topics...`; with another file, the topics that still fit stay as they are.

Compared with the live graph, `nav_replay.graph.yaml` only replaces the `sense` box with this driver; all other blocks and connections are the same. This is a direct benefit of separating wiring from code.

- In a tap recording, channel names are the taps' topic names; an mcap written by `out://` uses the source port (such as `ekf.pose`) as its channel name; an ordinary ROS bag uses topic names. `fw rec topics <file>` lists what a file has, each with its type, and which of them cannot be replayed and why.
- A graph with an mcap driver must set `use_sim_time: true`, and a graph can have only one mcap driver. The clock advances with the time in the file, and the replayed data keeps its original timestamps.
- `file:` can be a list; several files are played merged by time.
- Playback is controlled by the driver's parameters: `rate` (playback speed, 1.0 by default) and `lossless` (`false` by default).

To replay `ekf_nav` ([`fw/tests/fixtures/ekf_nav/`](../../../tests/fixtures/ekf_nav/)), first run the live graph to record some sensor data, then copy the `sense` box's recording to `bags/`:

```bash
fw launch graphs/nav_live.graph.yaml          # Ctrl-C after a while
cp out/runs/<session>/sense-*.mcap bags/drive.mcap
fw launch graphs/nav_replay.graph.yaml
```

## Offline evaluation and job mode

An ordinary replay sends data at the recorded speed (times `rate`), and when processing falls behind, data is dropped by the queue policies as usual, consistent with behavior on the robot. Evaluating an algorithm, however, requires every value to be processed and results independent of the machine's speed. For that, set `lossless` to `true`:

**`config/play_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

In `lossless` mode, the driver waits after each value until the box has processed it before sending the next, so no data is lost. The clock first moves to the next value's time, and the `PERIOD` ticks and group cycles due by then run before that value is sent; so what a `PERIOD` samples holds exactly the data stamped before it, and two replays give the same outputs, message for message. This guarantee extends only to the box the driver is in: cross-box connections go through ROS topics and have no back-pressure. Graphs for evaluation should therefore put the mcap driver and the blocks processing its data in the same box; `nav_eval.graph.yaml` puts `bag` in the `est` box. If a `lossless` driver has outputs connected to other boxes, a warning is issued at startup, and the receiving box reports the number of lost values when the input ends.

The playback's time is published on `/clock`, which every `use_sim_time` node on the same ROS domain receives. With two replays at once (or a simulator, or `ros2 bag play --clock`, during a replay), the boxes on both sides receive two clocks: data may be dropped, and the result is no longer the same as a run on its own. Give each replay its own `ROS_DOMAIN_ID`. A box that finds another node publishing `/clock` on its domain warns once and names those nodes.

For evaluation the program should usually exit by itself once the data has been played, which the graph file's `mode: job` achieves:

```yaml
version: 1
mode: job
ros_distro: humble
use_sim_time: true
```

In fw editor, both are in the graph's own **Details**, with nothing selected.

The end of data propagates step by step. The mcap driver calls `eos()` after reading the file; each block, once all of its `trigger` and `sync` upstreams have ended and it has processed the remaining data in its queues, calls its own `ON_EOS` and then passes the end signal downstream. `latest` connections take no part in this decision. With resources, writers' `ON_EOS` runs before readers', so readers see the final content in their `ON_EOS`. Behavior blocks work the same way, except that their outputs end before waiting for resources, so a tree reading a resource still ends when it sends data over a `trigger` connection to that resource's writer; see [Behavior trees](behavior-tree.md#after-eos). Once all blocks have ended, the boxes in `job` mode deactivate, clean up and exit their processes in turn.

`nav_eval.graph.yaml` has no entry point for the `reset` ROS service. This is deliberate: ROS inputs and service entry points never end, so blocks connected to them can never end either. `fw check` warns when a graph with `mode: job` contains trigger sources that never end.

```bash
fw launch graphs/nav_eval.graph.yaml
```

`lossless` playback does not wait for the clock; it plays as fast as the box can process. The 50 seconds of data recorded in the previous section are processed in a few seconds. The EKF's `ON_EOS` prints a line of statistics at the end, the boxes then report that they have ended, and `fw launch` returns exit code 0:

```text
[fw_container_est-1] ekf: end of data, 2597 update(s), 233 gps, 486 correction(s), at 2.577889782 -9.511066259 6.557989892
[fw_container_mission-3] [INFO] [mission]: box 'mission': every block has ended (EOS)
[fw_container_est-1] [INFO] [est]: box 'est': every block has ended (EOS)
[fw_container_io-2] [INFO] [io]: box 'io': every block has ended (EOS)
```

Compare with the counts of `fw rec show` earlier: 2364 wheel values plus 233 GPS values are exactly 2597 updates, with nothing lost. Evaluating the same recording twice in a row produces exactly the same line, down to the ninth decimal place of the position, so it can be used to confirm that differences before and after changing an algorithm really come from the algorithm itself.

In the same run, other boxes may print a warning like this:

```text
[fw_container_mission-3] [WARN] [mission]: input /_fw/est/ekf/pose ended; box 'mission' lost 258 of its message(s) (received 2231): 258 lost on the way (sequence gaps, or not arrived within eos_timeout)
```

This is an instance of the limitation described above: the `est` box sends poses far faster than real time, cross-box connections have no back-pressure, and the part the `mission` box could not receive in time is lost. The subject of evaluation is in the `est` box, so the results are unaffected; if the mission logic were also being evaluated, it should be placed in the same box.

Cross-box connections in job mode have two more timeouts, both box settings:

| Key | Default | Meaning |
|---|---|---|
| `connect_timeout` | 30s | The limit on waiting for all receiving boxes to connect before sending starts, so that early data is not sent to boxes not yet started. On timeout, the run does not start, and the receivers not yet connected are listed |
| `eos_timeout` | 5s | When the upstream ends, the limit on the sender waiting for receivers to acknowledge receipt, and on receivers waiting for the last value to arrive. A timeout only warns and reports the number of lost values. Data that arrives after the timeout no longer triggers any handler: the receiver turns it away, warns once, and counts it in the input statistics as `after_end`, until the next activate |

`fw launch` returns the most severe exit code among all boxes, so it can be used directly in automated pipelines:

| Exit code | Meaning |
|---|---|
| 0 | Normal end |
| 1 | Load or startup error |
| 2 | Invalid command-line arguments |
| 3 | Could not stop within `stop_timeout` |
| 4 | A block entered error in job mode |
| 5 | A box crashed and is not restarted |
