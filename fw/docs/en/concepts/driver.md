[fw documentation](../README.md) › Concepts

# Driver

A driver is a block that produces data actively; every sensor is implemented as a driver. The framework creates one thread per driver and calls its function, which has exactly one signature:

```cpp
void name(fw::DriverContext& ctx);
```

## A first driver

The wheel odometer of `ekf_nav` sends 50 odometry messages per second:

**`drivers/wheel_fake/wheel_fake.cpp`**

```cpp
#include <chrono>

#include <nav_msgs/msg/odometry.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
void wheel_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(2);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        nav_msgs::msg::Odometry o;
        o.header.frame_id = "odom";
        o.child_frame_id = "base_link";
        o.twist.twist.linear.x = tr.v * (1 + n(rng));
        o.twist.twist.angular.z = tr.w + n(rng);
        ctx.emit("odom", std::move(o), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(wheel_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200))));
```

The first argument of `FW_REGISTER_DRIVER` is the function name, which is also the block's registered name. A driver has only output ports; `PARAMS(T)` adds a parameter port named `params` ([Parameters](params.md)). Each port is described by one pair of parentheses, wrapped in an outer `OUTPUTS(...)`; neither pair may be omitted.

A graph refers to it with the `driver:` key and connects a parameter file to its `params` port:

```yaml
boxes:
  sense:
    blocks:
      wheel: { driver: wheel_fake }
edges:
  - config://sensors/wheel.yaml -> wheel.params
```

## DriverContext

A driver interacts with the framework through `fw::DriverContext`:

| Member | Purpose |
|---|---|
| `ctx.ok()` | Whether to keep running. `false` means the box is stopping and the loop must end |
| `ctx.sleep_for(d)` | Waits for a duration and returns early when asked to stop; returns the same as `ok()` |
| `ctx.sleep_period(period)` | For fixed-rate loops: waits until the time the previous wake-up was due plus one period (the first period counts from now), so the work of each iteration and late wake-ups do not add up over periods. When it falls more than one period behind, it restarts from now and does not catch up. On stopping it behaves and returns like `sleep_for` |
| `ctx.emit("port", value, timestamp)` | Sends one value. The timestamp is required |
| `ctx.emit("port", Msg<T>)` | Sends an existing message |
| `ctx.eos()` | Declares that all data has been sent; no `emit` may follow |
| `ctx.params<T>()` | The current parameters, as a `Msg<T>` |

Waiting must use `ctx.sleep_period` or `ctx.sleep_for`, never `std::this_thread::sleep_for`; otherwise a stopping box must wait for that sleep to finish. Likewise, set a timeout (about 100 ms) on a vendor SDK's read calls: a driver blocked indefinitely in a read cannot observe `ctx.ok()` change, and the whole box cannot stop.

Use the sensor's hardware time for timestamps whenever possible. Without hardware time, take the system time from `fw::SystemClock`, as in the example above.

## Data that must not be lost

An input port's queue has a default depth of 1; when processing falls behind, only the newest value is kept ([Queues](algorithm-function.md#queues)). That suits data such as images and point clouds, where only the newest value matters, but not data such as IMU or wheel speed that must be integrated sample by sample. For the latter, declare `STREAM(n)` on the output port:

```cpp
OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200)))
```

An input port connected to this output that does not specify its own queue depth uses depth `n`. If the downstream port explicitly specifies a smaller depth, `fw check` warns. Across boxes, a `STREAM` connection uses reliable QoS.

## End of data

A live sensor does not end: its loop runs until `ctx.sleep_period`, `ctx.sleep_for` or `ctx.ok()` returns `false`, and then returns.

A driver that reads a file or dataset does end. It must call `ctx.eos()` before returning, so that downstream blocks learn that the data has ended and call their `ON_EOS` in turn:

```cpp
void counter(fw::DriverContext& ctx) {
    for (int k = 1; k <= 5; ++k) {
        if (!ctx.sleep_period(std::chrono::milliseconds(50))) return;  // asked to stop
        ctx.emit("n", k, fw::Time{k * 1000000000LL});
    }
    ctx.eos();  // no more data
}
FW_REGISTER_DRIVER(counter, OUTPUTS(("n", int)));
```

How a driver ends, and the result:

| How it ends | Result |
|---|---|
| Returns after calling `ctx.eos()` | Normal end; downstream blocks receive the end signal |
| Returns after `ctx.sleep_period`, `ctx.sleep_for` or `ctx.ok()` is `false` | Normal (asked to stop) |
| Returns without calling `ctx.eos()` while the box is still running | Error; exit code 4 in job mode |
| Throws an exception | Error, handled according to `on_error` |

When the graph file sets `mode: job`, the process exits by itself once all blocks' data has ended ([Offline evaluation and job mode](recording.md#offline-evaluation-and-job-mode)); the default `mode: service` keeps running until it is stopped.
