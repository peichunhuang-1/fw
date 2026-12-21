[fw documentation](../README.md) › Guides

# Running a graph in a test world

Putting a graph into a simulated world: start the world, bind the graph to it, check, run. The rules and every option are in [Simulation](../concepts/sim.md); doing it once step by step is [B1](../example/b1-robot-sim.md).

## Start a world

The world is another program, such as Isaac Sim; without a simulator, use `fw_sim_mock`, which comes with fw. In a new tab of the project's terminal:

```bash
fw_sim_mock --robot robots/rover/robot.yaml:r1
```

`--robot` places one robot of the project's `robots/` (instance `r1`); options for motors, encoders and a
differential drive are in [Simulation](../concepts/sim.md). The test world takes the mode of the graph that connects (`sim: {
mode: … }`, realtime when it says none), unless another launch is already running in it. `fw sim world` checks that the world is up. Without a world, a run with `--target sim` ends after 10 seconds with `no simulated world within 10 s`.

## What the graph says

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # kind: robot.yaml's name; path may be left out, then the world tells fw the resources
sim: { mode: lockstep }                         # only the world's settings (mode, step_timeout); without mode it is realtime
boxes:
  drive:
    blocks:
      imu:   { driver: imu_serial, sim: { imu: imu } }                 # a port bound to a resource of the robot
      truth: { sim: { pose: truth/base_link }, targets: [sim] }      # only in the simulation
```

- A graph has a sim target only when it has `sim:` or a block bound to the world.
- Every key is in [Graph file](../reference/graph-file.md).

## Check and run

| What | Command |
|---|---|
| Inspect shared `/robots` (`~/.local/share/fw/assets/robots` on the host, managed by `fw_sim`) or update an older devcontainer | `fw robots list`, `fw robots migrate` |
| Check both targets, real and sim | `fw check <graph>` |
| Check the sim target only | `fw check --target sim <graph>` |
| See the running world, and whether this graph can run in it | `fw sim world [<graph>]` |
| Run in the world | `fw launch <graph> --target sim`; with several robots of one kind in the world, add `--instance r1`. In the editor: **Sim**, then **Run · sim** |

- Both sides need the same `ROS_DOMAIN_ID` and RMW (fw's and fw sim's default: Cyclone DDS, [The RMW](../concepts/boxes-ros.md#the-rmw)). When `fw sim world` finds no world, it says which ones it looked with.
- When the world resets, the boxes stop and start again on their own: no restart needed.
- Every command's options are in [Commands](../reference/commands.md).
