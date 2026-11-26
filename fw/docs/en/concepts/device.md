[fw documentation](../README.md) › Concepts

# Effector

An effector is a block that moves something physical: a motor, an arm, a gimbal. It has inputs only, and its handlers run on the box's workers like an algorithm's. Unlike an algorithm with inputs only, the framework guarantees these things, so no block has to remember them:

- there is always a **safe stop** (`SAFE_STOP`), called at every point where commands stop
- it **stops by itself** when commands pause for too long (`WATCHDOG`)
- it can have an **emergency stop** input (`ON_EMERGENCY`), which latches
- it **does not drive during a replay or a job**, unless the graph says so
- the editor, the manifest and `fw check` show which blocks move hardware

## Registration

An effector is always a class; its file goes in `effectors/`:

**`effectors/wheels/wheels.cpp`**

```cpp
#include <chrono>

#include <geometry_msgs/msg/twist.hpp>
#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/wheel_params.hpp"
#include "types/serial_bus.hpp"

namespace {
class Wheels {
  public:
    void on_cmd(const geometry_msgs::msg::Twist& cmd, const WheelParams& p, fw::Write<SerialBus> bus) {
        bus->send_speed(std::min(cmd.linear.x, p.max_speed), cmd.angular.z);
    }
    bool on_estop(const std_msgs::msg::Bool& e, const WheelParams&, fw::Write<SerialBus>) { return e.data; }
    void safe_stop(fw::StopReason why, fw::Optional<const WheelParams&>, fw::Write<SerialBus> bus) {
        bus->send_speed(0, 0);
        if (why == fw::StopReason::emergency) bus->brake();
    }
};
}  // namespace

FW_REGISTER_EFFECTOR_CLASS(Wheels,
    INPUTS(("params", WheelParams, latest)),
    RESOURCES(("bus", SerialBus, write)),
    ON(("cmd", geometry_msgs::msg::Twist, trigger), &Wheels::on_cmd, USES("params", "bus")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &Wheels::on_estop, USES("params", "bus")),
    SAFE_STOP(&Wheels::safe_stop, USES("params", "bus")),
    WATCHDOG("cmd", std::chrono::milliseconds(200)));
```

- Each command input is declared with `ON` and has its own handler; with a single command, `INPUTS` and `operator()` also work
- Parameters work as for an algorithm: a latest input of a FW_PARAMS type, taken with `USES`, hot-reloaded ([Parameters](params.md))
- When the driver or sampler that reads the feedback shares the serial / CAN link with the effector, make the link a [shared resource](resources.md) that both `USES`
- Not accepted: `OUTPUTS`, `PERIOD` / `ON_PERIOD`, `ON_SYNC`, `ON_EOS`, `CALLS`, `SERVES`, `FW_REENTRANT`. Like a missing `SAFE_STOP`, each is a compile error

`fw scaffold wheels --kind effector --input cmd=geometry_msgs/msg/Twist --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms --resource bus=demo/SerialBus:write` writes the skeleton above; so does the editor's `New block…` with effector ([Development tools](../reference/tools.md)).

## SAFE_STOP

The `SAFE_STOP` function is `void fn([fw::Context&,] fw::StopReason why, <the parameters of its USES>)`. The framework calls it at these points, once each time the effector goes from driving to stopped:

| `why` | When | Then |
|---|---|---|
| `deactivate` | The box stops: after the data it had is processed, before `ON_DEACTIVATE`; also when it never got a command | It stops as usual |
| `error` | After a command handler threw; before `on_error: restart` rebuilds the instance | The next command is handled as usual |
| `watchdog` | A `WATCHDOG` port had no command for its time | Health degraded; the next command recovers it and is handled |
| `emergency` | The `ON_EMERGENCY` function returned `true` | Health error, **latched**: commands are not given to the handlers until the next activate |
| `eos` | Every input ended (in place of `ON_EOS`) | The block ends |

- It may come before the first data, so the latest inputs it `USES` are `fw::Optional`
- It never runs at the same time as a command handler, so no lock is needed
- A pending `SAFE_STOP` goes before all other work of the block, and emergency data goes before commands. A handler already running is not interrupted
- A `SAFE_STOP` that throws puts health in error, saying the hardware may not have stopped
- If the process crashes, the framework cannot call it: the hardware still needs a timeout of its own (a motor driver's watchdog)

## Watchdog

`WATCHDOG("cmd", 200ms)`: counting from the first command after activate, no new command for that long calls `SAFE_STOP(watchdog)`. It uses the ROS clock (as [input_timeout](health.md#input_timeout) does). The graph can change the time or put it on another command port; `0` turns it off:

```yaml
wheels: { effector: Wheels, watchdog: { cmd: 100ms } }
```

## Replay and job

When the graph has an mcap driver (in any box), or is `mode: job`, effectors do not drive: commands and emergency stops are not given to the handlers (commands count as `suppressed` in the statistics), and `SAFE_STOP` is not called. `fw check` says so in a note. To drive the hardware during a replay, write `actuate: true` in the graph.

`use_sim_time` does not decide it: in Gazebo, the simulated hardware is what is driven.

## Statistics

The details panel and the statistics' `effectors`: `drives`, `latched`, `safe_stops` (by reason), `suppressed`, `watchdog_trips`; the health source is `actuator` ([Health and error handling](health.md)).

To run feedback, control and effectors one after the other at a fixed rate every period, see [Control loops](control-loop.md).
