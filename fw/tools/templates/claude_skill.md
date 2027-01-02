---
name: fw
description: How to build robot software with the fw framework (C++17 on ROS 2 Humble) in this project. Use when writing or changing blocks (drivers, algorithms, behavior-tree leaves), parameter structs or types, graph files (graphs/*.graph.yaml) or tree files, when running fw commands (fw scaffold, fw spec, fw check, fw launch, fw params, fw rec), or when reading an fw error message.
---

# fw @VERSION@

This project is an fw project: one ament_cmake package whose blocks are compiled into one library and wired
together by graph files. The full documentation of this fw version is installed with the framework:

```bash
fw --help             # list all commands (pass --help to any subcommand)
fw doctor --json      # verify ROS_DISTRO, AMENT_PREFIX_PATH, doxygen, and fw packages
fw packages --json    # inspect AMENT_PREFIX_PATH overlay order, shadowed packages, and ABI status
fw docs --path        # prints the user docs folder; English pages are under en/
fw docs list --json   # list all documented built-in, installed, and project types
fw docs show <type> --expand --json  # inspect any type's fields, wire .msg, header, and units
fw docs generate      # generate ROS Message Wiki (MD/HTML/JSON) for this project's types/ and params/
fw pack --verify      # export this project as an apt-installable .deb under /opt/ros/<distro>
```

Read `<that folder>/en/README.md` first; it indexes every page and has a "Where to look" table by task. Open only the
pages the task needs. If `fw` is not on PATH, run `source install/setup.bash` (or the base image's
`/opt/fw/setup.bash`) first; if the folder cannot be found, the documentation is not available on this machine.

## Rules that matter on every task

- Blocks are declared in C++ with the registration macros of `fw/fw.hpp` (`FW_REGISTER_DRIVER`,
  `FW_REGISTER_ALGORITHM`, `FW_REGISTER_ALGORITHM_CLASS`, `FW_REGISTER_DEVICE`, `FW_PARAMS`, `FW_REGISTER_TYPE`, ...). A block's ports are
  declared in its source; a graph file only connects existing ports.
- Start a new block, parameter or hardware struct, type, enum or message from a spec (see `en/reference/spec.md`):
  write it as JSON, run `fw spec check --json` on it (stdin) and fix each problem at its JSON pointer, then write the
  files with `fw scaffold --spec -`. A spec says a class's handlers, port and block options and a type's options,
  which the flags cannot; fw writes the registration, the stubs, and the `CMakeLists.txt` and `package.xml` lines for
  the message packages. A warning means fw writes a `TODO_` there, which does not build: give that part. For a simple
  block, `fw scaffold <Name> --kind ...` with flags (see `en/reference/tools.md`) writes the same files and warns
  the same way (`fw scaffold: warning: ...`): write the types it uses first. To see what a
  file registers, run `fw spec show <file> --json`.
- A robot's hardware (a wheel's radius, the track, a motor's top speed) is the robot's: written once, in its robot.yaml
  `hardware:`. A block takes it as a `FW_HARDWARE` struct (`fw scaffold <Name> --kind hardware`) connected from
  `robot://<robot>/hardware`. Never put such a value in a `FW_PARAMS` struct, a `config://` file or a C++ constant:
  fw cannot tell that a number is hardware (see `en/concepts/params.md`, "Hardware from the robot").
- The folders are fixed: `drivers/<name>/`, `algorithms/`, `devices/`, `types/`, `params/`, `filesystem/plugins/`, `config/`,
  `bags/`, `data/`, `graphs/`, `graphs/trees/`. `fw_add_blocks()` collects every `.cpp` under the block folders, so
  a new file needs no CMake change. Put a file's handler functions in an anonymous namespace.
- After changing C++: `colcon build && source install/setup.bash`. After changing a graph: `fw check <graph>`, then
  `fw launch <graph>`. A parameter file (`config/*.yaml`) applies when saved; `fw params edit config://<file>
  <key>=<value>` changes one key of it and keeps its comments.
- A graph file can be changed by hand or with `fw graph edit <graph> <operation> <name>=<value>...`
  (`fw graph operations` lists them: add_block, connect, rename, remove, set_queue, ...), which changes only the lines
  it is about, in every place that names a block. Several at once: `--ops -` with a JSON list on stdin.
  `fw tree new` and `fw tree edit` do the same for `*.tree.yaml` (`fw tree operations`: add_node, connect, add_key, ...).
- What runs: `fw ps`, `fw stats <graph> --json` (rates, losses), `fw tap <graph> --output <block.port> --publish on`
  then `ros2 topic echo /fw/tap/<box>/<block>/<port>`, `fw crashes`, and `fw stop <graph>`, which waits until it stopped.
- Test a block without a graph: a GoogleTest in `tests/` that includes the block's `.cpp` and gives it the fake
  contexts of `fw/testing.hpp`, added with `fw_add_test(<name> tests/<name>.cpp)` after `fw_add_blocks()`; run it with
  `colcon test && colcon test-result --verbose` (see `en/guides/testing.md`). Never use `fw/testing.hpp` in a block.
- A set of blocks used more than once (two wheel loops, two cameras' pipelines) is a sub-graph: a
  `graphs/subgraphs/<name>.subgraph.yaml` with `blocks`, `edges` and `ports`, placed as
  `<instance>: { subgraph: subgraphs/<name>.subgraph.yaml }` in a box (or `pkg://<pkg>/<name>.subgraph.yaml` from an
  installed package); connect `<instance>.<port>`, never the inner `<instance>__<block>` names (see
  `en/reference/graph-file.md`). Some of fw's messages still name them (`slam__p.a`): fix it on `<instance>.<port>`.
- A parameter port whose struct gives every field a DEFAULT may stay unconnected without a word from `fw check`: when
  the block needs this project's values (extrinsics, gains), connect its `config://` file. A `record: true` tap needs
  `tap_record: true` on the box of its block.
- Unknown keys in graph and parameter files are errors, never ignored. `fw check --json` gives each diagnostic a
  `code`; `fw explain <code>` says why and how to fix it. Look an error message up in
  `en/reference/errors.md`. A `§` number in a message refers to the framework's design plan, not to these pages.
- `.fw/` belongs to the tools (pending parameters, history, run output); do not edit it by hand.
- After an fw upgrade, delete `build install log` and build again; a library built against another fw ABI is
  refused at load time. Then run `fw skill --update` to replace this file with the new version's skill.
