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
- **The two VS Code extensions**: `fw-editor-<version>.vsix` and `fw-viewer-<version>.vsix`. A project's dev
  container installs them from the image; `fw: New project` runs in VS Code on your machine, so install them there
  too.

## Getting started

You need Docker, VS Code and its Dev Containers extension. fw runs in a project's dev container, on Linux or macOS.

```bash
docker pull ghcr.io/peichunhuang-1/fw-humble:0.2.0
gh release download v0.2.0 -R peichunhuang-1/fw -p '*.vsix'      # or from the release's page
code --install-extension fw-editor-0.2.0.vsix
code --install-extension fw-viewer-0.2.0.vsix
```

Then, in VS Code, run **fw: New project** from the command palette, give it a name, and press **Reopen in Container**.
The tutorial does the same in [A0](fw/docs/en/example/a0-start.md) and [B1](fw/docs/en/example/b1-robot-sim.md).
It names 0.2.0, the release the example projects are built on; a later 0.2 patch works the same (the
[newest release](https://github.com/peichunhuang-1/fw/releases)).

How versions and the ABI work, and what a project needs after an upgrade: [Versions and the
ABI](fw/docs/en/concepts/versioning.md), [Upgrading fw](fw/docs/en/guides/upgrade-fw.md).

## Example projects

Two fw projects, each its own repository, are submodules under `fw/examples/`. The tutorial builds them:

- [diffbot_fw](https://github.com/peichunhuang-1/diffbot_fw): a two-wheeled robot, from motors to odometry, ROS and a
  controller slot, on the robot and in a test world.
- [orb_slam3_fw](https://github.com/peichunhuang-1/orb_slam3_fw): ORB-SLAM3 as an fw graph, run on recordings.

## Repository layout

| Path | What |
|---|---|
| `fw/` | The framework: `include/`, `src/`, `tools/` (the `fw` command and the programs), `editor/` and `viewer/` (the extensions), `tests/`, `docker/` (build, test, package), `docs/` (the user documentation) |
| `docs/` | For maintainers, in Chinese: design rules, plans, notes on failures ([docs/README.md](docs/README.md)) |
| `ui-lab/` | Agents that use the extensions in a real VS Code, to find what the UI and the docs get wrong ([ui-lab/README.md](ui-lab/README.md)) |

## Contributing

[CONTRIBUTING.md](CONTRIBUTING.md) covers how a change reaches `main`, what CI runs, and what to do when a check
fails. [RELEASING.md](RELEASING.md) covers releases, version numbers, and how the example projects follow fw.

## License

GNU General Public License version 3 only ([LICENSE](LICENSE)). The editor adds one permission, to ship with elkjs:
[fw/editor/NOTICE](fw/editor/NOTICE).
