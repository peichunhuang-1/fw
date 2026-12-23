[fw documentation](../README.md) › Reference

# Benchmarks

fw's source tree includes a benchmark suite (`fw/bench/`) that measures the framework's own real-time behaviour, latency, memory and CPU cost. This page covers how to run it, how to compare two runs, and how to read the numbers in a report. The benchmarks measure the framework, not a project's blocks: their blocks do fixed, known work, so that the framework's cost can be separated out.

## Requirements

- The benchmarks are built with fw's sources and are not installed with the framework. You need fw's source tree and its build folder.
- The build must be Release. Numbers from a Debug build are not comparable, and `run_bench.py` refuses to run on one (`--allow-debug` forces it, and the report records this).
- The numbers belong to the machine that produced them. Results from different machines, kernel settings, or from inside and outside a container cannot be compared directly. Each report carries the machine's fingerprint, so you can check whether two runs are comparable.
- The cross-box benchmark (`bench_crossbox`) needs ROS 2 and `fw_msgs` (source the workspace's `install/setup.bash`).

In a container, grant the permissions the measurements need. Without them, the affected cases are reported as `skipped`, with the reason:

```bash
docker run --cap-add SYS_NICE --ulimit rtprio=99 --ulimit memlock=-1 --shm-size=1g ...
```

| Option | Needed for |
|---|---|
| `--cap-add SYS_NICE --ulimit rtprio=99` | SCHED_FIFO and negative nice values (`bench_group_rt` G3–G7, the control loop in `bench_cpu_burst`) |
| `--ulimit memlock=-1` | `lock_memory` (`mlockall`, G5) |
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
| `intrabox` | `bench_intrabox` | Latency of connections inside a box: chains, fan-out, `ON_SYNC`, calls, resources, backpressure |
| `crossbox` | `bench_crossbox` | Connections between boxes: latency, memory and CPU of `link: shm`, `link: ros` and plain `rclcpp` |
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

Cases are named `G<n>_<rate>hz`. `G0`–`G7` form a matrix of priority settings:
- G0 is the OS baseline.
- G1 and G2 use default scheduling.
- G3 uses `nice`.
- G4 uses `rt_priority`.
- G5 adds CPU pinning and `lock_memory` to G4.
- G6 has two groups, and a resource shared with an ordinary block.
- G7 has an ordinary thread on the same CPU that sends data to a member of the group without pause.

| Metric | Meaning |
|---|---|
| `start_delay` | How much later than scheduled each cycle starts. Same definition as `start_delay` in [`GroupStats`](../concepts/control-loop.md#jitter-and-overruns) |
| `chain_latency` | From the device's read to its write, within one cycle |
| `inter_cycle_gap` | The interval between two cycles' starts; `max` is the longest one |
| `fw_stats` | The box's own `GroupStats`: `late_starts`, `overruns`, `skipped`, for comparison |
| `minflt`, `majflt` | Page faults on the group's thread while measuring. They should be near 0 from G5 on (`lock_memory`) |

Compare G4 with G0 first. If their `start_delay` `p99` values are close, the framework adds little latency beyond the host's. The difference between G2 and G4 is what `rt_priority` buys under load. G6 and G7 show how long the group waits when it needs something an ordinary thread holds: the largest `cycle_time` in `fw_stats` should be close to the time that block holds the resource (G6, 300 µs) and to G4's value (G7), with no `overruns`. A group does not make up periods it missed (`skipped`). When the host's wake-up latency approaches one period, the loop runs at half its rate, and `skipped` is about equal to `cycles`.

### Latency inside and between boxes: `intrabox`, `crossbox`

In `intrabox`, `baseline` is the same chain done as plain function calls: the floor without any scheduling. Subtract it from another case's `latency` to get the framework's scheduling cost. `wait` is the box's `PortStats` wait from runnable to handler start; it shows whether there are enough workers. `loss_ratio` is expected to be above 0 only in the backpressure cases.

Each `crossbox` case runs over three transports: `shm`, `ros` and `rclcpp`. `rclcpp` is plain ROS 2 with the same message, for reference.

| Metric | Meaning |
|---|---|
| `latency` | One-way latency (both ends use the same `CLOCK_MONOTONIC`) |
| `loss_ratio` | The share of messages lost while measuring. If `link: shm` loses messages, check `/dev/shm`'s size first (the report's `notes`) |
| `memory_kb`, `memory_amplification_<transport>` | The sum of every process's PSS, and how many copies of each message stay in memory, relative to the same transport's 64 B case |
| `shm_kb_highest`, `shm_files_highest`, `shm_files_at_end` | Use of `/dev/shm/fw.*`. In the `varsize` cases the value at the end should be no higher than the highest: when the ring grows, its old segments must be released |
| `sender_cpu_us_per_msg`, `receiver_cpu_us_per_msg` | CPU time per message in the sending and receiving processes |
| `reconnect_ms` | `restart_*` cases only: from the killed process's restart to its first message. This includes process start, ROS initialization, configure/activate and discovery |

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
| G3–G7 are all `skipped` | The container lacks the `SYS_NICE`, `rtprio` or `memlock` permissions |
| `link: shm` loses large messages | `/dev/shm` is too small; see [Requirements](#requirements) |
| Two `quick` runs differ widely | Other load on the host, or CPU frequency scaling. Compare `standard` runs, or several runs |
| A thread that does only tens of µs of work (for example `fw:grp-<g>`) shows bursts of several ms, or more CPU in one window than the window is long | In a virtual machine, time the host takes from a vCPU is charged to the guest thread that was running (steal), and the burst monitor cannot tell it apart. Confirm on a physical machine |
| Memory numbers near 0 | The test data is zero or constant. fw's benchmarks avoid this; your own tests should too |
