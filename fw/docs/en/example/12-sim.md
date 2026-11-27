[fw documentation](../README.md) › [Example](README.md) › 12. In a simulated world

# 12. In a simulated world

The same `nav_live.graph.yaml`, its logic unchanged, on the rover of a simulated world ([Simulation](../concepts/sim.md)).

## What the graph adds

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # the rover's repository, under the robots root
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim, targets: [real] }        # on the robot: the simulated receiver
      gps_world: { sim: { fix: gps }, targets: [sim] }    # in the world: the rover's gps
      gps_local: { algorithm: GpsLocal }                  # ... a fix as the EKF reads one (both targets)
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
...
  - robot://rover/hardware -> [speed.hw, motors.hw]
  - gps.fix -> gps_local.fix         # on the robot
  - gps_world.fix -> gps_local.fix   # in the world
  - gps_local.local -> ekf.gps
  - config://gps_local.yaml -> gps_local.params
```

The rover's repository must be under the robots root, as fw_sim's is: `fw robots root <the host folder of the robot repositories>`, then Rebuild Container, so that `/robots/rover/robot.yaml` is there.

- Under the sim target, a driver with `sim:` is swapped for a bridge, and its data comes from the world. The EKF, the mapping and the mission are unchanged.
- `gps_sim` is only on the robot (`targets: [real]`); in the world the rover's own `gps` takes its place (`gps_world`). Both give a WGS84 fix by the same formula, and the same `GpsLocal` turns either into the EKF's metres. Under the two targets the graph differs only in what the world stands in for. `GpsLocal`'s origin is not configured anywhere: it is the mean of the first `fixes` fixes of status `min_status` or better (`config/gps_local.yaml`), found again whenever the box starts, and so after a reset in the new epoch. Each origin found that way is written to `state://gps_origin`, and until GPS gives one (or without GPS) `GpsLocal` uses the saved one (`gps_local.saved`). The EKF starts over then too, at that origin, heading as the first IMU message says (its `ON_ACTIVATE`; so do `SpeedPid`, `Keyframer` and `Battery`). So the EKF's frame starts where the rover was at its first fixes, give or take their noise: it is offset from the world's frame by the rover's start position.
- The drive loop's geometry is the rover's: `SpeedPid` and `WheelMotors` take `DriveGeometry` (wheel radius, track, top speed; [`params/drive_geometry.hpp`](../../../examples/ekf_nav/params/drive_geometry.hpp)) from `robot://rover/hardware`, and only the gains stay in `config/drive.yaml`. The rover names its top speed `max_wheel`, so both blocks map `max_speed: max_wheel`; the other two fields have the rover's names. Its 60 mm wheel radius arrives as 0.06 m. Under the sim target the values are the world's, compared with `/robots/rover/robot.yaml`.
- `WheelBus`'s ports are `ekf_nav::WheelSpeeds` and `MotorCommand`. Both are registered as `JointState` with a TypeAdapter ([`types/wheel_speeds_ros.hpp`](../../../examples/ekf_nav/types/wheel_speeds_ros.hpp), [`types/motor_command_ros.hpp`](../../../examples/ekf_nav/types/motor_command_ros.hpp)), so they bind to the rover's `joints` and `wheels`. `SpeedPid` and `WheelMotors` run as they are, and the world's rover drives. Each adapter was first written by `fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState` (the editor's **Write a TypeAdapter…** on the refused binding does the same), then filled in:
  - The joints are `fl, fr, rl, rr`, the rover's. A TypeAdapter cannot read the graph's parameters, so they are constants in the adapter.
  - Left goes to `fl` and `rl`, right to `fr` and `rr`. Read back, each side is the mean of its two wheels.
  - A brake is velocity 0 on all four.
  - A `JointState` that lacks one of the joints throws. It is not delivered, and is counted as `malformed`.
- With the robot's `path`, `fw check` checks the bindings, the hardware and its units without a world, for both targets.

## Running

Start the world as fw_sim's guide says, with `ROS_DOMAIN_ID=77` on both sides:

```bash
fw sim world graphs/nav_live.graph.yaml          # the world, /clock, and whether it publishes each topic the graph binds
fw launch graphs/nav_live.graph.yaml --target sim
```

In the editor, switch to **Sim**: the world node lists the sensors the world has built, and **Run** runs the sim target.
