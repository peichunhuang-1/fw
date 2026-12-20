[fw documentation](../README.md) › Guides

# Running a graph in a test world

Putting a graph into a simulated world: start the world, bind the graph to it, check, run. The rules and every option are in [Simulation](../concepts/sim.md); doing it once step by step is [B1](../example/b1-robot-sim.md).

## Start a world

The world is another program, such as Isaac Sim; without a simulator, use `fw_sim_mock`, which comes with fw. In a new tab of the project's terminal:

```bash
fw_sim_mock --robot robots/diffbot/robot.yaml:r1 --mode lockstep \
    --motor 0.01,0.02,0.05,1.5 --encoder-cpr 4096 --diff-drive 0.05,0.3
```

`--robot` places one robot (instance `r1`); the other options are in [Simulation](../concepts/sim.md). `fw sim world` checks that the world is up. Without a world, a run with `--target sim` ends after 10 seconds with `no simulated world within 10 s`.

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
| Set the robot root (takes effect after Rebuild Container) | `fw robots root <host folder>` |
| Check both targets, real and sim | `fw check <graph>` |
| Check the sim target only | `fw check --target sim <graph>` |
| See the running world, and whether this graph can run in it | `fw sim world [<graph>]` |
| Run in the world | `fw launch <graph> --target sim`; with several robots of one kind in the world, add `--instance r1`. In the editor: **Sim**, then **Run · sim** |

- Both sides need the same `ROS_DOMAIN_ID` and RMW. When `fw sim world` finds no world, it says which ones it looked with.
- When the world resets, the boxes stop and start again on their own: no restart needed.
- Every command's options are in [Commands](../reference/commands.md).
