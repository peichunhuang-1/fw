[fw documentation](../README.md) › Concepts

# Basic concepts

## Blocks, ports and graphs

The block is the basic unit of fw. A block usually corresponds to one C++ function or class and has a number of named, typed **input ports** and **output ports**. There are three kinds of blocks:

- **algorithm**: passive. The framework calls its handler when data arrives or a timer expires.
- **driver**: active. The framework gives it a dedicated thread, on which its own loop reads a sensor and sends data.
- **ROS boundary**: connects ports inside the graph to ROS topics, services or TF outside it.

Developers do not call handlers directly; they register them with the framework through registration macros:

```cpp
void tf_maker(const ekf_nav::EkfState& s, geometry_msgs::msg::TransformStamped& tf) { /* ... */ }

FW_REGISTER_ALGORITHM(tf_maker,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(2, drop_oldest))),
    OUTPUTS(("tf", geometry_msgs::msg::TransformStamped)));
```

The code declares only which ports a block has, not what they connect to. The connections are written in the graph file:

```yaml
boxes:
  est:
    blocks:
      ekf: { algorithm: Ekf }
      tfm: { algorithm: tf_maker }
edges:
  - ekf.state -> tfm.state
```

`tfm` is the name of this **instance**; `tf_maker` is the **type** name given at registration. One type can appear several times in a graph, and its instances are independent of each other. Connections always use instance names, written `instance.port`. Because wiring is separate from code, the same block can be used unchanged in different graphs, for example the graph that runs on the robot and the graph that replays a recording offline ([Recording, playback and replay](recording.md)).

An output port can be connected to several input ports; conversely, **an input port can have only one upstream connection**. To combine several sources, give each source its own port or use the built-in `fw/Merge` ([Built-in blocks](builtin-blocks.md)).

## Boxes

The blocks of a graph belong to one or more **process boxes** (boxes for short). A box corresponds to one operating-system process and has its own pool of worker threads. Within a box the framework passes pointers directly; a connection between boxes automatically becomes a ROS 2 topic, and the data is serialized at the boundary.

How blocks are split into boxes is decided by the graph file and is independent of the code. Performance is best when all blocks are in one box; split them only when you need crash isolation, different scheduling priorities, or a separation between external communication and core computation. [Boxes and the ROS boundary](boxes-ros.md) describes the rules and costs of splitting.

## Data ownership and zero copy

Within a box the framework passes every piece of data as a `shared_ptr<const T>`. How a handler receives the data is determined by its parameter type:

| Parameter type | Behavior |
|---|---|
| `const T&` | Borrowed. Not copied; must not be used after the function returns |
| `Msg<T>` | Held. Not copied; only the reference count is incremented. It can be stored in a member for later use, and its timestamp can be read |
| `T` | A modifiable copy, made by the framework |

Data flowing through ports is always read-only: the same data may be used by several downstream blocks at once, so the type system forbids modifying it. As a result, images or point clouds of hundreds of MB are passed within a box at no extra cost. State that several parties need to modify does not travel through ports; it is declared as a shared resource ([Shared resources](resources.md)).

## Triggers

Every input port declares a trigger policy, which decides whether the handler runs when data arrives:

| Policy | When data arrives |
|---|---|
| `trigger` | The data is queued and the handler runs |
| `latest` | The handler does not run; only the newest value is kept, to be read when the handler runs |
| `sync` | The data is matched by timestamp with the other `sync` ports of its group (all of them, unless the block has [several groups](algorithm-class.md#several-sync-groups)); the handler runs once a complete set is available |

Besides data, a block can also be triggered by a timer (`PERIOD`). A block can have several trigger sources, in which case each source has its own handler ([Algorithm: class form](algorithm-class.md)).

While a `latest` port has not received any data, handlers that use it do not run, and the data that would trigger them waits in the queue. This is the most common reason a handler "never runs"; [latest ports](algorithm-function.md#latest-ports) describes the two ways to deal with it.

## Timestamps

Every piece of data carries a timestamp (`fw::Time`, in nanoseconds). It is stored on the data's envelope, not in its content. A driver sets it when sending data, usually to the sensor's sampling time. By default a handler's outputs inherit the timestamp of the input that triggered it, so the final result of a sensor reading that passes through several blocks still carries the original sampling time. Outputs triggered by a timer take the current clock.

The framework uses the envelope timestamp for `sync` matching and latency statistics. The `header.stamp` inside a ROS message is part of the message content; the framework neither reads nor modifies it inside the graph, and converts between the two only at the ROS boundary, as configured ([ROS topics](boxes-ros.md#ros-topics)).

The clock is always the ROS 2 clock. When replaying an mcap file, set `use_sim_time: true`; timers and timestamps then advance with the recorded time. In fw editor, open the **Details** bar at the top right with nothing selected: it has the graph's own settings, and `use_sim_time` is ticked there.

## Threads and reentrancy

Each box has a set of worker threads (the number is set by the graph file's `workers`, 2 by default) on which handlers run. Each driver also has a thread of its own, which only reads its device and sends data.

All handlers and lifecycle callbacks of one block instance are mutually exclusive and never run at the same time, so the member variables of a class need no locks. The cost of this guarantee is that while one handler runs for a long time, data on the block's other ports must wait. The framework detects this situation and warns about it ([Detecting waiting time](algorithm-class.md#detecting-waiting-time)).

A block that needs internal parallelism declares the number of threads it needs with `OPTIONS(THREADS(n))` and uses `fw::parallel_for`; creating threads yourself is not recommended ([Context and parallel computation](algorithm-function.md#context-and-parallel-computation)).

## Error handling

The framework catches exceptions thrown by handlers. That execution is skipped, the block's health becomes degraded, and the next data is processed as usual; the process does not exit. The status recovers automatically once a statistics window passes without another exception.

The framework never decides that a block is broken because of how many exceptions it threw; that judgment belongs to the developer. A handler can report it explicitly with `ctx.report(fw::Health::error, "reason")`, also by the count that `ctx.exceptions()` gives ([Deciding by the number of exceptions](health.md#deciding-by-the-number-of-exceptions)), and the graph file's `on_error` then specifies whether to report it, restart the block, or stop the whole box ([Graph file](../reference/graph-file.md)).

For the sources of health status, `input_timeout`, `/diagnostics` and `on_error`, see [Health and error handling](health.md).

Crashes such as segmentation faults cannot be handled inside the process; only splitting into boxes isolates them. Whether a box is restarted after a crash is set by the graph file's `on_crash` ([Priority and crash handling](boxes-ros.md#priority-and-crash-handling)).

## Lifecycle

Each box goes through four stages in order: configure, activate, deactivate and cleanup, corresponding to a ROS 2 Lifecycle Node. Data flows only between activate and deactivate. A block can register callbacks for each stage to load models, open devices or release resources. There is also `ON_EOS`, called after all upstream data has ended, which offline processing uses to output final results ([Lifecycle callbacks and end of data](algorithm-class.md#lifecycle-callbacks-and-end-of-data)). For the order of stopping, `stop_timeout`, and what is kept when a stopped box is activated again, see [Stopping](health.md#stopping).
