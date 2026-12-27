[fw documentation](../README.md) › Example

# Example tutorial: ORB-SLAM3 and a two-wheeled robot

This tutorial explains fw through two projects, both git submodules of the fw repo:

| Project | Where | What it is | How this tutorial uses it |
|---|---|---|---|
| `orb_slam3_fw` | [`fw/examples/orb_slam3_fw/`](../../../examples/orb_slam3_fw/) | The stereo + IMU version of ORB-SLAM3, rewritten with fw's blocks, behavior trees and shared resources: it reads EuRoC's `.mcap` and outputs the body's pose; the whole SLAM is exported as a sub-graph | **Track A**: the project is finished (about twenty thousand lines of C++); in it, the reader builds a graph of their own chapter by chapter, adding a piece, running it and looking at it each time; of the algorithms' code, only the parts that concern fw are walked through |
| `diffbot_fw` | [`fw/examples/diffbot_fw/`](../../../examples/diffbot_fw/) | The control of a two-wheeled differential-drive robot, from the motors' torque to reaching a goal: a wheel-speed PID, kinematics, odometry, the ROS boundary, and a replaceable controller sub-graph | **Track B**: the whole project is made from an empty folder and runs in a test world that needs no simulator (`fw_sim_mock`) |

The two tracks meet in B6: the two-wheeled robot's controller takes ORB-SLAM3's pose as its feedback, and ORB-SLAM3 is placed in the robot's graph as a sub-graph of an installed package.

## How to read it

Read A0 (environment and data) first. After that, tracks A and B do not depend on each other and either can come first, but read B6 only after both. For a first look at fw, track B is the better start: the project is small, every line of code is written by you, and you see blocks, graphs and running as a whole sooner; track A shows how a large algorithm is split into blocks, behavior trees and shared resources.

Each chapter explains only what it uses; for the full rules of a mechanism, follow the links in the text to the [concepts](../README.md#concepts).

Where each chapter of track B leaves your project is a commit of `diffbot_fw`'s branch `tutorial`, named in [`examples/tutorial.yaml`](../../../examples/tutorial.yaml) (`b1` … `b6`; `start` is what `fw new` makes). To compare your project with the end of a chapter, or to start a chapter without doing the ones before it, check out that commit: `git -C <fw>/examples/diffbot_fw fetch origin tutorial`, then `git -C <fw>/examples/diffbot_fw diff <commit>` or `git archive <commit>`.

| Chapter | Project | What gets done | Mechanisms used for the first time |
|---|---|---|---|
| [A0. Environment and data](a0-start.md) | — | Image, extensions, the two projects, EuRoC data | Dev container, submodules |
| [A1. Reading a recording](a1-bag-driver.md) | orb | Building the project; a first graph of your own: the mcap driver and taps | Project layout, drivers, parameters, `config://`, `bags://`, taps |
| [A2. Feature extraction and matching](a2-features.md) | orb | ORB features and stereo matching after the driver | Types of your own, the class form of algorithms, `sync`, queues, the GPU resource |
| [A3. Tracking and local mapping](a3-tracking-mapping.md) | orb | IMU preintegration, the tracking and local mapping behavior trees, the first trajectory | Behavior trees, BT algorithms, sub-trees, `versioned` resources, computing outside the lock, `wake`, fs plugins, `on_error` |
| [A4. Loop closing](a4-loop-closing.md) | orb | Loop detection, correction and the global BA | A single writer, the rules for cycles, iterating in steps |
| [A5. Job mode and evaluation](a5-job-evaluation.md) | orb | Running a whole sequence, comparing it with the ground truth (ATE), playing it back in the viewer | lossless, job mode, recording, `fw rec`, `fw bt trace`, playback in fw viewer |
| [A6. Sub-graph and packaging](a6-subgraph-package.md) | orb | The whole SLAM extracted as a sub-graph, packaged as a `.deb`, installed | A sub-graph's interface and private resources, Extract to Subgraph, `fw pack`, `fw packages` |
| [B1. The robot and the test world](b1-robot-sim.md) | diffbot | A new project, the robot's description, starting in the test world | `fw new`, `robot.yaml`, `robots:`, the sim target, `fw_sim_mock` |
| [B2. Motors and encoders](b2-motors.md) | diffbot | The wheels' types, the motors' device, binding it in the test world | Types of your own and TypeAdapters, devices, `FW_HARDWARE` and `robot://`, `sim:` bindings |
| [B3. The wheel-speed loop and the emergency stop](b3-wheel-loop.md) | diffbot | Reading, estimating, PID and writing every 2 ms; kinematics; `/cmd_vel` and `/estop` | Actuators and `SAFE_STOP`, watchdogs, groups, ROS inputs, lockstep, adjusting parameters while running |
| [B4. Odometry and ROS](b4-odom-ros.md) | diffbot | `/odom`, `/tf`; a service that resets the odometry | Several handlers, `SERVES`, ROS outputs, TF, services, splitting into boxes |
| [B5. The controller's slot](b5-controller-slot.md) | diffbot | A controller that goes to `/goal_pose`, placed as a sub-graph | A sub-graph's interface, Extract to Subgraph, replacing the implementation, `ctx.report` |
| [B6. Putting the system together](b6-system.md) | both | The controller takes ORB-SLAM3's pose as its feedback | `pkg://` sub-graphs, installed packages, `systems/`, blocks that exist only in the world |

## What the UI does and what the code does

fw development has two kinds of work. **The architecture and the data flow** (which blocks there are, what ports each has, how they are split into processes, how data flows) are decided on the canvas in VS Code; only **the details of the functions** (what a handler does with the data it receives) are written in C++.

| What to decide | Where | Files it creates or changes |
|---|---|---|
| Creating a project | `fw: New project` in the command palette | The whole project folder |
| Parameter structs, simple data types | `New block…` on the canvas, kind `parameters` or `type` | Headers under `params/` and `types/` |
| A new block's kind, name, ports, types and triggers | The `New block…` questions on the canvas | `.cpp` skeletons under `drivers/`, `algorithms/` and `devices/` |
| The bodies of handlers; types with arrays or containers; blocks of the ROS boundary | The C++ editor | `.cpp`, `.hpp`, `CMakeLists.txt` |
| Boxes, block instances, connections, URIs, shared resources, sub-graphs | The canvas | `graphs/*.graph.yaml`, `graphs/subgraphs/*.subgraph.yaml` |
| The structure and interface of behavior trees | The tree tab | `graphs/trees/*.tree.yaml` |
| Parameter values | The YAML editor, or while running, the parameter panel and `fw params` | `config/*.yaml` |
| Running, stopping, observing | The canvas and fw viewer | Recordings under `out/runs/` |

What the UI's questions finally run is `fw scaffold`. After each set of questions, the chapters give the equivalent command, which you can run in a terminal instead of using the UI; the files it makes are the same.

## How this tutorial was verified

Every command, build, `fw check` and run in the test world of track B was done once, from an empty folder, following this text, in fw's development container; the finished project is the same as [`fw/examples/diffbot_fw/`](../../../examples/diffbot_fw/) (but for a lidar in `robots/diffbot/robot.yaml` and its world-only block `lidar` in `io`, kept for later work, which this tutorial does not use), and you can compare with it at any time. Every graph of track A was built and run on `orb_slam3_fw`, and A5's ATE is an actual result. The canvas steps of B1–B6 were also walked through from this text by ui-lab ([`ui-lab/`](../../../../ui-lab/README.md): an agent that sees only the screen and the docs operates a real VS Code), on fw v0.2.1-rc.2; where it got stuck or was misled the text was fixed, and B3–B6 carry its screenshots. The canvas steps of track A were written from the [editor reference](../reference/tools.md#fw-editor) and have not been through ui-lab. B6 only gets as far as `fw check`: driving to a goal in Isaac Sim with ORB-SLAM3's feedback needs a machine that runs Isaac Sim, and has not been verified.

---

Next: [A0. Environment and data](a0-start.md)
