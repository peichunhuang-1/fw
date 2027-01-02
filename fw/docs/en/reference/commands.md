[fw documentation](../README.md) › Reference

# Commands

```text
fw new <name> [--path <dir>]                    creates a project
fw docs [--path]                                the documentation folder of this fw version
fw docs generate [--root <project>] [--out <dir>] [--format md|html|json|all] [--manifest <file>]
                                                generates ROS Message Wiki docs (Markdown / HTML / JSON) via Doxygen
fw docs list [--types] [--blocks] [--subgraphs] [--trees] [--package <pkg>] [--root <project>] [--json]
                                                lists documented types/blocks across project, installed packages, and built-in fw
fw docs show <id-or-name> [--expand] [--root <project>] [--json]
                                                shows a type's ROS Message Wiki card (--expand unfolds nested structs)
fw doctor [--root <project>] [--json]           checks ROS 2, AMENT_PREFIX_PATH, doxygen, docs, and fw packages
fw completion bash|zsh                          prints a shell completion script
fw help [<command>]                             prints command help (or --help / -h on any command; fw --version)
fw skill [--update]                             the Claude Code skill of this fw version; --update writes it to the project
fw robots root|list|migrate [--json] [--root <project>]
                                                inspects the fixed robots root (~/.local/share/fw/assets/robots -> /robots), lists robots, or migrates an older devcontainer.json
fw robots diff [<robot>] [--json] [--root <project>]
                                                whether the project's own robot is the shared one of its name, and where not
fw robots sync <robot> --to-shared|--from-shared [--dry-run] [--force] [--json] [--root <project>]
                                                copies a robot's folder from the project to the shared robots, or the other way
fw scaffold <name> --kind algorithm|driver|device|bt_action|bt_stateful|bt_condition
            [--input p=T[:trigger|latest|sync]] [--output p=T[:device]] [--inout p=T]
            [--resource p=T[:read|write]] [--period <n>ns|us|ms|s] [--class]
            [--emergency p=T] [--watchdog p=<n>ns|us|ms|s]
fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]] [--to <msg>]
fw scaffold <Name> --kind hardware [--field <name>:int|double:<unit>] [--field <name>:bool|string]
                                                what an algorithm needs of the robot's hardware (FW_HARDWARE); its values come from robot://
fw scaffold <Type> --kind adapter --to <msg>    a TypeAdapter for a type the project has: it crosses as <msg>
fw scaffold --spec <file | -> [--json] [--edits] [--stdin-files] [--root <project>]
                                                what a spec says (fw_spec 1.3); --edits returns edits without writing disk
fw spec schema [--json]                         what a spec may say: each kind's keys; --json: its JSON Schema
fw spec check [--json] [--stdin-files] [--edit <file>[#<name>]] [--rename <old>=<new>]... [--root <project>]
                                                a spec on stdin: would fw scaffold write it, or --edit to check an edit; writes nothing
fw spec show <file>[#<name>] [--json] [--stdin-files] [--root <project>]
                                                a file's registrations as specs; read-only
fw spec list [--json] [--stdin-files] [--root <project>]
                                                the project's registrations and structs
fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]
                                                surgically apply a spec on stdin to an existing registration or struct, with explicit renames
fw types [--json] [--stdin-files]               the types and services ports can have
fw manifest [--all] [--json]                    lists every block (JSON)
fw manifest --package <pkg> [--source-dir <dir>] [--install-dir <dir>] [--version <ver>]
            [--types-target <target>] [--docs-index <path>] -o <file> <lib.so>...
                                                writes a package's manifest v2 (fw_add_blocks() calls it in the build)
fw packages [--json]                            shows AMENT_PREFIX_PATH overlay order, discovered fw packages, shadowed prefixes & ABI
fw pack [--root <project>] [-o <out-dir>] [--prefix <dir>] [--version <ver>] [--no-build] [--allow-todo] [--verify]
                                                exports a project as an apt-installable .deb (default prefix /opt/ros/$ROS_DISTRO)
fw build [--root <project>] [--workspace <dir>]  builds the project's package (with colcon build)
fw graph new <graph> [--ros-distro <distro>]    writes an empty graph
fw graph edit <graph> <operation> [<name>=<value>]...
                                                changes a graph file, as the editor's canvas does
fw graph edit <graph> --ops <file | ->          several operations, a JSON list: all of them or none
fw graph edit <graph> --json                    for editors: the text and the operations on stdin, the new text on stdout
fw graph extract <graph> --blocks <a,b,...> --name <name> [--description <text>] [--json]
                                                moves blocks into a sub-graph file, and places it in their stead
fw graph operations [--json]                    lists the operations and what each takes
fw tree new <tree>                              writes an empty tree file
fw tree edit <tree> <operation> [<name>=<value>]...
                                                changes a tree file, as the tree tab does
fw tree edit <tree> --ops <file | ->            several operations, a JSON list: all of them or none
fw tree edit <tree> --json                      for editors: the text and the operations on stdin, the new text on stdout
fw tree operations [--json]                     lists the operations and what each takes
fw check [--json [--stdin | --stdin-files] | --explain] [--profile dev|prod] [--target real|sim] <graph>
                                                checks without running
fw check --json [--stdin-files] --tree <tree.yaml>
                                                checks one tree file
fw explain <code> [--json] | fw explain --list [--json]
                                                what a fw check diagnostic code means, when it happens, and a minimal fix
fw launch <graph> [-o <file>] [--no-run] [--for-install] [--profile dev|prod] [--target real|sim] [--instance <name>] [--runtime-dir <dir>]
                                                generates a launch file and runs it
fw ps [--json]                                  lists the graphs that run on this machine, and their boxes
fw stop [<graph>] [--timeout <s>] [--no-wait]   stops a running graph, as Ctrl-C at its fw launch does
fw stats [<graph>] [--box <box>] [--json]       rates, counts and losses of a running graph's ports and topics
fw tap [<graph>]                                lists what can be tapped, and the switches as they are
fw tap [<graph>] --output <block.port> | --trace <tree> | --key <tree>/<key> | --resource <name>
       [--record on|off] [--publish on|off] [--period <n>ms|s]
                                                switches a tap of the running graph; the graph file stays
fw crashes [<graph>] [--json]                   the latest crashes of boxes
fw crashes <graph> --clear                      clears this graph's crashes
fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]
                                                looks at the running simulated world; starts nothing
fw params set [--runtime-dir <dir>] [<instance>:]'config://<file>#/<key>' <value>
fw params diff | commit | discard [--runtime-dir <dir>] [--group <g>] [config://<file>]
fw params edit [--runtime-dir <dir>] config://<file>[#/<path>] <key>=<value>...
                                                writes values into the file, whether anything runs or not
fw params edit --json                           for editors: the text and the edits on stdin
fw data backups data://<file> [--json]
fw data restore data://<file> --backup <n>
fw rec list [--graph <g>] [--since <t>] [--all] [--runtime-dir <dir>] [--json]
fw rec show <session> [--json]
fw rec topics <file.mcap>... [--json]           the topics of any mcap file: type, messages, whether they can be replayed
fw rec mv <session> <new name>
fw rec note <session> <text>
fw rec recover <session>
fw rec rm <session> [--yes]
fw rec prune --keep <n> | --older-than <t> [--graph <g>] [--yes | --json]
fw bt import <file.xml> <dir under graphs/> [--force] [--json]
fw bt export <tree.yaml> [-o <file.xml>] [--json]
fw bt trace <file.mcap> [--block <b>] [--at <seconds>] [--json]
fw_container --graph <file> --box <name> [--autostart] [--graph-sha256 <hex>] [--profile dev|prod]
             [--target real|sim] [--instance <name>] [--runtime-dir <dir>]
             [--exit-with-parent]
                                                runs one box on its own
```

`--profile` decides how cross-box connections without `link` are carried: `dev` (default) over DDS, `prod` over shared memory ([Fast same-machine connections](../concepts/boxes-ros.md#fast-same-machine-connections)). `fw launch` writes it as the default of the launch file's argument `profile`, which `ros2 launch <file> profile:=dev` can change; `fw check --profile` also lists each cross-box connection's transport under that profile.

`--target` chooses where the graph runs ([Simulation](../concepts/sim.md#running)): `real` (default) on the hardware, `sim` in the simulated world, driving the robot the graph's `robots:` names. When the world has several robots of its kind, `--instance` names one of them; it overrides the `instance` of the robot's `robots:` entry. A graph has a sim target when it has `sim:` or a block bound to the world. Without `--target`, `fw check` checks the real target and, for a graph with a sim target, the sim target too, marking what only one of them finds with `real target:` or `sim target:` (what both find is not marked). For such a graph `fw launch` writes both as the defaults of the launch file's arguments `target` and `instance`.

`fw sim world [<graph>] [--instance <name>] [--timeout <s>] [--json]` looks at the running simulated world without starting anything: its name, mode, robots and `/clock` (how many a second, and how fast against the wall). Given a graph, it also runs the checks a box runs before it starts: whether the graph may run in this world, which robot it would drive, and whether the world publishes each sensor topic the graph binds and subscribes to each command topic. When there is no world, it says which `ROS_DOMAIN_ID` and RMW it looked with. Exit code 0 when all is well. `--json` is for the editor's world node.

`fw ps`, `fw stop`, `fw stats`, `fw tap` and `fw crashes` look at and operate running graphs, and do what the editor does. They ask [`fw_agent`](../concepts/tools-agent.md#fw_agent), and except for `fw crashes`, which reads the crash log, never start it. Without `<graph>` they mean the only graph that runs; when several run, they list them and ask for one.

- `fw stop` sends SIGINT to the `fw launch` that started the graph, and returns once every box has stopped. After `--timeout` (60 seconds by default) it exits with 1, while the graph goes on stopping. `--no-wait` returns once the signal is sent. Boxes started by `ros2 launch` or by `fw_container` itself are left alone: `fw stop` says which processes they are.
- `fw stats` takes two samples a second apart for its rates; `--json` prints both as they came. What the fields mean: [Runtime statistics](../concepts/tools-agent.md#runtime-statistics).
- `fw tap` is for this run only: a switch that is not named stays as it is, and the graph file does not change. For a tap in every run, write it in the graph's `taps:` ([tap](../concepts/recording.md#tap)). `--record on` needs `tap_record: true` on the box; a resource needs `--period`, how often to sample it.

`fw build` runs `colcon build --packages-select <package>` in the workspace, and its exit code is colcon's. The workspace is the nearest folder above the project that has an `install/setup.bash`, or the project itself when none has; `--workspace` names another. Run `source install/setup.bash` yourself after it: a command cannot change the shell that called it.

`fw graph edit` makes the changes that the editor's canvas makes, which calls it for each of them. It changes only the lines an operation is about; comments and the way the rest is written stay.

```bash
fw graph edit graphs/nav.graph.yaml add_block name=plan kind=algorithm type=planner box=main
fw graph edit graphs/nav.graph.yaml connect from=slam.pose to=plan.pose
fw graph edit graphs/nav.graph.yaml set_queue block=plan port=pose depth=4 policy=drop_oldest
fw graph edit graphs/nav.graph.yaml remove nodes=plan        # its edges and taps too
```

- `fw graph operations` lists the operations and what each takes. A list is `a,b`, a map `a=x,b=y`, connections `a.out->b.in` (in quotes in a shell). An empty value (`policy=`) takes the setting out of the file. A value with a comma in it, in a list or a map, needs `--ops`.
- `--ops <file>` (`-`: stdin) takes a JSON list, `[{"op": "connect", "from": "slam.pose", "to": "plan.pose"}, ...]`. Each works on what the one before left; when one is refused, the file stays as it was.
- It knows how a graph file is written, not whether the graph makes sense: run `fw check` after it. It works on a `*.subgraph.yaml` too, which has no boxes; there `port://<name>` is one of its ports.
- `fw graph extract` writes `graphs/subgraphs/<name>.subgraph.yaml`. Each connection that crossed goes through a port; which ports are resources or services comes from the built packages. Blocks that a sub-graph's own ports or probes name stay in it.
- The graph's `.layout.json` is not touched: on the canvas a new block is placed automatically, and a renamed one loses its place.

`fw tree edit` changes a tree file (`*.tree.yaml`) in the same way; the tree tab calls it for each of its changes:

```bash
fw tree new graphs/trees/patrol.tree.yaml
fw tree edit graphs/trees/patrol.tree.yaml add_node kind=Sequence name=main          # no parent: it is the root
fw tree edit graphs/trees/patrol.tree.yaml add_node kind=GoTo parent=main
fw tree edit graphs/trees/patrol.tree.yaml add_key section=inputs name=goal type=fw/bool mode=trigger depth=1
fw tree edit graphs/trees/patrol.tree.yaml connect node=GoTo port=goal key=goal
fw tree edit graphs/trees/patrol.tree.yaml move_node node=GoTo parent=main index=0
```

- A node is named by its name; one without a `name:` has the name `fw check` gives it (its kind, with `_2`, `_3` when that is taken). Or by its place: `.` is the root, `0.2` the third child of its first child.
- A node or a key owns the comments on its lines and the comment lines right above it: moved, it takes them with it; deleted, they go with it. A node written in `{ }` is first written over several lines when a child goes in or out; its children stay as they are written.
- Renaming a key changes where it is declared and every node that names it. A key that a built-in node must have (the `entry` of `SkipUnlessUpdated`, for one) cannot be removed until the node is connected to another.

`fw robots root [--json]` shows the fixed robots root path and mount status (`~/.local/share/fw/assets/robots` on the host, mounted at `/robots` in the dev container, managed by `fw_sim`). `fw robots list [--json]` lists available robots under `/robots` with validation and git status, and the sensors and actuators skipped because their kind is not known; after them, whether the project's own robots (`robots/<name>/`) are the shared ones. `fw robots migrate` updates an older project's `.devcontainer/devcontainer.json` to mount the fixed root (takes effect after a Rebuild Container); it makes the read-only mount fw 0.3 wrote writable too, for `fw robots sync` ([Simulation](../concepts/sim.md#the-robot-and-the-world)).

The `<robot>` of `fw robots diff` and `fw robots sync` is a robot's name, or its folder in the project (`robots/rover`); without one, diff looks at each of the project's. What makes two of them one robot: [Simulation](../concepts/sim.md#the-same-robot-on-both-sides).

- `fw robots diff` lists the path of each difference with the project's value and the shared robot's, then the files that are not alike (a mesh, a comment). It exits with 0 when all are the same, and with 1 when one is different, not shared yet or cannot be compared.
- `fw robots sync` copies the whole folder; it leaves `.git`, `.gitattributes` and `.gitignore` alone and deletes nothing: files that only the other side has are listed. `--dry-run` only lists what it would write.
- It stops, and names the files, when what it would write over is committed nowhere and did not come from an earlier sync; `--force` writes over it all the same.
- `--to-shared` makes the robot when the shared folder does not have it, as a git repository; when it has, the changes stay there for you to commit in fw sim. A world that is open needs the robot reloaded in fw sim. For large meshes in Git LFS, bring the robot in with fw sim's Import the first time.

`fw spec` and `fw scaffold --spec` read and write a spec: what `fw scaffold` makes, described in JSON (fw_spec 1.3). It says all the flags say, and the handlers and options they cannot; the editor and Claude Code use it, and [spec](spec.md) has all of it. It is read strictly: a key it does not know, and one on another kind, are errors, never skipped. `fw spec schema` lists each kind's keys; `--json` prints a JSON Schema. `fw spec check` reads a spec on stdin (or `{"spec": {...}, "files": {<path>: <text>}}` with `--stdin-files`) and says whether `fw scaffold --spec` would write it: if so, the spec as fw reads it and what fw derives from it (the form, whether it writes a device, the files and their full preview `files`, the ROS packages it needs, each function's signature, for a class which of each handler's ports may be ticked, and a block's entry in its manifest once built); if not, where the first problem is in the spec (a JSON pointer) and why. What fw writes as a `TODO_` (a role, an access or a type not given, a function nothing starts, a type fw cannot name), a spelling of a type whose header it cannot find, and a `.msg` `fw types` does not list, are only warnings: `fw scaffold --spec` writes the file all the same. It writes no file, and its exit code is 1 with an error. `fw scaffold --spec` with `--json` prints `{"wrote": [...], "added": [...], "left": [...]}`.

`fw spec show` reads each registration in a file as a spec, with the line and column of each of its parts. One it cannot read says why: a macro of the project's own, an `#if` around it, or something a spec has no place for. `fw spec list` lists every registration and struct of the project: its kind, name, file and line, whether a block is built, and whether show reads it. Both only read; `--stdin-files` reads `{"files": {<path>: <text>}}` on stdin, the editor's unsaved text. `fw spec apply` reads a changed spec from stdin and rewrites only what differs in the registration, leaving the handlers' bodies alone ([fw spec apply](spec.md#fw-spec-apply)).

`fw docs` (or `fw docs --path`) prints the folder of the documentation installed with this fw version (`share/fw/docs`; `en/` holds the English pages). The environment variable `FW_DOCS_DIR` overrides it. The Claude Code skill that `fw new` writes (`.claude/skills/fw/SKILL.md`) reads the documentation from there, so it always matches the framework the project builds against. `fw docs generate` combines Doxygen XML with `FW_REGISTER_TYPE`, `FW_PARAMS`, `FW_HARDWARE`, `FW_ENUM`, and the built manifest (when present) to generate ROS Message Wiki Markdown, offline searchable HTML, and `docs_index.json` from `types/` and `params/` (default output: `.fw/docs`); the blocks, sub-graphs and trees in them come from the package's manifest (the installed one, or the one `--manifest` names; `fw_add_blocks()` passes the one just built). `fw docs list` and `fw docs show <id-or-name> [--expand]` query the current project, installed packages' `share/<pkg>/docs/docs_index.json` along `AMENT_PREFIX_PATH`, and built-in `fw` API docs (`share/fw/docs/api/`), with `--json` for AI agents and tools.

`fw doctor [--json]` checks `ROS_DISTRO`, the RMW and `ROS_DOMAIN_ID` ([The RMW](../concepts/boxes-ros.md#the-rmw)), `AMENT_PREFIX_PATH` order, `doxygen` availability, documentation paths, and discovered `fw` packages. `fw packages [--json]` prints the `AMENT_PREFIX_PATH` overlay precedence, every discovered `fw` package's version and ABI status, and any shadowed lower-priority installations. `fw pack` builds in Release mode (as many compile jobs as CPU cores; set `CMAKE_BUILD_PARALLEL_LEVEL` to override, lower when memory runs out) and exports a reproducible Debian package (`ros-<distro>-<pkg-kebab>_<ver>_<arch>.deb`, default prefix `/opt/ros/<distro>`) containing headers, `<pkg>::types`, block libraries, subgraphs, behavior trees, root graphs, launch files, read-only default `config/`, and Doxygen docs; it stops before building, listing them, when files under `graphs/` use other installed fw packages (`pkg://`, block types, URI prefixes) that `package.xml` does not name ([A .deb's dependencies](../concepts/versioning.md#a-debs-dependencies)); when running an installed package standalone, writable state (`out://`, `state://`, `data://`, `config://` overlay, `.fw/`) is separated into `FW_RUNTIME_DIR` (default `${XDG_DATA_HOME:-$HOME/.local/share}/fw/<pkg>`, overridable via `--runtime-dir` or `runtime_dir:=`). `fw completion bash|zsh` prints a shell completion script (`/opt/fw/setup.bash` loads bash completion automatically in interactive shells); it completes commands, subcommands and options, and file names elsewhere. Every command accepts `--help` / `-h` and `fw help <command>` (exit code 0). With a wrong argument, the first line says what is wrong, and the usage of that command follows (exit code 2).

`fw params edit config://<file> <key>=<value>...` writes values into a file of `config/` with nothing that runs; `fw params set` is for a graph that does. A key may be a path (`left/kp`), a value is YAML (`limits=[1, 2]`), and `<key>=` with nothing after it takes the key out of the file. The comments stay, and a file or a key that is not there is made. It does not know the structure that reads the file, so a wrong name or a value outside its `RANGE` is found by `fw check`.

`--json` after `fw data backups` lists each backup for a program, and after `fw rec prune` the sessions that would go; with it nothing is removed, so it does not go with `--yes`.

`fw skill` prints the skill of this fw version; `fw skill --update` writes it to the project's `.claude/skills/fw/SKILL.md`, replacing the version an older fw wrote, and changes nothing when the content is the same. Run it once after upgrading fw. The file is managed by fw, and `--update` overwrites manual changes; put the project's own instructions for Claude Code in `CLAUDE.md`.

Options for tools:
- `fw check --json` is the form the editor reads. `--stdin` reads the graph file's unsaved text from stdin; `--stdin-files` reads `{"graph": <text>, "files": {"trees/nav.tree.yaml": <text>}}`, with unsaved tree files too; `--tree` checks one tree file and its SubTrees only. The file's path is still given: fw finds the project root from it.
- Each diagnostic's `targets` are the targets that found it (`["real"]`, `["sim"]` or both; when both targets are checked, what only one finds carries no `real target:` / `sim target:` prefix), and the top-level `targets_checked` are the targets checked. Each diagnostic's `code` is a stable diagnostic code; a code with an explanation also carries `cause` and `suggestion` (a minimal fix), and `fw explain <code>` adds its typical situations (`fw explain --list` lists them all). Without `--json`, `fw check --explain` follows the messages with each one's cause and fix, naming the sub-graph instance and the targets checked. When the graph places sub-graphs (`*.subgraph.yaml`), the result's `subgraphs` lists each instance's name, box, file and ports in flattened names, and `config`: for a top-level instance `{overrides, files}`, where `overrides` is the URI of the overrides file its config pin takes (`null` when none) and each item of `files` is a config file the instance reads: `key` (its key in the overrides file), `uri`, `default_path` (where the defaults are), `read_only` (the defaults come from an installed package) and `overridden_keys` (the keys the overrides file sets, as JSON Pointers); `null` for a nested instance ([Graph file](graph-file.md)); a diagnostic about a block inside a sub-graph also has `instance_path` (e.g. `["left_ctrl"]`), `subgraph`, `subgraph_file` and `inner_name`, and its line is the instance's line in the parent graph; an error in a sub-graph file itself names that file in `file` (relative to `graphs/`). The top-level `sub_files` lists each sub-graph file read (`file`, `sha256` of its text) in the order the graph's `sha256` takes them: that `sha256` is the SHA-256 of the graph's text followed by `\n<file>\n<sha256>` for each, which the editor makes from its own text to tell whether what runs is that text. The top-level `connections` lists each cross-box connection as resolved: `from` and `to` (flattened names, `block.port`), `from_box`, `to_box`, `link` (written on the connection, otherwise `null`), `reliability`, `depth`, `latest` (into a `latest` input), `override` (the graph's `qos:` as `{reliability, depth}`, each `null` when not written, or `null`), `stream` (the output's `STREAM(n)`, otherwise `null`) and `job` (a `mode: job` graph, where every connection is reliable) ([Cross-box connections](../concepts/boxes-ros.md#cross-box-connections)).
- `fw manifest --package` is what CMake's `fw_add_blocks()` calls in the build, to write a package's manifest. `subgraphs` lists the sub-graph files the package installs (`pkg://<pkg>/<path>`); `subgraph_interfaces` gives each one's interface as the file writes it: `description`, the inner blocks (name → `<kind>: <type>`) and `ports` (kind → port → the inner `block.port`s it names). A file that does not read as a sub-graph is listed in `subgraphs` only. Each of `libraries` names the `blocks` and the file `validators` it registers; a run loads the library of every block the graph uses and of every `validate:` it names.
- `fw_container --graph-sha256` is written into the launch file by `fw launch`: when the graph file is no longer the one the launch file was made from, the box does not start, so a box added to the graph since then is not silently left out.
- `fw_container --exit-with-parent` is written into the launch file by `fw launch` too: when the process that started the box ends without stopping it (`ros2 launch` killed, or ended by a SIGTERM sent to it rather than to `fw launch`), the box stops in order, as on SIGTERM, rather than run on alone. Started by hand, without it, a box outlives what started it.
- `fw_container` lets the memory allocator keep up to 24 MB of freed memory in each heap, so that a large message sent over DDS does not get its memory from the system anew each time. To decide this yourself, set one of the environment variables `MALLOC_TRIM_THRESHOLD_`, `MALLOC_MMAP_THRESHOLD_`, `MALLOC_TOP_PAD_` and `MALLOC_MMAP_MAX_`, or a `glibc.malloc.*` entry in `GLIBC_TUNABLES`: `fw_container` then changes none of them.

`fw scaffold`, `fw types`, `fw skill --update`, `fw robots`, `fw params`, `fw data` and `fw rec` (but `topics`, which reads only the files it is given) accept `--root <project>` to specify the project root; otherwise it is the first folder upward from the current one that contains a `package.xml`. The URI of `fw params diff | commit | discard` can take `#/<path>` to handle only part of a file. `fw` without arguments lists the commands, and `fw rec` its subcommands.
