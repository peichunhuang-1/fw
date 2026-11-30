[fw documentation](../README.md) › Reference

# Graph file

Unknown keys are always errors. Times must have a unit (`ns`, `us`, `ms`, `s`, `m`, `h`); a bare number is an error.

**Top level**

| Key | Required | Meaning |
|---|---|---|
| `version` | Yes | Always `1` |
| `ros_distro` | Yes | `humble` |
| `boxes` | Yes | At least one box |
| `edges` | | Connections |
| `taps` | | [tap](../concepts/recording.md#tap) |
| `mode` | | `service` (default; keeps running) or `job` (exits when the data ends) |
| `use_sim_time` | | Uses simulated time; required with an mcap driver |
| `cores` | | The number of cores of the target machine, for checking thread budgets; this machine's when not set |
| `robots` | | The graph's robot, shared by both targets: `{ name: { kind, path, instance } }`. `kind` (the `name:` of the robot's `robot.yaml`) is required; `path` is its folder or its `robot.yaml`, relative to the graph file; `instance` is the world's instance under the sim target. Names, `kind` and `instance` use only `a-z`, `0-9` and `_`. A graph has one robot for now ([Simulation](../concepts/sim.md#the-robot-and-the-world)) |
| `sim` | | The simulated world's settings: `{ mode, step_timeout }` ([Simulation](../concepts/sim.md#the-robot-and-the-world)). A graph has a sim target when it has `sim:` or a block bound to the world. The old keys `robot` and `instance` are errors: the robot is written in `robots:` |
| `groups` | | Control-loop groups: `{ name: { period, blocks, jitter_warn, rt_priority, cpu } }`; `period` and `blocks` are required, `jitter_warn` is 10% by default ([Control loops](../concepts/control-loop.md#group)) |

**Boxes (`boxes.<name>`)**. Names consist of letters, digits and underscores, start with a letter, and must not be `tap`.

| Key | Default | Meaning |
|---|---|---|
| `blocks` | | Block instances; names are unique within the whole graph |
| `resources` | | Shared resources |
| `workers` | 2 | The number of threads running handlers; deserialization of cross-box and ROS inputs also runs on them ([Receiving threads](../concepts/boxes-ros.md#receiving-threads)) |
| `stop_timeout` | 5s | The limit on waiting when stopping; exceeding it gives exit code 3 ([Stopping](../concepts/health.md#stopping)) |
| `eos_timeout` | 5s | After cross-box data ends, the limit on waiting for the last value ([Offline evaluation and job mode](../concepts/recording.md#offline-evaluation-and-job-mode)) |
| `connect_timeout` | 30s | In job mode, the limit on waiting for other boxes to connect (as above) |
| `stats_window` | 1s | The statistics window ([Runtime statistics](../concepts/tools-agent.md#runtime-statistics)) |
| `detection_min_samples` | 20 | The minimum number of samples for waiting-time detection |
| `tap_record` | `false` | Whether to write a recording |
| `tap_queue` | 256 | The depth of the tap queue |
| `on_crash`, `restart_backoff`, `max_restarts`, `restart_window` | `report` | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |
| `priority` | | [Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling) |

**Block instances (`blocks.<name>`)**. Exactly one kind key of `algorithm`, `driver`, `device`, `ros` and `tree`, matching how the block is registered; a block with `targets: [sim]` and `sim:` may have none ([Simulation](../concepts/sim.md#binding-blocks-to-the-world)).

| Key | Applies to | Meaning |
|---|---|---|
| `threads` | algorithm | Overrides `THREADS` |
| `queue` | Input ports | `{ port: depth }` or `{ port: { depth: n, policy: drop_oldest } }` |
| `max_wait` | Input ports | `{ port: 50ms }` or `{ port: unbounded }` |
| `input_timeout` | `trigger` and `sync` ports | `{ port: 2s }`; becomes degraded when no data arrives for this long, and ok again when data resumes ([input_timeout](../concepts/health.md#input_timeout)) |
| `on_error` | | See below and [on_error](../concepts/health.md#on_error-after-entering-error) |
| `watchdog` | An actuator's command ports | `{ port: 100ms }`; instead of the registered `WATCHDOG`, `0` turns it off ([Watchdog](../concepts/device.md#watchdog)) |
| `actuate` | Devices | `true`: it is opened and driven during a replay (an mcap driver in the graph) or `mode: job` too ([Replay and job](../concepts/device.md#replay-and-job)) |
| `period` | A device that reads, outside a group | How often it reads, instead of its registered `PERIOD` ([Devices](../concepts/device.md#devices)) |
| `sim` | Devices and drivers | `{ port: resource }`: under the sim target the block is replaced by a bridge, each port bound to a resource of the robot; every output and written input must be bound ([Simulation](../concepts/sim.md#binding-blocks-to-the-world)) |
| `targets` | | `[real]` or `[sim]`: the block exists only under that target; under the other it is removed with its connections |
| `hardware` | Blocks with an `FW_HARDWARE` input | `{ field: entry }`: which `hardware:` entry of the robot's `robot.yaml` a field of the struct takes; a field not written takes the entry of its own name ([The robot's hardware](../concepts/sim.md#the-robots-hardware)) |
| `robot` | Blocks with `sim` or `hardware` | Which robot (its name in `robots:`) the block's `sim:` and `hardware:` belong to, kept for several robots later; a graph has one robot for now, so it need not be written. When written, it must be a name in `robots:`, or it is an error |
| `restart_backoff`, `max_restarts`, `restart_window` | `on_error: restart` | As for boxes; `restart_backoff` is required |
| `topics` | ROS boundary, mcap driver | [ROS topics](../concepts/boxes-ros.md#ros-topics), [Replay](../concepts/recording.md#replay) |
| `service` | ROS service | [ROS services and TF](../concepts/boxes-ros.md#ros-services-and-tf) |
| `file` | mcap driver | `bags://x.mcap` or a list |
| `init`, `op` | Built-in blocks | [Built-in blocks](../concepts/builtin-blocks.md) |

A behavior block (`tree:`) must not have `queue` or `max_wait`; its queues are written in the tree file.

`on_error` specifies what happens when a block enters the **error** state. An exception thrown by a handler counts only as degraded; error arises only from: calling `ctx.report(fw::Health::error, ...)`, a driver returning without calling `ctx.eos()` or throwing, and `ON_DEACTIVATE` or `ON_CLEANUP` throwing.

| Value | Behavior |
|---|---|
| `report` | The default. Only reports |
| `stop_box` | Stops the whole box; in job mode, exits with a non-zero code |
| `restart` | Rebuilds the block (a driver runs its function again). Queues and `latest` values are kept; member variables start over |

ROS boundary blocks and blocks declaring `RESTART_PROCESS` cannot set `restart`.

`input_timeout` watches inputs that should keep arriving. The live graph of `ekf_nav` sets 2 seconds for the EKF's GPS input; the simulated GPS drops out for 3 seconds every two minutes, and the dropout and the recovery are each logged:

```text
[WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[INFO] [est]: block 'ekf' reports ok (input)
```

**Resources (`boxes.<name>.resources.<name>`)**

| Key | Meaning |
|---|---|
| `type` | The type ID; required for ordinary resources |
| `policy` | `writer_pref` (default) or `versioned` |
| `max_retained_tiles` | `versioned` only ([versioned and copy-on-write types](../concepts/resources.md#versioned-and-copy-on-write-types)) |
| `store` | A `data://` path ([Saving and loading](../concepts/resources.md#saving-and-loading)) |
| `plugin` | A `data://` path; with this key the resource is an `fw::File` ([fw::File](../concepts/resources.md#fwfile)) |
| `create_if_missing`, `backup_on_open`, `keep` | [Saving and loading](../concepts/resources.md#saving-and-loading), [fw::File](../concepts/resources.md#fwfile) |
| `after_crash`, `copy_on_open`, `validate` | `fw::File` only |

**Connections (`edges`)**

```yaml
edges:
  - a.out -> b.in                       # an ordinary connection
  - a.out -> [b.in, c.in]               # one output to several inputs
  - config://x.yaml -> b.params         # parameters
  - config://x.yaml#/part -> b.params   # part of a file
  - robot://rover/hardware -> b.hw      # the robot's hardware: read-only, only to an FW_HARDWARE port
  - vocab://w.txt -> b.words            # a plugin's output
  - map://s.bin:snapshot -> b.map       # a plugin with several outputs
  - a.out -> out://x.mcap               # writing a file
  - a.proposal -> config://x.yaml       # a parameter proposal
  - grid -> [a.grid, b.grid]            # a resource
  - grid.version -> c.v                 # a resource's version events
  - ask.add -> add.add                  # a call: caller -> provider
  - config://w.yaml -> maps://s/:params # a plugin's parameters
  - { from: a.out, to: b.in, qos: { reliability: reliable, depth: 10 } }   # cross-box QoS
  - { from: a.out, to: b.in, link: shm }                                   # cross-box transport: shm or ros
  - { from: a.out, to: out://x.mcap, queue: 4096 }                         # the queue of a write
```
