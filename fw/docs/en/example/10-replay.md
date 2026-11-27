[fw documentation](../README.md) › [Example tutorial](README.md) › 10. Recording and replay

# 10. Recording, playback and replay

After this step, you will have viewed the recording of a run and live data with fw viewer, and run the same algorithms again with the recorded sensor data replacing the simulated sensors: once as a replay at the original speed, and once as an offline evaluation that runs to completion as fast as possible.

The three terms differ: **playback** means viewing a recording with the viewer; **replay** means running the graph again with a recording as its sensors; **offline evaluation** is a replay that does not wait for the clock, loses no data, and ends when it is done.

> A recording made before `gps_sim` wrote WGS84 degrees (its fixes are local metres, with `status.service` 0) does not replay into these graphs: `GpsLocal` refuses such a fix with an error that says so. Record it again.

## 10.1 Playing back a recording

The graph of the previous step sets `tap_record: true` and `taps:`, so every run leaves a **session** in `out/runs/`. **fw recordings** below the Explorer is the entry point of fw viewer; it lists each session, and under **Live** the graphs currently running.

Selecting a session puts all of its recordings on one timeline: one track per recorded tap, buttons at the top that step by tick or by root, and in the lower half the state of the behavior tree at the cursor's moment:

![A session opened in the viewer; each track is a recorded tap](../../img/ui-viewer-replay.png)

The **Panels** row is for viewing the content of data. Choose a topic in the drop-down and press `message` to add a message panel, which shows the message at the cursor's moment; topics of `PointCloud2` also offer `3D`, and image topics an image panel. Each numeric field in a message panel has a `plot` beside it, which draws that field's values over the whole recording as a curve:

![A message panel and a curve panel: x and y of the ekf state; the red line is the cursor position](../../img/ui-viewer-plot.png)

With the cursor at the start of the recording, a topic may have no message yet; the panel then shows `nothing recorded by the cursor` and a **go to its first message** button. The name of each channel track at the left of the timeline can also be selected to open that topic's panel. **Save layout** saves the panel arrangement in the project.

**Open tree** on the behavior-tree status row opens the same tree in a tree tab bound to this playback. The tree tab gains a row of playback controls at the top, synchronized with the viewer's cursor; the tab is then read-only:

![A tree tab bound to playback: node colors are the states at that moment](../../img/ui-tree-replay.png)

While a graph runs, expand **Live** and select it, or press **Live** in the canvas toolbar, to open the live panel. It works like playback, with data coming directly from the running boxes; the traces of all behavior trees are streamed by default, and other items are checked after expanding "N of M streamed", without writing them in `taps:` beforehand:

![The live panel: the state of each node of the mission tree](../../img/ui-viewer-live.png)

Managing sessions in a terminal:

```bash
fw rec list                    # every session: time, graph, boxes, length, size, state
fw rec show <session>          # its files and channels
```

For the recording format and the other `fw rec` commands, see [Recordings](../concepts/recording.md#recordings).

## 10.2 A driver that reads recordings

mcap files are read by a special kind of driver that only declares ports and types. This file is written by hand; its four outputs are the same as those of the four simulated sensors:

**`drivers/sense_bag/sense_bag.cpp`**

```cpp
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four simulated sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
```

Playback is controlled by its parameters. Create two parameter files, then build once more:

**`config/play.yaml`**

```yaml
rate: 2.0
lossless: false
```

**`config/play_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

## 10.3 The replay graph

The blocks need no changes; replaying only takes another graph. Copy `graphs/nav.graph.yaml` to `graphs/nav_replay.graph.yaml`, then change it:

1. Add `use_sim_time: true` at the top level: the clock follows the time in the recording.
2. Move `gps_local` from the `sense` box to `est` (the recording has the receiver's WGS84 fixes; `GpsLocal` still turns them into metres). Then remove the whole `sense` box and its four `config://sensors/...` connections.
3. Add the driver that reads the recording to the `est` box, specifying the channel in the file for each port:

   ```yaml
         bag: { driver: sense_bag, file: bags://drive.mcap,
                topics: { imu: /fw/tap/sense/imu/imu, odom: /fw/tap/sense/wheel/odom, fix: /fw/tap/sense/gps/fix, cloud: /fw/tap/sense/lidar/cloud } }
   ```

4. Make the four sensor connections start from `bag`, and connect its parameters:

   ```yaml
     - config://play.yaml -> bag.params
     - bag.imu   -> ekf.imu
     - bag.odom  -> ekf.odom
     - bag.fix   -> gps_local.fix
     - bag.cloud -> deskew.cloud
   ```

5. A replay must not touch the live state: remove the blocks `reset` and `chaos` with their connections, the connection to `state://last_pose`, the `input_timeout` of `ekf` and the `on_crash` of `mission`; change the `store` of `graph` to `data://graph/replay.txt` and the `out://` file name to `traj/replay-{start}.mcap`; keep only `ekf.status` and the trace of `mission` in `taps:`.

The finished file is [`graphs/nav_replay.graph.yaml`](../../../examples/ekf_nav/graphs/nav_replay.graph.yaml). These changes can also be made on the canvas: remove blocks, drag `sense_bag` in from the palette, and redraw the connections.

Channel names in a recording are the taps' topic names (`/fw/tap/<box>/<block>/<port>`); there is data to replay here because the previous step recorded the four sensors' outputs in `taps:`.

Run the live graph to record some data, copy the `sense` box's recording to `bags/`, then replay:

```bash
fw launch graphs/nav.graph.yaml               # Ctrl-C after a while
fw rec list                                   # find the session just recorded
cp out/runs/<session>/sense-*.mcap bags/drive.mcap
fw launch graphs/nav_replay.graph.yaml
```

The replay runs at twice the speed (`rate: 2.0`), and topics such as `/nav/status` can be observed as in a live run.

## 10.4 Offline evaluation

Copy `nav_replay.graph.yaml` to `nav_eval.graph.yaml` and change four places:

```yaml
mode: job                                             # top level: exits by itself once the data is processed
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/eval.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  - config://play_eval.yaml -> bag.params             # lossless: true
  - ekf.pose -> [ros.pose, mission.pose, out://traj/eval-{start}.mcap]
```

With `lossless: true`, the driver waits after each value until the box has processed it before sending the next, without waiting for the clock and without losing data. A graph with `mode: job` exits by itself once all data has been processed; the EKF's `ON_EOS` (added in step 7) is then called and prints the final statistics:

```text
$ fw launch graphs/nav_eval.graph.yaml
[fw_container_est-1] ekf: end of data, 1022 update(s), 84 gps, 192 correction(s), at -3.966373363 9.066579770 3.547186590
[INFO] [fw_container_est-1]: process has finished cleanly [pid 5387]
```

`fw launch` returns the most severe exit code among all boxes, so it can be used directly in automated pipelines. Evaluating the same recording twice in a row gives the same numbers, which is the basis for comparing results before and after tuning an algorithm.

This graph has no entry point for the `reset` ROS service. This is deliberate: ROS inputs and service entry points never end, so blocks connected to them never reach an end of data.

## Verification

- `fw check` reports `ok` for all three graphs.
- `nav_eval` exits by itself and prints `ekf: end of data, ...`; the number of updates equals the sum of the wheel and GPS values in the recording.

## What next

[The next step](11-control-loop.md) turns the mission's velocity command into wheel speeds: a control loop at a fixed rate, and a block that moves hardware.

---

Previous: [9. Options and observation](09-options.md)　Next: [11. Control loop](11-control-loop.md)
