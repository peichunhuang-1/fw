[fw documentation](../README.md) › [Example](README.md) › 12. In a simulated world

# 12. In a simulated world

The same `nav_live.graph.yaml`, its logic unchanged, on the rover of a simulated world ([Simulation](../concepts/sim.md)).

## What the graph adds

```yaml
sim: { robot: rover }   # the name only: the world tells the boxes what the rover has
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim }                    # the rover has no GPS: it runs as it is
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, targets: [real] }   # speed and motors too
```

- Under the sim target, a driver with `sim:` is swapped for a bridge, and its data comes from the world. The EKF, the mapping and the mission are unchanged.
- `WheelBus`'s ports are `ekf_nav::WheelSpeeds` and `MotorCommand`. To bind them to the rover's `joints` and `wheels`, they must first be registered as `JointState`, with a TypeAdapter. Until then the whole drive loop (`wheels`, `speed`, `motors`) runs only on the robot, so the simulated rover does not drive.
- With only the robot's name, `fw check` can only check the port names; the resources and their types are checked when a box connects to the world. To check offline, give `robot:` the path to the rover's `robot.yaml`.

## Running

Start the world as fw_sim's guide says, with `ROS_DOMAIN_ID=77` on both sides:

```bash
fw sim world graphs/nav_live.graph.yaml          # the world, /clock, and whether it publishes each topic the graph binds
fw launch graphs/nav_live.graph.yaml --target sim
```

In the editor, switch to **Sim**: the world node lists the sensors the world has built, and **Run** runs the sim target.
