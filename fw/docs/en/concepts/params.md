[fw documentation](../README.md) › Concepts

# Parameters

fw does not use the ROS parameter mechanism. Parameters are YAML files under `config/`, sent to a block's port over an ordinary connection. Parameters therefore use the same mechanism as all other data: their source is visible on the graph, their type is checked at load time, and a modified file is reloaded automatically.

## Declaring a parameter struct

A parameter set is a struct described with `FW_PARAMS`. Each parameter struct of `ekf_nav` has its own header, for example `FakeParams`, shared by the fake sensors:

**`params/fake_params.hpp`, `params/ekf_params.hpp`** (excerpt)

```cpp
namespace ekf_nav {
struct FakeParams {
    double rate = 0;           // no DEFAULT: the file must give it
    double radius = 10;        // the robot drives a circle of this radius
    double speed = 1;          // m/s
    double noise = 0.01;
    int points = 0;            // lidar only
    double dropout_every = 0;  // gps only: seconds between 3 s outages (0: never)
};

struct EkfParams {
    double q_pos = 0;  // no DEFAULT: the file must give it
    double q_yaw = 0;
    double r_odom = 0;
    double r_gps = 0;
    double corr_gain = 0.2;
};
}  // namespace ekf_nav

FW_PARAMS(ekf_nav::FakeParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)))
FW_PARAMS(ekf_nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
```

Each `FIELD` accepts the following options:

| Option | Meaning |
|---|---|
| `DEFAULT(v)` | The field may be omitted from the YAML; `v` is used when it is |
| `RANGE(a, b)` | The value must lie within the range; for an array, every element is checked |
| `DESC("...")` | A description, shown in the editor |
| `KEY("name")` | Used when the YAML key differs from the member name |

Two points need attention. First, a struct member's initializer (such as `rate = 0`) **is not a default**: a field without `DEFAULT` must be given in the YAML, or loading fails. `rate` above is such a field, so every sensor's parameter file must specify its sampling rate. Second, `FW_PARAMS` must be written at global scope; the struct itself may be inside a namespace and is then referred to by its full name. If `FW_PARAMS` is written inside a namespace, the compiler reports `explicit specialization of non-template '...::fw::TypeName'`.

A field can be a number, `bool`, `std::string`, `std::array<T, N>`, `std::vector<T>`, or another `FW_PARAMS` struct (a nested map in the YAML).

The corresponding parameter files:

**`config/sensors/wheel.yaml`**

```yaml
rate: 50
```

**`config/ekf.yaml`**

```yaml
# EKF noise
q_pos: 0.01
q_yaw: 0.001
r_odom: 0.05
r_gps: 1.0
corr_gain: 0.2
```

## Connecting parameters to a block

A driver declares its parameters with `PARAMS(T)`; the port is always named `params`, and the function reads it with `ctx.params<T>()`.

An algorithm's parameter port is a `latest` input port whose type is the parameter struct, with a name of your choice. Below is the EKF's handler for wheel speed; the parameters arrive as an ordinary input argument:

```cpp
void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p) {
    const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
    s_.v += k * (o.twist.twist.linear.x - s_.v);
    ++s_.updates;
}
```

In the graph, a URI beginning with `config://` is the source of the connection; the path is relative to the project's `config/` folder:

```yaml
edges:
  - config://sensors/wheel.yaml -> wheel.params
  - config://ekf.yaml           -> ekf.params
  - config://keyframe.yaml      -> [kfr.params, pg.params]    # one file for several blocks
```

A URI may be followed by `#/path` to take only part of the file, for example `config://robot.yaml#/ekf -> ekf.params`; the port's type then corresponds to the structure of that fragment. One URI (including its fragment) can correspond to only one type.

When every field of a parameter struct has a `DEFAULT`, the parameter port may be left unconnected and all defaults are used; if any field lacks a `DEFAULT`, leaving the port unconnected is a load error.

## Hot reload

A parameter file is reloaded as soon as it is saved, and the new values take effect from the **next** call of the handler; parameters never change during a call. If the file's content is invalid, the previous values are kept and the source is marked degraded; it recovers automatically once corrected.

A driver gets the new values on its next call of `ctx.params<T>()`. The GPS of `ekf_nav` re-reads its parameters on every iteration of its loop, so its sampling rate can be adjusted while running; the wheel odometer reads them only once at the start, so a change to its parameter file takes effect at the next start:

```cpp
for (;;) {
    const auto p = ctx.params<ekf_nav::FakeParams>();  // re-read every sample: hot reload
    // ...
}
```

The same holds for algorithms: parameters used only in `ON_CONFIGURE` (model paths, device names and the like) take effect only after a restart, because `ON_CONFIGURE` does not run again.

## Adjusting parameters while running

Instead of editing the file directly, you can try new values with `fw params` first and write them back to the file once confirmed. While the graph runs, open another terminal (and `source install/setup.bash` there as well):

```bash
fw params set 'config://ekf.yaml#/r_gps' 2.5    # applies immediately; the file is unchanged
fw params diff                                  # lists the differences from the file
fw params commit                                # writes them to the file; or fw params discard
```

The output of each command is shown below. A value outside `RANGE` is refused and does not apply:

```text
$ fw params set 'config://ekf.yaml#/r_gps' 2.5
config://ekf.yaml#/r_gps = 2.5: applied, pending (group '(default)'); fw params commit writes it to the file
$ fw params set 'config://ekf.yaml#/r_gps' 5000
fw params set: box 'est': /workspaces/ekf_nav/config/ekf.yaml:1:1: /r_gps: 5000 is outside RANGE(0.0001, 1000)
$ fw params diff
config/ekf.yaml group '(default)'
  /r_gps: 1.0 -> 2.5
$ fw params discard
discarded: config/ekf.yaml /r_gps (2.5)
```

Quote the URI with single quotes, because `#` has a special meaning in the shell. Writing back preserves the file's comments; the previous file is kept in `.fw/history/`, and changes not yet confirmed are kept in `.fw/pending/`. A restart reads only the YAML files; pending changes are not applied automatically.

For a config file read by a sub-graph instance whose config pin takes an overrides file ([Graph file](../reference/graph-file.md)), name the instance by putting `<instance>:` before the URI. The change is pending in that instance's overrides file, and `fw params commit` writes it to the overrides file, not to the default file the sub-graph reads:

```text
$ fw params set slam:'config://orb_extractor.yaml#/nfeatures' 1000
slam:config://orb_extractor.yaml#/nfeatures = 1000: applied, pending (group '(default)'); fw params commit writes it to the instance's overrides file
$ fw params diff
config/slam.yaml group '(default)'
  /orb_extractor.yaml/nfeatures: (not in the file) -> 1000
```

`fw params diff`, `commit` and `discard` name the overrides file itself (`config://slam.yaml`) and do not take the `<instance>:` form. When the instance has no overrides file, `fw params set` says to connect one first.

## The form in the editor

In fw editor, select the `config://` node of a file. Its details are a form made from the structure that reads the file: each field with its `UNIT`, `RANGE` and `DESC`, in the structure's order and under the names of its groups.

- **Nothing that reads the file runs:** a value is written into the file at once, as [`fw params edit`](../reference/commands.md) does. Comments stay. A value equal to the `DEFAULT` is not written, and **Default** takes one that is there out of the file.
- **A box that reads it runs:** the value goes to the running box, as `fw params set` does, and the field says what the file still has. Commit or discard it in the toolbar's **unsaved params** list.
- A value outside `RANGE` or of another type is refused where it is typed.
- A key of the file that is no field of the structure, a misspelt one for example, is listed with **Take it out**.
- A file that is not there yet is made by the first value set, or by **Create with the defaults…**, which writes every field.

A file that several structures read has a part for each.

## Groups and persistence

`GROUP` puts fields into groups. A group is the smallest unit written back to the file: its fields are written back or discarded together. For example, the rotation and translation of an extrinsic calibration belong in one group, so that only half of it is never saved:

```cpp
FW_PARAMS(ControllerParams,
    GROUP("motion", PERSIST(ask),
          FIELD(mode, DESC("slow or fast")),
          FIELD(max_speed, RANGE(0, 500))),
    GROUP("debug", PERSIST(never),
          FIELD(verbose, DEFAULT(false))),
    FIELD(scale, DEFAULT(1.0)))
```

| Setting | Meaning |
|---|---|
| `PERSIST(ask)` | Changes made while running are written to the file only after confirmation. Ungrouped fields belong to the default group, which behaves the same way |
| `PERSIST(never)` | Valid for this run only and never written back; suited to debugging switches |
| `APPLY(immediate)` | New values proposed by an algorithm take effect without confirmation (see below) |

`fw params commit --group motion` writes back only the given group.

## Parameters proposed by an algorithm

Algorithms such as online calibration compute new parameter values. Connecting such an output to `config://` makes it a **proposal**:

```yaml
edges:
  - config://gain.yaml -> tune.gain
  - tune.proposal -> config://gain.yaml
```

A proposal does not take effect immediately. Like a change made with `fw params set`, it is listed by `fw params diff`, marked `proposed by an algorithm`, and is written to the file and takes effect only after `fw params commit`. Confirmation is skipped only when its group declares `APPLY(immediate)`.

## Hardware from the robot

A robot's hardware (a wheel's radius, the track, a motor's top speed) is not a parameter of the project: it is the robot's, written in its `robot.yaml` ([Simulation: the robot's hardware](sim.md#the-robots-hardware)). A block declares what it needs of it with `FW_HARDWARE`, in its own names and units:

```cpp
struct DriveGeometry { double wheel_radius = 0; double track = 0; double max_speed = 0; };
FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m")),
            FIELD(max_speed, UNIT("rad/s")))
```

- It is a `latest` input, as parameters are, and is connected from `robot://<robot>/hardware` only. A `config://` file cannot feed it.
- A field has no `DEFAULT` or `RANGE` and there are no `GROUP`s; a number field names its `UNIT` (`m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz 1`). These are compile errors.
- Fields are numbers, lists of numbers, `bool` or `std::string`. fw fills each from the robot's entry of its name (or the one the block's `hardware:` names) and converts it to the field's unit.
- It is read-only: `fw params set` and proposals do not reach it.
- `fw scaffold DriveGeometry --kind hardware --field wheel_radius:double:m ...` writes such a struct ([Tools](../reference/tools.md#fw-scaffold)). In the editor: the robot node's **New struct…**, or **New block…**'s kind **hardware**, where the robot's entries can be added as fields ([Sim](sim.md)).
