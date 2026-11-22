[fw documentation](../README.md) › [Example tutorial](README.md) › 2. Creating a project

# 2. Creating a project and running it

After this step, there is an empty project named `ekf_nav`: it has been built once, and its included example graph has been run on the canvas.

## Creating the project

In VS Code on this machine, open the command palette (`Cmd+Shift+P`) and run `fw: New project`. The command first asks for the folder to create the project in, then for the project name (lowercase letters, digits and underscores); enter `ekf_nav`. When it is created, the window switches to the new project, and a Dev Containers prompt appears at the bottom right:

![After creating the project, the prompt Reopen in Container at the bottom right](../../img/ui-new-project.png)

Press **Reopen in Container**. The first time, the container is built from `.devcontainer/Dockerfile`; when done, the bottom left shows `Dev Container: ekf_nav`, and the two fw extensions and the Claude Code extension are installed in the container. The Claude Code extension is downloaded from the VS Code Marketplace, so the first build of the container needs an internet connection.

Without the interface, create the project with the following commands, then open it in VS Code and choose **Reopen in Container**:

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work fw-humble:0.1.0 fw new ekf_nav
code ekf_nav
```

To use only a terminal, enter the container with the following command, whose arguments match the project's `devcontainer.json`:

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/ekf_nav:/workspaces/ekf_nav" -w /workspaces/ekf_nav fw-humble:0.1.0 bash
```

## What the project contains

```text
ekf_nav/
├── package.xml, CMakeLists.txt
├── .devcontainer/
├── .claude/skills/fw/SKILL.md                          the Claude Code skill (fw docs)
├── drivers/example_count/, drivers/example_pulse/      the example's two drivers
├── algorithms/example/example_print.cpp                the example's algorithm
├── types/, params/                                     empty
├── config/  bags/  data/                               empty
└── graphs/example.graph.yaml, example_job.graph.yaml   two example graphs
```

The project is one `ament_cmake` package, and the folder itself is the colcon workspace. `CMakeLists.txt` contains a single `fw_add_blocks()`, which collects every `.cpp` under `drivers/`, `algorithms/`, `types/` and `params/`, so files added later never require a CMake change. For the purpose of each folder, see [Project structure and build](../concepts/project.md).

## The first build

Open `graphs/example.graph.yaml`; it is shown as a canvas. A line at the top of the canvas says:

```text
fw check did not run: /workspaces/ekf_nav/install/setup.bash does not exist: build the project first (colcon build), or set fw.setupScript
```

The canvas needs the manifest of a build to know which blocks the project has. Press **Build** in the canvas toolbar to build once; the output is in the "fw build" channel of the Output panel. If VS Code's environment has no `ROS_DISTRO`, the reason is shown; build in a terminal (`` Ctrl+Shift+` ``) instead:

```bash
colcon build && source install/setup.bash
```

> **Note** **Build** builds only this project's package, and is only on the graph canvas; the tree tab has no such button. To run `fw` or `ros2` commands in a terminal, every newly opened terminal must first run `source install/setup.bash`.

`colcon build` occasionally reports `1 package had stderr output`; if the output is only `GLOB mismatch!`, new files were detected and it can be ignored.

## The first run

After the build, the banner disappears and the left palette lists the blocks of the project, of `fw`, and the built-in ones. Press **Run** in the toolbar: a terminal named `fw: example.graph.yaml` opens below with the output, the toolbar shows `Running`, the box's title shows `active`, and the dot at the top right of each block shows its health. Selecting a block makes the details panel on the right list the rate, count and execution time of each port and handler:

![The example graph running; the details panel after selecting print](../../img/ui-first-run.png)

A line `example_print: 1 -> 2` appears in the terminal every 500 ms. Press **Stop**; the box deactivates and the toolbar returns to `Run`.

The same in a terminal:

```bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C to stop
```

`fw check` only checks, without running; `fw launch` runs the same checks before starting.

## Verification

- `fw check graphs/example.graph.yaml` prints `ok (1 box(es), 2 block(s))`, with no `error`.
- While running, the terminal keeps printing `example_print: ...`.

The three example blocks are not used later. Keeping them does not affect later steps; to remove them, delete `drivers/example_count/`, `drivers/example_pulse/`, `algorithms/example/` and the two example graphs together, then build again.

---

Previous: [1. Setting up the environment](01-setup.md)　Next: [3. A first driver](03-first-driver.md)
