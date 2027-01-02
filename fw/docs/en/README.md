# fw documentation

[中文](../README.md)

fw is a C++17 robotics framework built on ROS 2 Humble. Developers write algorithms as **blocks** and describe how blocks connect in a **graph file**; the framework handles scheduling, data passing, parameters, recording and process management. Blocks within one process pass data by pointer, without copying or serialization; only data crossing processes goes through ROS 2.

The framework consists of:

- **The registration API** (`fw/fw.hpp`): macros that declare a function or class as a block, together with its ports, parameters and resources.
- **Graph files** (`graphs/*.graph.yaml`): the process boxes, block instances and connections.
- **The `fw` command-line tool**: creates projects, generates skeletons, checks and runs graphs, adjusts parameters, and manages recordings.
- **`fw_container`**: the program that runs one process box, started by `fw launch`; it rarely needs to be used directly.
- **`fw_agent`**: the control channel between running graphs and the tools, started automatically when needed.
- **The ROS boundary** (`fw/ros/*.hpp`): blocks that connect to existing topics, services, TF and mcap files.
- **Behavior trees**: mission flows described in tree files, with semantics following BehaviorTree.CPP 4.
- **VS Code extensions**: the graphical editor fw editor, and fw viewer for playback and live viewing.

This documentation assumes familiarity with C++ and a basic knowledge of ROS 2 topics, services and `colcon`; no prior knowledge of fw's design is needed. The framework's internal design rules and development records are outside its scope; see `docs/plans/framework/` at the repository root (entry point `docs/plans/framework/README.md`).

This documentation is installed with the framework in `share/fw/docs` (`fw docs --path` prints its location); the English pages are in `en/`. Projects created by `fw new` include a Claude Code skill (`.claude/skills/fw/SKILL.md`) that has Claude Code read the English pages of the same fw version on demand.

## How to read

The documentation has four parts, each in its own files, cross-referenced by links:

| Part | How to read | Content |
|---|---|---|
| [Example tutorial](example/README.md) | **In order** | Two projects: a graph built chapter by chapter in the finished ORB-SLAM3, and a two-wheeled robot from an empty folder; every chapter builds, runs, and verifies its result |
| [Guides](#guides) | When doing one thing | The steps of one task: running in a test world, upgrading fw, debugging |
| [Concepts](#concepts) | As needed | The complete rules and rationale of each mechanism; start with [Basic concepts](concepts/basics.md) for an overview |
| [Reference](#reference) | Lookup | Graph-file keys, registration macros, commands, error messages |

If you are new to fw, read [Basic concepts](concepts/basics.md) first (about ten minutes), then start from A0 of the [example tutorial](example/README.md). Each chapter of the tutorial links to the concepts it uses.

## Example tutorial

Track A (ORB-SLAM3: a graph of your own, chapter by chapter, in the finished project) and track B (a two-wheeled robot, from an empty folder) do not depend on each other; read B6 after both. The [example tutorial](example/README.md) explains the order.

- [A0. Environment and data](example/a0-start.md)
- [A1. Reading a recording](example/a1-bag-driver.md)
- [A2. Feature extraction and matching](example/a2-features.md)
- [A3. Tracking and local mapping](example/a3-tracking-mapping.md)
- [A4. Loop closing](example/a4-loop-closing.md)
- [A5. Job mode and evaluation](example/a5-job-evaluation.md)
- [A6. Sub-graph and packaging](example/a6-subgraph-package.md)
- [B1. The robot and the test world](example/b1-robot-sim.md)
- [B2. Motors and encoders](example/b2-motors.md)
- [B3. The wheel-speed loop and the emergency stop](example/b3-wheel-loop.md)
- [B4. Odometry and ROS](example/b4-odom-ros.md)
- [B5. The controller's slot](example/b5-controller-slot.md)
- [B6. Putting the system together](example/b6-system.md)

The two projects are in [`fw/examples/orb_slam3_fw/`](../../examples/orb_slam3_fw/) and [`fw/examples/diffbot_fw/`](../../examples/diffbot_fw/).

## Guides

| Guide | Content |
|---|---|
| [Running a graph in a test world](guides/sim-world.md) | Start the world, bind the graph, check and run |
| [Upgrading fw](guides/upgrade-fw.md) | Rebuild the project, check its packages and graphs, update the dev container |
| [Testing blocks](guides/testing.md) | `fw_add_test()`, the fake contexts, testing a device, several blocks together |
| [Debugging](guides/debugging.md) | Where to start, log files, gdb, reporting a problem |

## Concepts

Most code snippets in the concept pages come from [`fw/tests/fixtures/ekf_nav/`](../../tests/fixtures/ekf_nav/): a test project that does EKF localization, mapping, a pose graph and a mission tree with fake sensors. It exists to test the framework and is not a tutorial; to follow along step by step, use the example tutorial above.

| Topic | Content | Sections |
|---|---|---|
| [Basic concepts](concepts/basics.md) | Blocks, ports, graphs, boxes, triggers, timestamps, threads, errors, lifecycle. Every other page builds on it | [Blocks, ports and graphs](concepts/basics.md#blocks-ports-and-graphs), [Boxes](concepts/basics.md#boxes), [Data ownership and zero copy](concepts/basics.md#data-ownership-and-zero-copy), [Triggers](concepts/basics.md#triggers), [Timestamps](concepts/basics.md#timestamps), [Threads and reentrancy](concepts/basics.md#threads-and-reentrancy), [Error handling](concepts/basics.md#error-handling), [Lifecycle](concepts/basics.md#lifecycle) |
| [Project structure and build](concepts/project.md) | The purpose of each folder, `fw_add_blocks()`, the build-and-run cycle | [Project structure](concepts/project.md#project-structure), [Build and run](concepts/project.md#build-and-run) |
| [Driver](concepts/driver.md) | Blocks that actively read sensors | [A first driver](concepts/driver.md#a-first-driver), [DriverContext](concepts/driver.md#drivercontext), [Data that must not be lost](concepts/driver.md#data-that-must-not-be-lost), [End of data](concepts/driver.md#end-of-data) |
| [Devices and actuators](concepts/device.md) | Blocks for hardware connections and the blocks that write them: safe stop, watchdog, emergency stop, not opened during a replay | [Devices](concepts/device.md#devices), [Actuators](concepts/device.md#actuators), [SAFE_STOP](concepts/device.md#safe_stop), [Watchdog](concepts/device.md#watchdog), [Writes and reads](concepts/device.md#writes-and-reads), [Replay and job](concepts/device.md#replay-and-job) |
| [Control loops: groups](concepts/control-loop.md) | Feedback, computation and actuation in order every period at a fixed rate, with the jitter measured | [Group](concepts/control-loop.md#group), [Jitter and overruns](concepts/control-loop.md#jitter-and-overruns), [In the editor](concepts/control-loop.md#in-the-editor) |
| [Simulation](concepts/sim.md) | One graph on the robot and in a simulated world: the sim target, binding devices and drivers to the world, the bridges, time | [The robot and the world](concepts/sim.md#the-robot-and-the-world), [Binding blocks to the world](concepts/sim.md#binding-blocks-to-the-world), [What the bridges do](concepts/sim.md#what-the-bridges-do), [Running](concepts/sim.md#running), [When the world starts over](concepts/sim.md#when-the-world-starts-over), [Lockstep](concepts/sim.md#lockstep), [Time](concepts/sim.md#time) |
| [Parameters](concepts/params.md) | Parameter structs, parameter files, hot reload, adjusting while running | [Declaring a parameter struct](concepts/params.md#declaring-a-parameter-struct), [Connecting parameters to a block](concepts/params.md#connecting-parameters-to-a-block), [Hot reload](concepts/params.md#hot-reload), [Adjusting parameters while running](concepts/params.md#adjusting-parameters-while-running), [Groups and persistence](concepts/params.md#groups-and-persistence), [Parameters proposed by an algorithm](concepts/params.md#parameters-proposed-by-an-algorithm) |
| [Algorithm: function form](concepts/algorithm-function.md) | Blocks with one trigger source: registration, parameter forms, `latest`, queues, periodic execution, `sync`, parallel computation | [Registration](concepts/algorithm-function.md#registration), [Parameter order and forms](concepts/algorithm-function.md#parameter-order-and-forms), [latest ports](concepts/algorithm-function.md#latest-ports), [Queues](concepts/algorithm-function.md#queues), [Periodic execution](concepts/algorithm-function.md#periodic-execution), [sync](concepts/algorithm-function.md#sync), [Context and parallel computation](concepts/algorithm-function.md#context-and-parallel-computation), [Other options](concepts/algorithm-function.md#other-options) |
| [Algorithm: class form](concepts/algorithm-class.md) | Blocks with several trigger sources or state: `ON`, `ON_PERIOD`, lifecycle callbacks | [A single handler](concepts/algorithm-class.md#a-single-handler), [Several handlers](concepts/algorithm-class.md#several-handlers), [Parameter order of handlers](concepts/algorithm-class.md#parameter-order-of-handlers), [ON_PERIOD](concepts/algorithm-class.md#on_period), [Detecting waiting time](concepts/algorithm-class.md#detecting-waiting-time), [Lifecycle callbacks and end of data](concepts/algorithm-class.md#lifecycle-callbacks-and-end-of-data), [ON_SYNC and SYNC_TIMEOUT](concepts/algorithm-class.md#on_sync-and-sync_timeout) |
| [Data types](concepts/types.md) | In-process types, ROS messages, custom messages, `VIEW`, `TypeAdapter` | [In-process types](concepts/types.md#in-process-types), [ROS messages](concepts/types.md#ros-messages), [Custom messages](concepts/types.md#custom-messages), [VIEW](concepts/types.md#view), [TypeAdapter](concepts/types.md#typeadapter) |
| [Shared resources](concepts/resources.md) | State read and written by several blocks: locks, computing outside the lock, copy-on-write, saving | [Declaration and use](concepts/resources.md#declaration-and-use), [Locks](concepts/resources.md#locks), [Long computations: computing outside the lock](concepts/resources.md#long-computations-computing-outside-the-lock), [Version events](concepts/resources.md#version-events), [versioned and copy-on-write types](concepts/resources.md#versioned-and-copy-on-write-types), [Saving and loading](concepts/resources.md#saving-and-loading), [Snapshots](concepts/resources.md#snapshots), [fw::File](concepts/resources.md#fwfile) |
| [Tiled maps: fw::TiledMap](concepts/tiled-map.md) | Large, locally updated data such as maps: designing tiles and keys, COW types, snapshots and versioned resources, differences, working sets larger than memory | [Designing tiles and keys](concepts/tiled-map.md#designing-tiles-and-keys), [Basic operations](concepts/tiled-map.md#basic-operations), [COW types](concepts/tiled-map.md#cow-types), [Sending snapshots](concepts/tiled-map.md#sending-snapshots), [As a versioned resource](concepts/tiled-map.md#as-a-versioned-resource), [Processing only what changed](concepts/tiled-map.md#processing-only-what-changed), [Memory](concepts/tiled-map.md#memory), [Larger than memory: fw::WorkingSet](concepts/tiled-map.md#larger-than-memory-fwworkingset) |
| [Cycles and feedback](concepts/feedback.md) | The rules cycles in a graph must follow |  |
| [Call connections](concepts/calls.md) | Requests and responses between blocks: `SERVES` and `CALLS` |  |
| [Files and URIs](concepts/files.md) | `config://`, `out://`, `state://`, `data://`, `bags://` and file plugins | [Built-in prefixes](concepts/files.md#built-in-prefixes), [out://](concepts/files.md#out), [state://](concepts/files.md#state), [File-reading plugins](concepts/files.md#file-reading-plugins), [File-writing plugins](concepts/files.md#file-writing-plugins) |
| [Boxes and the ROS boundary](concepts/boxes-ros.md) | The rules and costs of splitting into boxes, cross-box connections, ROS topics, services, TF, priority and crashes | [Splitting into boxes](concepts/boxes-ros.md#splitting-into-boxes), [Cross-box connections](concepts/boxes-ros.md#cross-box-connections), [ROS topics](concepts/boxes-ros.md#ros-topics), [ROS services and TF](concepts/boxes-ros.md#ros-services-and-tf), [Priority and crash handling](concepts/boxes-ros.md#priority-and-crash-handling) |
| [Behavior trees](concepts/behavior-tree.md) | Tree files, BT algorithms, keys and ports, interoperating with BehaviorTree.CPP | [The mission tree](concepts/behavior-tree.md#the-mission-tree), [BT algorithms](concepts/behavior-tree.md#bt-algorithms), [Keys and ports](concepts/behavior-tree.md#keys-and-ports), [Tree files](concepts/behavior-tree.md#tree-files), [Behavior of a behavior block](concepts/behavior-tree.md#behavior-of-a-behavior-block), [Interoperating with BehaviorTree.CPP and Groot](concepts/behavior-tree.md#interoperating-with-behaviortreecpp-and-groot) |
| [Recording, playback and replay](concepts/recording.md) | Taps, recordings, fw viewer, replay, offline evaluation | [tap](concepts/recording.md#tap), [Recordings](concepts/recording.md#recordings), [fw viewer](concepts/recording.md#fw-viewer), [Replay](concepts/recording.md#replay), [Offline evaluation and job mode](concepts/recording.md#offline-evaluation-and-job-mode) |
| [Built-in blocks](concepts/builtin-blocks.md) | `fw/Merge` and the other built-in blocks |  |
| [Health and error handling](concepts/health.md) | The sources of ok / degraded / error, `input_timeout`, `/diagnostics`, `on_error`, the order of stopping | [Sources of status](concepts/health.md#sources-of-status), [input_timeout](concepts/health.md#input_timeout), [Publishing: /diagnostics](concepts/health.md#publishing-diagnostics), [on_error](concepts/health.md#on_error-after-entering-error), [Stopping](concepts/health.md#stopping) |
| [The editor, statistics and fw_agent](concepts/tools-agent.md) | The manifest the tools rely on, the canvas and running graphs, what the statistics contain, the role of `fw_agent`, extension settings | [The manifest](concepts/tools-agent.md#the-manifest-the-blocks-the-tools-see), [Graph files and the canvas](concepts/tools-agent.md#graph-files-and-the-canvas), [Runtime statistics](concepts/tools-agent.md#runtime-statistics), [fw_agent](concepts/tools-agent.md#fw_agent), [Extension settings](concepts/tools-agent.md#extension-settings) |
| [Versions and the ABI](concepts/versioning.md) | The fw version and the ABI tag, the check at load time, `fw packages` statuses, a `.deb`'s version binding; the steps of an upgrade are in [Upgrading fw](guides/upgrade-fw.md) | [The check at load time](concepts/versioning.md#the-check-at-load-time), [What raises the ABI](concepts/versioning.md#what-raises-the-abi), [A .deb's dependencies](concepts/versioning.md#a-debs-dependencies) |

## Reference

| Topic | Content |
|---|---|
| [Graph file](reference/graph-file.md) | Every key of graph files |
| [Registration macros](reference/macros.md) | All registration macros |
| [Port declarations and parameter forms](reference/ports.md) | Port declarations and the parameter forms of handlers |
| [Commands](reference/commands.md) | Every `fw` command |
| [Error messages](reference/errors.md) | Common error messages and their remedies |
| [Development tools](reference/tools.md) | Quick reference for `fw scaffold` and fw editor |
| [spec](reference/spec.md) | Blocks and types as JSON: `fw spec`, `fw scaffold --spec` |
| [Benchmarks](reference/benchmarks.md) | Running the benchmarks, comparing two runs, reading the real-time, memory, CPU and burst reports |
| [Known limitations](reference/limits.md) | What is not possible yet |
| [Simulator protocol](reference/sim-protocol.md) | The robot description, control messages and time shared with a simulator |

## Where to look

| Goal | See |
|---|---|
| Create a new block | [A1](example/a1-bag-driver.md) (driver), [A2](example/a2-features.md) (algorithm), [B2](example/b2-motors.md) (device); in the editor, [the block editor](reference/tools.md#the-block-editor); for the command, [fw scaffold](reference/tools.md#fw-scaffold); as JSON, [spec](reference/spec.md) |
| Add a port to an existing block | [Changing an existing block](reference/tools.md#changing-an-existing-block); for the command, [fw spec apply](reference/spec.md#fw-spec-apply) |
| Define parameters and adjust them while running | [Parameters](concepts/params.md), [running B3](example/b3-wheel-loop.md#b35-running) |
| Define your own data types or messages | [Data types](concepts/types.md), [A2.1](example/a2-features.md#a21-the-type), [B2.1](example/b2-motors.md#b21-the-wheels-types) |
| Share state among several blocks | [Shared resources](concepts/resources.md), [A3.4](example/a3-tracking-mapping.md#a34-two-trees-sharing-a-map-versioned) |
| Store maps or other large tiled data | [Tiled maps: fw::TiledMap](concepts/tiled-map.md), [A3.4](example/a3-tracking-mapping.md#a34-two-trees-sharing-a-map-versioned) |
| Drive motors, arms and other hardware | [B2](example/b2-motors.md), [B3](example/b3-wheel-loop.md), [Devices and actuators](concepts/device.md) |
| Run the same graph in a simulator | [Running a graph in a test world](guides/sim-world.md), [B1](example/b1-robot-sim.md), [Simulation](concepts/sim.md), [Simulator protocol](reference/sim-protocol.md) |
| A control loop that runs in order at a fixed rate | [B3](example/b3-wheel-loop.md#b34-the-group-and-the-graph), [Control loops: groups](concepts/control-loop.md) |
| Rebuild a project after upgrading fw | [Upgrading fw](guides/upgrade-fw.md) |
| Run a long computation without blocking other blocks | [Long computations: computing outside the lock](concepts/resources.md#long-computations-computing-outside-the-lock), [Context and parallel computation](concepts/algorithm-function.md#context-and-parallel-computation) |
| Communicate with existing ROS nodes | [B4](example/b4-odom-ros.md), [Boxes and the ROS boundary](concepts/boxes-ros.md) |
| Put blocks in different processes | [Splitting into boxes](concepts/boxes-ros.md#splitting-into-boxes) |
| Write mission flows | [A3.2](example/a3-tracking-mapping.md#a32-the-tracking-behavior-tree), [Behavior trees](concepts/behavior-tree.md) |
| Read and write files, keep data across runs | [Files and URIs](concepts/files.md), [A3.6](example/a3-tracking-mapping.md#a36-the-vocabulary-an-fs-plugin) |
| Observe data inside the graph | [tap](concepts/recording.md#tap), [B1.5](example/b1-robot-sim.md#b15-running-in-the-world) |
| Record, play back, replay from a recording | [A5](example/a5-job-evaluation.md), [Recording, playback and replay](concepts/recording.md) |
| Restart or stop a block automatically on error | [on_error](concepts/health.md#on_error-after-entering-error), [Priority and crash handling](concepts/boxes-ros.md#priority-and-crash-handling) |
| Understand the statistics in the details panel | [Runtime statistics](concepts/tools-agent.md#runtime-statistics) |
| Measure the framework's latency, memory and CPU cost | [Benchmarks](reference/benchmarks.md) |
| Test a block without running a graph | [Testing blocks](guides/testing.md) |
| A handler never runs; the build or check fails | [Debugging](guides/debugging.md), [Error messages](reference/errors.md) |
| Look up a key of the graph file | [Graph file](reference/graph-file.md) |
| Let Claude Code read this documentation | `fw docs --path`, [Commands](reference/commands.md) |
