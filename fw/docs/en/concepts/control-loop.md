[fw documentation](../README.md) › Concepts

# Control loops: samplers and groups

A control loop needs "read feedback → compute → control → actuate" to finish in order every period, at a fixed rate. Ordinary blocks are each dispatched to the workers through queues, so neither the order nor the delay is guaranteed, and the jitter cannot be seen. A **group** runs some blocks of one box on the group's own thread, one after the other, once per period; a period starts with its **samplers**.

## Sampler

A sampler takes one sample each time it is called, sends it with `ctx.emit` and returns; it runs no loop of its own. Its file goes in `samplers/`:

**`samplers/encoder/encoder.cpp`**

```cpp
#include <chrono>

#include "fw/fw.hpp"
#include "types/serial_bus.hpp"

namespace {
void encoder(fw::SampleContext& ctx, fw::Write<SerialBus> bus) {
    ctx.emit("joints", bus->read_joints(), ctx.now());
}
}  // namespace

FW_REGISTER_SAMPLER(encoder,
    RESOURCES(("bus", SerialBus, write)),
    OUTPUTS(("joints", JointState)),
    PERIOD(std::chrono::milliseconds(2)));
```

- The function takes `fw::SampleContext&`, then its `INPUTS` (latest only) and `RESOURCES` in their order. With state, use `FW_REGISTER_SAMPLER_CLASS` and `ON_SAMPLE(&Cls::fn, USES(...))`, with lifecycle callbacks if needed
- `SampleContext`: `now()` is the ROS time this period started; `emit(port, value, stamp)` sends at most one value per output per call; a source whose data ends (a simulation, a file) calls `eos()`: what it sent in that call goes out, and it is not called again
- **Outside a group**: the framework gives it a thread of its own and calls it every period. The period is the graph's `period:`, else the registered `PERIOD`; neither is a load error. Its outputs are dispatched as usual; it behaves like a periodic driver
- **In a group**: the group calls it every cycle; `PERIOD` and `period:` do not apply

```yaml
enc:  { sampler: encoder }               # outside a group: every 2ms (its PERIOD)
enc2: { sampler: encoder, period: 5ms }  # outside a group: the graph's period
```

A source whose read blocks until an event comes, with no fixed period (a camera, a LiDAR, a file reader), stays a [driver](driver.md).

## Group

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [encoder, pid, motor]   # in any order
    jitter_warn: 10%                # optional, 10% by default
    rt_priority: 80                 # optional: SCHED_FIFO 1..99
    cpu: 3                          # optional: the CPU it is pinned to
```

Each cycle, the samplers take their samples first; then the other members, in the order of the group's trigger connections, each handle what this cycle gave them, all one after the other on the group's thread.

- What a member sends inside the group is handled in the same cycle; what it sends outside (taps, recording, other blocks) is dispatched as usual and does not hold up the cycle
- A member's latest inputs may come from anywhere (a goal, parameters); its trigger inputs come from the same group only. An effector's emergency input is the exception: it may come from anywhere, and is handled as soon as it comes, not at the next cycle
- The period is on the ROS clock; when it falls more than a period behind, missed periods are skipped, not caught up
- When a resource a member uses is held elsewhere, the group waits on its own thread, and the wait counts in the cycle's time
- A member that throws: the rest of the cycle does not run, and the group's effectors `SAFE_STOP(error)` at once ([Effector](effector.md#safe_stop))
- A sampler that calls `eos()`: the group finishes the cycle and stops; its members end by the usual rules
- Stopping stops the groups first, after their running cycle; the commands members had not handled are dropped, and the group's effectors `SAFE_STOP(deactivate)`
- `rt_priority` and `cpu` apply to the group's thread only; without the permission it warns once and runs with normal scheduling (for the permission, see [Priority and crash handling](boxes-ros.md#priority-and-crash-handling))

**What members may be** (`fw check` errors): in one box, each block in one group; samplers, algorithms or effectors (a driver runs its own loop, so a group cannot call it once per cycle: write it as a sampler); without timing of their own: no `PERIOD` / `ON_PERIOD`, `CALLS`, `SERVES` or `ON_SYNC`; at least one sampler.

## Jitter and overruns

Each cycle measures two things, kept in the statistics' `groups` and shown on the group's node on the canvas and in its details panel:

- **Start delay**: how much later than planned the cycle started; beyond `jitter_warn × period` it counts as a `late_start` and is warned about
- **Cycle time**: how long the whole cycle took; beyond `period` it counts as an `overrun` and is warned about

Each kind of warning comes at most once a second, and health does not change. Nothing is measured on a simulated clock (during a `lossless` replay the clock stands still, so the delay means nothing).

## In the editor

Select the samplers and the other members, then right-click or use the panel's `New group…`, and answer the name, the period, `jitter_warn`, `rt_priority` and `cpu`; blocks that cannot form a group are refused at once, with the reason. Once made, the graph's tab folds the group into one node, titled with its name and period; its ports are written `block.port`, and a line drawn from one connects that block; it shows only the ports wired to the outline's sides in the group's tab, and those already connected outside the group. Lines only between its blocks are folded inside. The graph file does not change: the blocks are still in their box's `blocks:`.

- Drag the node: its blocks move together
- Drag a block onto the node: it joins the group
- Click the node: its details panel, to change its settings, or `Remove group` to remove only the group (its blocks stay)
- Select the node and press Delete: the group goes with all its blocks and their lines
- Double-click the node: the group's tab, with only its blocks and the lines between them; its **Auto layout** places only them, and the group stays where it is in the graph. There a block dragged anywhere only moves; click a block and press `Take out` in its details panel to take it out of the group
- Choose the ports it shows in the group's tab: wire a block's input to the `+` on the outline's left side, or an output to the `+` on its right, and it appears on the node; select that line and press Delete to hide it again. A port already connected outside the group is always shown (in italics): delete the outside line first. A pin sits level with its port and slides along the side as the block moves; the tab's Auto layout places the blocks with the pins as ports on the outline's sides, so that their lines do not cross other blocks. The choice is kept in the graph's `.layout.json`, not in the graph file
