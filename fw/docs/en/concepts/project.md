[fw documentation](../README.md) › Concepts

# Project structure and build

## Project structure

An fw project is one `ament_cmake` package, and the project folder itself is the colcon workspace. The purpose of each folder is fixed; no separate configuration file is needed:

```text
demo/
├── package.xml, CMakeLists.txt
├── .devcontainer/                 development container settings; hardware devices go in runArgs
├── .claude/skills/fw/SKILL.md     the Claude Code skill (points to fw docs --path)
├── drivers/<name>/                drivers
├── algorithms/                    algorithms; subfolders may be arranged freely
├── devices/                       devices (serial buses, motor drivers and other hardware connections); subfolders may be arranged freely
├── types/, params/                custom types, parameter structs
├── filesystem/plugins/            custom file plugins
├── tests/                         tests of the blocks (see Testing blocks)
├── config/  bags/  data/          the folders of config://, bags:// and data://
├── graphs/*.graph.yaml            graph files
├── graphs/*.graph.layout.json     where the canvas places each graph's nodes, for Real and for Sim (written by the graph editor; does not change a run)
├── graphs/trees/*.tree.yaml       behavior-tree files
├── systems/*.graph.yaml           system graphs that place other packages' sub-graphs (not installed; see below)
├── out/runs/                      a run's recordings, one folder per session (written by Run and fw launch; see Recording)
└── .fw/                           pending parameters, history and run output (not version-controlled)
```

`fw_add_blocks()` in `CMakeLists.txt` collects every `.cpp` under `drivers/`, `algorithms/`, `devices/`, `types/`, `params/` and `filesystem/plugins/` and compiles them into one shared library. Consequently:

- Adding a `.cpp` requires no CMake change.
- All files are compiled into the same library, so put handler functions in an anonymous `namespace`; otherwise functions with the same name in different files collide.
- A block's registered name must be unique within the project. A duplicate fails the last step of the build with `duplicate block name`.
- `#include` paths start from the project root, for example `#include "types/ekf_state.hpp"`.
- Code in other folders (by convention `libs/`) is not collected; write its CMake yourself and link it with `fw_add_blocks(LIBRARIES ...)`. Keeping the fw-independent core of an algorithm there, with the block as a thin adapter, is recommended: the core can then be tested on its own and is easy to keep up to date with upstream. A static library needs `POSITION_INDEPENDENT_CODE ON`; otherwise linking fails with `recompile with -fPIC`.

`graphs/` and `systems/` differ in installation. At build time the root graphs in `graphs/` are installed and their launch files generated, so every other package they reference with `pkg://` must already exist when the project builds. A graph that assembles a whole robot from other packages' sub-graphs (SLAM or navigation, for example) belongs in `systems/`. Graphs there are not installed and get no launch file at build time; they run from the source with `fw launch systems/<name>.graph.yaml` or the editor's Run. A graph in `systems/` that references this project's sub-graphs also gives their paths relative to `graphs/`.

## Build and run

A project created by `fw new` comes with a runnable example graph. In the project folder, inside the container, run:

```bash
colcon build
source install/setup.bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C to stop
```

A line `example_print: 1 -> 2` appears every 500 ms. The other graph, `example_job.graph.yaml`, ends by itself: after counting to 20 it prints `done after 20 value(s)` and exits with code 0.

In VS Code the same steps are buttons. Open `graphs/example.graph.yaml` (it opens in the graph editor), press **Build** on the canvas toolbar (a notification shows while it builds; when it ends, its output is in the Output panel under **fw build**), then **Run · real**. The lines appear in a terminal named `fw: example.graph.yaml`, and **Stop** ends the run. **Real** is the default target: a graph with no robot runs on this machine. **Sim** needs a robot ([Simulation](sim.md)).

Each line is what a block prints itself: `example_print:` is the text of `algorithms/example/example_print.cpp`, and `[fw_container_main-1]` before it is the process of the box `main`, shared by all its blocks. Two blocks of the same algorithm therefore print the same kind of line, interleaved. To see what one block receives, select it on the canvas while the graph runs: the details panel lists each input with its rate and count (`in n` `2.0 /s · 14`), and hovering over a connection shows its rate. `int` values cannot be shown in fw viewer, which then lists no streams ([tap](recording.md#tap)).

In the dev container, VS Code completes C++ with clangd: after `ctx.` it lists every function of the context with its parameters, and hovering over a function shows what it does. clangd reads how each file is compiled from `build/compile_commands.json`, which `colcon build` writes: until the first build it cannot find `fw/fw.hpp` and underlines it. A new file is completed right away, and right after opening a file the list can take a few seconds to fill. To leave the file out, `set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)` before `fw_add_blocks()`.

Development consists of repeating these four steps. A change to each of the three kinds of files calls for a different action:

| What changes | Where | Afterwards |
|---|---|---|
| A block's ports and computation | `.cpp` | `colcon build` again |
| Connections, boxes, thread counts | `graphs/*.graph.yaml` | `fw launch` again |
| Parameter values | `config/*.yaml` | Applies when saved; no restart |

`fw check` only checks, without running, and reports errors and suspicious constructs in the graph file; `fw launch` runs the same checks before starting. Unknown keys in graph and parameter files are always errors, reported with line and column and similar names; they are never ignored.

After a framework upgrade (a new base image), rebuild the project with the new version: delete `build install log`, then run `colcon build`. A library built with the old headers is refused at load time rather than failing while running:

```text
cannot load '.../libekf_nav_blocks.so': built against fw ABI 9, the framework is ABI 10; rebuild it with this framework version (...)
```

The framework is released with a fixed toolchain (Humble, Ubuntu 22.04, GCC 11, built separately for arm64 and amd64); blocks and the framework must be built with the same version and for the same architecture.

`colcon build` occasionally reports `1 package had stderr output`; if the output is only `GLOB mismatch!`, new files were detected and it can be ignored.
