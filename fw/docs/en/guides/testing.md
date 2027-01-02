[fw documentation](../README.md) › Guides

# Testing blocks

A test calls a block's functions directly, without a graph: it gives the inputs, and looks at what the block sent. `fw/testing.hpp` has a stand-in for each context that fw gives a block.

## A first test

A project of `fw new` has the driver `example_count`, which counts to 20 and ends. Its test goes in `tests/test_example_count.cpp` and includes the block's `.cpp`:

```cpp
#include "drivers/example_count/example_count.cpp"  // the block itself

#include <gtest/gtest.h>

#include "fw/testing.hpp"

TEST(ExampleCount, counts_and_ends) {
    fw::testing::FakeDriverContext ctx("example_count");  // the registered name
    example_count(ctx);
    const auto n = ctx.sent<int>("n");
    ASSERT_EQ(n.size(), 20u);
    EXPECT_EQ(*n.back(), 20);
    EXPECT_TRUE(ctx.ended());
}
```

In `CMakeLists.txt`, after `fw_add_blocks()`:

```cmake
fw_add_blocks()
fw_add_test(test_example_count tests/test_example_count.cpp)
```

```bash
colcon build
colcon test
colcon test-result --verbose
```

The driver sleeps 100 ms between two values, but the test does not wait two seconds: a fake context's time moves only when the block sleeps, and it moves at once.

A test is a [GoogleTest](https://google.github.io/googletest/) program. It links what the project's blocks link; give what only the test needs as `LIBRARIES`.

## The fake contexts

| Context | Stand-in | What a test gives | What it looks at |
|---|---|---|---|
| `fw::DriverContext` | `FakeDriverContext ctx("<driver>")` | `set_params(...)`, `stop_at(<time>)`, `stop()` | `sent<T>("<port>")`, `ended()`, `elapsed()` |
| `fw::ReadContext` | `FakeReadContext ctx("<device>", <time>)` | `next_read(<time>)` before each further read | `sent<T>("<port>")`, `ended()`, `reports()` |
| `fw::Context` | `FakeContext ctx("<block>", "<handler>")` | | `called<Request>("<port>")`, `reports()` |
| `fw::PluginContext` | `FakePluginContext ctx("<plugin>", "<file>")` | `set_params(...)`, `set_now(...)`, `set_fragment(...)` | `sent<T>("<port>")`, `bytes_written()`, `warnings()`, `reports()`; the file, after `end_output()` |
| `fw::Reply<Srv>` | `FakeReply<Srv>(request, response)`, or `(request, fw::CallStatus::timeout)` | | |
| `fw::Responder<Srv>` | `FakeRequest<Srv> q(request)`, then `q.request()` and `q.responder()` | | `q.status()`, `q.response()`, `q.error()` |

- `FakeReadContext`, `FakeContext` and `FakePluginContext` also take `set_exceptions({<total>, <recent>})`, which is what `ctx.exceptions()` then gives.
- `FakePluginContext::end_output()` does what fw does once `ON_EOS` or `ON_CLEANUP` has returned: the file written to `ctx.output()` gets its name.
- All are in `fw::testing`. `sent` gives a list of `fw::Msg<T>`: `*m` is the value, `m.stamp()` its time.
- They know the block's registration and refuse what a run refuses, with the same exception: a port that is not declared, a value of another type, a call missing from the handler's `USES`, a value sent after `ctx.eos()`.
- A driver that runs until it is stopped needs `stop_at`: `ctx.ok()` and the sleeps then give `false` at that time. Without it the driver is stopped after an hour of its own time.
- The time of a driver that waits for its hardware, and does not sleep in `ctx`, never moves, so `stop_at` never comes: let the test's stand-in for the hardware call `ctx.stop()` when it has nothing more to give.
- A handler without a context needs no stand-in: call it with its inputs and outputs. An `fw::Optional<T>&` output is an `fw::Optional<T>` variable of the test.

## Testing a device

The fakes replace fw, not the hardware. Let the device reach the hardware through a small interface, so that a test can give it another one:

```cpp
struct Bus {  // what the device needs of the hardware
    virtual ~Bus() = default;
    virtual double speed() = 0;
};
std::unique_ptr<Bus> open_bus(const std::string& port);  // the real one

class Wheel {
public:
    explicit Wheel(std::unique_ptr<Bus> bus = nullptr) : bus_(std::move(bus)) {}  // a test gives a fake Bus
    void open(const BusParams& p) { if (!bus_) bus_ = open_bus(p.port); }
    void read(fw::ReadContext& ctx) { ctx.emit("speed", bus_->speed(), ctx.now()); }

private:
    std::unique_ptr<Bus> bus_;
};
```

What only the real hardware shows, such as its timing, still has to be tried on the robot or in the [test world](sim-world.md).

## Several blocks together

To test blocks with their connections, run a small graph that ends by itself (`mode: job`): a driver or a file gives the data, `out://` writes the result, and a script compares the file ([Offline evaluation and job mode](../concepts/recording.md#offline-evaluation-and-job-mode)). A job does not open devices.

[`fw/examples/demo/`](../../../examples/demo/) is a small project with both kinds: `tests/test_*.cpp` test its blocks one by one, and `tests/check_graphs.py` runs each of its graphs and compares what it wrote.

## Only in tests

The stand-ins cannot reach a robot. `fw/testing.hpp` stops the build anywhere but in a test made by `fw_add_test()`, `fw_add_blocks()` refuses a library that brings `fw::testing`, and a block library that has it all the same is not loaded. `fw pack` leaves the tests out.
