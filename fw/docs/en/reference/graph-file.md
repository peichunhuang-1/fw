[fw documentation](../README.md) › Reference

# Graph file

Unknown keys are always errors. Times must have a unit (`ns`, `us`, `ms`, `s`, `m`, `h`); a bare number is an error.

An edit on the canvas changes only the lines it is about; the rest of the text, its alignment and its comments stay as they are. An item (a block, a resource, a group and so on) owns the comments on its lines and the comment lines right above it (no blank line between, indented at least as far as it): moved to another box or extracted into a sub-graph, it takes them with it; deleted, they go with it. A comment with a blank line under it belongs to no item and stays where it is. An edge or a tap owns only the comments on its lines: a line above it often heads several, so it stays.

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
| `blocks` | | Block instances and sub-graph instances; names are unique within the whole graph |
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
| `queue` | `trigger` and `sync` ports | `{ port: depth }` or `{ port: { depth: n, policy: drop_oldest } }`; a depth alone leaves the policy as it is ([Queues](../concepts/algorithm-function.md#queues)) |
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

**Sub-graph instances (`blocks.<instance name>: { subgraph: <file> }`)**. A sub-graph (`*.subgraph.yaml`) is a reusable set of blocks within one box. The key is the instance's name, unique in the whole graph; `subgraph:` is the sub-graph's file, which is its identity, so one file may be placed several times, in one box or in several. The file is named relative to the project's `graphs/` (or to the sub-graph that places it), or as `pkg://<package>/<relative path>.subgraph.yaml` (an installed package's `share/<package>/subgraphs/`). Inside a sub-graph from an installed package, a behavior block's `tree:` named relative to `graphs/` is the package's own tree (`trees/nav.tree.yaml` is read as `pkg://<package>/nav.tree.yaml`, from `share/<package>/trees/`), so the sub-graph works the same placed from any project.

```yaml
boxes:
  drive:
    blocks:
      left_ctrl:  { subgraph: subgraphs/drive_loop.subgraph.yaml }
      right_ctrl: { subgraph: pkg://ekf_nav/drive_loop.subgraph.yaml }
edges:
  - mission.left_cmd -> left_ctrl.target     # into an input port of the instance
  - left_ctrl.speeds -> telemetry.left       # out of an output port of the instance
  - shared_map -> left_ctrl.grid             # a resource of the box into a resource port
```

A sub-graph file's top level may have `version` (required, `1`), `description`, `blocks` (required), `resources`, `groups`, `edges` and `ports`. A sub-graph runs in the box of its instance and drives no robot of its own, so `boxes`, `robots`, `sim`, `mode`, `cores`, `use_sim_time`, `ros_distro` and `taps` are errors; inner blocks and nested instances cannot have `hardware`, `sim` or `robot` either: the parent graph writes them on the instance. A sub-graph cannot place a ROS boundary block (`ros:`) either, because its topic and service names belong to the whole graph and every instance would use the same ones, nor can it write a `robot://` connection. Both go to the parent graph through ports: the parent places the ROS boundary block and connects it to the instance's ports, and connects `robot://<robot>/hardware -> <instance>.<port>` for the hardware parameters. `ports` declares the ports the parent graph connects to; their types are those of the inner ports:

```yaml
ports:
  inputs:    { target: { to: speed.target }, cfg: { to: [wheels.params, speed.params] } }   # may fan out to several inner ports
  outputs:   { speeds: { from: wheels.speeds } }
  resources: { grid: { to: [match.grid, paint.grid] } }    # takes a shared resource of the parent's box
  calls:     { plan: { from: planner.plan } }              # a call the sub-graph makes: <instance>.plan -> provider.svc
  serves:    { pose: { to: loc.pose } }                    # a service it provides: caller.ask -> <instance>.pose
  sim:       { wheel_speeds: { bind: wheels.speeds } }     # a device / driver port the parent binds to the simulated world
```

The parent writes `hardware` and `sim` on the instance:

```yaml
left_ctrl:
  subgraph: subgraphs/drive_loop.subgraph.yaml
  hardware: { max_speed: left_max_wheel }    # FW_HARDWARE field -> the hardware entry of robot.yaml
  sim: { wheel_speeds: left_joints }         # a ports.sim name -> the world's resource
```

`hardware` applies to every inner block that `robot://<robot>/hardware` reaches through the instance (as a block's `hardware` does), so a `robot://<robot>/hardware -> <instance>.<port>` connection is required; `sim` binds the inner ports through `ports.sim`, by the rules of a block's `sim`.

On loading, sub-graphs are expanded into an ordinary graph: the inner block `b` of instance `i` becomes the block `i__b` of the box (`i__j__b` when nested), groups and private resources take the same prefix, and a connection to `i.<port>` becomes connections to the inner ports that port names. Every check, the scheduling and the run are therefore those of the same graph written by hand. Names inside a sub-graph have no `__`; an expanded name that the graph already declares is an error. The parent's `groups` cannot list an instance (the loop is written in the sub-graph's own `groups`); `taps` may name an instance's output port as `output: <instance>.<output port>`, or an inner block as `output: <instance>/<block>.<port>`, `trace: <instance>/<block>` or `key: <instance>/<block>/<key>` (`<instance>/<instance>/<block>` when nested). `fw check --json` lists each instance and its ports under `subgraphs`, with its own behavior blocks and the tree file each runs under `trees` (`{"slam__tracking": "pkg://orb_slam3_fw/tracking/tracking.tree.yaml"}`), and a diagnostic about an inner block carries `instance_path`; the error codes are in [Commands](commands.md) (`fw explain`). The sub-graph files' content also counts in the graph's sha256 that a launch file written by `fw launch` records.

**A sub-graph's probes**. A sub-graph may offer sets of taps by name, for whoever places it to turn on without knowing its inside: `probes: { <name>: [<block>.<port>, <block>, ...] }`, each entry an inner output, or a behavior block's trace when it has no dot, and each naming a block of the sub-graph. The parent turns one on in its `taps:` as `{ probe: <instance>/<name>, record: true, publish: false }` (`<instance>/<instance>/<name>` when nested), which taps every entry with those switches; a tap the parent also writes of the same output or trace takes both switches. This works the same for an installed sub-graph, whose file is read-only: the taps are written in the placing graph. `fw check --json` lists each instance's probes under `subgraphs[].probes`; an unknown probe, or an entry naming what the sub-graph does not have, is an error (code `subgraph_probe`).

**URIs in a sub-graph**. A URI that a connection in a sub-graph writes resolves by the instance and by where the sub-graph comes from:

- `out://`, `state://` and `data://` are the instance's own: instance `i`'s `out://traj.mcap` is written to `out/i/traj.mcap` (`out/i/j/traj.mcap` when nested), and likewise for `state://` and `data://`, so two instances of one sub-graph never write the same file. A `data://` read looks for the instance's own file first, then for the shared `data/<path>`; a private resource's `store:` and `plugin:` (`data://`) are copied from the shared file to the instance's path when first used.
- A sub-graph placed as `pkg://P/…`, where P is not the placing project itself (an installed sub-graph), reads its own package's files: `config://` is read only from P's installed `share/P/config/` (the read-only defaults; a file of the same name in the placing project is not read; to change their values, see the config pin below); other prefixes (such as `orb_vocabulary://`, which a plugin reads) are looked for in the placing graph's runtime folder first, then in `share/P/`; writes always go to the placing graph's runtime folder.
- Each of these URIs is a plugin instance of its own, named `<instance>:<URI>` (for example `slam:out://traj.mcap`; nested instances are joined by `__`); an installed sub-graph's file that is not the instance's own is `<package>:<URI>` (for example `orb_slam3_fw:orb_vocabulary://ORBvoc.bin`, shared by that package's instances). Statistics, health and diagnostics use that name. A project sub-graph's `config://` and other files still share the parent's plugin instance.

**An instance's config pin**. Every top-level sub-graph instance has a built-in pin `config` (so a sub-graph's `ports` may not declare a pin named `config`), which takes one config overrides file: `config://<file>[#/<path>] -> <instance>.config`. The overrides file is in the placing project's `config/` and, like any other `config://`, is read and written in the runtime folder. Its top-level keys are the config files the sub-graph reads, written as the sub-graph writes them (`cam.yaml`; the `drive.yaml` read by a nested instance `d` is `d/drive.yaml`), and under each key only the values that differ from the defaults:

```yaml
# config/slam.yaml, connected as config://slam.yaml -> slam.config
orb_extractor.yaml:
  nfeatures: 1000     # only this value changes; the rest keeps its default
```

The overrides are merged onto the defaults: mappings are merged key by key, lists and scalars are replaced whole, and keys left out keep their defaults. The defaults are the files the sub-graph reads: `share/P/config/` for an installed sub-graph, the project's `config/` for a project sub-graph. With `#/<path>`, a part of a file is selected, so several instances can share one overrides file (for example `config://robots.yaml#/left -> left.config`). For an instance with an overrides file, each config file it reads is a plugin instance of the instance's own, `<instance>:config://<file>`, so each instance sees its own values. Changing the overrides file while running reloads just as changing a config file does, and `fw params set <instance>:'config://<file>#/<key>' <value>` writes its change into the overrides file (see [Parameters](../concepts/params.md#adjusting-parameters-while-running)).

These are errors, and a parameter error carries the line number in the overrides file: the `config` pin of a nested instance, a source that is not `config://`, an instance connected twice, or a connection to a declared pin (error code `subgraph_port`); the same URI also connected elsewhere, a file that is missing or lacks the given path, overrides that are not a mapping, or a top-level key that is not a file the sub-graph reads (error code `subgraph_config`). Without an overrides file, an installed sub-graph's config is read-only: parameter changes proposed by its blocks cannot be committed, and `fw check` warns. `fw check --json` lists, in `subgraphs[].config`, the overrides file and every config file the instance reads (see [Commands](commands.md)).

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
