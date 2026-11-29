[fw documentation](../README.md) › Example tutorial

# Example tutorial: building ekf_nav from an empty folder

This tutorial starts from an empty folder and builds the complete project `ekf_nav` step by step. Each step uses only what earlier steps have completed; at the end of every step the project builds and runs, and the step explains how to verify the result. Read the steps in order (chapter 0 is explanation only and can be read now or consulted later); when you need the full explanation of a mechanism, follow the links in the text to the [concepts](../README.md#concepts).

`ekf_nav` is a simulated robot driving at constant speed on a circle of radius 10 m. It localizes by fusing IMU, wheel speed and GPS with an EKF, builds an occupancy grid with a lidar, maintains a pose graph, and runs a patrol-and-charge mission with a behavior tree. The finished project is in [`fw/examples/ekf_nav/`](../../../examples/ekf_nav/); it is identical to what this tutorial produces and can be consulted at any time.

## Steps

| Step | What it completes | Mechanisms used for the first time |
|---|---|---|
| [0. Design and mathematics](00-math-and-architecture.md) | Explanation only: the design rationale of the data flow and data structures, and the mathematics of the example algorithms | |
| [1. Setting up the environment](01-setup.md) | The image and the two VS Code extensions | |
| [2. Creating a project](02-project.md) | An empty project, running the included example graph | Project structure, building, the canvas |
| [3. A first driver](03-first-driver.md) | A fake IMU on a graph of your own | Parameter structs, drivers, `New block…`, `config://` |
| [4. Localization](04-ekf.md) | Wheel speed, GPS and the EKF | Custom types, custom messages, class-form algorithms, taps |
| [5. Connecting to ROS](05-ros.md) | `/nav/pose`, `/nav/status`, `/nav/reset` | The ROS boundary, splitting into boxes, services |
| [6. Lidar and the map](06-mapping.md) | Scan deskewing, matching, the occupancy grid | Shared resources, `VIEW`, feedback |
| [7. The pose graph](07-pose-graph.md) | Keyframes, the pose graph, optimization, TF | Computing outside the lock, saving resources, `state://`, `out://` |
| [8. The mission](08-mission.md) | The battery and the patrol-and-charge behavior tree | Behavior trees, BT algorithms, subtrees |
| [9. Options and observation](09-options.md) | Box options, recording settings, runtime panels | `workers`, `on_crash`, `taps:`, the parameter panel |
| [10. Recording and replay](10-replay.md) | Playing back recordings, replay from a recording, offline evaluation | fw viewer, mcap drivers, job mode |
| [11. In a simulated world](11-sim.md) | The same graph on Isaac Sim's rover: the sensors come from the world | the robots root, `robots:`, the sim target, bindings, reset, lockstep |
| [12. Control loop](12-control-loop.md) | The mission's velocity command as wheel speeds, read back, computed and sent at a fixed rate, with an emergency stop; a fake motor under real, the rover's wheels under sim; the wheel radius and the like come from the robot | devices, actuators, groups, `FW_HARDWARE` and `robot://`, TypeAdapters |

## The finished data flow

![The finished ekf_nav: five process boxes sense, est, mission, io and drive, and the data flow between them](../../img/ui-canvas-flow.png)

The picture is the editor's canvas (open the image file to enlarge it). Solid lines are connections within a box; dashed lines cross boxes. `ros` publishes `/nav/pose`, `/nav/status`, `/nav/map` and `/nav/cmd_vel`, `tf` publishes `/tf`, and `reset` connects the `/nav/reset` service to `ekf`. The dashed magenta node in the box `drive` is the control loop `drive_loop` (step 11), its three blocks folded into it by the canvas, and `estop` takes `/nav/estop`. For clarity, the picture omits the parameter files connected to each block's `params`, the `state://` and `out://` connections of `ekf.last`, and `chaos`, which only demonstrates crashes.

## Division of work between the interface and code

Development with fw consists of two kinds of work. **Architecture and data flow** (which blocks exist, what ports each has, how many processes there are, how data flows) are decided on the VS Code canvas; only **the details of functions** (what a handler does with the data it receives) are written in C++.

| What is decided | Where | Files created or changed |
|---|---|---|
| Creating a project | `fw: New project` in the command palette | The whole project folder |
| Parameter structs, simple data types | `New block…` on the canvas, with kind `parameters` or `type` | Headers under `params/` and `types/` |
| A new block's kind, name, ports, types and triggering | The questions of `New block…` on the canvas | `.cpp` skeletons under `drivers/` and `algorithms/` |
| Handler bodies; types with arrays or containers; custom messages; ROS boundary blocks | The C++ editor | `.cpp`, `.hpp`, `msg/`, `CMakeLists.txt` |
| Process boxes, block instances, connections, URIs, shared resources | The canvas | `graphs/*.graph.yaml` |
| The structure and interface of behavior trees | The tree tab | `graphs/trees/*.tree.yaml` |
| Options of boxes and resources, taps to record | Text mode of the graph file | `graphs/*.graph.yaml` |
| Parameter values | A YAML editor, or `fw params` while running | `config/*.yaml` |
| Running, stopping, observing | The canvas and fw viewer | Recordings under `out/runs/` |

The interface's questions end by running `fw scaffold`. Each step gives the equivalent command after its table of answers; without the interface, run it directly in a terminal, and the generated files are the same.

## How this tutorial was verified

Every step was actually performed in VS Code in a `fw-humble:0.1.0` container, in order, starting from `fw: New project`: the questions, dragging and connecting on the canvas, Build, Run and every panel. The screenshots were taken during that run. The handwritten code is taken from the text of this tutorial itself, so the project at the end of each step has been built and run. The scripts used are in [`fw/docs/tours/`](../../tours/README.md) and can be rerun after the interface changes.

The real part of step 12 (the control loop) was also performed by tour scripts (`s11a`, `s11b`, from when it was step 11 and the hardware was still in `DriveParams`), including making the group, Run and the emergency stop on `/nav/estop`; its opening canvas figure was made by `canvas.sh`. This step needs a newer fw and editor than the `fw-humble:0.1.0` image has, which were installed into the container for the run (see [the tours' notes](../../tours/README.md)). Step 11 (the simulated world) and step 12 as rewritten on 2026-11-29 have no tour scripts yet: the rewritten step 12 was done as its text says from the project as step 11 leaves it (every command, the builds, `fw check` of both targets, Run · real and `/nav/estop`), not through VS Code and not in the world.

---

Next: [1. Setting up the environment](01-setup.md)
