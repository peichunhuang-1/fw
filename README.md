# fw

fw is a C++17 robotics framework built on ROS 2 Humble. You write algorithms as **blocks** and describe how they
connect in a **graph file**. The framework handles scheduling, data passing, parameters, recording and processes.
Blocks in one process pass data by pointer, without copying or serialization. Only data that crosses processes goes
through ROS 2.

- **Graphs and blocks**: graph files and the registration API (`fw/fw.hpp`). Drivers, devices with safe stops and
  watchdogs, fixed-rate control loops, and behavior trees with BehaviorTree.CPP 4 semantics.
- **The same graph on the robot and in a simulator**: a world (Isaac Sim, or the test world that comes with fw)
  that follows [the simulator protocol](fw/docs/en/reference/sim-protocol.md), in real time or in lockstep.
- **Tools**: the `fw` command (new project, scaffold, check, launch, params, recordings, `fw pack` to a `.deb`) and
  two VS Code extensions: a graph editor that also runs the graph, and a recording viewer.

## Documentation

The documentation comes in Chinese ([fw/docs](fw/docs/README.md)) and English ([fw/docs/en](fw/docs/en/README.md)).
It is installed with fw (`fw docs --path`). It has four parts:

| Part | For |
|---|---|
| [Example tutorial](fw/docs/en/example/README.md) | Learning fw by building two projects: ORB-SLAM3 and a two-wheeled robot |
| [Guides](fw/docs/en/README.md#guides) | One task's steps: run in a test world, upgrade fw, debug |
| [Concepts](fw/docs/en/README.md#concepts) | Each mechanism's rules and reasons |
| [Reference](fw/docs/en/README.md#reference) | Graph-file keys, macros, commands, error messages |

New to fw? Read [Basic concepts](fw/docs/en/concepts/basics.md) first, then start the tutorial at
[A0](fw/docs/en/example/a0-start.md).

## Install

Each release is on [GitHub Releases](https://github.com/peichunhuang-1/fw/releases) and in the container registry:

- **A dev container image**: `ghcr.io/peichunhuang-1/fw-humble:<version>` (amd64 and arm64; public, no login).
  A project made by `fw new` builds its dev container on it.
- **A Debian package** for Ubuntu 22.04 with ROS 2 Humble: `fw-humble_<version>_{amd64,arm64}.deb`, installed
  in `/opt/fw`.
- **Three VS Code extensions**: `fw-editor-<version>.vsix` and `fw-viewer-<version>.vsix`, which a project's dev
  container installs from the image, and `fw-host-<version>.vsix`, the one you install on your machine. fw-host has a
  version of its own and works with every fw version from 0.3: it makes new projects, pulls fw's images and changes a
  project's fw version.

## Getting started

You need Docker, VS Code and its Dev Containers extension. fw runs in a project's dev container, on Linux or macOS.

```bash
gh release download -R peichunhuang-1/fw -p 'fw-host-*.vsix'      # the newest release; or from its page
code --install-extension fw-host-*.vsix
```

Working over Remote SSH, install it on the host that has Docker: the same command in the SSH window's terminal.

Then, in VS Code, run **fw: New project…** from the command palette, pick an fw version, a folder and the project's
name, and press **Open in Container**. fw-host pulls the version's image the first time. The tutorial does the same in
[A0](fw/docs/en/example/a0-start.md) and [B1](fw/docs/en/example/b1-robot-sim.md).

Up to 0.2 there was no fw-host: you installed `fw-editor-<version>.vsix` on your machine, and its **fw: New project**
made the project. A project made then moves to 0.3 as [Upgrading fw](fw/docs/en/guides/upgrade-fw.md) says.

How versions and the ABI work, and what a project needs after an upgrade: [Versions and the
ABI](fw/docs/en/concepts/versioning.md), [Upgrading fw](fw/docs/en/guides/upgrade-fw.md).

## Example projects

Two fw projects, each its own repository, are submodules under `fw/examples/`. The tutorial builds them:

- [diffbot_fw](https://github.com/peichunhuang-1/diffbot_fw): a two-wheeled robot, from motors to odometry, ROS and a
  controller slot, on the robot and in a test world.
- [orb_slam3_fw](https://github.com/peichunhuang-1/orb_slam3_fw): ORB-SLAM3 as an fw graph, run on recordings.

[`fw/examples/demo/`](fw/examples/demo/README.md) is a third, in this repository: small blocks of every kind, each with
a test and a graph that runs without hardware.

## Repository layout

| Path | What |
|---|---|
| `fw/` | The framework: `include/`, `src/`, `tools/` (the `fw` command and the programs), `editor/` and `viewer/` (the extensions in a project's container), `host/` (fw-host, the extension on your machine), `tests/`, `docker/` (build, test, package), `docs/` (the user documentation) |
| `docs/` | For maintainers, in Chinese: design rules, plans, notes on failures ([docs/README.md](docs/README.md)) |
| `ui-lab/` | Agents that use the extensions in a real VS Code, to find what the UI and the docs get wrong ([ui-lab/README.md](ui-lab/README.md)) |

## Contributing

[CONTRIBUTING.md](CONTRIBUTING.md) covers how a change reaches `main`, what CI runs, and what to do when a check
fails. [RELEASING.md](RELEASING.md) covers releases, version numbers, and how the example projects follow fw.

## License

GNU General Public License version 3 only ([LICENSE](LICENSE)). The editor adds one permission, to ship with elkjs:
[fw/editor/NOTICE](fw/editor/NOTICE).
