[fw documentation](../README.md) › Concepts

# Algorithm: function form

An algorithm is a block triggered by data or by a timer. An algorithm without internal state and with a single trigger source can be written as one function. This is the simplest form and should be preferred.

## Registration

```cpp
FW_REGISTER_ALGORITHM(function,
    INPUTS(("port", Type, trigger|latest|sync [, options...]), ...),
    RESOURCES(("port", Type, read|write [, NONBLOCKING]), ...),
    OUTPUTS(("port", Type [, STREAM(n)]), ...),
    PERIOD(duration [, catchup]),
    OPTIONS(...));
```

Every clause is optional, but a block needs at least one trigger source: a `trigger` port, a group of `sync` ports, or `PERIOD`. The function form can have only **one** trigger source; with two or more, use the class form ([Algorithm: class form](algorithm-class.md)); otherwise compilation fails.

The block in `ekf_nav` that transforms lidar point clouds into the map frame is a typical example: it runs when a point cloud arrives and reads the newest pose at that moment.

**`algorithms/scan_deskew/scan_deskew.cpp`** (excerpt)

```cpp
void scan_deskew(const sensor_msgs::msg::PointCloud2& c, const ekf_nav::EkfState& pose, ekf_nav::Scan& out) {
    out.at = pose;
    out.xy.reserve(c.width * 2);
    const double cs = std::cos(pose.yaw), sn = std::sin(pose.yaw);
    for (std::uint32_t i = 0; i < c.width; ++i) {
        float p[3];
        std::memcpy(p, &c.data[static_cast<std::size_t>(i) * c.point_step], 12);
        out.xy.push_back(static_cast<float>(pose.x + cs * p[0] - sn * p[1]));
        out.xy.push_back(static_cast<float>(pose.y + sn * p[0] + cs * p[1]));
    }
}

FW_REGISTER_ALGORITHM(scan_deskew,
    INPUTS(("cloud", sensor_msgs::msg::PointCloud2, trigger, QUEUE(4, drop_oldest)),
           ("pose", ekf_nav::EkfState, latest, INIT(ekf_nav::EkfState{}))),
    OUTPUTS(("scan", ekf_nav::Scan)));
```

## Parameter order and forms

The framework binds ports to the function's parameters **by position**, regardless of parameter names. The order is fixed:

```text
[fw::Context&]  →  INPUTS in declaration order  →  RESOURCES in declaration order  →  OUTPUTS in declaration order
```

A mismatch in order, count or type is a compile error. The compiler's messages are usually long; the actual cause is on the line beginning with `fw:`, for example:

```text
fw: this parameter is bound to an input port but is an output form (non-const reference); check the parameter order
fw: parameter type differs from the type of the input port it is bound to
fw: the handler's parameter count does not match its ports (the order is inputs, resources, outputs)
```

An input parameter can take the following forms; the port's type is `T` in every case:

| Form | Use |
|---|---|
| `const T&` | The general case. Borrows the data without copying |
| `Msg<T>` | When the timestamp is needed (`x.stamp()`), or the data is stored in a member for later use. Access the value with `*x` or `x->` |
| `T` | When the received content must be modified; the framework copies it first |
| `fw::Optional<const T&>`, `fw::Optional<Msg<T>>` | `latest` ports only: empty while there is no data yet, for the function to handle |

The form of an output parameter decides whether this execution sends data:

| Form | Behavior |
|---|---|
| `T& out` | Always sent; the content of `out` when the function returns is the output |
| `fw::Optional<T>& out` | May be left unsent. If not assigned, no message is produced and nothing downstream is triggered |
| `Msg<T>& out` | Sets its own timestamp, or forwards a received message unchanged; throws if not assigned |
| `fw::Optional<Msg<T>>& out` | As above, but may be left unsent |

`scan_match` sends no correction while the map is still empty, which is what an optional output is for:

```cpp
void scan_match(const ekf_nav::Scan& s, fw::Read<ekf_nav::Grid> grid, fw::Optional<ekf_nav::Correction>& corr) {
    if (grid->tiles.size() == 0) return;   // nothing is sent, nothing downstream runs
    ekf_nav::Correction c;
    // ...
    corr = c;
}
```

Outputs are sent after the function returns; they never trigger downstream blocks recursively during the call. An output inherits the triggering input's timestamp by default. To set it explicitly, use `Msg<T>&` with `fw::make_msg(value, stamp)`; to forward an input unchanged (keeping its timestamp, without copying), assign the received `Msg<T>` to the output.

## latest ports

A `latest` port keeps the newest value, which every execution can read, but the port itself does not trigger execution. Parameters, maps and feedback values are usually received on `latest` ports.

While a `latest` port has not received data, handlers that use it do not run, and the data that triggers them stays in the queue. Two ways avoid this wait:

- Give the port an initial value with `INIT(value)`, like the `pose` port of `scan_deskew` above. `INIT` applies only to `latest` ports.
- Declare the parameter as `fw::Optional<const T&>`; the handler then runs without a value and handles that case itself.

Parameters from `config://` are always delivered first at startup, so parameter ports need no `INIT`.

The value of a `latest` port is read on every execution, whether or not it has been updated. Feedback that is an event (for example the result of one relocalization) and must be handled only once is told apart by its timestamp:

```cpp
struct NewValueOnly {
    fw::Time seen{};
    void on_n(const int& n, fw::Optional<Msg<int>> fix) {
        if (fix && fix->stamp() != seen) {
            seen = fix->stamp();
            // a new value
        }
    }
};
```

## Queues

A block executes only once at a time. Data arriving during an execution waits in the input port's queue, whose depth and overflow policy are declared with `QUEUE`:

| Declaration | Behavior |
|---|---|
| None | Depth 1; only the newest value is kept (10 for `sync` ports; `n` when the upstream declares `STREAM(n)`) |
| `QUEUE(16, drop_oldest)` | Up to 16 values; when full, the oldest is dropped |
| `QUEUE(16, drop_newest)` | Up to 16 values; when full, the newly arrived value is dropped |

A default depth of 1 means that data is replaced when processing falls behind. This is usually the right behavior for sensor data, but it is easily mistaken for a bug at first: a block with the default queue that receives five values from a driver at one instant often processes only the first and the last.

The framework offers no policy that blocks the upstream when a queue is full, because on a graph with feedback that causes deadlocks. Data that must not be lost is declared with `STREAM` ([Data that must not be lost](driver.md#data-that-must-not-be-lost)) or given a sufficient queue depth.

Queue depths can be overridden per instance in the graph, without changing the code:

```yaml
match: { algorithm: scan_match, queue: { scan: 8 } }
match: { algorithm: scan_match, queue: { scan: { depth: 8, policy: drop_newest } } }
```

In fw editor, select the block: its details list each input's queue under **Inputs**, and where it comes from: the block's `QUEUE`, the upstream's `STREAM(n)`, or fw's default. Changing the depth or the policy writes `queue:` in the graph, and **Default** takes it out.

Dropped values are counted in the port's statistics, shown in the details panel too.

## Periodic execution

`PERIOD` makes a block execute at a fixed period, without a triggering input. `ekf_nav` exports its map as an `OccupancyGrid` every two seconds:

**`algorithms/map_export/map_export.cpp`** (excerpt)

```cpp
void map_export(fw::Read<ekf_nav::Grid> grid, nav_msgs::msg::OccupancyGrid& out) { /* ... */ }

FW_REGISTER_ALGORITHM(map_export,
    RESOURCES(("grid", ekf_nav::Grid, read)),
    OUTPUTS(("map", nav_msgs::msg::OccupancyGrid)),
    PERIOD(2s));
```

The period follows the ROS clock, and therefore simulated time during replay. Periods missed because the block could not run in time are merged into one execution; `PERIOD(2s, catchup)` runs each of them instead. Time literals (`2s`, `500ms`) can be written directly in the macro. The input ports of a periodic block are usually `latest`.

## sync

`sync` is for data that must be processed in pairs, such as the left and right images of a stereo camera. Ports declared `sync` are matched by timestamp, and the handler runs once a complete set is available:

```cpp
void pair_up(Msg<Reading> a, Msg<Reading> b, double& diff) { diff = a->celsius - b->celsius; }

FW_REGISTER_ALGORITHM(pair_up,
    INPUTS(("a", Reading, sync), ("b", Reading, sync)),
    OUTPUTS(("diff", double)),
    OPTIONS(SYNC_SLOP(50ms)));
```

The matching method is given in `OPTIONS`:

| Option | Behavior |
|---|---|
| None | Approximate matching: the set closest in time, with no limit on the time difference |
| `SYNC_SLOP(t)` | Approximate matching; values more than `t` apart are not matched |
| `SYNC_EXACT` | Matched only when the timestamps are identical; mutually exclusive with `SYNC_SLOP` |

The output's timestamp is that of the first `sync` port. A function's `sync` ports are one group; a block with several groups, each matched on its own, uses the class form ([Several sync groups](algorithm-class.md#several-sync-groups)).

Every `sync` port is required: if any one stream stops, the whole block stops executing. A fusion that must keep working with one stream missing should not use `sync`; use the class form instead, handling the main data with `ON` and reading the others as `latest`. If a missing stream needs special handling, use `SYNC_TIMEOUT` ([ON_SYNC and SYNC_TIMEOUT](algorithm-class.md#on_sync-and-sync_timeout)). If a block is never called while the log warns that data was dropped before it could be matched, first check whether the two streams' timestamps come from the same clock.

## Context and parallel computation

A handler that needs to interact with the framework adds `fw::Context&` as its **first parameter**. It corresponds to no port:

| Member | Purpose |
|---|---|
| `ctx.report(fw::Health::ok / degraded / error, "message")` | Reports health status, shown in `/diagnostics` and the editor |
| `ctx.exceptions()` | How many exceptions this block has thrown, `total` and `recent` ([Deciding by the number of exceptions](health.md#deciding-by-the-number-of-exceptions)) |
| `ctx.threads()` | This block's thread budget |
| `ctx.call("port", request)` | Calls another block ([Call connections](calls.md)) |

Pose-graph optimization is the only long-running computation in `ekf_nav`. It declares two threads and parallelizes with `fw::parallel_for`:

**`algorithms/optimize/optimize.cpp`** (excerpt)

```cpp
void optimize(fw::Context& ctx, const ekf_nav::LoopProblem& lp, ekf_nav::LoopResult& out) {
    out.query = lp.query;
    out.poses = lp.poses;
    fw::parallel_for(ctx, 0, out.poses.size(), [&](std::size_t i) {
        // ... the work on pose i
    });
}

FW_REGISTER_ALGORITHM(optimize,
    INPUTS(("problem", ekf_nav::LoopProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", ekf_nav::LoopResult)),
    OPTIONS(THREADS(2)));
```

`THREADS(n)` is the **total** number of threads available to the block while it executes, including the worker that runs it. `fw::parallel_for` runs in parallel within this budget, and the calling thread takes part; `ctx.report` and `ctx.call` must not be used inside the loop body. The graph can override the budget per instance with `threads:`.

The framework adds up each box's workers and all blocks' extra threads, and warns at load time when the total exceeds the machine's cores (the graph file's `cores`, or this machine's when not set). While running it also monitors the process's actual thread count and warns when it exceeds what was declared. Always use `fw::parallel_for` rather than creating threads yourself or relying on OpenMP: OpenMP keeps a set of threads for every thread that calls it, a number the block cannot control.

## Other options

| Option in `OPTIONS` | Meaning |
|---|---|
| `SYNC_EXACT`, `SYNC_SLOP(t)` | How `sync` matches ([sync](#sync)); with several groups, how those match that do not say it themselves |
| `MAX_WAIT(t)` | The warning threshold for waiting time ([Detecting waiting time](algorithm-class.md#detecting-waiting-time)) |
| `THREADS(n)` | The thread budget ([Context and parallel computation](#context-and-parallel-computation)) |
| `FW_REENTRANT` | Allows the same block to execute several times concurrently. Use only when the function is known to be safe to run in parallel, and only for blocks with a single handler |
| `RESTART_PROCESS` | Declares that this block cannot be restarted cleanly within the process (for example because it uses a third-party library with global state); when a restart is needed, the whole process must be restarted |
