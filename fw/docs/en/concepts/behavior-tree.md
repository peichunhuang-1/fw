[fw documentation](../README.md) › Concepts

# Behavior trees

Mission-level flows, such as checking a condition first, doing something else on failure, aborting halfway, timeouts and retries, quickly become hard to maintain when expressed with ordinary blocks and connections. fw handles such flows with **behavior trees**: the flow is written in a tree file, the tree's leaf nodes are short pieces of C++, and the whole tree is one block in the graph, called a behavior block. Node semantics follow BehaviorTree.CPP 4.11 (BT.CPP below), so readers familiar with it can apply their existing knowledge directly.

## The mission tree

The mission of `ekf_nav`: patrol four waypoints while the battery is sufficient, and return to charge when it is low. The tree is split into three files; the root tree refers to the other two as subtrees:

**`graphs/trees/mission.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  battery: { type: fw/float64, mode: latest, init: 100 }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
  charging: { type: fw/bool }
root:
  Fallback:
    children:
      - ReactiveSequence:
          children:
            - battery_ok: { level: "{battery}", min: 20 }
            - SubTree: { tree: trees/patrol.tree.yaml, name: patrol, pose: "{pose}", cmd: "{cmd}" }
      - SubTree: { tree: trees/dock.tree.yaml, name: dock, level: "{battery}", charging: "{charging}" }
```

**`graphs/trees/patrol.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
blackboard:
  wp: { type: fw/int32, init: 0 }
root:
  Sequence:
    children:
      - next_goal: { index: "{wp}", goal: "{goal}" }
      - RetryUntilSuccessful:
          num_attempts: 3
          child:
            Timeout:
              duration: 40s
              child: { GoTo: { pose: "{pose}", goal: "{goal}", cmd: "{cmd}" } }
```

**`graphs/trees/dock.tree.yaml`**

```yaml
version: 1
inputs:
  level: { type: fw/float64 }
outputs:
  charging: { type: fw/bool }
root:
  Sequence:
    children:
      - Sleep: { duration: 1s }
      - Charge: { level: "{level}", charging: "{charging}" }
```

A tree file's `inputs` and `outputs` are the tree's external interface and become the behavior block's ports in the graph:

```yaml
boxes:
  mission:
    blocks:
      bat:     { algorithm: Battery }
      mission: { tree: trees/mission.tree.yaml }     # relative to graphs/
edges:
  - ekf.pose         -> mission.pose
  - bat.level        -> mission.battery
  - mission.charging -> bat.charging
  - mission.cmd      -> ros.cmd
```

A tree executes in units of **ticks**. `pose` is a `trigger` input: every pose received ticks the tree once from the root. `battery` is `latest`: it only updates a value and causes no tick. The root's `Fallback` tries patrolling first; `ReactiveSequence` re-checks `battery_ok` on every tick, and when the charge drops below 20 it fails, the patrol in progress is aborted (`GoTo` receives halted and sends zero velocity), and `Fallback` moves on to the charging subtree until the charge is back above 95.

## BT algorithms

The leaf nodes of a tree are called BT algorithms. They are a different kind of block from ordinary algorithms: they are registered with a different set of macros, can only be placed in tree files, are triggered by the tree's ticks rather than by data, and return a `fw::bt::Status`. Using one kind in place of the other is a load error.

There are three kinds of BT algorithms, corresponding to the three node kinds of BT.CPP:

| BT.CPP | Registration macro | When it is called | May return |
|---|---|---|---|
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` | Every tick | SUCCESS, FAILURE |
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` | Every tick | SUCCESS, FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START, ON_RUNNING, ON_HALTED)` | See below | SUCCESS, FAILURE, RUNNING |

The first two also have `_CLASS` versions, which specify their handler with `ON_TICK(&Cls::fn)`. The leaves of `ekf_nav` cover all three kinds:

**The `.cpp` files of the same name under `algorithms/battery_ok/`, `next_goal/` and `GoTo/`** (excerpt)

```cpp
fw::bt::Status battery_ok(const double& level, const double& min) {
    return level >= min ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}

// The next waypoint of a square patrol
fw::bt::Status next_goal(fw::InOut<int>& index, ekf_nav::Goal& goal) {
    if (!index.has_value()) index.emplace(0);
    static const double wp[4][2] = {{10, 0}, {0, 10}, {-10, 0}, {0, -10}};
    *index = (*index + 1) % 4;
    goal = ekf_nav::Goal{wp[*index][0], wp[*index][1]};
    return fw::bt::Status::SUCCESS;
}

struct GoTo {
    fw::bt::Status start(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, Twist& cmd);
    fw::bt::Status running(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, fw::Optional<Twist>& cmd);
    void halted(fw::Optional<Twist>& cmd) { cmd = Twist{}; }
};

FW_REGISTER_BT_CONDITION(battery_ok, INPUTS(("level", double, latest), ("min", double, latest)));
FW_REGISTER_BT_ACTION(next_goal, INPUTS(("index", int, inout)), OUTPUTS(("goal", ekf_nav::Goal)));
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", PoseWithCovarianceStamped, latest), ("goal", ekf_nav::Goal, latest)),
    OUTPUTS(("cmd", Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, EMITS("cmd")));
```

The three handlers of a `StatefulAction` are called at different times: `ON_START` when the node is ticked from IDLE; `ON_RUNNING` when it is ticked again while RUNNING; and `ON_HALTED` when it is aborted while RUNNING. All three must be declared.

The rules for BT algorithms:

- Inputs are always `latest` or `inout`. They are not triggered by data, so they cannot declare `trigger` or `sync`, nor use clauses such as `ON`, `ON_SYNC`, `PERIOD`, `ON_EOS`, `CALLS` and `SERVES`. They can use `RESOURCES`, `OPTIONS(THREADS(n))` and the four lifecycle callbacks.
- A Condition has no outputs, cannot write resources, and cannot have `inout` ports; register it as an Action when it needs to write.
- `ON_HALTED` returns `void`. It is called whether or not its inputs have values, so the inputs it `USES` must be declared `fw::Optional`.
- Ports must not be named `name`, `child` or `children`, which are reserved words of tree files.
- Returning a status that is not allowed (for example RUNNING from a Condition) counts as FAILURE and is counted in `bad_status`.
- Each leaf in a tree is an independent object; the same class appearing twice is two objects.

## Keys and ports

Data within a tree is stored on **keys**, which correspond to BT.CPP's blackboard entries and keep only the newest value. In a tree file, each port of a leaf is connected to a key or given a constant: a string that is exactly `"{name}"` connects to a key, and anything else is a constant, converted according to the port's type at load time. In the example above, `min: 20` is a constant, and `level: "{battery}"` connects to the key `battery`.

Keys come from three sources: the tree's `inputs` and `outputs` (their names are the key names), the internal keys declared in `blackboard:`, and keys implicitly created by the first port that writes them (such as `goal` in `patrol`). Ports using the same key must have the same type. The tree's `inputs` are read-only within the tree.

A leaf's parameter form decides what happens when a key has no value:

| Parameter | When the key has no value |
|---|---|
| `const T&`, `Msg<T>` | The node is not called and counts as FAILURE, counted in `missing_input` |
| `fw::Optional<const T&>`, `fw::Optional<Msg<T>>` | Called as usual, for the node to handle |
| `T&` (output) | Always written to the key on return, whatever the returned status |
| `fw::Optional<T>&` (output) | Neither written nor sent if not assigned |
| `fw::InOut<T>&` | Called as usual, with `has_value()` `false` |

`fw::InOut<T>` corresponds to BT.CPP's bidirectional ports: it reads and rewrites the same key. It is declared as `inout` in `INPUTS` and provides `has_value()`, `*`, `->`, `emplace()` and `reset()`; on return, a value is written back to the key, and after `reset()` the key is cleared. Only BT algorithms can use it.

A leaf that throws counts as FAILURE, writes no key, and makes the block degraded.

Types that can be written directly as constants are `fw/bool`, integers and floating-point numbers, `fw/string`, `FW_PARAMS` structs (written as a YAML map), and enumerations declared with `FW_ENUM` (written by name):

```cpp
namespace learn { enum class Mode { AUTO, MANUAL }; }
FW_ENUM(learn::Mode, "learn/Mode", AUTO, MANUAL)
```

`FW_ENUM` also registers the type ID, must be written at global scope, and accepts only `enum class`. Enumerations are often combined with `Switch2`–`Switch6` to choose a branch by a key's value.

## Tree files

Tree files are under `graphs/`, with names ending in `.tree.yaml`, by convention in `graphs/trees/`.

| Key | Meaning |
|---|---|
| `version` | Always `1` |
| `inputs.<name>` | An external input. `type`, `mode` (default `latest`), `queue` (required for `trigger` and `wake`), `init` (`latest` only) |
| `outputs.<name>` | An external output. `type`. Sent when a node writes this key |
| `resources.<name>` | A resource port. `type`. Connected in the graph as described in [Shared resources](resources.md) |
| `blackboard.<name>` | An internal key. `type`, `init` |
| `tick` | `{ period: 100ms }`: periodic ticks |
| `sync` | Required with `sync` inputs: `{ slop: 20ms }` or `{ exact: true }` |
| `root` | The root node |

An input's `mode` decides whether data arriving on it ticks the tree:

| mode | When data arrives |
|---|---|
| `latest` | Only updates the key |
| `trigger` | Updates the key and ticks once; once per value, never merged |
| `sync` | When a set is matched, updates the whole set's keys and ticks once |
| `wake` | Like `trigger`, but excluded from the cycle rules and the end-of-data decision. For receiving feedback, such as the results of actions |

A root tree needs at least one tick source: a `trigger`, `sync` or `wake` input, or `tick: period`. A high-rate `trigger` makes the tree tick at the same rate; the tree of `ekf_nav` ticks 50 times per second, which is no problem because its leaves are light. fw has no `tickWhileRunning` polling as in BT.CPP: when the root stays RUNNING and no new data arrives, the tree does not advance. Connect the data needed to decide whether an action has finished as `trigger` or `wake`; wrap the node in `Timeout` when a timeout is needed.

A node is written as `{ kind: { ... } }`. The children of a Control node go in `children:`, the child of a Decorator in `child:`, and a leaf's ports and a built-in node's parameters at the same level. Each node can be given a name unique within the tree with `name:`; otherwise it is named automatically in preorder (`GoTo`, `GoTo_2`), and statistics and taps use that name.

The built-in nodes, with the same semantics as in BT.CPP 4.11:

| Category | Nodes |
|---|---|
| Control | `Sequence`, `SequenceWithMemory`, `ReactiveSequence`, `AsyncSequence`, `Fallback`, `ReactiveFallback`, `AsyncFallback`, `Parallel` (`success_count`, `failure_count`), `ParallelAll` (`max_failures`), `IfThenElse`, `WhileDoElse`, `Switch2`–`Switch6` (`variable`, `case_1`…) |
| Decorator | `Inverter`, `ForceSuccess`, `ForceFailure`, `Repeat` (`num_cycles`), `RetryUntilSuccessful` (`num_attempts`), `KeepRunningUntilFailure`, `Timeout` (`duration`), `Delay` (`delay`), `RunOnce` (`then_skip`), `SkipUnlessUpdated`, `WaitValueUpdate` (`entry`), `SubTree` |
| Leaves | `AlwaysSuccess`, `AlwaysFailure`, `Sleep` (`duration`), `SetBlackboard` (`value`, `output_key`) |

The parameters of built-in nodes accept only constants. Time-based nodes use the ROS clock, and the framework adds a tick itself when they expire, so the nodes after a `Delay` need not wait for the next data. Scripting nodes such as `Script` and `Precondition`, and pre- and post-conditions on nodes (`_skipIf` and others), are not supported; express conditions with a Condition combined with `IfThenElse` or `Sequence`.

`SubTree` refers to another tree file, whose `inputs` and `outputs` are the subtree's interface. Keys other than `tree` and `name` are the subtree's ports: `"{key}"` shares one entry with the parent tree's key, and inputs can also take constants. Each instance of a subtree has its own internal keys. When a tree file is used as a subtree, its `mode`, `queue`, `tick` and `sync` have no effect; ticks come from the parent tree.

## Behavior of a behavior block

- **Ports**: from the tree file's `inputs`, `outputs` and `resources`. There is also a built-in output `status` (type `fw/BtStatus`, with `result`, `tick_seq` and `root_ticks`), sent once each time the root completes a round (SUCCESS or FAILURE), and not while RUNNING.
- **When outputs are sent**: a leaf's outputs are sent as soon as it returns, without waiting for the whole tick to finish. Their timestamp is that of the data that triggered the tick; ticks caused by a timer take the current clock.
- **Queues**: written in the tree file. A behavior block in the graph must not have `queue:`.
- **One tick at a time**: ticks from all sources enter one queue and run in order.
- **Starting and stopping**: on activate, the whole tree returns to IDLE, and the blackboard is cleared and its `init` values applied. On deactivate, the whole tree is aborted first (RUNNING nodes receive `ON_HALTED`, and their outputs are sent as usual), and then the blackboard is cleared.
- **End of data**: when all `trigger` and `sync` inputs have ended and there is no `tick: period`, the tree ends in the order described in [After EOS](#after-eos).
- **Resources**: locks are acquired once per tick and held until the tick ends. When the tree writes a `writer_pref` resource, readers and other writers wait for the whole tick; when readers cannot wait, use `versioned` instead.
- **Publishing `versioned` resources**: each leaf that declares write gets its own copy and publishes it when its handler returns, without waiting for the whole tick. Within one tick, later leaves continue writing on the result of earlier ones, so as many versions and version events are produced as there are writing leaves. When a leaf throws, its copy is discarded; returning FAILURE still publishes. Leaves that only read should declare read, so that versions without changes are not produced. The write lock is still held for the whole tick: readers are unaffected, but other writers wait until the tick ends. Within one tick, readers all see the same version, the one current when the tick began.

A skeleton for a new leaf can be generated with `fw scaffold <name> --kind bt_action|bt_stateful|bt_condition`.

## After EOS

A tree without `tick: period` goes through the following stages, in order, after its data ends:

1. **Draining**: once all `trigger` and `sync` inputs have ended and the queued ticks have run, no new ticks are accepted. A tick in progress runs to completion, including ticks caused by wake inputs and timers. Pending timers are then cancelled, and unprocessed data on wake inputs is discarded.
2. **Halting**: if the root is not RUNNING, all outputs (including `status`) end immediately and the tree moves directly to Closed. If the root is RUNNING, the outputs that `ON_HALTED` never sends (including `status`) end first, and then the whole tree is aborted.
3. **Closed**: once the abort completes, the outputs that `ON_HALTED` may send end. These are the outputs a stateful leaf's `ON_HALTED` lists in `EMITS`, and the tree outputs that the `InOut` ports it `USES` map to through keys.
4. **Ended**: the block ends only after every resource the tree reads has ended (a resource ends with its last writer).

The abort does not wait for the resources the tree reads to end, so what `ON_HALTED` sees is not necessarily a resource's final content; only the end of the block waits for resources. Consequently, a tree that reads resource R ends normally in `mode: job` even if it sends data over a `trigger` connection to R's writer, and its leaves need not declare R as write for this reason.

The R6 check of `fw check` uses the same rules: in the wait chain, `<block> (halts)` denotes this abort.

## Interoperating with BehaviorTree.CPP and Groot

```bash
fw bt export graphs/trees/mission.tree.yaml -o mission.xml    # a tree file and its subtrees → one XML document
fw bt import nav.xml graphs/trees                             # each <BehaviorTree> → one tree file
```

The export is XML with `BTCPP_format="4"`, including a `TreeNodesModel` from which Groot shows each node's ports. A tree's ID is the tree file's path under `graphs/trees/`, with `/` written as `__`. The sections specific to fw (`inputs`, `outputs`, `resources`, `blackboard`, `tick`, `sync`) are placed in each `<BehaviorTree>` as `<!-- fw: ... -->` comments and restored unchanged on re-import.

When importing, note the following:

- BT.CPP trees have no external interface, so an imported root tree has no `inputs:`, and `fw check` reports that there is no tick source. The import report lists keys that some node reads but no node writes, as a basis for adding `inputs:`.
- Leaves not found in the project are written to the tree file as they are, and the report includes the `fw scaffold` command that generates each one's skeleton.
- If a target file already exists, nothing is written; `--force` overwrites.
- `Script` is kept as a placeholder node. Any other unsupported content (scripting nodes, pre- and post-conditions, `@key`, built-in node parameters connected to keys, tree IDs, ports and keys whose names fw does not accept, `BTCPP_format="3"`) causes nothing to be written, and all problems are listed at once with line numbers. Convert version 3 XML to version 4 with Groot2 first.

Whether Groot2 preserves the `<!-- fw: ... -->` comments when saving has not been verified. If it does not, a tree file re-imported after editing in Groot2 needs those sections added again.
