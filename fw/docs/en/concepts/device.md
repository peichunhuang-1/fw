[fw documentation](../README.md) › Concepts

# Devices and actuators

A **device** is a block that stands for one hardware connection: a serial / CAN bus, a motor driver, an IMU. It is the only code that calls the hardware: it opens and closes the connection, writes the commands it is sent, and reads back the feedback. An **actuator** is a block that writes a device: an ordinary algorithm that holds the logic of the commands (limits, kinematics) and also declares `SAFE_STOP`, which decides what the device is sent when commands stop.

Splitting the two makes the moment a value enters or leaves the hardware a typed value of its own:

- The logic of the commands and of stopping is in the actuator, and still runs when the device is swapped (another model of driver, a simulator)
- What the device is sent is an ordinary output, which taps and recordings see; during a replay the device is not opened, and those values are still recorded
- The framework guarantees these things, so no block has to remember them:
  - an actuator always has a **safe stop** (`SAFE_STOP`), called at every point where commands stop; the stop values it sends are written to the device at once
  - it **stops by itself** when commands pause for too long (`WATCHDOG`)
  - it can have an **emergency stop** input (`ON_EMERGENCY`), which latches
  - devices are **not opened during a replay or a job**, unless the graph says so
  - only actuators write devices, and `fw check` and the editor show which blocks move hardware

## Devices

A device is always a class; its file goes in `devices/`:

**`devices/wheel_bus/wheel_bus.cpp`**

```cpp
#include "fw/fw.hpp"
#include "libs/motor_driver/motor_driver.hpp"
#include "params/bus_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelBus {
  public:
    void open(const BusParams& p) { drv_.open(p.port, p.baud); }  // throws on failure: the box fails to start
    void close() { drv_.close(); }
    void read(fw::ReadContext& ctx) { ctx.emit("speeds", drv_.read_speeds(), ctx.now()); }
    void write(const MotorCommand& c) {
        if (c.brake) drv_.brake();
        else drv_.set_speeds(c.left, c.right);
    }

  private:
    motor::Driver drv_;
};
}  // namespace

FW_REGISTER_DEVICE(WheelBus,
    INPUTS(("params", BusParams, latest)),
    OUTPUTS(("speeds", WheelSpeeds)),
    ON_READ(&WheelBus::read),
    ON(("cmd", MotorCommand, trigger), &WheelBus::write),
    ON_CONFIGURE(&WheelBus::open, USES("params")),
    ON_CLEANUP(&WheelBus::close),
    PERIOD(std::chrono::milliseconds(10)));
```

- **Reads**: its `OUTPUTS` are what it reads, sent with `ctx.emit` by the `ON_READ` function `void fn(fw::ReadContext& ctx, <the parameters of its USES>)`, at most one value per output each time. In a group it is called once a cycle ([Control loops](control-loop.md)); outside one the framework gives it a thread of its own and calls it every `period` (the graph's `period:`, else the registered `PERIOD`; neither is a load error). It returns soon: it reads once when called and runs no loop of its own
- **Writes**: each `ON((port, T, trigger), fn)` is one channel it writes. A value sent to it is written **at once**, on the sender's thread, without a queue ([Writes and reads](#writes-and-reads))
- **Open and close**: `ON_CONFIGURE` opens the connection and may `USES` its parameters (connected to `config://`); `ON_CLEANUP` closes it. `ON_ACTIVATE` / `ON_DEACTIVATE` may be used too
- Its `INPUTS` are latest only (its parameters). A device may only read, only write, or both
- `ReadContext`: `now()` is the ROS time this read was due; when its data is finite (a simulation, a file) it calls `eos()`: what it sent this time is sent, and it is not read again; for `report()` and `exceptions()` see [health](health.md)
- None of its calls (reads, writes, lifecycle) overlap, so it needs no lock
- Not accepted: `SAFE_STOP`, `WATCHDOG` and `ON_EMERGENCY` (they belong to the actuator that writes it), `RESOURCES`, `ON_PERIOD`, `ON_SYNC`, `ON_EOS`, `CALLS`, `SERVES`, `OPTIONS`; `ON` takes no `EMITS`. Each is a compile error

Sources that are event-driven and whose reads block, such as cameras, do not suit a device: a device's read must return soon, because it shares its time with the writes. Write those as a [driver](driver.md).

## Actuators

An actuator is an algorithm class with `SAFE_STOP`:

**`algorithms/wheel_motors/wheel_motors.cpp`**

```cpp
#include <algorithm>
#include <chrono>

#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/wheel_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelMotors {
  public:
    void on_cmd(const WheelSpeeds& cmd, const WheelParams& p, fw::Optional<MotorCommand>& out) {
        out = MotorCommand{std::clamp(cmd.left, -p.max_speed, p.max_speed),
                           std::clamp(cmd.right, -p.max_speed, p.max_speed), false};
    }
    bool on_estop(const std_msgs::msg::Bool& e) { return e.data; }
    void safe_stop(fw::StopReason why, fw::Optional<MotorCommand>& out) {
        out = MotorCommand{0, 0, why == fw::StopReason::emergency};  // an emergency also brakes
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("params", WheelParams, latest)),
    OUTPUTS(("out", MotorCommand)),
    ON(("cmd", WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("params"), EMITS("out")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &WheelMotors::on_estop),
    SAFE_STOP(&WheelMotors::safe_stop, EMITS("out")),
    WATCHDOG("cmd", std::chrono::milliseconds(200)));
```

```yaml
blocks:
  wheels: { device: WheelBus }
  motors: { algorithm: WheelMotors }
edges:
  - config://bus.yaml    -> wheels.params
  - config://wheels.yaml -> motors.params
  - motors.out           -> wheels.cmd
```

- `SAFE_STOP` declares the outputs it sends with `EMITS`, as a command handler does. What it sends is written to the device at once, also while the box stops (data flows no longer then, except to devices)
- With a single command, `INPUTS` and `operator()` also work; `SAFE_STOP` and `WATCHDOG` do not count as handlers
- `ON_EMERGENCY` and `WATCHDOG` need `SAFE_STOP`; with `SAFE_STOP` there is no `ON_EOS` (`SAFE_STOP(eos)` takes its place); `ON_EMERGENCY` takes no `EMITS`: when it returns `true`, `SAFE_STOP(emergency)` sends the stop values. Each is a compile error
- Otherwise it is an ordinary algorithm: it may have other outputs, resources, `ON_PERIOD`, `CALLS`

Whether a block writes a device is the graph's to say, so these rules are checked at load time and by `fw check`:

- A block connected directly to a device's write channel must have `SAFE_STOP`, and its `SAFE_STOP` must EMITS that output. No block without `SAFE_STOP` (such as `fw/Gate`) may stand in between
- A block that writes a device is in the device's box

`fw scaffold wheel_bus --kind device --input params=demo/BusParams:latest --input cmd=demo/MotorCommand --output speeds=demo/WheelSpeeds --period 10ms` and `fw scaffold wheel_motors --kind algorithm --input cmd=demo/WheelSpeeds --output out=demo/MotorCommand:device --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms` write the two skeletons above ([Development tools](../reference/tools.md)).

## SAFE_STOP

The `SAFE_STOP` function is `void fn([fw::Context&,] fw::StopReason why, <the parameters of its USES>, <the outputs of its EMITS>)`. The framework calls it at these points, once each time the actuator goes from driving to stopped:

| `why` | When | Then |
|---|---|---|
| `deactivate` | The box stops: after the data it had is processed, before `ON_DEACTIVATE`; also when it never got a command | It stops as usual |
| `error` | After a command handler threw; after a write to its device failed; before `on_error: restart` rebuilds the instance | The next command is handled as usual |
| `watchdog` | A `WATCHDOG` port had no command for its time | Health degraded; the next command recovers it and is handled |
| `emergency` | The `ON_EMERGENCY` function returned `true` | Health error, **latched**: commands are not given to the handlers until the next activate |
| `eos` | Every input ended (in place of `ON_EOS`) | The block ends |

- It may come before the first data, so the latest inputs it `USES` are `fw::Optional`
- Its stop values are stamped with the current ROS time, but never before the last command it handled since activate: in a simulation the ROS clock can be a step behind the data, and what the actuator sends does not go back in time
- It never runs at the same time as a command handler, so no lock is needed
- A pending `SAFE_STOP` goes before all other work of the block, and emergency data goes before commands. A handler already running is not interrupted
- A `SAFE_STOP` that throws, or whose stop values cannot be written to the device, puts health in error, saying the hardware may not have stopped
- If the process crashes, the framework cannot call it: the hardware still needs a timeout of its own (a motor driver's watchdog)

## Watchdog

`WATCHDOG("cmd", 200ms)`: counting from the first command after activate, no new command for that long calls `SAFE_STOP(watchdog)`. It uses the ROS clock (as [input_timeout](health.md#input_timeout) does), so a paused simulated clock does not trip it. The framework's timer usually finds the gap; when it could not look in time (the whole process or VM was paused, and a new command came first on resuming), that command finds it: `SAFE_STOP(watchdog)` and its stop value first, then the command, as if the timer had found it. The graph can change the time or put it on another command port; `0` turns it off:

```yaml
motors: { algorithm: WheelMotors, watchdog: { cmd: 100ms } }
```

Choosing the time: a watchdog stops the motors when the commands' source stops or is cut off, so make it several times the command period (say, at least 5 times the group's period), and longer than the scheduling pauses this machine can have. For an actuator in a group, compare it with the **longest gap** in the group's details panel: when that exceeds the watchdog's time, the watchdog trips. On a busy machine with normal scheduling (a VM included), an occasional trip is expected, and the next command recovers it; to avoid it, give the group an `rt_priority`, or allow more time ([Jitter and overruns](control-loop.md#jitter-and-overruns)).

## Writes and reads

- A value sent to a device's write channel is **written at once, on the sender's thread**: when the actuator's handler returns and its outputs are sent, the device's function is called, and the sender goes on once it is done. In a group the write therefore happens within the same cycle, in a fixed order
- A device's reads, writes and lifecycle callbacks never overlap. While the device is busy (say, another thread is sending an emergency stop's value), the writer waits for it
- A write that throws: counted in the device's `write_errors`, and the actuator that wrote it runs `SAFE_STOP(error)`. When the actuator had stopped already (the stop value itself could not be written), its health is error, saying the hardware may not have stopped
- A read that throws: handled by the device's `on_error`; in a group, the rest of the cycle does not run and the group's actuators run `SAFE_STOP(error)`

## Replay and job

When the graph has an mcap driver (in any box), or is `mode: job`, devices are **not opened**: none of their lifecycle callbacks, reads or writes is called, and what is sent to them counts as `suppressed` in the statistics. Actuators run as usual, so what they send is still in taps and recordings. A device that reads ends at activate (there is nothing to read), so a job can end. `fw check` says so in a note. To move the hardware during a replay, write `actuate: true` on the device:

```yaml
wheels: { device: WheelBus, actuate: true }
```

`use_sim_time` does not decide it: in a simulator, the simulated hardware is what is driven.

## Statistics

The details panel and the statistics' `actuators`: `latched`, `safe_stops` (by reason), `latched_commands` (commands not given to the handlers while latched), `watchdog_trips`; the health source is `actuator` ([Health and error handling](health.md)). `devices`: `drives` (whether it is opened), `writes`, `write_errors`, `reads`, `read_errors`, `suppressed`.

To read feedback, compute and actuate one after the other at a fixed rate every period, see [Control loops](control-loop.md).
