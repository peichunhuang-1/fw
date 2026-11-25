[fw documentation](../README.md) › Reference

# Development tools

## fw scaffold

`fw scaffold` generates a block's skeleton from the given ports:

```bash
fw scaffold scale --kind algorithm --input x=fw/int32 --output y=fw/int32
fw scaffold smooth --kind algorithm --input pose=fw/Pose:trigger --input gain=fw/float64:latest \
    --resource map=ekf_nav/Grid:read --output out=fw/Pose
fw scaffold beat --kind algorithm --period 100ms --output n=fw/int32
fw scaffold fusion --kind algorithm --class --input a=fw/int32 --input b=fw/float64 --output y=fw/float64
fw scaffold dock_free --kind bt_condition --input level=fw/float64
fw scaffold wheels --kind effector --input cmd=geometry_msgs/msg/Twist --input params=demo::WheelParams:latest \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms --resource bus=demo/SerialBus:write
fw scaffold encoder --kind sampler --output joints=demo/Joints --resource bus=demo/SerialBus:write --period 2ms
```

A port is written `<port>=<type ID>[:<role>]`. The role of `--input` is `trigger`, `latest` or `sync`; the role of `--resource` is `read` or `write`. `--kind` can be `algorithm`, `driver`, `effector`, `sampler`, `bt_action`, `bt_stateful` or `bt_condition`. With several trigger sources, `--class` is required, and each source gets its own handler.

An effector (written in `effectors/<name>/`) is always a class: each `--input` that is not `latest` is a command with an `ON` handler of its own; `--emergency` is the emergency stop input, and `--watchdog <port>=<time>` a command port's `WATCHDOG`; the `SAFE_STOP` function is left empty to fill in. It has no outputs, and takes no `--output`, `--period` or `--class`. A sampler (written in `samplers/<name>/`) has `latest` inputs only and at least one `--output`; `--period` is its `PERIOD` outside a group, and without it the graph's `period:` or a group decides; `--class` writes `ON_SAMPLE` ([Effector](../concepts/effector.md), [Control loops](../concepts/control-loop.md)).

Whatever the skeleton cannot determine is written as a name beginning with `TODO_`, which does not compile until changed; this is deliberate. When every type and role is given, the generated file builds as it is, leaving only the `// TODO:` comments inside the handlers. The comment at the top of the file lists the dependencies to add to `CMakeLists.txt` and `package.xml`.

The available types are listed by `fw types`: fw and ROS types, custom types used by built blocks, and types declared in headers under the project's `params/` and `types/` (even when no block uses them yet, marked `<package> (not built)`). Types written in other folders and not yet used by any built block are not listed; write their type ID directly the first time. The project's own `.msg` types are written `<package>/msg/<Name>`.

It can also generate parameter structs and simple data types:

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5 --field window:int
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
```

The former writes `params/filter_params.hpp` with its `FW_PARAMS`, the latter `types/goal.hpp` with its `FW_REGISTER_TYPE` (type ID `<package>/Goal`); the struct is placed in a namespace named after the package. Field types are `bool`, `int`, `double` or `string`; add other types in the file yourself. When a parameter field has no default, the parameter file must provide it.

## fw editor

This section is a quick reference for the editor's operations. For complete walkthroughs with screenshots, see the [example tutorial](../example/README.md); for what the editor is based on and how it connects to boxes through `fw_agent` while running, see [The editor, statistics and fw_agent](../concepts/tools-agent.md).

Opening a `*.graph.yaml` inside the container shows the canvas by default; the button at the top right switches back to text. When the project is not built yet, the canvas prompts to run `colcon build` first.

| Goal | Operation |
|---|---|
| Adding a block | Drag it from the left palette onto the canvas. Dropped inside a box, it belongs to that box; dropped outside, you are asked for a new box's name |
| Connecting | Drag from port to port. Type mismatches are refused immediately |
| Deleting, renaming | Select and press Delete; double-click a name to rename it, and related connections are updated as well |
| Connecting a URI | Right-click a port and choose `Connect a URI...` |
| Replacing a block | Right-click a block and choose `Replace block...` |
| Creating a new block | `New block…` in the palette: answer the kind, the name, and each port's name and type in turn; when done it runs `fw scaffold`, opens the generated file, and offers to build immediately. An effector also asks for its emergency input and each command's watchdog, a sampler for its period |
| Creating a control-loop group | Select the samplers and the other members, then right-click or the toolbar's `New group`, and answer the name, the period and the optional settings; blocks that cannot form a group are refused at once, with the reason. The group is folded into one node on the graph: drag it to move its blocks, drop a block on it to add it, click it for its details panel, double-click it for a tab with only its blocks, where `Take out` in a block's details panel takes it out ([Control loops](../concepts/control-loop.md#in-the-editor)) |
| Adding a behavior tree | The "tree" group of the palette lists the tree files under `graphs/`; drag one into a box. Double-click a tree block to open its tree tab |
| Viewing problems | The Problems panel, or the problem list at the top right of the canvas |
| Starting and stopping | Run and Stop in the toolbar; output appears in the terminal below |
| Statistics and taps | Select a block to view each port's statistics and switch taps in the details panel at the bottom right. A colored connection has dropped data |
| Parameters and crash records | The parameter panel and crash list in the toolbar |
| Exporting the launch file | `fw: Export the launch file` in the command palette |

The canvas and the text are two views of one file; the layout is stored separately in `<graph>.layout.json`, which is best version-controlled. Changes to a running graph do not take effect; the canvas indicates that what is running is not this content, and Run must be pressed again. Ports cannot be added to or removed from an existing block on the canvas, because that means changing C++ source.

A `*.tree.yaml` opens in a tree tab with two views sharing selection and undo: the **control view** shows the node hierarchy, where nodes can be dragged in from the palette and reordered by dragging; the **data view** shows the wiring between keys and ports. A tree's interface can be edited entirely here:

- "+ input" and "+ output" in the toolbar add external inputs and outputs, asking for the name, type and `mode` in turn.
- Selecting a key in the data view lets the details panel change its type, `mode`, queue and initial value, or its role (a key within the tree, blackboard, input, output).
- With nothing selected, the details panel shows the `tick` and `sync` settings.
- `New block…` in the tree tab's palette creates a new BT algorithm.
- XML import and export are `fw: Import BehaviorTree.CPP XML...` in the command palette and `fw: Export as BehaviorTree.CPP XML` in the tree tab's "…" menu.

While a graph runs, both the canvas and the tree tab are colored by status, and a tree block's title shows how long its root has been RUNNING.

Both extensions are already installed in the Dev Container of a new project. To use them outside the container (for example only to play back recordings locally), install them with `code --install-extension`; the commands to install, update, verify and remove them are in "Installing the extensions" of [Setting up the environment](../example/01-setup.md).
