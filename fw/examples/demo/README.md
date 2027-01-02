# demo

The blocks of fw's step-by-step tutorial, small ones, one thing each. All of them are tested, and every graph runs as it
is, without hardware.

## Build, test, run

In fw's development container, or with ROS 2 humble and fw 0.4.0 sourced in each shell:

```bash
cd fw/examples/demo
colcon build
source install/setup.bash
colcon test
colcon test-result --verbose
fw launch graphs/average.graph.yaml
```

In VS Code with the graph editor: open `graphs/average.graph.yaml`, press **Build**, then **Run · real**.

## The graphs

| Graph | What it shows | Ends | What it writes |
|---|---|---|---|
| `average` | A driver, its parameter file, an algorithm | by itself | `csv/sine.csv`, `csv/average.csv` |
| `motor` | A device, its robot's hardware file, an algorithm that stops it safely | Ctrl-C | `csv/motor_speed.csv` |
| `record` | A recording | by itself | `out/sine.mcap`, `csv/recorded.csv` |
| `replay` | The recording in place of the driver | by itself | `csv/replayed.csv`, `csv/replayed_average.csv` |
| `smooth` | A file plugin, `csv://`: reads a file, again when it is saved, and writes one | Ctrl-C | `csv/smooth.csv` |
| `threshold` | A behavior tree | by itself | `csv/sine.csv`, `csv/total.csv` |
| `ros` | Topics and a service from and to ROS 2 | Ctrl-C | |
| `log` | A file kept from run to run, with backups | by itself | `data/log.csv` |
| `range` | A block that reports its health | Ctrl-C | |

`replay` needs the recording first: `fw launch graphs/record.graph.yaml`, then copy `out/sine.mcap` to `bags/`.

## The blocks

| Block | What it is |
|---|---|
| `SineSource` | A driver: a sine wave, with parameters |
| `SineReplay` | A driver that plays a recording |
| `SimMotor` | A device: a motor in software |
| `MovingAverage` | An algorithm with parameters, which also answers a service |
| `SpeedCommand` | An algorithm that drives a motor: a limit, a watchdog, a safe stop |
| `PlaySeries` | An algorithm with a period |
| `ResetBridge` | An algorithm that answers one service by calling another |
| `stamp_sample` | An algorithm in one function, with the project's own message |
| `CsvLog` | An algorithm that writes a file which fw looks after |
| `check_range` | An algorithm in one function that reports when something is wrong |
| `value_in`, `mean_out`, `reset_in` | Two ROS topics and a ROS service |
| `beyond`, `count` | A condition and an action of a behavior tree |
| `CsvFile` | The file plugin of `csv://` |

`types/` has the project's own types: a struct, a service, an enum, and the validator `Csv`. `msg/` has its message.

## The tests

- `tests/test_algorithms.cpp`, `test_hardware.cpp`, `test_files.cpp` call each block's functions by themselves, without a
  graph. `guides/testing.md` in `fw docs --path` says how such a test is written.
- `tests/check_graphs.py` runs each graph in a copy of this folder and compares what it wrote with what it should have
  written.
