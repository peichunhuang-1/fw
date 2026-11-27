[fw documentation](../README.md) › [Example](README.md) › 12. In a simulated world

# 12. In a simulated world

The same `nav_live.graph.yaml`, its logic unchanged, on the rover of a simulated world ([Simulation](../concepts/sim.md)). The graph has two targets, picked with **Real | Sim** beside Run on the canvas toolbar (or in the title bar) (Run says which: **Run · real** or **Run · sim**) or with `--target` on `fw launch`:

- **real**, on the robot. This example has no robot, so the fake sensors of the earlier steps (`imu_fake`, `wheel_fake`, `gps_fake`, `lidar_fake`) stand in for its hardware.
- **sim**, in the simulated world: Isaac Sim with fw_sim's rover. Each block bound with `sim:` is swapped for the rover's own sensor or actuator.

## Bringing the robot in, in the editor

None of this needs a world: what the robot has (sensors, actuators, hardware parameters) is in its `robot.yaml`, and the editor draws from that file.

1. **The robots root.** Every graph's canvas has the robot node; with no robot yet it says *no robot yet*. Its **robots root: …** is the host folder mounted at `/robots`. Click it, give the folder of your robot repositories (the same one fw_sim mounts), then Rebuild Container. On the command line: `fw robots root <host folder>`.
2. **Adding the robot.** Click **Add robot…** on the robot node and pick `rover`. The list has the robots root's robots, the running world's when one runs, and a `robot.yaml` from anywhere. The graph gets `robots: rover: { kind: rover, path: /robots/rover }`, and the node lists the rover's hardware. To use another robot later, the same button reads **Change robot…**. The robot keeps its name `rover` in the graph, so every `robot://rover/` line still holds.
3. **Hardware (under Real).** Drag from the robot node's **hardware** port to `speed.hw` and `motors.hw`. This writes `robot://rover/hardware -> [speed.hw, motors.hw]`. Only a `FW_HARDWARE` input takes it. A field named differently from the rover's (`max_speed` for the rover's `max_wheel`) is written in the block's text for now: `hardware: { max_speed: max_wheel }`.
4. **Binding sensors and actuators (under Sim).** Switch to **Sim**, and the robot node lists the rover's sensors and actuators. Drag from a block's output to a sensor (`imu.imu` → `imu`, `wheels.speeds` → `joints`), or from an actuator to a device's input (`wheels` → `wheels.cmd`), and the block's `sim:` is written. A line whose types do not fit is not drawn, and the reason shows by the pointer. With a block selected, its details can pick the binding too.
5. **A block only in the world.** For data only the world has (ground truth, say), drag a sensor of the robot node onto empty canvas, or use **New block… → from the world (sim only)**. It is a `targets: [sim]` block, absent under real.
6. **Several rovers in the world.** With the world running, the robot node's **instance** list picks the one this graph drives. It is written as `robots: rover: { …, instance: … }`.

The targets chip of `imu`, `wheel`, `gps` and `lidar` reads **real+sim**. These blocks are in both targets, so nothing downstream changes. Under sim each is replaced by the sensor it is bound to: `imu_fake` does not run, and `imu.imu` carries the rover's `imu`. With `targets: [real]` instead, the block and its lines would be gone under sim, and the EKF would get no IMU.

## What the graph adds

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # the rover's repository, under the robots root
...
      imu:   { driver: imu_fake, sim: { imu: imu } }
      wheel: { driver: wheel_fake, sim: { odom: odom } }
      gps:   { driver: gps_fake, sim: { fix: gps } }      # NavSatFix in degrees (WGS84) under both targets
      gps_local: { algorithm: GpsLocal }                  # a fix as the EKF reads one
      lidar: { driver: lidar_fake, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
...
  - robot://rover/hardware -> [speed.hw, motors.hw]
  - gps.fix -> gps_local.fix
  - gps_local.local -> ekf.gps
  - config://gps_local.yaml -> gps_local.params
```

The rover's repository must be under the robots root, as fw_sim's is: `fw robots root <the host folder of the robot repositories>`, then Rebuild Container, so that `/robots/rover/robot.yaml` is there.

- Under the sim target, a driver with `sim:` is swapped for a bridge, and its data comes from the world. The EKF, the mapping and the mission are unchanged. Each sensor is one block: its fake under real, the rover's under sim.
- `gps_fake` and the rover's `gps` both give a WGS84 fix by the same formula, so `gps` is bound like the other sensors, and the same `GpsLocal` turns either into the EKF's metres. `GpsLocal`'s origin is not configured anywhere: it is the mean of the first `fixes` fixes of status `min_status` or better (`config/gps_local.yaml`), found again whenever the box starts, and so after a reset in the new epoch. Each origin found that way is written to `state://gps_origin`, and until GPS gives one (or without GPS) `GpsLocal` uses the saved one (`gps_local.saved`). The EKF starts over then too, at that origin, heading as the first IMU message says (its `ON_ACTIVATE`; so do `SpeedPid`, `Keyframer` and `Battery`). So the EKF's frame starts where the rover was at its first fixes, give or take their noise: it is offset from the world's frame by the rover's start position.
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

In the editor, switch to **Sim**: the robot node lists the sensors the world has built, and **Run · sim** runs the sim target.
