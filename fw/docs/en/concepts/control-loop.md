[fw documentation](../README.md) › Concepts

# Control loops: groups

A control loop needs "read feedback → compute → control → actuate" to finish in order every period, at a fixed rate. Ordinary blocks are each dispatched to the workers through queues, so neither the order nor the delay is guaranteed, and the jitter cannot be seen. A **group** runs some blocks of one box on the group's own thread, one after the other, once per period, as ros2_control's read → update → write does: the group is the loop's clock.

## Group

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [arm, pid, motors]      # in any order
    jitter_warn: 10%                # optional, 10% by default
    rt_priority: 80                 # optional: SCHED_FIFO 1..99
    cpu: 3                          # optional: the CPU it is pinned to
```

Each cycle, all on the group's thread:

1. Its [devices](device.md) read: each device's `ON_READ` is called and what it reads is sent
2. Its members' `PERIOD` / `ON_PERIOD` handlers are called, once a cycle
3. The members handle what this cycle gave them, in the order of the group's trigger connections. What an actuator sends a device is written at once, within the cycle

```yaml
blocks:
  arm:    { device: ArmBus }        # reads the joints, is written the torques
  pid:    { algorithm: JointPid }
  motors: { algorithm: ArmMotors }  # an actuator: limits, SAFE_STOP
edges:
  - arm.joints  -> pid.joints
  - pid.torque  -> motors.cmd
  - motors.out  -> arm.cmd
```

- In a group, `PERIOD` / `ON_PERIOD` means once a cycle; the period it registers does not apply. A group can therefore run without feedback (open loop): a trajectory generator with `ON_PERIOD` → an actuator → a device
- A device in a group reads once a cycle; its `PERIOD` and `period:` do not apply. Outside a group, a device reads on a thread of its own at its period ([Devices](device.md#devices))
- What a member sends inside the group is handled in the same cycle; what it sends outside (taps, recording, other blocks) is dispatched as usual and does not hold up the cycle
- A member's latest inputs may come from anywhere (a goal, parameters); its trigger inputs come from the same group only, so a device in a group is written by its group only. An actuator's emergency input is the exception: it may come from anywhere, and is handled as soon as it comes, not at the next cycle; its stop value is written to the device at once
- The period is on the ROS clock; when it falls more than a period behind, missed periods are skipped, not caught up
- When a resource a member uses is held elsewhere, the group waits on its own thread, and the wait counts in the cycle's time. With `rt_priority`, the box's workers run just below the group's priority during that wait, so however busy the machine is, it lasts only until the handler that holds the resource is done. How long that is depends on the handler: keep those that hold a shared resource short
- A member that throws: the rest of the cycle does not run, and the group's actuators `SAFE_STOP(error)` at once; their stop values are written in the same cycle ([SAFE_STOP](device.md#safe_stop))
- A device that calls `eos()` in its read: the group finishes the cycle and stops; its members end by the usual rules
- Stopping stops the groups first, after their running cycle; the commands members had not handled are dropped, and the group's actuators `SAFE_STOP(deactivate)`
- `rt_priority` and `cpu` apply to the group's thread only (another thread gets the group's priority just for the moment in which the group waits for it); without the permission it warns once and runs with normal scheduling (for the permission, see [Priority and crash handling](boxes-ros.md#priority-and-crash-handling))

**What members may be** (`fw check` errors): in one box, each block in one group; devices or algorithms (a driver runs its own loop, so a group cannot call it once per cycle: what it reads belongs in a device); without timing of their own other than `PERIOD`: no `CALLS`, `SERVES`, `ON_SYNC` or `SYNC_TIMEOUT`; at least one member that runs every cycle (a device that reads, or a `PERIOD` handler), or none of them would ever run.

## Jitter and overruns

Each cycle measures the following, kept in the statistics' `groups` and shown on the group's node on the canvas and in its details panel:

- **Start delay**: how much later than planned the cycle really started (once its thread was scheduled); beyond `jitter_warn × period` it counts as a `late_start` and is warned about
- **Cycle time**: how long the whole cycle took; beyond `period` it counts as an `overrun` and is warned about
- **Missed periods** (`skipped`): the periods skipped because the group fell more than a period behind, counted over the whole run
- **Longest gap** (`longest_gap`): the longest time from one cycle's start to the next, pauses that skipped periods included. This is what a group's actuator's `WATCHDOG` sees: when the longest gap exceeds the watchdog's time, it trips

Each kind of warning comes at most once a second, and health does not change.

The operating system takes a while to wake a thread. So that this does not show in the start delay, the group's thread wakes a little before the cycle's time and waits the rest awake. How early follows from how late its last wake-ups were, and is at most 5% of the period: that share of one CPU core is what it can cost. On a machine whose CPUs are all busy, a group without real-time priority loses its CPU while it waits awake; for its next 1000 cycles it then sleeps until their time, and after them it tries again.

Missed periods almost always come from the thread being woken late, not from members computing too long (the cycle time stays short). When the machine's CPUs are all busy, a group with normal scheduling can be held back for tens of milliseconds: on a 16-core Linux machine with 32 busy loops, a 10ms group missed 6 periods in about 30 seconds, its worst start 43.6ms late; with `rt_priority: 80` the worst was 0.015ms and none was missed. Give a control loop an `rt_priority`. In a VM (Docker Desktop on macOS, say) the host can pause the whole vCPU, which `rt_priority` cannot prevent: on a Mac's Docker Desktop, a 10ms group missed 1–6 periods every 60 seconds, its longest gap 25–29ms; with `rt_priority: 80` (its thread SCHED_FIFO indeed) it missed 0–17, its longest gap 18–83ms, no better. A VM is fine for development; check a control loop's timing on the robot. Nothing is measured on a simulated clock (during a `lossless` replay the clock stands still, so the delay means nothing).

## In the editor

Select the group's members (devices and algorithms), then right-click or use the panel's `New group…`, and answer the name, the period, `jitter_warn`, `rt_priority` and `cpu`; blocks that cannot form a group are refused at once, with the reason. Once made, the graph's tab folds the group into one node, titled with its name and period; its ports are written `block.port`, and a line drawn from one connects that block; it shows only the ports wired to the outline's sides in the group's tab, those already connected outside the group, its `FW_HARDWARE` inputs (only the robot's hardware feeds one, and a group's tab has no robot node), and under Sim the ports of its devices that are bound to the world ([Simulation](sim.md)). Lines only between its blocks are folded inside. The graph file does not change: the blocks are still in their box's `blocks:`.

- Drag the node: its blocks move together
- Drag a block onto the node: it joins the group
- Click the node: its details panel, to change its settings, or `Remove group` to remove only the group (its blocks stay)
- Select the node and press Delete: the group goes with all its blocks and their lines
- Double-click the node: the group's tab, with only its blocks and the lines between them; its **Auto layout** places only them, and the group's node in the graph keeps its place, the order of its ports (the file's) and its lines; the other way round, moving the group in the graph, or the graph's Auto layout, leaves the blocks and lines in the tab as they are. There a block dragged anywhere only moves; click a block and press `Take out` in its details panel to take it out of the group
- Choose the ports it shows in the group's tab: wire a block's input to the `+` on the outline's left side, or an output to the `+` on its right, and it appears on the node; select that line and press Delete to hide it again. A port already connected outside the group is always shown (in italics): delete the outside line first. A pin sits level with its port and slides along the side as the block moves; the tab's Auto layout places the blocks with the pins as ports on the outline's sides, so that their lines do not cross other blocks. The choice is kept in the graph's `.layout.json`, not in the graph file
