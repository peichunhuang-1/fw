[fw documentation](../README.md) › Reference

# Benchmarks

fw's source tree includes a benchmark suite (`fw/bench/`) that measures the framework's own real-time behaviour, latency, memory and CPU cost. This page covers how to run it, how to compare two runs, and how to read the numbers in a report. The benchmarks measure the framework, not a project's blocks: their blocks do fixed, known work, so that the framework's cost can be separated out.

## Requirements

- The benchmarks are built with fw's sources and are not installed with the framework. You need fw's source tree and its build folder.
- The build must be Release. Numbers from a Debug build are not comparable, and `run_bench.py` refuses to run on one (`--allow-debug` forces it, and the report records this).
- The numbers belong to the machine that produced them. Results from different machines, kernel settings, or from inside and outside a container cannot be compared directly. Each report carries the machine's fingerprint, so you can check whether two runs are comparable.
- The cross-box benchmark (`bench_crossbox`) needs ROS 2 and `fw_msgs` (source the workspace's `install/setup.bash`).
- The comparison with ros2_control (`bench_ros2_control`) is built only when ros2_control is installed (`sudo apt install ros-humble-controller-manager ros-humble-realtime-tools`; fw's development image `fw/docker/Dockerfile` has it). Otherwise `run_bench.py` reports it as `skipped`, with the reason.

In a container, grant the permissions the measurements need. Without them, the affected cases are reported as `skipped`, with the reason:

```bash
docker run --cap-add SYS_NICE --ulimit rtprio=99 --ulimit memlock=-1 --shm-size=1g ...
```

| Option | Needed for |
|---|---|
| `--cap-add SYS_NICE --ulimit rtprio=99` | SCHED_FIFO and negative nice values (`bench_group_rt` G3–G8, `bench_ros2_control` G4–G8, the control loop in `bench_cpu_burst`) |
| `--ulimit memlock=-1` | `lock_memory` (`mlockall`, G5 of both) |
| `--shm-size=1g` | The `link: shm` ring for multi-MB messages. 8 MB messages take 16–24 MB, and more than Docker's default of 64 MB when the receiver lags, so messages are lost |

## Running

```bash
cd fw
python3 bench/run_bench.py --build <build folder> --profile quick -o bench_report.json
```

| Option | Description |
|---|---|
| `--profile quick` | About 10 minutes. Run it before and after a change to compare the two |
| `--profile standard` | About an hour. Use it before a release or to establish a baseline |
| `--profile soak --soak-hours H` | A long run (1–24 hours) of the memory-leak benchmark only |
| `--suite <name>` | Runs only the named benchmark; may be repeated. `--list` prints the names |
| `-o <file>` | Where to write the report |

Every run starts with `calibrate`, which checks the instruments against known events (see [Calibration](#calibration)). If calibration fails, the report is marked `calibration.ok: false` and `run_bench.py` exits with code 2.

| Name | Program | What it measures |
|---|---|---|
| `calibrate` | `bench_calibrate` | The host's wake-up latency; the instruments' error |
| `group_rt` | `bench_group_rt` | Start delay of a control-loop group, and what its priority settings achieve |
| `ros2_control` | `bench_ros2_control` | The same control loop run by ros2_control, to compare with `group_rt` |
| `intrabox` | `bench_intrabox` | Latency of connections inside a box: chains, fan-out, `ON_SYNC`, calls, resources, backpressure; the same graphs with `rclcpp` nodes |
| `crossbox` | `bench_crossbox` | Connections between boxes: latency, memory and CPU of `link: shm`, `link: ros` and plain `rclcpp` (on Cyclone DDS, on Fast DDS, and on Cyclone DDS with iceoryx) |
| `memory_audit` | `bench_memory_audit` | Zero copy, duplicated resources, COW retention, the tap queue's memory bound, the memory of each block |
| `memory_soak` | `bench_memory_soak` | Memory leaks over a long run (`soak` profile only) |
| `cpu_preload` | `bench_cpu_preload` | The cost of each start-up stage |
| `cpu_sustained` | `bench_cpu_sustained` | Idle cost, framework cost per message, tap cost |
| `codec` | `bench_codec` | The cost of writing each kind of message as CDR and reading it back, next to the RMW's own serialization |
| `cpu_burst` | `bench_cpu_burst` | The framework's occasional CPU bursts and their effect on a 1 kHz control loop |

Each program can also be run on its own (for example `build/bench_group_rt --profile quick --cases G0,G4`). Its options are listed in the comment at the top of its source file. With the environment variable `FW_BENCH_JSON=<file>` set, it writes its results to that file; otherwise it prints them on one line of standard output starting with `BENCH_JSON `.

### Comparing two runs

```bash
python3 bench/compare_bench.py before.json after.json [--threshold 10] [--only REGEX] [--fail-on-regression]
```

`compare_bench.py` first compares the two reports' machine fingerprints. If the CPU, kernel, PREEMPT_RT, build type or container differ, it says the comparison is of limited value. It then compares each number. A metric whose name means lower is better (`…_ns`, `…_kb`, `cpu…`, `overruns`, `skipped`, `minflt` and similar) has regressed when it grows by more than the threshold (10% by default); messages per second (`msgs_per_s`) have regressed when they drop by as much. Values below the noise floor (1 µs for `…_ns`, 64 kB for `…_kb`) are not judged. With `--fail-on-regression`, it exits with code 1 when anything regressed, for use in CI.

## The report

```text
{
  "schema": "fw-bench-report/1",
  "profile": "standard",
  "env": { cpu_model, cpu_count, kernel, preempt_rt, container, cap_sys_nice, build_type, fw_commit, ... },
  "calibration": { "ok": true, "why": null },
  "benches": [
    { "name": "group_rt", "program": "bench_group_rt", "exit_code": 0, "wall_s": ..., "stdout": "...",
      "result": { "notes": [...], "cases": [ { "name": "G4_1000hz", "metrics": {...} },
                                              { "name": "G5_1000hz", "skipped": "reason" } ] } }
  ]
}
```

- `env`: the machine's fingerprint. Check `container`, `preempt_rt` and `cap_sys_nice` before reading anything else. In a container, or on a kernel without PREEMPT_RT, tail latencies mostly reflect the host.
- `notes`: the program's remarks about the run, for example that `/dev/shm` is too small or that SCHED_FIFO was not permitted.
- `skipped`: the case did not run, and why. This is not a failure.
- `stdout`: a short text version of the same results, for reading directly.

Latencies are always recorded in nanoseconds (`_ns`), with `p50`, `p95`, `p99`, `p99_9`, `p99_99`, `max` and `count`. Percentiles are accurate to about 1.5%. `p99_99` means something only with at least ten thousand samples; a `quick` case usually has a few thousand, so read its tail from `max`.

## Reading the results

### Calibration

| Case | What it does | How to read it |
|---|---|---|
| `os_baseline` | A 1 kHz loop that only calls `clock_nanosleep` | The wake-up latency this host gives any thread. An fw group cannot be more punctual than this, so it is the floor for every real-time number |
| `inject_2ms` | Injects 2.0 ms of work every 500 cycles | The measured maximum cycle time must be within 5% of 2.0 ms |
| `burst` | A thread named `fw:calib` uses 5 ms of CPU at a known moment | The burst monitor must name that thread at that moment |

If the `p50` of `os_baseline` is already several hundred µs (common with Docker Desktop on macOS), the host's timer resolution or virtualization accounts for most of the latency. Group numbers from that host are then useful only for before-and-after comparisons on the same host.

### Real time: `group_rt`

Cases are named `G<n>_<rate>hz`. `G0`–`G8` form a matrix of priority settings:
- G0 is the OS baseline.
- G1 and G2 use default scheduling.
- G3 uses `nice`.
- G4 uses `rt_priority`.
- G5 adds CPU pinning and `lock_memory` to G4.
- G6 has two groups, and a resource shared with an ordinary block.
- G7 has an ordinary thread on the same CPU that sends data to a member of the group without pause.
- G8 is G4 with a member of the group sending each cycle's output to a block outside the group, the way a loop publishes its state.

| Metric | Meaning |
|---|---|
| `start_delay` | How much later than scheduled each cycle starts. Same definition as `start_delay` in [`GroupStats`](../concepts/control-loop.md#jitter-and-overruns) |
| `chain_latency` | From the device's read to its write, within one cycle |
| `inter_cycle_gap` | The interval between two cycles' starts; `max` is the longest one |
| `fw_stats` | The box's own `GroupStats`: `late_starts`, `overruns`, `skipped`, for comparison |
| `minflt`, `majflt` | Page faults on the group's thread while measuring. They should be near 0 from G5 on (`lock_memory`) |

Compare G4 with G0 first. If their `start_delay` `p99` values are close, the framework adds little latency beyond the host's. The difference between G2 and G4 is what `rt_priority` buys under load. G6 and G7 show how long the group waits when it needs something an ordinary thread holds: the largest `cycle_time` in `fw_stats` should be close to the time that block holds the resource (G6, 300 µs) and to G4's value (G7), with no `overruns`. A group does not make up periods it missed (`skipped`). When the host's wake-up latency approaches one period, the loop runs at half its rate, and `skipped` is about equal to `cycles`.

### Latency inside and between boxes: `intrabox`, `crossbox`

In `intrabox`, `baseline` is the same chain done as plain function calls: the floor without any scheduling. Subtract it from another case's `latency` to get the framework's scheduling cost. `wait` is the box's `PortStats` wait from runnable to handler start; it shows whether there are enough workers. `loss_ratio` is expected to be above 0 only in the backpressure cases. `cpu_ms_per_s` and `cpu_us_per_msg` are the whole process's CPU. The `rclcpp_` cases are described under [Against ROS 2](#against-ros-2).

Each `crossbox` case runs over five transports:
- `shm`: fw's `link: shm`.
- `ros`: fw's `link: ros`.
- `rclcpp`: plain ROS 2 with the same message, on the default RMW (Cyclone DDS).
- `rclcpp_fastdds`: the same on Fast DDS, with its shared memory transport on, as by default.
- `rclcpp_iceoryx`: the same on Cyclone DDS with its shared memory (iceoryx) on. The case starts `iox-roudi` itself, and is `skipped` when it is not on `PATH`.

Every connection has the same QoS on every transport: reliable, depth 8, as `rclcpp::QoS(8)`. On its own, fw would make this graph's connection best_effort, because it is a plain output into a queue (see [Cross-box connections](../concepts/boxes-ros.md#cross-box-connections)). The benchmark therefore overrides the QoS on each connection. `size_6mb_30hz_best_effort` repeats the 6 MB case over best_effort, depth 8, on the four DDS transports; `shm` has no QoS of its own. The metric `qos` says which QoS a case used.

| Metric | Meaning |
|---|---|
| `latency` | One-way latency (both ends use the same `CLOCK_MONOTONIC`) |
| `loss_ratio` | The share of messages lost while measuring. If `link: shm` loses messages, check `/dev/shm`'s size first (the report's `notes`) |
| `memory_kb`, `memory_amplification_<transport>` | The sum of every process's PSS, and how many copies of each message stay in memory, relative to the same transport's 64 B case |
| `shm_kb_highest`, `shm_files_highest`, `shm_files_at_end` | Use of `/dev/shm/fw.*`. In the `varsize` cases the value at the end should be no higher than the highest: when the ring grows, its old segments must be released |
| `sender_cpu_us_per_msg`, `receiver_cpu_us_per_msg` | CPU time per message in the sending and receiving processes |
| `network_bytes_per_msg`, `network_share` | The bytes all network interfaces sent during the window (the loopback one, and the one DDS multicasts on), per message sent and as a share of the message size. A transport that really uses shared memory has a share near 0. Near 1 or more, the messages went over UDP; for `shm`, `rclcpp_fastdds` and `rclcpp_iceoryx` with messages of 4 kB or more, the report then says so in `notes` |
| `reconnect_ms` | `restart_*` cases only: from the killed process's restart to its first message. This includes process start, ROS initialization, configure/activate and discovery |

### Against ROS 2

`ros2_control`, and the `rclcpp_` cases of `intrabox` and `crossbox`, run the same work as an fw case the way ROS 2 does it. Each is paired with an fw case: the same work, load, rate, number of threads and permissions, and the same metrics. Compare a pair only within one report: both sides ran on the same host, one right after the other.

#### The control loop: `ros2_control` against `group_rt`

`bench_ros2_control` runs `group_rt`'s loop (read, 20 µs of PID, write) in ros2_control: a `SystemInterface` is the device, a `ControllerInterface` is the PID, and a `ControllerManager` runs them. The loop's thread is a copy of the one in `ros2_control_node` (Humble, controller_manager 2.54). Its real-time settings are that node's parameters `thread_priority`, `cpu_affinity` and `lock_memory`. The noise is `group_rt`'s. Inside the process, where `group_rt`'s box has a driver that gives its workers 150 µs of work every 200 µs, a timer on the controller manager's executor does the same.

| Case | fw counterpart | What ros2_control does |
|---|---|---|
| `R2C_G1`, `R2C_G2` | `G1`, `G2` | Default scheduling, without and with the noise |
| `R2C_G4` | `G4` | `thread_priority: 80` (SCHED_FIFO) |
| `R2C_G5` | `G5` | `G4`, plus `cpu_affinity` on the last CPU and `lock_memory` |
| `R2C_G7` | `G7` | Everything on the last CPU. A normal thread writes the setpoint without pause into a `realtime_tools::RealtimeBuffer`, and the controller reads it |
| `R2C_G7_sub` | `G7` | The same, but the setpoint arrives on a topic every 50 µs, and the controller's subscription writes it into the buffer |
| `R2C_G8` | `G8` | Each cycle, the controller publishes its state through a `realtime_tools::RealtimePublisher` |

`G3` (the box's `nice`) and `G6` (two loops and a resource shared with a block outside them) have no ros2_control counterpart.

The metrics are `group_rt`'s. Where the two sides work differently, read them as follows:

- **Waking early.** An fw group wakes a little before each cycle and waits the rest awake ([Jitter and overruns](../concepts/control-loop.md#jitter-and-overruns)), so its `start_delay` can be lower than `G0`, the host's own wake-up latency. ros2_control sleeps until the cycle's time, so its `start_delay` cannot be lower than `G0`. That waiting costs CPU, which `thread_cpu_us_per_cycle` shows: compare the two together.
- **Timer slack.** A thread with default scheduling (`G1`, `G2`) sleeps up to 50 µs longer than asked: that is Linux's timer slack. Under SCHED_FIFO there is none.
- **Missed periods.** When a cycle starts too late, ros2_control runs the periods it missed back to back (`caught_up`), whereas an fw group skips them (`fw_stats.skipped`). After a long delay, ros2_control's next few cycles are also late, and `inter_cycle_gap` gets very short.
- **`R2C_G7`'s setpoint.** `RealtimeBuffer::readFromRT` does not wait: while the writer holds the buffer, the controller reads the previous setpoint. Its `chain_latency` therefore cannot show a wait; what it gives up instead is the newest value. In fw's `G7`, the loop waits for the value the driver is handing over, and `chain_latency` shows how long.
- **Default settings.** `ros2_control_node`'s default `thread_priority` is 50; the benchmark sets 80, like `G4`. That node turns `lock_memory` on by default only on a PREEMPT_RT kernel. When permissions are missing, `ros2_control_node` itself only warns and runs anyway; the benchmark reports such a case as `skipped` instead.

#### Inside one process: the `rclcpp_` cases of `intrabox`

Each `rclcpp_` case is the fw case of the same name, built with `rclcpp` nodes in one process with `use_intra_process_comms(true)`. The source publishes from a thread of its own, at the same rate. Chains pass `UniquePtr`, which moves the message instead of copying it. Fan-out uses `ConstSharedPtr`, so all subscriptions share one message. Both are rclcpp's fastest path for these graphs.

| Case | Executor | fw counterpart |
|---|---|---|
| `rclcpp_chain_<n>` | `MultiThreadedExecutor`, 2 threads | `chain_<n>` (2 workers) |
| `rclcpp_fanout_<n>` | `MultiThreadedExecutor`, 4 threads | `fanout_<n>` (4 workers) |
| `rclcpp_workers_<n>` | `MultiThreadedExecutor`, n threads | `workers_<n>` |
| `rclcpp_chain_<n>_static`, `rclcpp_fanout_8_static` | `StaticSingleThreadedExecutor` | rclcpp's best case in Humble: one thread, and the wait set is not rebuilt each time. The thread count is not the same as the fw case's |

`cpu_ms_per_s` and `cpu_us_per_msg` are the whole process's CPU. For rclcpp, that includes the DDS threads it starts even when every message stays in the process. The `rclcpp_` cases have no `wait` and no `deactivate_ms`, because stopping an executor is not the same as deactivating a box.

#### Between processes: the `rclcpp*` transports of `crossbox`

Before comparing latency, check `network_share`. On one machine, DDS sends either over the network interfaces, which stays on the machine, or through shared memory. Other network traffic on the machine during the window counts too; in a container there is almost none. A share near 0 means the messages went through shared memory; near 1 or more, over UDP. A transport named after shared memory is not always using it: whether it can depends on the message type, its size and the transport's own settings. The report says which happened in each case.

In `size_6mb_30hz_best_effort`, a transport that goes over UDP loses a whole message whenever one of its fragments is lost, and nothing is sent again. Its `loss_ratio` therefore shows how close the receiving socket's buffer is to full. That depends on the host and on the load, so it is not a property of the transport. Linux counts the dropped packets in `RcvbufErrors` on the `Udp:` line of `/proc/net/snmp`. Over reliable, the same drops show as a longer tail latency instead, while the lost fragments are sent again.

### Memory: `memory_audit`, `memory_soak`

`memory_audit` always fills its data with non-zero random content. Otherwise Linux would map zero pages, and RSS and PSS would read too low. Each case checks that one frame takes at least its own size in memory (`frame_resident`).

| Case | Expected |
|---|---|
| `fanout_<payload>_<n>` | `zero_copy: true`: memory with 1, 4 and 8 consumers differs by less than half a frame, so fan-out does not copy the data |
| `resources_shared` vs `resources_separate` | The first takes about one resource's memory; the second about four |
| `versioned_slow_reader` | `retained_tiles_max`: how many tiles a slow reader's version keeps from being freed |
| `tap_queue_<n>` | `bounded: true`: the tap queue's memory stays below `tap_queue + 6` frames |
| `blocks_<n>` | No expected value; for comparing two runs. `block_heap_bytes` is what one block takes on the heap. `block_bytes` is the memory the process grew by, divided by the number of blocks. It includes threads and the allocator, so it is larger with few blocks |

`memory_soak` samples once a second. It reduces each series to its lowest value per 10 s, which excludes frames in flight, then fits a line to get a slope per hour and an R². The verdict rests on the heap in use (`heap`) and the memory outside the heap (`outside_heap`). PSS is reported for reference only: glibc keeps freed large blocks in its arenas for reuse, so PSS rises and then levels off while the heap in use stays flat.

| Metric | Meaning |
|---|---|
| `verdict.leak` | Whether a leak was found |
| `verdict.<series>.slope_mb_per_h`, `r2` | Growth per hour and how linear it is, for each series (`heap`, `outside_heap`, `pss`, `rss`, `private_dirty`). It is a leak when `heap` or `outside_heap` has a slope above 10 MB/h, an R² above 0.6, and more than 2 MB of growth over the analysed span |
| `verdict.threads_grew`, `verdict.fds_grew` | More threads or file descriptors at the end than after the warm-up; also a leak |
| `series` | One sample every `--series-every` seconds, for plotting |
| `calibration_ok` | The self-check before the run: an injected leak (1 MB per 100 frames in each of four holders, about 4 GB/h) must be reported as a leak, and a run without it must not |

The leak rate the soak can detect depends on how long it runs. In 45 s, the slopes of a run without a leak still wander by a few hundred MB/h, so the self-check's injected leak is about 4 GB/h; an hour can see about 10 MB/h. Confirming a slower leak takes a longer soak.

### CPU: `cpu_preload`, `cpu_sustained`, `codec`

`cpu_preload` runs each start in a process of its own. For each stage (`load`, `parse_flat`, `parse_sub`, `validate`, `configure`, `ttff`, `par_first`, `par_second`), it records wall time, CPU, page faults and threads added, and reports the median and the maximum. The difference between `par_first` and `par_second` is the cost of creating a `THREADS(n)` thread pool lazily.

In `cpu_sustained`, the handlers do nothing, so what it measures is the framework's own CPU:

| Case | How to read it |
|---|---|
| `idle_<n>blocks_<b>boxes` | CPU used per second with no data flowing (`cpu_ms_per_s`), and context switches per second (`switches_per_s`) |
| `tax_<rate>hz` vs `bare_<rate>hz` | CPU (`cpu_us_per_msg`) and heap allocations (`allocs_per_msg`) per message over 5 hops, and the rate reached. `bare_` is plain function calls at the same pacing. A rate below target means this machine is saturated |
| `full_<n>workers` vs `full_<n>workers_rt` | Four sources send without pause, each through 5 blocks: how many messages the box finishes per second at most (`msgs_per_s`), and the allocations per message. In `_rt` the box also has a group with `rt_priority`. The two should be close; a large difference means the group's priority slows down the other blocks |
| `tap_<load>_<mode>` | The cost of a tap in each mode: `off` (not tapped), `publish`, `record` (`TapRecorder`, as `fw_container` records), and `mcap_none` / `mcap_lz4` / `mcap_zstd`. Look at the `fw:tap` thread's CPU and at `dropped`: `fw:tap` near 1000 ms/s means writing cannot keep up with the data |

Each `codec` case is one type of message:

| Metric | Meaning |
|---|---|
| `to_1000_ns`, `from_1000_ns` | Time to write a thousand messages as CDR, and to read them back. It is for a thousand because a small message takes only a few ns, below the comparison's noise floor |
| `to_allocs`, `from_allocs` | Heap allocations per message |
| `rmw_to_…`, `rmw_from_…` | The same message through `rclcpp::Serialization`, for reference |
| `copy_1000_ns` | Time to only copy as many bytes: the floor for any serialization. Messages of several hundred KB or more should come close to it |

### Occasional CPU bursts: `cpu_burst`

In every scenario, the box runs a 1 kHz group control loop (SCHED_FIFO 80 when permitted). Meanwhile a burst monitor watches every `fw:*` thread in 5 ms windows. A thread whose CPU in one window exceeds both 1 ms and its mean plus five standard deviations counts as one burst.

| Scenario | What it triggers |
|---|---|
| `B0` | The loop alone, as the baseline |
| `B1` | 100 blocks with several handlers each, and a versioned `TiledMap`: the timer goes over them every statistics window |
| `B2` | Tap recording of a 30 Hz, 6.2 MB output |
| `B4` | A COW resource of 50,000 tiles, with a slow reader that releases an old version every 2 s |
| `B5` | The first `parallel_for` of a `THREADS(8)` block, and six blocks waiting for one resource |
| `B6` | Four 1 kHz chains, while a fifth source ends partway through (EOS) |
| `B7` | A `config://` parameter file rewritten every 250 ms |
| `B9` | 8 MB allocated and written 200 times a second |

| Metric | Meaning |
|---|---|
| `bursts_by_thread` | Bursts by thread role (`fw:worker`, `fw:timer`, `fw:watch`, `fw:tap`, `fw:grp-<g>` and so on): count, and the highest CPU in one window |
| `largest_bursts` | The five largest bursts: time, thread, CPU, and the page faults at that moment |
| `rt_gap`, `rt_chain` | The loop's interval between cycles, and its chain latency |
| `rt_late_cycles`, `rt_skipped_periods` | How many intervals exceeded 1.5 periods, and how many periods the group skipped |
| `perf_top` | The scenario's hottest symbols, when run with `--perf` and `perf` is installed |

Compare each scenario with `B0`:
- The thread named in a burst shows where the cost comes from.
- Whether the loop's `rt_gap` and `rt_skipped_periods` get worse during those bursts shows whether that source affects the control loop.

If `B0` itself skips more than 5% of its periods, the report says so in `notes`. In that case the host's wake-up latency is close to one period, and the loop numbers in every scenario mostly reflect the host.

## Common sources of distortion

| Symptom | Cause and remedy |
|---|---|
| Every tail latency is several hundred µs or more | Virtualization, or a kernel without PREEMPT_RT. Check `os_baseline` under `calibrate`. Firm real-time conclusions need a physical machine |
| G3–G8 (and `R2C_G4`–`R2C_G8`) are all `skipped` | The container lacks the `SYS_NICE`, `rtprio` or `memlock` permissions |
| `ros2_control` is `skipped` as `not built` | ros2_control is not installed; see [Requirements](#requirements) |
| `rclcpp_iceoryx` is `skipped` | `iox-roudi` is not on `PATH` (it comes with `ros-humble-iceoryx-posh`) |
| `link: shm` loses large messages | `/dev/shm` is too small; see [Requirements](#requirements) |
| The `_best_effort` case loses most messages, or receives none | The receiving socket's buffer fills, and over best_effort a lost UDP fragment loses the whole message. See [Cross-box connections](../concepts/boxes-ros.md#cross-box-connections) |
| Two `quick` runs differ widely | Other load on the host, or CPU frequency scaling. Compare `standard` runs, or several runs |
| A thread that does only tens of µs of work (for example `fw:grp-<g>`) shows bursts of several ms, or more CPU in one window than the window is long | In a virtual machine, time the host takes from a vCPU is charged to the guest thread that was running (steal), and the burst monitor cannot tell it apart. Confirm on a physical machine |
| Memory numbers near 0 | The test data is zero or constant. fw's benchmarks avoid this; your own tests should too |
