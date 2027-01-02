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
| Adding a block | Drag it from the left palette onto the canvas. Dropped inside a box, it belongs to that box; dropped outside, you choose one of the boxes or `New box…`. The box grows with what is in it, and the robot node goes aside when it would be under it |
| Connecting | Drag from port to port. Type mismatches are refused immediately. An input port takes one connection: a second one into it is drawn but marked as an error (fan-in); connect the second source to another block, or merge the two with `fw/Merge` ([Basics](../concepts/basics.md)) |
| Deleting, renaming | Select and press Delete; double-click a name to rename it, and related connections are updated as well |
| Selecting a connection | The connection nearest to the mouse lights up, and a click selects the one that is lit. Where several run over each other, the hint next to the mouse says which of them this is; click again in the same place for the next one |
| Seeing what is selected | Click a block, a resource or a group, or a node or a key in a tree tab: the **Details** bar at the top right names it, and starts folded. Click the bar to open the details panel; it then stays open for whatever you select next, until you hide it again |
| Connecting a URI | Right-click a port and choose `Connect a URI...`. What fits the port's type is listed: `config/`'s files for parameters, a filesystem plugin's files for the types it reads or writes, `state://` and `out://` for types with a `.msg` form. `New <prefix>://...` asks for the name of a file that is not there yet; where no URI fits, the editor says why |
| Replacing a block | Right-click a block and choose `Replace block...` |
| Creating a new block or type | `New block…` in the palette: choose the kind, then finish it in the [block editor](#the-block-editor). The kinds are the blocks (`algorithm`, `device`, `driver`, `mcap_driver`, `fs_plugin`, the ROS boundary), a behavior tree (`tree`), the types (`type`, `params`, `hardware`, `enum`, `msg`, `service`, `file_validator`), and a sensor that exists only in the world |
| Changing a block's ports and options | Right-click the block and choose `Edit block…` ([Changing an existing block](#changing-an-existing-block)) |
| Choosing the recording to replay | Dropped into a box, an mcap driver asks which file it plays and which topic each output plays; later, `Change…` in its details panel, or right-click and choose `Recording and topics...` ([Replay](../concepts/recording.md#replay)) |
| Creating a control-loop group | Select the group's members (devices and algorithms), then right-click or the toolbar's `New group`, and answer the name, the period and the optional settings; blocks that cannot form a group are refused at once, with the reason. The group is folded into one node on the graph: drag it to move its blocks, drop a block on it to add it, click it for its details panel, double-click it for a tab with only its blocks, where `Take out` in a block's details panel takes it out, and Ctrl+S (Cmd+S) saves the graph ([Control loops](../concepts/control-loop.md#in-the-editor)) |
| Adding a behavior tree | The "tree" group of the palette lists the tree files under `graphs/`; drag one into a box. Double-click a tree block to open its tree tab |
| Viewing problems | The Problems panel, or the problem list at the top right of the canvas. There, **Why, and how to fix it** under a problem tells its cause and the smallest change that fixes it, as [`fw explain`](commands.md) does |
| Starting and stopping | Run and Stop in the toolbar; output appears in the terminal below. Stop also stops a graph that `fw launch` started in a terminal, and `fw stop` one that was Run from here |
| Statistics and taps | While it runs, select a block to view each port's rate and count and switch taps in the details panel at the top right; hover over a connection to see its rate. A colored connection has dropped data |
| Setting parameters | Select a `config://` node: its details are a form of the file, each field with its unit, range and description. A value is written into the file, and **Default** takes it out again. While a box that reads the file runs, the value goes to the running box instead, and into the file once you commit it in the toolbar's **unsaved params** list ([Parameters](../concepts/params.md#the-form-in-the-editor)) |
| Crash records | The crash list in the toolbar |
| Setting a block | Select it: its details panel has the block's settings of the [graph file](graph-file.md) that mean something to it: `on_error` with its restarts, `threads`, a device's `period` and `actuate`, the `op` of `fw/Compare`. **Default** takes one out of the file. What does not apply is greyed, with the reason (in a group, for example, the group decides `period` and `threads`) |
| Setting an input | In the same panel, under **Inputs**: the queue's depth and policy ([Queues](../concepts/algorithm-function.md#queues)), `max_wait`, `input_timeout`, an actuator's `watchdog`, the `init` of `fw/Gate` and `fw/Switch` |
| Setting a connection | Select the block it comes from. **To other boxes** has each connection's `link` and QoS ([Cross-box connections](../concepts/boxes-ros.md#cross-box-connections)), and **To files** the `queue` of what is written into a file |
| Setting how a resource is shared, stored and backed up | Select the resource: its details panel has each option, `policy` to `copy_on_open`, with **Change…**. One that needs another first is greyed, and the mouse over it says which; taking one out also takes out those that mean nothing without it. `validate` lists the file validators of the built packages ([fw::File](../concepts/resources.md#fwfile)). **Restore…** lists the backups of its file and puts the one chosen back |
| Setting a ROS topic or service | Select the ROS boundary block: its details panel lists its topics or its service. `Change…` gives another name, and the options are below the name: a topic's `stamp`, `reliability`, `depth` and `durability`; `/tf` or `/tf_static` for a TF output; `timeout` and `max_inflight` for a service called from outside. What is the same as the default is not written in the graph ([ROS topics](../concepts/boxes-ros.md#ros-topics)) |
| Taking the time from `/clock` | With nothing selected, the **Details** bar reads `Graph`: open it and tick `use_sim_time`. With an mcap driver in the graph it cannot be turned off |
| The cores and the ROS 2 distribution a graph is for | With nothing selected, in the same **Details**: `cores`, which `fw check` compares the graph's threads with, and `ros_distro` |
| A graph that ends by itself | With nothing selected, in the same **Details**: `mode`, `service` (it runs until it is stopped) or `job` (it ends when its data ends; [Offline evaluation and job mode](../concepts/recording.md#offline-evaluation-and-job-mode)) |
| Setting a box | Click its frame: its details panel has `workers`, its time limits (`stop_timeout`, for example), its statistics and taps, `on_crash` with its restarts, and under **Priority** how its process is scheduled ([Priority and crash handling](../concepts/boxes-ros.md#priority-and-crash-handling)). `workers` is also asked for by a double-click on the thread count in the box's header (`2 threads`; an empty box has `workers` there) |
| Building | **Build** in the toolbar, or `fw: Build` in the command palette: `fw build` (`colcon build` of the project's package), its output in Output, fw build. A good build says so in a notification that stays until closed. Before the first build the bar above the canvas and the palette offer it too |
| Exporting the launch file | `fw: Export the launch file` in the command palette |
| The environment, the skill and the documentation | The "…" menu of **fw Library** in the Explorer, or the command palette: **Open the fw Documentation**, **Generate the Project's Documentation** (`fw docs`), **Check the Environment** (`fw doctor`), **Update the Claude Code Skill** (`fw skill --update`) |

The canvas and the text are two views of one file; the layout is stored separately in `<graph>.layout.json`, one arrangement for Real and one for Sim (Sim's is the `sim` section, left out while it is the same as Real's), and is best version-controlled. Changes to a running graph do not take effect; the canvas indicates that what is running is not this content, and Run must be pressed again. A block's ports are declared in its C++ source, not in the graph file: change them with `Edit block…`, and the canvas follows once the package is built again.

A `*.tree.yaml` opens in a tree tab with two views sharing selection and undo: the **control view** shows the node hierarchy, where nodes can be dragged in from the palette and reordered by dragging; the **data view** shows the wiring between keys and ports. Every change is made by [`fw tree edit`](commands.md), which gives the same result in a terminal. A tree's interface can be edited entirely here:

- Select a node and open the **Details** bar at the top right: each of its ports is a menu of the tree's keys (for a resource port, the tree's `resources:`). Those of another type are greyed, and the mouse over one says why. `a constant` takes a value instead (chosen from a menu when there are only a few: an enumeration's names, `true` and `false`), and `new key…` makes a key and connects it.
- "+ input" and "+ output" in the toolbar add external inputs and outputs, "+ blackboard" a variable of the tree's own. A key that nodes use and the tree does not declare yet is in the menu: choosing it declares it, with the type of the port that uses it; `a new key…` asks for a name and a type. An input's `mode` is asked next.
- Select a key in the data view and open the **Details** bar to change its name, type, `mode`, queue and initial value, or its role (a key within the tree, blackboard, input, output).
- With nothing selected, the **Details** bar reads `tick and sync` and opens the tree's `tick` and `sync` settings.
- `New block…` in the tree tab's palette creates a new BT algorithm: choose its kind, finish it in the [block editor](#the-block-editor), and once built it is in the palette.
- XML import and export are `fw: Import BehaviorTree.CPP XML...` in the command palette and `fw: Export as BehaviorTree.CPP XML` in the tree tab's "…" menu.

While a graph runs, both the canvas and the tree tab are colored by status, and a tree block's title shows how long its root has been RUNNING.

### The block editor

Blocks and types are created, and existing registrations changed, on one page. What it edits is a [spec](spec.md), and every change is checked by `fw spec check`, so the choices, errors and previews on the page are those of the command line.

| Opened from | Gives |
|---|---|
| `New block…` in the canvas's palette | A new block or type of the kind chosen |
| `New block…` in the tree tab's palette | A new BT algorithm |
| The robot node's `New struct…` | A new `hardware` struct; the robot's entries can be added one by one or all at once |
| `New…` on a group of **fw Library**, in the Explorer | A kind of that group |
| For a block without source code, `Create this block's source file` in its right-click menu | A new block, its ports filled in from the connections in the graph |
| `Edit block…` in a block's right-click menu; `Edit in fw Block Editor` above a registration in the source | An existing block or type |

- **On the left is what is being made**: a block's inputs, outputs, resources, calls and services, or a struct's fields, added and removed there.
- **The right edits the item selected on the left**: a port, a handler, or the block itself (click its title). A struct's fields are edited in the table on the left; the right has only the settings the table has no room for. On a narrow page (beside a graph, for example) this part is below the block instead.
- **The kind can be changed until it is created**: what the new kind has too (the name, ports, fields, descriptions) stays. What it cannot have is listed at the top of the page under `Left out`, and is back once the old kind is chosen again.
- **Wherever the choices are fixed there is a menu**, with a search bar when it is long. A type's menu lists the types of `fw types`, those of the project that are not built yet too; `New type…` makes one on the spot, and for one not in the list, `C++ type…` takes its C++ name.
- **What cannot be changed is shown as text**: a type's ID is always `<package>/<Name>`, its namespace the package's, and a file's place follows from the kind and the name.
- **What is of no use now is greyed**, with the reason beside it: `sync_slop` once `sync_exact` is ticked, for example, or `read_write`, which only a `fw/File` takes.
- **Sync inputs are put into groups by a menu**: a `sync` input's `sync group` names the inputs it is matched with, and `A new group` gives it a group of its own, to which its partners are then added. Each group has its row under **Handlers**, where its `SYNC_EXACT` or `SYNC_SLOP` is set, and `+ Handler` offers a `sync_timeout` for each group ([Several sync groups](../concepts/algorithm-class.md#several-sync-groups)).
- **An input that no other block feeds is marked**: parameters (`params`, from `config://`), the robot's hardware values (`hardware`, from `robot://`), transforms (`TF`, from the built-in `tf_buffer`). **Inputs** in the details panel of the canvas has the same marks. Where a filesystem plugin can read an input's type, its `<prefix>://` is named as well.
- Below (on a wide page, beside the block), **Problems** lists errors and warnings, and a click on one goes to its field; **Preview** is the full text of the files to be written; **Build** lists the packages that will be added to `CMakeLists.txt` and `package.xml`.

With an error, nothing can be created. With warnings only, it can: they are what is not decided yet, which fw writes as names beginning with `TODO_`, to be changed before it compiles. `Create` only writes the files, and for a block asks whether to build; `Create & Build` builds at once. A block created from the canvas is placed in the graph once it is built, and the ROS boundary and an mcap driver ask for their bindings first.

What is not created (or not applied) yet is kept by the editor in VS Code's workspace state, not in the project:

- **When the window reloads, or VS Code crashes and is opened again**, the tab is back with what it held, less the changes of the last second at most. About a tab that VS Code had no time to write down, the editor asks when it next starts (when a graph is opened, for example) whether to open it again; after seven days it is dropped.
- **Closing such a tab** asks at once after it closed: `Keep Editing` opens it again as it was, `Discard` drops it.
- **When only the extensions restart** (`Restart Extensions`), the tabs VS Code leaves no longer respond: close them, and the editor asks whether to open them again.

The tab of a block that was created already comes back as its `Edit block…`; if the block was not in the graph yet, drag it in from the palette once it is built.

#### The Handlers table

Each row is a handler, with the signature fw writes; each column is a port.

| Mark | Meaning |
|---|---|
| `trig` | This port starts it |
| `U` | It uses the port (`USES`): a `latest` input, a resource or a call port |
| `?` | It runs without a value too; the argument is a `fw::Optional` |
| `E` | It may send it (`EMITS`) |

A handler that comes from a port, the period or a service appears and goes with it, and has no remove button; the others (`ON_EOS`, the lifecycle and so on) are added with `+ Handler`, whose menu has only what can still be added. With no handler yet, it says what to add to get one, or that an error has to be fixed before they can be listed.

An algorithm's handler that comes by itself uses every `latest` input and resource and may send every output: untick what it does not need. Once you have changed a handler (a mark or its name), a port you add later is not ticked in its row; tick it there yourself. A port no handler uses is pointed out below the table.

A name left empty is given by fw; when only one thing starts an algorithm's class, a handler with no name and every port ticked is `operator()`.

#### A type outside its box

A type can be just a C++ struct. It needs a `.msg` only to cross boxes or to be recorded ([Data types](../concepts/types.md)); **Outside its box** chooses one of three:

| Choice | What fw writes |
|---|---|
| Stays in its box | The struct and its registration only |
| Crosses boxes as a .msg | A TypeAdapter in the header as well: the conversions both ways, to fill in |
| Stays in its box; a tap records it as a .msg | The `VIEW` function in `types/<snake>.cpp`, which makes that `.msg` from the type, to fill in |

For the last two, choose the `.msg` in the **Message** menu below the choice; until then it is an error.

#### Changing an existing block

The page reads the registration from the source; **Diff** shows what will change in each file, and nothing is written until `Apply`. fw rewrites only what changes, and always keeps the handlers' bodies:

| Change | Result |
|---|---|
| Adding ports or handlers, changing options, renaming a port (graphs, tree files and layouts are updated with it) | Done automatically |
| Removing a port, switching between `trigger` and `latest` | The registration and signatures are rewritten; where a body still uses it, you change it, and the page lists the places |
| The kind, the name, function or class | Changed in the source; the page only shows them |

Blocks of installed packages, built-in blocks and registrations fw cannot read open read-only, with the reason.

### Installation

The editor and the viewer are already installed in the Dev Container of a new project. On your machine (the host, when you work over Remote SSH) you install only fw-host: its `fw: New project…` makes projects, and it manages the fw images on your machine and changes a project's fw version. To play back recordings outside the container, also install the viewer on your machine with `code --install-extension`; the commands to install, update, verify and remove them are in [A0.2 The extensions](../example/a0-start.md#a02-the-extensions).
