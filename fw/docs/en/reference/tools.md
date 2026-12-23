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
fw scaffold wheel_motors --kind algorithm --input cmd=demo/WheelSpeeds --input params=demo/WheelParams:latest \
    --output out=demo/MotorCommand:device --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms
fw scaffold wheel_bus --kind device --input params=demo/BusParams:latest --input cmd=demo/MotorCommand \
    --output speeds=demo/WheelSpeeds --period 10ms
```

A port is written `<port>=<type ID>[:<role>]`. The role of `--input` is `trigger`, `latest` or `sync`; the role of `--resource` is `read` or `write`; an `--output` written `:device` writes a device. `--kind` can be `algorithm`, `driver`, `device`, `bt_action`, `bt_stateful` or `bt_condition`. With several trigger sources, `--class` is required, and each source gets its own handler.

An algorithm with a `:device` output writes a device (an actuator) and is always a class with `SAFE_STOP`: each `--input` that is not `latest` is a command with an `ON` handler of its own, which EMITS all the outputs; `SAFE_STOP` EMITS the `:device` outputs only; `--emergency` is the emergency stop input, and `--watchdog <port>=<time>` a command port's `WATCHDOG`, and both need a `:device` output; the stop values are left to fill in. It takes no `--period` or `--class`. A device (written in `devices/<name>/`) is always a class: `--output` is what it reads (`ON_READ`), each `--input` that is not `latest` a channel it writes (`ON`), and the `latest` inputs its parameters, which `ON_CONFIGURE` takes when it opens the connection; `--period` is how often it reads outside a group (its `PERIOD`), and without it the graph's `period:` or a group decides; it takes no `--resource` or `--class` ([Devices and actuators](../concepts/device.md), [Control loops](../concepts/control-loop.md)).

Whatever the skeleton cannot determine is written as a name beginning with `TODO_`, which does not compile until changed; this is deliberate. When every type and role is given, the generated file builds as it is, leaving only the `// TODO:` comments inside the handlers. The comment at the top of the file lists the dependencies to add to `CMakeLists.txt` and `package.xml`.

The available types are listed by `fw types`: fw and ROS types, custom types used by built blocks, and types declared in headers under the project's `params/` and `types/` (even when no block uses them yet, marked `<package> (not built)`). Types written in other folders and not yet used by any built block are not listed; write their type ID directly the first time. The project's own `.msg` types are written `<package>/msg/<Name>`.

It can also generate parameter structs and simple data types:

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5 --field window:int
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
fw scaffold DriveGeometry --kind hardware --field wheel_radius:double:m --field max_speed:double:rad/s
```

The first writes `params/filter_params.hpp` with its `FW_PARAMS`, the second `types/goal.hpp` with its `FW_REGISTER_TYPE` (type ID `<package>/Goal`); the struct is placed in a namespace named after the package. Field types are `bool`, `int`, `double` or `string`; add other types in the file yourself. When a parameter field has no default, the parameter file must provide it.

The third writes `params/drive_geometry.hpp` with its `FW_HARDWARE` ([Hardware from the robot](../concepts/params.md#hardware-from-the-robot)). Its values come from the robot, so a field has no default. An `int` or a `double` is written `<name>:<type>:<unit>`, the unit one of `m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz 1`; a `bool` or a `string` has none.

### From a spec

What the flags cannot say (a class's handlers, port and block options, a type's options, enums, `.msg` files, filesystem plugins, the ROS boundary) is said by a spec: a JSON document `fw scaffold --spec` writes from, described in [spec](spec.md). Check it first with `fw spec check`, which writes nothing:

```bash
echo '{"fw_spec": "1.2", "kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL"]}' | fw spec check
echo '{"fw_spec": "1.2", "kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL"]}' | fw scaffold --spec -
```

The flags' `fw scaffold` turns its flags into a spec first, and both write the same files. Where a spec leaves a part out (a role, an access, a type), fw writes a name starting with `TODO_` as well, and `fw spec check` warns of each; `fw scaffold` prints the same warnings as it writes the file (`fw scaffold: warning: ...`, with flags as with `--spec`).

## fw editor

This section is a quick reference for the editor's operations. For complete walkthroughs with screenshots, see the [example tutorial](../example/README.md); for what the editor is based on and how it connects to boxes through `fw_agent` while running, see [The editor, statistics and fw_agent](../concepts/tools-agent.md).

Opening a `*.graph.yaml` inside the container shows the canvas by default; the button at the top right switches back to text. When the project is not built yet, the canvas prompts to run `colcon build` first, and the palette stays empty, the built-in blocks too: press **Build** in the canvas toolbar, and when it is done the palette lists the project's blocks and the built-in ones.

| Goal | Operation |
|---|---|
| Creating a graph | `fw: New empty graph` in the command palette asks for the name and writes `graphs/<name>.graph.yaml` with one empty box `main`; double-click the box's name to rename it |
| Adding a block | Drag it from the left palette onto the canvas. Dropped inside a box, it belongs to that box; dropped outside, you choose one of the boxes or `New box…` |
| Connecting | Drag from port to port. Type mismatches are refused immediately. An input port takes one connection: a second one into it is drawn but marked as an error (fan-in); connect the second source to another block, or merge the two with `fw/Merge` ([Basics](../concepts/basics.md)) |
| Deleting, renaming | Select and press Delete; double-click a name to rename it, and related connections are updated as well |
| Seeing what is selected | Click a block, a resource or a group: the **Details** bar at the top right names it, and starts folded. Click the bar to open the details panel; it then stays open for whatever you select next, until you hide it again |
| Connecting a URI | Right-click a port and choose `Connect a URI...` |
| Replacing a block | Right-click a block and choose `Replace block...` |
| Creating a new block | `New block…` in the palette: answer the kind, the name, and each port's name and type in turn; when done it runs `fw scaffold`, opens the generated file, and offers to build immediately. An algorithm's ports menu has "Add an output to a device" (what a device writes); after one, an emergency input is offered, and each command's watchdog is asked at the end; when the file is written from the canvas, an output wired to a device is one of these; a device asks only for the outputs it reads, the inputs it writes and its parameters, then for how often it reads. The kinds parameters, type and hardware write a struct's header, which is not built; hardware's fields can be the robot's entries, and the robot node's `New struct…` asks the same |
| Creating a control-loop group | Select the group's members (devices and algorithms), then right-click or the toolbar's `New group`, and answer the name, the period and the optional settings; blocks that cannot form a group are refused at once, with the reason. The group is folded into one node on the graph: drag it to move its blocks, drop a block on it to add it, click it for its details panel, double-click it for a tab with only its blocks, where `Take out` in a block's details panel takes it out, and Ctrl+S (Cmd+S) saves the graph ([Control loops](../concepts/control-loop.md#in-the-editor)) |
| Adding a behavior tree | The "tree" group of the palette lists the tree files under `graphs/`; drag one into a box. Double-click a tree block to open its tree tab |
| Viewing problems | The Problems panel, or the problem list at the top right of the canvas |
| Starting and stopping | Run and Stop in the toolbar; output appears in the terminal below |
| Statistics and taps | While it runs, select a block to view each port's rate and count and switch taps in the details panel at the top right; hover over a connection to see its rate. A colored connection has dropped data |
| Parameters and crash records | The parameter panel and crash list in the toolbar |
| Setting a box's threads | Double-click the thread count in the box's header (`2 threads`): it asks for the box's `workers` (empty: 2) |
| Building | **Build** in the toolbar, or `fw: Build` in the command palette: `colcon build` of the project's package, its output in Output, fw build. A good build says so in a notification that stays until closed. Before the first build the bar above the canvas and the palette offer it too |
| Exporting the launch file | `fw: Export the launch file` in the command palette |

The canvas and the text are two views of one file; the layout is stored separately in `<graph>.layout.json`, one arrangement for Real and one for Sim (Sim's is the `sim` section, left out while it is the same as Real's), and is best version-controlled. Changes to a running graph do not take effect; the canvas indicates that what is running is not this content, and Run must be pressed again. Ports cannot be added to or removed from an existing block on the canvas, because that means changing C++ source.

A `*.tree.yaml` opens in a tree tab with two views sharing selection and undo: the **control view** shows the node hierarchy, where nodes can be dragged in from the palette and reordered by dragging; the **data view** shows the wiring between keys and ports. A tree's interface can be edited entirely here:

- "+ input" and "+ output" in the toolbar add external inputs and outputs, asking for the name, type and `mode` in turn.
- Selecting a key in the data view lets the details panel change its type, `mode`, queue and initial value, or its role (a key within the tree, blackboard, input, output).
- With nothing selected, the details panel shows the `tick` and `sync` settings.
- `New block…` in the tree tab's palette creates a new BT algorithm.
- XML import and export are `fw: Import BehaviorTree.CPP XML...` in the command palette and `fw: Export as BehaviorTree.CPP XML` in the tree tab's "…" menu.

While a graph runs, both the canvas and the tree tab are colored by status, and a tree block's title shows how long its root has been RUNNING.

The editor and the viewer are already installed in the Dev Container of a new project. On your machine (the host, when you work over Remote SSH) you install only fw-host: its `fw: New project…` makes projects, and it manages the fw images on your machine and changes a project's fw version. To play back recordings outside the container, also install the viewer on your machine with `code --install-extension`; the commands to install, update, verify and remove them are in [A0.2 The extensions](../example/a0-start.md#a02-the-extensions).
