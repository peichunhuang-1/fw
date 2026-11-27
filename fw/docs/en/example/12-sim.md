[fw documentation](../README.md) › [Example](README.md) › 12. In a simulated world

# 12. In a simulated world

The same `nav_live.graph.yaml`, its logic unchanged, on the rover of a simulated world ([Simulation](../concepts/sim.md)).

## What the graph adds

```yaml
sim: { robot: rover }   # the name only: the world tells the boxes what the rover has
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim, targets: [real] }   # the rover has no GPS: in the world the EKF runs without it
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

- Under the sim target, a driver with `sim:` is swapped for a bridge, and its data comes from the world. The EKF, the mapping and the mission are unchanged.
- `gps` is only on the robot (`targets: [real]`). Left as it is, it would feed the EKF a made-up track that is not the world's. In the world, `ekf.gps` has no connection (`fw check` warns), so its `input_timeout` reports `ekf` degraded: "no data on 'gps' for more than 2000.0 ms". The EKF goes on with imu, wheel odometry and the lidar's corrections.
- `WheelBus`'s ports are `ekf_nav::WheelSpeeds` and `MotorCommand`. Both are registered as `JointState` with a TypeAdapter ([`types/wheel_speeds_ros.hpp`](../../../examples/ekf_nav/types/wheel_speeds_ros.hpp), [`types/motor_command_ros.hpp`](../../../examples/ekf_nav/types/motor_command_ros.hpp)), so they bind to the rover's `joints` and `wheels`. `SpeedPid` and `WheelMotors` run as they are, and the world's rover drives. Each adapter was first written by `fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState` (the editor's **Write a TypeAdapter…** on the refused binding does the same), then filled in:
  - The joints are `fl, fr, rl, rr`, the rover's. A TypeAdapter cannot read the graph's parameters, so they are constants in the adapter.
  - Left goes to `fl` and `rl`, right to `fr` and `rr`. Read back, each side is the mean of its two wheels.
  - A brake is velocity 0 on all four.
  - A `JointState` that lacks one of the joints throws. It is not delivered, and is counted as `malformed`.
- `config/drive.yaml` gives `SpeedPid` its wheel radius and track (0.1 m, 0.5 m). The rover's are 0.06 m and 0.34 m, so under the sim target it drives at about 0.6 of the commanded speed. The speed loop on the wheels is closed either way. To drive it to scale, change those two values.
- With only the robot's name, `fw check` can only check the port names; the resources and their types are checked when a box connects to the world. To check offline, give `robot:` the path to the rover's `robot.yaml`.

## Running

Start the world as fw_sim's guide says, with `ROS_DOMAIN_ID=77` on both sides:

```bash
fw sim world graphs/nav_live.graph.yaml          # the world, /clock, and whether it publishes each topic the graph binds
fw launch graphs/nav_live.graph.yaml --target sim
```

In the editor, switch to **Sim**: the world node lists the sensors the world has built, and **Run** runs the sim target.
