[fw documentation](../README.md) › [Example](README.md) › B3. The wheel-speed loop and the emergency stop

# B3. The wheel-speed loop and the emergency stop

After this chapter a velocity command on `/cmd_vel` moves the robot: the command becomes the two wheels' target speeds, and every 2 ms the loop reads the encoders, estimates the speeds, computes the torques with a PID and writes them to the motors, in that order. When the commands stop, `/estop` arrives, or the control loop stalls, the motors' torque goes to zero.

This chapter uses these things for the first time:

- **Actuators**: algorithms that write a device, here `WheelPid`. The framework guarantees it a safe stop (`SAFE_STOP`) and gives it a watchdog and an emergency-stop input
- **group**: a few blocks run in order, every period, on a thread of their own, with their jitter measured
- **ROS boundary inputs**: blocks that bring ROS topics into the graph
- **lockstep**: the world and the graph take turns, so the same scene gives the same result every time
- **Adjusting parameters while running**

## B3.1 Estimating the speed

An encoder only gives angles, in whole counts: at a 2 ms period and 4096 counts, the difference of two readings turned into a speed moves in steps of 0.77 rad/s. `SpeedEstimator` takes the difference and smooths it with a first-order low-pass filter.

```bash
fw scaffold EstimatorParams --kind params --field cutoff:double=25
fw scaffold SpeedEstimator --kind algorithm --class --input angles=diffbot_fw/WheelAngles:trigger \
    --input params=diffbot_fw::EstimatorParams:latest --output speeds=diffbot_fw/WheelSpeeds
```

**`config/estimator.yaml`**

```yaml
cutoff: 25.0   # Hz
```

**`algorithms/SpeedEstimator/SpeedEstimator.cpp`**

```cpp
// SpeedEstimator: the wheels' speeds from their encoders. An encoder gives angles in whole counts, so the difference
// of two readings jumps by a count's worth (2*pi/cpr / period: 0.77 rad/s at 4096 counts and 500 Hz); a first-order
// low-pass filter with its corner at `cutoff` smooths it, at the cost of some lag. In the group wheel_loop it runs right
// after motors reads, in the same cycle.
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"
#include "params/estimator_params.hpp"
#include "types/wheels.hpp"

namespace {
// The angle a wheel turned between two readings. The encoders' angle may wrap (the world's joint_state gives it within
// [-2*pi, 2*pi)): a jump of a whole number of turns is a wrap, not motion. Exact while a wheel turns less than half a
// turn a cycle (1570 rad/s at 500 Hz).
double turned(double now, double before) { return std::remainder(now - before, 2 * M_PI); }

class SpeedEstimator {
  public:
    void operator()(const fw::Msg<diffbot_fw::WheelAngles>& angles, const diffbot_fw::EstimatorParams& p,
                    fw::Optional<fw::Msg<diffbot_fw::WheelSpeeds>>& speeds) {
        const std::int64_t now = angles.stamp().ns;
        if (have_ && now > last_ns_) {
            const double dt = (now - last_ns_) * 1e-9;
            const double a = 1.0 - std::exp(-2 * M_PI * p.cutoff * dt);  // the filter's step, for this dt
            speed_.left += a * (turned(angles->left, last_.left) / dt - speed_.left);
            speed_.right += a * (turned(angles->right, last_.right) / dt - speed_.right);
            speeds = fw::make_msg(speed_, angles.stamp());
        }
        if (!have_ || now > last_ns_) last_ = *angles, last_ns_ = now, have_ = true;
    }

    void on_activate() { have_ = false, speed_ = {}; }  // every start, and a world that starts over

  private:
    bool have_ = false;
    diffbot_fw::WheelAngles last_;
    std::int64_t last_ns_ = 0;
    diffbot_fw::WheelSpeeds speed_;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(SpeedEstimator,
    INPUTS(("angles", diffbot_fw::WheelAngles, trigger), ("params", diffbot_fw::EstimatorParams, latest)),
    OUTPUTS(("speeds", diffbot_fw::WheelSpeeds)), ON_ACTIVATE(&SpeedEstimator::on_activate));
```

- `fw::Msg<T>` carries the data's timestamp. The speed is computed from the angles' time difference and sent with the angles' timestamp: it is the speed *at that moment*, not at the moment it was computed.
- The output is an `fw::Optional`: the first angle has no previous one to subtract, so nothing is sent.
- `turned` takes a jump of a whole turn for no motion: the world's `joint_state` gives a wheel's angle within [-2π, 2π), so it wraps; `std::remainder` keeps the difference within half a turn, exact while a wheel turns less than half a turn a cycle.
- `ON_ACTIVATE` clears the state: it is called at every start and whenever the world starts over ([When the world starts over](../concepts/sim.md#when-the-world-starts-over)), so an angle from before a reset is never subtracted from one after it.

## B3.2 The speed controller: the actuator WheelPid

Every period `WheelPid` takes the measured speeds, runs a PI controller for each wheel (with a D term on the measurement and a feed-forward against Coulomb friction), and sends the torques. It writes a device, so it is an **actuator**.

```bash
fw scaffold PidParams --kind params --field kp:double=0.25 --field ki:double=2.5 --field kd:double=0 \
    --field friction:double=0.05 --field setpoint_timeout:double=0.3
fw scaffold WheelPid --kind algorithm --input speeds=diffbot_fw/WheelSpeeds:trigger \
    --input setpoint=diffbot_fw/WheelSpeeds:latest --input hw=diffbot_fw::DriveHardware:latest \
    --input gains=diffbot_fw::PidParams:latest --output torque=diffbot_fw/WheelTorques:device \
    --emergency estop=fw/Bool --watchdog speeds=50ms
```

In the UI it is **New block…**, kind `algorithm`: the torque is added with **Add an output to a device**, after which the menu offers **Add an emergency input**; after Done, it asks how each input is used (`speeds` is `trigger`, the others `latest`) and how long without `speeds` before it stops (`50ms`).

**`config/wheel_pid.yaml`**

```yaml
# The wheels' speed controller. Tune it while it runs: fw params set 'config://wheel_pid.yaml#/kp' 0.3
kp: 0.25
ki: 2.5
kd: 0.0
friction: 0.05
setpoint_timeout: 0.3
```

**`algorithms/WheelPid/WheelPid.cpp`**

```cpp
// WheelPid: the wheels' speed controller, and the actuator that writes the motors. Each cycle of the group wheel_loop
// it takes the measured speeds (SpeedEstimator) and the setpoint (kinematics, a latest input: it comes from outside
// the group), and sends each motor a torque: a PI controller on the speed error, a D term on the measured speed, and a
// feed-forward against Coulomb friction, limited to the motors' torque.
//
// - Anti-windup: the integral stops growing while the torque is at its limit in the same direction, and is itself
//   kept within the torque limit.
// - A setpoint older than setpoint_timeout counts as standing still: when its source stops (the controller crashed, the
//   link to it is cut), the wheels are braked to rest rather than left at the last speed.
// - SAFE_STOP sends zero torque: when the box stops, /estop says so (latched until the next activate), a handler
//   throws, or the loop's speeds stop coming for the watchdog's time.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"
#include "fw/ros/msgs/std.hpp"
#include "params/drive_hardware.hpp"
#include "params/pid_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelPid {
  public:
    void on_speeds(const fw::Msg<diffbot_fw::WheelSpeeds>& speeds,
                   fw::Optional<fw::Msg<diffbot_fw::WheelSpeeds>> setpoint, const diffbot_fw::DriveHardware& hw,
                   const diffbot_fw::PidParams& p, fw::Optional<diffbot_fw::WheelTorques>& torque) {
        const std::int64_t now = speeds.stamp().ns;
        const double dt = last_ns_ != 0 && now > last_ns_ ? (now - last_ns_) * 1e-9 : 0.0;
        last_ns_ = now;
        diffbot_fw::WheelSpeeds want;  // standing still, unless a fresh setpoint says otherwise
        if (setpoint && (now - setpoint->stamp().ns) * 1e-9 <= p.setpoint_timeout) want = **setpoint;
        torque = diffbot_fw::WheelTorques{left_.update(want.left, speeds->left, dt, hw, p),
                                          right_.update(want.right, speeds->right, dt, hw, p)};
    }

    bool on_estop(const fw::Bool& stop) { return stop.data; }

    void safe_stop(fw::StopReason, fw::Optional<diffbot_fw::WheelTorques>& torque) {
        torque = diffbot_fw::WheelTorques{};
        left_ = right_ = {};  // the next command starts from nothing
        last_ns_ = 0;
    }

  private:
    struct Loop {
        double integral = 0;  // N*m
        double last_speed = 0;
        bool have_last = false;

        double update(double want, double speed, double dt, const diffbot_fw::DriveHardware& hw,
                      const diffbot_fw::PidParams& p) {
            want = std::clamp(want, -hw.max_speed, hw.max_speed);
            const double err = want - speed;
            const double d = have_last && dt > 0 ? -p.kd * (speed - last_speed) / dt : 0.0;
            last_speed = speed, have_last = true;
            const double ff = want > 0 ? p.friction : want < 0 ? -p.friction : 0.0;
            const double u = p.kp * err + integral + d + ff;
            const bool saturated = (u >= hw.max_torque && err > 0) || (u <= -hw.max_torque && err < 0);
            if (!saturated) integral = std::clamp(integral + p.ki * err * dt, -hw.max_torque, hw.max_torque);
            return std::clamp(u, -hw.max_torque, hw.max_torque);
        }
    };
    Loop left_, right_;
    std::int64_t last_ns_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelPid,
    INPUTS(("setpoint", diffbot_fw::WheelSpeeds, latest), ("hw", diffbot_fw::DriveHardware, latest),
           ("gains", diffbot_fw::PidParams, latest)),
    OUTPUTS(("torque", diffbot_fw::WheelTorques)),
    ON(("speeds", diffbot_fw::WheelSpeeds, trigger), &WheelPid::on_speeds, USES("setpoint", "hw", "gains"),
       EMITS("torque")),
    ON_EMERGENCY(("estop", fw::Bool, trigger), &WheelPid::on_estop),
    SAFE_STOP(&WheelPid::safe_stop, EMITS("torque")),
    WATCHDOG("speeds", std::chrono::milliseconds(50)));
```

What changed from the skeleton:

- `setpoint` became `fw::Optional<fw::Msg<...>>`: it is empty until the first command, and a command arrives with its timestamp; one older than `setpoint_timeout` counts as standing still. When the command's source crashes or is cut off, the wheels brake to rest instead of keeping the last speed.
- The `USES` that `on_estop` and `safe_stop` do not need were removed.
- **`SAFE_STOP` is required.** The framework calls it when the box stops, a handler throws, `speeds` has not come for 50 ms (the watchdog), on an emergency stop, and at the end of the data; once per stop. The torque it sends is written to the device right away.
- An **`ON_EMERGENCY`** input is handled as soon as it arrives, not queued behind other data; returning `true` stops, latched until the next activate, and no later `speeds` is handled.

The limits, the anti-windup and the stop are written in the actuator, not in the device: with another motor controller (or the world), only the device changes, and this logic still runs. The full rules are in [Actuators](../concepts/device.md#actuators) and [SAFE_STOP](../concepts/device.md#safe_stop).

## B3.3 Kinematics and two ROS inputs

A velocity command is the body's forward speed `v` and turn rate `w`; `kinematics` turns it into the two wheels' target speeds. It is a function without state:

```bash
fw scaffold kinematics --kind algorithm --input cmd=fw/Twist:trigger \
    --input hw=diffbot_fw::DriveHardware:latest --output setpoint=diffbot_fw/WheelSpeeds
```

**`algorithms/kinematics/kinematics.cpp`**

```cpp
// kinematics: a velocity command (forward speed v in m/s, turn rate w in rad/s) to the two wheels' speed setpoints
// of a differential drive: left = (v - w*track/2) / r, right = (v + w*track/2) / r. When either would be faster
// than the motors' top speed, both are scaled down together, so the robot keeps its curve and only goes slower.
// The setpoint keeps the command's stamp: WheelPid takes an old one as standing still.
#include <algorithm>
#include <cmath>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "params/drive_hardware.hpp"
#include "types/wheels.hpp"

namespace {
void kinematics(const fw::Twist& cmd, const diffbot_fw::DriveHardware& hw, diffbot_fw::WheelSpeeds& setpoint) {
    const double v = cmd.linear.x, w = cmd.angular.z;
    double left = (v - w * hw.track / 2) / hw.wheel_radius;
    double right = (v + w * hw.track / 2) / hw.wheel_radius;
    const double fastest = std::max(std::abs(left), std::abs(right));
    if (fastest > hw.max_speed) left *= hw.max_speed / fastest, right *= hw.max_speed / fastest;
    setpoint = {left, right};
}
}  // namespace

FW_REGISTER_ALGORITHM(kinematics,
    INPUTS(("cmd", fw::Twist, trigger), ("hw", diffbot_fw::DriveHardware, latest)),
    OUTPUTS(("setpoint", diffbot_fw::WheelSpeeds)));
```

When a function-form algorithm does not use `fw::Msg`, its output takes the timestamp of the triggering input, so `setpoint` carries the command's time. `fw::Twist` is an fw type whose `.msg` form is `geometry_msgs/msg/Twist` (`fw/ros/msgs/geometry.hpp`).

The commands and the emergency stop come from ROS topics, which needs **ROS boundary** blocks. `New block…` has no such kind; write them by hand, in any subfolder of `algorithms/`:

**`algorithms/io/diffbot_ros.cpp`**

```cpp
// The ROS boundary: what comes in from ROS nodes outside the graph, and what goes out to them. Only ports and types:
// the topics and the service's name are the graph's (topics:, service:).
#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/std.hpp"

FW_REGISTER_ROS_INPUT(cmd_in, OUTPUTS(("cmd", fw::Twist)));             // teleop: /cmd_vel
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", fw::Bool)));           // /estop: true stops the motors (latched)
```

The file declares only ports and types; the topics' names are written on the graph. Press **Build**.

## B3.4 The group and the graph

Open `graphs/drive.graph.yaml`:

1. Drag `SpeedEstimator`, `WheelPid` and `kinematics` into `drive`, named `estimator`, `pid` and `kinematics`. Drag `cmd_in` and `estop_in` into `drive` too, named `cmd` and `estop`; when they are dropped, the UI asks for the topic: answer `/cmd_vel` and `/estop`.
2. Connect: `motors.encoders` → `estimator.angles`, `estimator.speeds` → `pid.speeds`, `pid.torque` → `motors.torque`, `cmd.cmd` → `kinematics.cmd`, `kinematics.setpoint` → `pid.setpoint`, `estop.stop` → `pid.estop`.
3. Parameters: `config://estimator.yaml` to `estimator.params`, `config://wheel_pid.yaml` to `pid.gains`; from the robot node's **hardware**, drag to `pid.hw` and `kinematics.hw` too.
4. Select `motors`, `estimator` and `pid` (drag a box around them with Shift held, or Ctrl-click each) and press **New group** on the toolbar. It asks five things in turn, and the grey text in each field is only an example: type each value. Name `wheel_loop`; period `2ms`; how late a cycle may start before a warning: leave it empty (10%); realtime priority `80` (this is `rt_priority`); the CPU to pin it to: leave it empty. The three blocks fold into one node, `wheel_loop`, with a dashed outline. Until step 5 it is red, with one error: `block 'motors' runs in group 'wheel_loop', at its period; its own period does not apply`.

   ![The group wheel_loop just after New group: red until motors' own period is removed](../../img/b3-new-group.png)

5. Double-click the `wheel_loop` node to open the group's own tab, click `motors` there, and press **Default** beside `period` in its details: this takes `period: 2ms` out. In a group, the group decides when a device is read.
6. Turn on the taps in each block's details, under **Startup taps (saved in graph file)**: tick **record** for `estimator.speeds`, `kinematics.setpoint` and `pid.torque`, and untick **publish** for `motors.encoders`. `motors`, `estimator` and `pid` are inside the group now: click them in the group's tab. Save in the graph's tab, `drive.graph.yaml`.

   ![The group's tab: estimator's details, its speeds ticked for record](../../img/b3-startup-taps.png)

Every period, `motors` reads the encoders first, `estimator` estimates next, and `pid` sends the torque last; the torque is written into `motors` at once. All of it runs in order on `wheel_loop`'s own thread, not on the box's workers. `kinematics.setpoint` comes from outside the group, so `pid.setpoint` must be `latest`: a group's members may only be triggered by data from inside the group, and data from outside is read as the latest value. `pid.estop` is an emergency input and the exception: it may come from outside the group, and it is handled as soon as it arrives.

**lockstep.** Under **Sim**, choose `lockstep` for the robot node's **mode**. The world and the graph take turns: the world advances to its next step only after every box has handled this one, so the same scene gives the same result every time. `fw check` then gives a note: `drive` has two workers, so a block reading a `latest` input (`kinematics` reads `hw`) may see it before or after it is written. Add `workers: 1` to `drive`.

The graph file:

**`graphs/drive.graph.yaml`**

```yaml
# The drive: a velocity command (/cmd_vel) to the two motors, through the wheel loop.
#   fw launch graphs/drive.graph.yaml                 the real target: the bench's motor model (devices/Motors)
#   fw launch graphs/drive.graph.yaml --target sim    the robot's motors and encoders in the world
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
sim: { mode: lockstep }
boxes:
  drive:
    workers: 1   # the wheel loop has its own thread; one worker keeps a lockstep run repeatable
    tap_record: true
    blocks:
      truth:      { sim: { pose: truth/base_link }, targets: [sim] }
      motors:     { device: Motors, sim: { encoders: encoders, torque: motors } }
      estimator:  { algorithm: SpeedEstimator }
      pid:        { algorithm: WheelPid }
      kinematics: { algorithm: kinematics }
      cmd:        { ros: cmd_in, topics: { cmd: /cmd_vel } }
      estop:      { ros: estop_in, topics: { stop: /estop } }
edges:
  - config://bench.yaml      -> motors.params
  - config://estimator.yaml  -> estimator.params
  - config://wheel_pid.yaml  -> pid.gains
  - robot://diffbot/hardware -> [motors.hw, pid.hw, kinematics.hw]
  # the wheel loop: read the encoders, estimate the speeds, control, write the motors
  - motors.encoders    -> estimator.angles
  - estimator.speeds   -> pid.speeds
  - pid.torque         -> motors.torque
  # its setpoint, from outside the loop
  - cmd.cmd            -> kinematics.cmd
  - kinematics.setpoint -> pid.setpoint
  - estop.stop         -> pid.estop
groups:
  wheel_loop: { period: 2ms, blocks: [motors, estimator, pid], rt_priority: 80 }
taps:
  - { output: truth.pose, publish: true }
  - { output: estimator.speeds, record: true }
  - { output: kinematics.setpoint, record: true }
  - { output: pid.torque, record: true }
```

The rules for groups are in [Control loops: groups](../concepts/control-loop.md); lockstep is in [Simulation](../concepts/sim.md#lockstep).

## B3.5 Running

**Run · real** (the bench's motor model), and in another terminal send a 0.4 m/s command for 2 seconds:

```bash
ros2 topic pub -t 20 -r 10 /cmd_vel geometry_msgs/msg/Twist "{linear: {x: 0.4}}"
```

- Click the `wheel_loop` node: the details panel shows the cycle count (about 500 per second), missed cycles, start latency, run time, and the longest gap between two cycle starts. On a busy machine (a build at the same time, running in a VM), a start latency over 10% of the period produces the warning `group 'wheel_loop': a cycle started … late`.

  ![wheel_loop's details while it runs: cycles, periods missed, late start, cycle time, longest gap](../../img/b3-group-details.png)

- 0.3 s after the commands stop (`setpoint_timeout`), `pid` takes the target as 0 and the wheels brake.
- After stopping, the newest folder under `out/runs/` has `drive-*.mcap`: open it in fw viewer and plot `estimator.speeds` and `kinematics.setpoint` together to see the speed follow the target ([Recording, playback and replay](../concepts/recording.md)).

**Emergency stop.** While it runs, send:

```bash
ros2 topic pub --once /estop std_msgs/msg/Bool "{data: true}"
```

`pid` goes to error with the message `emergency stop on 'estop': commands are not handled until the box is activated again`; the details panel's `safe stops` gains `emergency 1`, later `speeds` count as `not handled`, and the torque stays 0. Press **Stop**, then **Run**, to release the latch.

![pid's details after /estop: the error, latched, safe stops: emergency 1, not handled climbing](../../img/b3-estop.png)

**In the world.** With the test world up, switch to **Sim**, press **Run · sim**, and send the same command. This time the wheels drive the body:

```bash
ros2 topic echo --once /fw/tap/drive/truth/pose --field twist.twist.linear
```

`x` is about 0.4. In lockstep the graph sets the world's time, so `/clock` can be slower than real time.

**Tuning the gains.** While it runs, edit `config/wheel_pid.yaml` and save: the new values take effect at once. To try a value without writing it to the file yet:

```bash
fw params set 'config://wheel_pid.yaml#/kp' 0.4
```

The toolbar shows `● 1 unsaved params`; press it, then **Commit** to write the value to the file or **Discard** to go back to the file's value ([Adjusting parameters while running](../concepts/params.md#adjusting-parameters-while-running)).

## Check

- `fw check graphs/drive.graph.yaml` and `--target sim` both print `ok (1 box(es), 7 block(s))`.
- With a 0.4 m/s command, `estimator.speeds` reaches 8 rad/s (0.4 / 0.05) within about 0.1 s, with less than 20% overshoot.
- After `/estop`, `pid.torque` is 0, and no non-zero torque is sent after it.

The example project's `tests/check_wheel_loop.py` checks these three in the test world: the rise time, overshoot and steady-state error, the torque after an emergency stop, and B5's reaching a goal.

## Further reading

- [Devices and actuators](../concepts/device.md): SAFE_STOP, watchdog, emergency stop
- [Control loops: groups](../concepts/control-loop.md): period, jitter and overruns, `rt_priority`
- [Boxes and the ROS boundary](../concepts/boxes-ros.md#ros-topics): ROS topics
- [Parameters](../concepts/params.md): hot reload and adjusting while running

---

Previous: [B2. Motors and encoders](b2-motors.md)　Next: [B4. Odometry and ROS](b4-odom-ros.md)
