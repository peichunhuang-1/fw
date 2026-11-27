[fw documentation](../README.md) › [Example tutorial](README.md) › 8. The mission

# 8. The mission: a behavior tree

After this step, the robot has a mission described by a behavior tree: patrol four points while the battery is sufficient, and go to charge when it is low. The mission runs in a process box of its own, `mission`, and velocity commands are published on `/nav/cmd_vel`.

In fw a behavior tree is one block (a **behavior block**): the inputs and outputs the tree file declares are its ports in the main graph. The tree's leaves are **BT algorithms** written in C++, the tree's structure is written in the tree file, and the semantics follow BehaviorTree.CPP 4.

![What step 8 adds: the behavior tree mission and bat in the process box mission, with the ekf and ros they connect to](../../img/ui-canvas-stage8.png)

The picture is the editor's canvas, showing only the blocks added in this step and the `ekf` and `ros` they connect to. `ekf.pose` is the tree's input `pose`; between `bat` and `mission` there are two connections in opposite directions (`bat.level` → `mission.battery`, `mission.charging` → `bat.charging`), the two crossing lines; `mission.cmd` is published as `/nav/cmd_vel` through `ros`.

## 8.1 The battery

The fake battery is an ordinary algorithm: every 500 ms it increases or decreases the charge depending on whether it is charging. Create its parameters first: **New block…**, kind `parameters`, name `MissionParams`, fields `drain_per_s` and `charge_per_s` (`double`, neither with a default).

```bash
fw scaffold MissionParams --kind params --field drain_per_s:double --field charge_per_s:double
```

Add the ranges `FIELD(drain_per_s, RANGE(0, 100)), FIELD(charge_per_s, RANGE(0, 100))` and create the parameter file:

**`config/mission.yaml`**

```yaml
drain_per_s: 0.5
charge_per_s: 5.0
```

Then the block: **New block…**, kind `algorithm`, name `Battery`, parameters `ekf_nav::MissionParams`, input `charging`: `fw/bool` (role `latest`), output `level`: `fw/float64`, period `500ms`, written as a class.

```bash
fw scaffold Battery --kind algorithm --class --input params=ekf_nav::MissionParams:latest \
    --input charging=fw/bool:latest --output level=fw/float64 --period 500ms
```

Replace its content with [`algorithms/Battery/Battery.cpp`](../../../examples/ekf_nav/algorithms/Battery/Battery.cpp). The only differences from the skeleton are the body and `INIT(false)` on `charging`: until some block sends `charging`, the battery is treated as not charging.

## 8.2 The leaves

A patrol waypoint is a simple type: **New block…**, kind `type`, name `Goal`, fields `x` and `y` (`double`, `0`).

```bash
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
```

There are three kinds of leaves, corresponding to the three node kinds of BehaviorTree.CPP:

| Kind | When to use | Leaves in this tutorial |
|---|---|---|
| condition | Returns success or failure immediately and changes nothing | `battery_ok` |
| action | An action that completes immediately | `next_goal` |
| stateful action | An action that takes several ticks to complete and can be aborted | `GoTo`, `Charge` |

Leaves are created with **New block…** of the tree tab (the tree tab exists only after the tree file is created in the next section; the commands below can be used first instead). The questions are the same as for ordinary blocks; conditions and actions are finally asked whether to be written as a function or a class (choose a function for all of them here), and stateful actions are always classes:

| | `battery_ok` | `next_goal` | `GoTo` | `Charge` |
|---|---|---|---|---|
| Kind | condition | action | stateful action | stateful action |
| Add an input | `level`, `min`: `fw/float64` | | `pose`: `geometry_msgs/msg/PoseWithCovarianceStamped`; `goal`: `ekf_nav/Goal` | `level`: `fw/float64` |
| Add an inout | | `index`: `fw/int32` | | |
| Add an output | | `goal`: `ekf_nav/Goal` | `cmd`: `geometry_msgs/msg/Twist` | `charging`: `fw/bool` |

```bash
fw scaffold battery_ok --kind bt_condition --input level=fw/float64 --input min=fw/float64
fw scaffold next_goal --kind bt_action --inout index=fw/int32 --output goal=ekf_nav/Goal
fw scaffold GoTo --kind bt_stateful --input pose=geometry_msgs/msg/PoseWithCovarianceStamped \
    --input goal=ekf_nav/Goal --output cmd=geometry_msgs/msg/Twist
fw scaffold Charge --kind bt_stateful --input level=fw/float64 --output charging=fw/bool
```

The skeleton of a stateful action has three handlers: `start` on the first tick, `running` on each later tick, and `halted` when the parent no longer needs it:

```cpp
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, latest), ("goal", ekf_nav::Goal, latest)),
    OUTPUTS(("cmd", geometry_msgs::msg::Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, USES("pose", "goal"), EMITS("cmd")));
```

Replace the contents of the four files with the example project's versions: [`battery_ok.cpp`](../../../examples/ekf_nav/algorithms/battery_ok/battery_ok.cpp), [`next_goal.cpp`](../../../examples/ekf_nav/algorithms/next_goal/next_goal.cpp), [`GoTo.cpp`](../../../examples/ekf_nav/algorithms/GoTo/GoTo.cpp), [`Charge.cpp`](../../../examples/ekf_nav/algorithms/Charge/Charge.cpp). The `halted` of `GoTo` and `Charge` reads no inputs, so the example removes the `USES` of `ON_HALTED`. For writing leaves, see [BT algorithms](../concepts/behavior-tree.md#bt-algorithms).

Finally, make the velocity commands publishable. In `algorithms/io/nav_ros.cpp`, add `#include <geometry_msgs/msg/twist.hpp>` and give `nav_ros_out` a fourth input:

```cpp
           ("cmd", geometry_msgs::msg::Twist, trigger)));
```

`nav_ros.cpp` now has the same content as [the example project's version](../../../examples/ekf_nav/algorithms/io/nav_ros.cpp). Press **Build**.

## 8.3 Three trees

The mission is split into three tree files in `graphs/trees/`: patrolling, charging, and the main tree combining them. Press **New block…** on the graph canvas and choose the kind `tree` to create a tree file; files under `graphs/trees/` open in a **tree tab**. The toolbar switches between two views: **Control** shows the control flow, with parents above children; **Data** shows the data flow, with the tree's inputs at the left, its outputs at the right, and the leaves reading and writing these keys in between.

![The Control view of the tree tab](../../img/ui-tree-control.png)

![The Data view of the tree tab: pose and battery at the left are the tree's inputs, cmd and charging at the right its outputs](../../img/ui-tree-data.png)

Trees are edited entirely in these two views, and each operation is written to the tree file directly:

| Operation | How | What is written to the tree file (example) |
|---|---|---|
| Adding a node | In the Control view, drag a control node, decorator or leaf from the palette between two children; the insertion point is marked while dragging. In an empty tree, the first node dropped becomes the root and can be placed anywhere on the canvas | `- battery_ok: { name: battery_ok }` |
| Reordering | Drag an existing node to another position; `Cmd+Z` undoes | The order of children |
| Adding a tree input | **+ input** in the toolbar, which asks for the name, type and `mode` (`trigger`, `latest`, `sync`, `wake`, or `none: a SubTree's input` for a tree used as a subtree) in turn; `trigger` also asks for the queue depth, and `latest` for an initial value | `battery: { type: fw/float64, mode: latest }` |
| Adding a tree output | **+ output** in the toolbar, which asks for the name and type | `charging: { type: fw/bool }` |
| Adding a variable of the tree | **+ blackboard** in the toolbar, which asks for the name, type and initial value | `wp: { type: fw/int32, init: 0 }` |
| Connecting a key to a leaf's port | In the Data view, draw from the key's endpoint to the leaf's port | `level: "{battery}"` |
| Connecting two leaves | In the Data view, draw from one leaf's output to another leaf's input: both are connected to the key the output already writes, or to a new key named after the output | `goal: "{goal}"` (on both) |
| A key from a port | In the Data view, let a leaf's port go over empty space: a key of the port's name, asking whether it is a key of the tree, a blackboard key, an input or an output | as chosen |
| Changing a key | In the Data view, select a key and change its name, role, type, `mode` and initial value in the panel at the top right | The corresponding entry in `inputs:`, `outputs:` or `blackboard:` |

> **Note** Dragging a node to the edge of the canvas pans the view automatically, and the tree may move out of view entirely; press Fit view at the bottom left to return to the whole tree.

### Building the three trees in the tree tab

In the order of what is depended on: first the two subtrees `patrol` and `dock`, then `mission`, which puts them together. Each tree is created from the graph's canvas with **New block…** → `tree`, typing its file name (`patrol`, `dock`, `mission`); the tree tab opens.

**patrol**

1. Control view: drag `Sequence` from the palette onto the canvas (it becomes the root) and `next_goal` into it; drag `RetryUntilSuccessful` after `next_goal`, `Timeout` into `RetryUntilSuccessful`, and `GoTo` into `Timeout`.
2. Select `RetryUntilSuccessful` and enter `3` for `num_attempts` in the panel; select `Timeout` and enter `40s` for `duration`.
3. **+ input**: name `pose`, type `geometry_msgs/msg/PoseWithCovarianceStamped`, and for the mode the last row, `none: a SubTree's input`. This tree runs as a subtree of `mission`: its ticks come from its parent, so a `mode` has no effect (`fw check` says so in a note).
4. **+ output**: `cmd`, `geometry_msgs/msg/Twist`.
5. **+ blackboard**: `wp`, `fw/int32`, init `0`. A variable of the tree itself (the number of the next waypoint), neither an input nor an output.
6. Switch to the Data view and draw: from the right end of key `wp` to `next_goal.index` (`index` is inout: read, then written back to the same key, so it is drawn as two lines, there and back); `pose` → `GoTo.pose`; `GoTo.cmd` → `cmd`.
7. Draw from `next_goal`'s output `goal` straight to `GoTo`'s input `goal`: a key `goal` appears between them (a key of this tree only, its type from the ports, marked `inferred`), and the file writes `"{goal}"` on both. Letting a port go over empty space also makes a key of the port's name, asking which kind of key it is.

![patrol in the Control view](../../img/ui-tree-patrol-control.png)

![patrol in the Data view: wp is a blackboard key, goal the key between next_goal and GoTo](../../img/ui-tree-patrol-data.png)

**dock**

1. Control: `Sequence` as the root, its children `Sleep` (`duration` `1s`) and then `Charge`.
2. **+ input**: `level`, `fw/float64`, mode `none: a SubTree's input`. **+ output**: `charging`, `fw/bool`.
3. Data: `level` → `Charge.level`, `Charge.charging` → `charging`.

![dock in the Control view](../../img/ui-tree-dock-control.png)

![dock in the Data view](../../img/ui-tree-dock-data.png)

**mission**

1. Control: `Fallback` as the root; its first child `ReactiveSequence`, under which come `battery_ok` and a `SubTree` (dropping it asks which tree file it runs: pick `trees/patrol.tree.yaml`, then change its `name` to `patrol` in the panel); the second child of `Fallback` is another `SubTree`, `trees/dock.tree.yaml`, named `dock`. Select `battery_ok` and enter `20` for `min`.
2. **+ input**: `pose`, `geometry_msgs/msg/PoseWithCovarianceStamped`, mode `trigger`, queue depth `4`, `drop_oldest`; `battery`, `fw/float64`, mode `latest`, initial value `100`. This tree is a block on the graph, whose inputs really tick it, so they have a mode.
3. **+ output**: `cmd` (`geometry_msgs/msg/Twist`) and `charging` (`fw/bool`).
4. Data: `battery` → `battery_ok.level` and `dock.level`; `pose` → `patrol.pose`; `patrol.cmd` → `cmd`; `dock.charging` → `charging`.

![mission in the Control view](../../img/ui-tree-mission-control.png)

![mission in the Data view](../../img/ui-tree-mission-data.png)

Finished, the three tree files should be the same as below (`name:` and the order of fields aside); where they differ, compare with the problems at the top of the tree tab and with these pictures.

The contents of the three finished tree files follow. You can also create the three files directly and view them in the tree tab. Files built in the tree tab contain one more thing, with the same effect: every node has a `name:` (by default the same as its kind).

**`graphs/trees/patrol.tree.yaml`**: take the next waypoint and go there; retry at most 3 times, with 40 seconds per attempt.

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

**`graphs/trees/dock.tree.yaml`**: wait 1 second, then charge until full.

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

**`graphs/trees/mission.tree.yaml`**: patrol while the charge is 20 or more, otherwise charge. `ReactiveSequence` re-checks `battery_ok` on every tick, so the patrol is aborted as soon as the charge is low.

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

The notation `"{battery}"` connects a leaf's port to a **key** of the tree; a key can be an input or output of the tree, a variable declared in `blackboard:`, or a key used only within the tree (such as `{goal}`). The `pose` of the main tree is `trigger`: every pose received ticks the tree once. For the full description of keys and tree files, see [Keys and ports](../concepts/behavior-tree.md#keys-and-ports) and [Tree files](../concepts/behavior-tree.md#tree-files).

## 8.4 Placing it on the graph

1. The `tree` group at the bottom of the palette lists the tree files under `graphs/trees/`. Drag `trees/mission.tree.yaml` outside the boxes, choose "New box…", enter `mission`, and name it `mission`. It becomes a behavior block whose ports are the tree file's `pose`, `battery`, `cmd` and `charging`, plus a built-in output `status`.
2. Drag `Battery` into `mission`, name it `bat`, and connect its `params` to `config://mission.yaml` (written above, so **Connect a URI...** lists it).
3. Draw connections: `ekf.pose` → `mission.pose`, `bat.level` → `mission.battery`, `mission.charging` → `bat.charging`, `mission.cmd` → `ros.cmd`.
4. The last section gave `nav_ros_out` a `cmd` port, and `ros.cmd` has no topic yet: double-click `ros` and enter `/nav/cmd_vel` (or press **Set…** beside `cmd` in the details panel).

What the graph file gains:

```yaml
boxes:
  mission:
    blocks:
      bat: { algorithm: Battery }
      mission: { tree: trees/mission.tree.yaml }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
edges:
  - config://mission.yaml -> bat.params
  - ekf.pose -> [ros.pose, mission.pose, state://last_pose, out://traj/live-{start}.mcap]
  - bat.level -> mission.battery
  - mission.charging -> bat.charging
  - mission.cmd -> ros.cmd
```

## 8.5 A block that crashes

The next step demonstrates automatic restart after a process box crashes, so first place a block in the `mission` box that can be set to crash after some seconds. **New block…**: parameters `ChaosParams` (field `crash_after_s`: `double`, `0`), then the algorithm `Chaos` (parameters `ekf_nav::ChaosParams`, no inputs or outputs, period `1s`, class).

```bash
fw scaffold ChaosParams --kind params --field crash_after_s:double=0
fw scaffold Chaos --kind algorithm --class --input params=ekf_nav::ChaosParams:latest --period 1s
```

In `params/chaos_params.hpp`, add the range:

```cpp
FW_PARAMS(ekf_nav::ChaosParams, FIELD(crash_after_s, DEFAULT(0.0), RANGE(0, 1000000)))
```

Replace its content with [`algorithms/Chaos/Chaos.cpp`](../../../examples/ekf_nav/algorithms/Chaos/Chaos.cpp), create `config/chaos.yaml` containing the single line `crash_after_s: 0`, build, then drag `Chaos` into `mission`, name it `chaos`, and connect its `params` to `config://chaos.yaml` (picked from the **Connect a URI...** list). `0` means it never crashes.

## Verification

The toolbar now shows several warnings: besides the `ON_EOS` one from the previous step, there is `the boxes need 9 threads together, more than the 8 cores of this machine` (the core count depends on the machine). The four boxes each use the default number of threads, which together exceed this machine's cores; once [the next step](09-options.md) sets `workers` for each box, the warning disappears, and for now it does not affect running.

Press **Run**. All four boxes show `active`.

- `ros2 topic echo /nav/cmd_vel` shows commands with `linear.x: 1.0` while patrolling.
- Double-click `mission` in the main graph: the tree tab that opens is bound to this running instance (tab title `mission.tree.yaml — mission`). Nodes are colored by status, and **Keys** at the right lists each key's current value and write count; when the charge drops below 20, execution can be seen switching from `patrol` to `dock`:

![The tree tab bound to a running instance; at the right, the live content of each key](../../img/ui-tree-live.png)

All of the project's blocks are now complete. The complete graph:

![The complete nav graph: 4 boxes, 19 blocks, 2 shared resources](../../img/ui-canvas-full.png)

## Further reading

- [Behavior trees](../concepts/behavior-tree.md): when ticks happen, control nodes, subtrees
- [Behavior of a behavior block](../concepts/behavior-tree.md#behavior-of-a-behavior-block)
- [Interoperating with BehaviorTree.CPP and Groot](../concepts/behavior-tree.md#interoperating-with-behaviortreecpp-and-groot)

---

Previous: [7. The pose graph](07-pose-graph.md)　Next: [9. Options and observation](09-options.md)
