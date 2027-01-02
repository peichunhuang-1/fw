[fw documentation](../README.md) › Concepts

# Boxes and the ROS boundary

## Splitting into boxes

The live graph of `ekf_nav` splits its 19 blocks into four boxes:

```yaml
boxes:
  sense:
    workers: 1
    tap_record: true
    blocks: { ... }            # the four sensor drivers
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks: { ... }            # ekf, scan, map, pose graph
    resources: { ... }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
    blocks: { ... }            # battery, the mission tree
  io:
    workers: 1
    priority: { nice: 10 }
    blocks: { ... }            # the ROS topics and TF
```

Splitting is constrained by two rules, both enforced by the load-time checks:

- Blocks that use the same resource must be in the same box. The users of `grid` and `graph` are therefore all in `est`.
- The type of a cross-box connection must have a `.msg` form. Blocks connected by in-process types such as `ekf_nav::Scan` and `ekf_nav::KeyPose` must therefore be in the same box.

Beyond that, splitting is a design choice. It brings crash isolation and independent priorities, at the cost of serialization at the boundary. The reasoning in `ekf_nav`: sensors are separate from estimation, so that a recording can later replace the whole `sense` box; mission logic has a box of its own with automatic restart, so that its failures do not affect localization; and external ROS communication is in the low-priority `io` box, so that the condition of external nodes does not affect core computation.

Note that high-rate data that must not lose a single value still bears the cost of serialization when it crosses boxes, and data may also be lost if the receiving box cannot keep up. For offline evaluation, keep a data source and the blocks processing it in the same box ([Offline evaluation and job mode](recording.md#offline-evaluation-and-job-mode)).

## Cross-box connections

A cross-box connection is written in the graph like a connection within a box and needs no code. For each cross-box output the framework creates a topic named `/_fw/<box>/<block>/<port>`, whose content is the framework's envelope type, holding the original message and the envelope's timestamp. These topics are internal to the framework; to observe data in its original type, use a tap or connect it to a ROS output.

The QoS is derived from the declarations at both ends of the connection:

| Connection | QoS |
|---|---|
| To a `latest` port | reliable, transient_local, depth 1. A box that starts later or restarts still gets the upstream's last value |
| The upstream declares `STREAM(n)` | reliable, depth `n` |
| Otherwise | best_effort, with the depth of the receiver's queue |
| A graph with `mode: job` | Always reliable |

It can be overridden per connection where needed. Strengthening (reliable, a greater depth) is always allowed; weakening the guarantee of `STREAM(n)` is a load error and requires changing the declaration in the code:

```yaml
edges:
  - { from: ekf.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }
```

In fw editor, select a block: its details list each of its connections to other boxes under **To other boxes**, with the QoS it travels with, which comes from its ports or from the graph's `qos:`. The `reliability` menu and the `depth` field write `qos:` on that connection, and **Default** takes it out. What the ports do not allow cannot be chosen: `best_effort` behind a `STREAM(n)` output or in a `mode: job` graph, a depth below `n`, and a depth other than 1 into a `latest` input. A target written with others (`a.out -> [b.in, c.in]`) moves to an edge of its own, because `qos:` there would apply to the others too. The QoS shows once `fw check` has read the graph.

A large message, such as an image or a point cloud, travels over DDS in many UDP fragments. Over best_effort, one lost fragment loses the whole message, and nothing is sent again. Fragments are lost when the receiving socket's buffer fills, for example while the receiving process is busy. Then most messages, or all of them, can go missing. The receiving box counts them as `lost`. It counts those between two messages that did arrive, and those after the last one that did, also when none arrives at all: the sending box reports once a second how many it sent. When most of what a sender sent in that time did not arrive, the receiving box warns once in its log. Linux counts these drops in `RcvbufErrors` on the `Udp:` line of `/proc/net/snmp`. Setting the `MALLOC_*` variables yourself (see [fw_container](../reference/commands.md)) makes this more likely: each large message then costs the receiver more. For large messages, do one of these:

- On one machine, use `link: shm` (in fw editor, the `link` menu of the connection, above its QoS).
- Make the connection reliable: override it as above, or declare `STREAM(n)` on the upstream output. A lost fragment is then sent again.
- Give the receiving socket a larger buffer. With Cyclone DDS, the default RMW, set `CYCLONEDDS_URI` to `<CycloneDDS><Domain><Internal><SocketReceiveBufferSize min="4MB"/></Internal></Domain></CycloneDDS>`. The kernel's `net.core.rmem_max` must allow that size.

Connecting an in-process type to another box is a load error; the message suggests putting the two blocks in the same box or having the upstream output a `.msg` version.

### Fast same-machine connections

Between boxes on the same machine, a cross-box connection can bypass DDS and use the framework's own shared-memory ring instead. The two boxes remain two processes, and crashes, priorities, lifecycle and restarts stay independent as before; what is saved is the DDS transport and its thread hand-offs. For the sensor data of `ekf_nav` (265 values per second), the transport cost per value is about a quarter of DDS's, and the latency about half.

Which transport is used is decided by the runtime **profile**, not written in the graph:

| profile | Cross-box connections without `link` |
|---|---|
| `dev` (default) | Over DDS, as before |
| `prod` | Over shared memory |

```bash
fw launch graphs/nav_live.graph.yaml --profile prod
fw launch graphs/nav_live.graph.yaml --no-run --profile prod   # a launch file for deployment, defaulting to prod
ros2 launch nav_live.launch.py profile:=dev                     # back to dev for once
```

To fix the transport of one connection, write `link` in the graph; it does not change with the profile:

```yaml
edges:
  - { from: ekf.pose, to: mission.pose, link: ros }
```

Both transports behave the same: the ring holds the same envelopes that DDS carries, and the receiver's sequence numbers, loss statistics, EOS, type checks and QoS depth are identical. When the ring is full, the oldest value is overwritten (like DDS keep_last), and values overwritten before being read count as transport losses; the sender never waits for the receiver, so a stalled or crashed receiver never blocks the sender. The differences:

- Same machine only. The framework does not fall back to DDS: when the receiver cannot find the sender's ring, that input receives no data and the reason is logged.
- With `prod`, there is no data on `/_fw/<box>/...`, so `ros2 topic echo` shows nothing; always observe data with taps.
- A message is written straight into the shared memory (`/dev/shm`) and read there, without a copy in between. The ring takes that memory as it needs it: two or three messages while every receiver keeps up, and up to about twice the depth per receiver when one lags. There is no size limit. The development container created by `fw new` runs with `--ipc=host` and uses the host's `/dev/shm` (usually half of memory); a container started by hand with `docker run` and without `--ipc=host` has only 64 MB, so add `--ipc=host` or `--shm-size` when sending large messages such as images, or write that connection as `link: ros`.
- All boxes of one run must use the same profile. If they differ, the block receiving the connection has health status error, and the message states that the two sides' profiles differ.

## ROS topics

Data is exchanged with ROS nodes outside the graph through ROS boundary blocks. A boundary block declares only ports and types and needs no handler; topic names are written in the graph:

**`algorithms/io/nav_ros.cpp`** (excerpt)

```cpp
FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger),
           ("map", nav_msgs::msg::OccupancyGrid, trigger),
           ("cmd", geometry_msgs::msg::Twist, trigger)));
```

```yaml
ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
```

Subscribing to an external topic uses `FW_REGISTER_ROS_INPUT(name, OUTPUTS((port, type)))`. The kind key in the graph is `ros:`. Each port in `topics:` can be given just a topic name, or a map with options:

```yaml
sub: { ros: scan_in, topics: { scan: { topic: /scan, qos: { reliability: best_effort, depth: 5 }, stamp: header_or_receive } } }
```

`stamp` decides how the envelope timestamp and `header.stamp` are converted:

| Direction | Value | Behavior |
|---|---|---|
| Input | `header` | Takes `header.stamp`; when it is 0, the value is dropped and degraded is reported. The default for types with a header |
| Input | `header_or_receive` | Takes `header.stamp`; when it is 0, uses the receive time instead |
| Input | `receive` | Takes the receive time. The only choice for types without a header |
| Output | `envelope` | Writes the envelope timestamp into `header.stamp`. The default for types with a header |
| Output | `message` | Keeps the `header.stamp` written by the handler |

When an input's `header.stamp` is 0, the framework does not switch to the receive time on its own, because that would decide for the user to mix two clocks. For such a source, set `stamp: header_or_receive` explicitly.

Without `qos`, a topic is reliable and volatile, with depth 10. In fw editor, select the block: its details panel has these options under each topic, `stamp`, `reliability`, `depth` and `durability`. Choosing one writes it in the graph file, and choosing the default takes it out.

Data flows only between activate and deactivate, and a ROS input refuses what arrives outside that. An input whose `qos` has `durability: transient_local`, such as `tf_in`'s `/tf_static`, gets the messages a publisher keeps only once, when it first matches that publisher. Like a cross-box `latest` input, it therefore subscribes when the box activates and unsubscribes when it deactivates. Those messages then arrive on every activation, even when the box was configured some time before it was activated.

### Receiving threads

Each box has two ROS threads: one handles the lifecycle and parameter services, the other receives cross-box inputs, ROS inputs and services. The receiving thread only takes out each message's bytes; deserialization and delivery take place on the box's workers. Messages of one input are processed in order of arrival, while different inputs can be processed at the same time on different workers, so one large image does not delay other topics. Deserialization therefore occupies `workers`; for a box with large inputs, account for this load when setting `workers`. The exception is a message of at most 16 KB whose type has no `TypeAdapter`: deserializing it is faster than waking a worker, so the receiving thread delivers it itself, in the same order. Messages waiting for a worker are kept up to the input's QoS depth; beyond it the oldest is discarded, counted as `dropped` in the statistics, and listed in the loss warning when the input ends. For `stamp: receive`, the receive time is the time the message arrived, excluding the time spent waiting for a worker.

### The RMW

fw runs on Cyclone DDS (`rmw_cyclonedds_cpp`), not on Fast DDS, ROS 2 Humble's own default. Humble's Fast DDS (2.6) can crash a process when several processes stop at the same moment, as boxes do when a job ends; the bug is fixed in newer Fast DDS but not in 2.6 ([eProsima/Fast-DDS#3303](https://github.com/eProsima/Fast-DDS/issues/3303)). The `.deb` installs Cyclone DDS, `/opt/fw/setup.bash` sets `RMW_IMPLEMENTATION=rmw_cyclonedds_cpp` when the shell has not chosen one, and fw's base image sets it for every process in the container.

- ROS nodes outside fw that exchange data with it should use the same RMW: `apt install ros-humble-rmw-cyclonedds-cpp` and `export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`. Nodes on different RMWs often find each other, but ROS does not promise it.
- To stay on Fast DDS, set `RMW_IMPLEMENTATION=rmw_fastrtps_cpp` before `setup.bash` (in a dev container, under `containerEnv` in `devcontainer.json`). fw keeps it, and `fw doctor` warns about the crash.
- Use a `ROS_DOMAIN_ID` from 0 to 101. Above 101 a domain's ports fall in Linux's ephemeral port range, where another socket can take them first, and a node then fails to start now and then (`failed to create domain`). `fw doctor` and `fw launch` warn about it.
- fw sim's world uses the same RMW: its `fwSim.rmw` setting is `rmw_cyclonedds_cpp` by default.

## ROS services and TF

| Macro | Direction | Connection in the graph |
|---|---|---|
| `FW_REGISTER_ROS_SERVICE_IN(name, Srv [, &on_error])` | An external request enters the graph and goes to a `SERVES` | `reset.call -> ekf.reset` |
| `FW_REGISTER_ROS_SERVICE_OUT(name, Srv)` | A `CALLS` in the graph is forwarded to an external service | `caller.x -> out.serve` |

```cpp
#include "fw/ros/service.hpp"

void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
```

```yaml
reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
```

A ROS service has no channel for reporting errors, so `ROS_SERVICE_IN` can take a function that fills in the response when the call inside the graph does not end with `ok`; without it, the external caller receives no response, and `fw check` warns. The `timeout` of `service:` is required for `ROS_SERVICE_IN`; `max_inflight` is how many calls from outside may wait for their response at once, 1 by default, and one more ends with `busy`. Both belong to the caller's `CALLS` for `ROS_SERVICE_OUT` and are not written here.

TF is published with `FW_REGISTER_TF_OUTPUT`, whose input is a `geometry_msgs::msg::TransformStamped`, a `tf2_msgs::msg::TFMessage`, or a type with one of them as its `.msg` form, such as `fw::TransformStamped`. With `topics: { port: { static: true } }` in the graph, it publishes to `/tf_static`; in fw editor, the details panel has the choice of `/tf` or `/tf_static`.

```cpp
#include "fw/ros/tf.hpp"
FW_REGISTER_TF_OUTPUT(nav_tf, INPUTS(("base", geometry_msgs::msg::TransformStamped, trigger)));
```

TF is read with the built-in `tf_in` (a ROS boundary block with outputs `tf` and `tf_static`) and `tf_buffer` (an algorithm whose output `buffer` has type `fw::TfBuffer`). A block that needs to look up transforms receives the buffer on a `latest` port and calls `tf.lookup("map", "base_link", time)`; on failure the result carries an `error`. Its file includes `fw/ros/tf.hpp`, and the package links `fw::tf`: `fw_add_blocks(LIBRARIES fw::tf)`. The editor and `fw scaffold` add both when a port's type is `fw/TfBuffer`.

## Names of topics and services

`ros2 topic list` and `ros2 service list` show what you asked for: the ROS boundaries and the taps with **publish**, and ROS's own. Each of fw's own names has a part that starts with `_`, which ROS 2 takes as hidden:

| Name | What it is | Listed by default |
|---|---|---|
| The topics and services of a ROS boundary, `/fw/tap/...` | What the graph says | Yes |
| `/diagnostics`, `/clock`, `/tf`, `/tf_static` | ROS's usual names, which other tools look for | Yes |
| `/rosout`, `/parameter_events` | Every ROS 2 node has them | Yes |
| `/<box>/change_state`, `get_state`, `get_available_transitions` | `ros2 lifecycle` needs them | Yes |
| `/_fw/<box>/<block>/<port>`, `/_fw/<box>/flow` | The cross-box connections | No |
| `/<box>/_fw/...` | The rest of the lifecycle interface | No |

To see all of them while debugging, add `--include-hidden-topics` or `--include-hidden-services`:

```bash
ros2 topic list --include-hidden-topics
```

A box has no ROS parameter services: fw's parameters are in `config://` and change with `fw params` ([Parameters](params.md)).

## Priority and crash handling

A box's `priority` sets the scheduling priority of its process, either `nice` (-20 to 19) or `realtime` (1 to 99):

```yaml
priority: { nice: 10 }
priority: { realtime: 50, cpus: [2, 3], lock_memory: true }
```

`realtime` is soft real-time and gives no hard real-time guarantee. Insufficient permissions are a load error; the container needs `--cap-add=SYS_NICE --ulimit rtprio=99`, which the development container created by `fw new` already includes.

`on_crash` decides what happens after a box crashes:

| Key | Meaning |
|---|---|
| `on_crash: report` | The default. Only reports; no restart |
| `on_crash: restart` | Restarts that box; other boxes are unaffected |
| `restart_backoff` | How long to wait before restarting; required with `restart` |
| `max_restarts`, `restart_window` | The maximum number of restarts within a time window, beyond which restarting stops. No limit by default |

In fw editor, click the box's frame: its details have `on_crash` with these keys, and **Priority** with `nice`, `realtime`, `cpus` and `lock_memory`.

The `mission` box of `ekf_nav` is set to restart automatically. The project includes a fault-injection block, `Chaos`: setting `crash_after_s` in `config/chaos.yaml` to a positive value (for example 20) makes the `mission` box call `abort()` that many seconds after starting. `fw launch` then prints messages about the box crashing and restarting; two seconds later `mission` is running again, while the other three boxes keep running. For a run in which a box crashed, the final exit code of `fw launch` is 5.

The crash log (the last 50 entries) is stored in `/tmp/fw-$(id -u)/crashes.jsonl`, or in `$XDG_RUNTIME_DIR/fw/` when `XDG_RUNTIME_DIR` is set.
