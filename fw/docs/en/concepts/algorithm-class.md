[fw documentation](../README.md) › Concepts

# Algorithm: class form

A block that keeps state, or has two or more trigger sources, is registered as a class. The class's members are private to that block instance; as [Threads and reentrancy](basics.md#threads-and-reentrancy) explains, the handlers of one instance never run at the same time, so members need no locks.

## A single handler

With one trigger source, the registration is the same as in the function form, and the handler is `operator()`. `Keyframer` remembers the position of the previous keyframe and sends a new keyframe only after moving a certain distance:

```cpp
class Keyframer {
public:
    void operator()(const ekf_nav::EkfState& s, const ekf_nav::KeyframeParams& p, fw::Optional<ekf_nav::KeyPose>& kf) {
        if (have_ && std::hypot(s.x - lx_, s.y - ly_) < p.min_dist) return;
        have_ = true;
        lx_ = s.x;
        ly_ = s.y;
        kf = ekf_nav::KeyPose{++id_, s.x, s.y, s.yaw};
    }

private:
    bool have_ = false;
    double lx_ = 0, ly_ = 0;
    std::uint64_t id_ = 0;
};

FW_REGISTER_ALGORITHM_CLASS(Keyframer,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(4, drop_oldest)), ("params", ekf_nav::KeyframeParams, latest)),
    OUTPUTS(("kf", ekf_nav::KeyPose, STREAM(64))));
```

The block's registered name is the class name; the graph writes `kfr: { algorithm: Keyframer }`.

## Several handlers

The EKF has four triggering inputs and a timer, each handled differently: the IMU is used for prediction; wheel speed, GPS and the scan matcher's corrections are used for updates; and the timer outputs the state every 20 ms. Each trigger source then declares its own handler with an `ON` clause:

**`algorithms/Ekf/Ekf.cpp`** (excerpt)

```cpp
class Ekf {
public:
    void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last);
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const ekf_nav::EkfParams& p);
    void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p);
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const ekf_nav::EkfParams& p);
    void on_corr(const ekf_nav::Correction& c, const ekf_nav::EkfParams& p);
    void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
    void on_eos(EkfStatus& status);
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r);

private:
    ekf_nav::EkfState s_;
    double last_t_ = 0;
    std::uint64_t gps_ = 0, corr_ = 0;
};

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest), ("last", PoseWithCovarianceStamped, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_CONFIGURE(&Ekf::on_configure, USES("last")),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON(("corr", ekf_nav::Correction, trigger, QUEUE(8, drop_oldest)), &Ekf::on_corr, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    ON_EOS(&Ekf::on_eos, EMITS("status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
```

With several handlers, each handler must declare explicitly the ports and resources it uses:

| Clause | Meaning |
|---|---|
| `ON((port), &Cls::fn, ...)` | Data on this `trigger` port is handled by `fn` |
| `USES("a", "b")` | The `latest` ports `fn` reads, the resources it accesses, and the call ports it may call |
| `EMITS("x", "y")` | The outputs `fn` may send |

Anything not listed must not be used. This tells the framework each handler's dependencies, so that the load-time checks (cycles, the order in which data ends, resource access) work per handler instead of treating the block as a whole.

This form has several rules that differ from a single handler:

- `INPUTS` may contain only `latest` ports. `trigger` ports are written inside `ON(...)`, and `sync` ports inside `ON_SYNC(...)`.
- A declared `latest` port that no handler `USES`, and an output that no handler `EMITS`, are compile errors.
- The same `latest` port can be in several handlers' `USES`, and the same output in several handlers' `EMITS`.

A block's data is processed in **order of arrival**, regardless of port. The EKF therefore updates its state in the order in which IMU, wheel and GPS data actually arrive. The framework guarantees only order of arrival; a fusion that must reorder by timestamp (to handle late measurements) buffers and sorts them itself.

## Parameter order of handlers

The parameters of every kind of handler are bound by position, in the following order. Any of them may also start with `fw::Context&`.

| Handler | Parameter order |
|---|---|
| `ON` | The triggering input → `USES` in order → `EMITS` in order |
| `ON_SYNC` | Each `sync` input in order → `USES` → `EMITS` |
| `SYNC_TIMEOUT` | A `fw::Optional<const T&>` per `sync` port → `USES` → `EMITS` |
| `ON_PERIOD`, `ON_EOS` | `USES` → `EMITS` |
| A `CALLS` reply handler | `const fw::Reply<Srv>&` → `USES` → `EMITS` |
| `SERVES` | `const Srv::Request&` → `fw::Responder<Srv>` → `USES` → `EMITS` |
| `ON_CONFIGURE` and the other lifecycle callbacks | `USES` |

A call port listed in `USES` is only a permission and produces no parameter. `Ekf::on_period`, for example, has no `USES` and `EMITS` three outputs, so its parameters are the three outputs in order:

```cpp
ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status"))
void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status);
```

## ON_PERIOD

`ON_PERIOD` is a timer alongside data handling, with the same semantics as `PERIOD`; it also accepts `catchup`. The EKF uses a common arrangement: each `ON` only updates internal state, and `ON_PERIOD` outputs at a fixed rate, which makes the output rate independent of the sensors' rates.

## Detecting waiting time

Blocks are not reentrant, so while one handler runs for a long time, data on the block's other ports must wait. In every statistics window the framework checks the waiting time of each `trigger` port; if the 95th percentile exceeds the allowed value and the time was mostly taken by other handlers of the same block, it warns, for example:

```text
[warn] estimator: on_imu(imu) allowed wait 5.0 ms, p95 wait 38.0 ms over 200 samples / 1.0 s, occupied by on_features (mean 40.0 ms); consider splitting the high-rate work into its own block
```

The allowed value defaults to the mean interval between arrivals on that port, that is, it assumes each value should be processed before the next one arrives. The developer can set this threshold:

```cpp
ON(("imu", Imu, trigger), &F::on_imu, MAX_WAIT(20ms))            // warn beyond 20 ms
ON(("log", Log, trigger), &F::on_log, MAX_WAIT(fw::unbounded))   // never warn on this port
OPTIONS(MAX_WAIT(fw::unbounded))                                 // never warn on this block
```

The graph can also override it: `max_wait: { imu: 50ms }`. This warning is diagnostic only and does not change the block's health. When it appears, the high-rate work should usually be split into another block.

## Lifecycle callbacks and end of data

Lifecycle callbacks must be declared with macros; the framework does not detect them by member-function name:

| Callback | When it is called | Typical use |
|---|---|---|
| `ON_CONFIGURE` | Once at startup, before data starts flowing | Loading models, opening devices, allocating memory |
| `ON_ACTIVATE` | Before each start of execution | Resetting state |
| `ON_EOS` | After all upstream data has ended | Outputting final results |
| `ON_DEACTIVATE` | When stopping | Pausing devices |
| `ON_CLEANUP` | Last | Releasing resources |

Lifecycle callbacks can `USES` resources and `latest` ports, but data is not flowing yet at that point, so a `latest` port they use must be connected to a source that is guaranteed to have an initial value (`config://`, or a plugin output declared `GUARANTEED`); otherwise it must be declared `fw::Optional`. In `ON_CONFIGURE` the EKF reads the pose left by the previous run (from `state://`, [state://](files.md#state)); the first run has no such value, so the parameter is `fw::Optional`:

```cpp
void on_configure(fw::Optional<const PoseWithCovarianceStamped&> last) {
    if (last) {  // state:// from the previous run
        s_.x = last->pose.pose.position.x;
        s_.y = last->pose.pose.position.y;
    } else {
        s_.x = 10;  // where the simulated robot starts
    }
    s_.yaw = M_PI / 2;
}
```

`ON_EOS` is called only when the data has **really ended**, that is, after every `trigger` and `sync` upstream has sent its end signal. It can `USES` and `EMITS`. When a replay ends, the EKF prints its final statistics and sends a last state, for comparison in offline evaluation ([Offline evaluation and job mode](recording.md#offline-evaluation-and-job-mode)).

For a block connected to live sensors or ROS topics, `ON_EOS` is never called, because those sources never end; pressing Ctrl-C stops the graph, which is not an end of data, and triggers only `ON_DEACTIVATE` and `ON_CLEANUP`. `fw check` points out such `ON_EOS` callbacks that can never run at load time. Work that must be completed on stopping belongs in `ON_DEACTIVATE`.

A block that only buffers data in `ON` and processes it in `ON_PERIOD` needs one more consideration: when the block ends, its timer stops first and `ON_EOS` is called afterwards, so the last unprocessed data must be processed in `ON_EOS`.

## ON_SYNC and SYNC_TIMEOUT

The class form declares a group of `sync` ports with `ON_SYNC`, and can declare a matching-timeout handler with `SYNC_TIMEOUT`. It is called when one port has data but no matching data arrives within the time limit; ports that have data have a value, and the others are empty.

```cpp
struct PairBlock {
    void on_pair(const Reading& a, const Reading& b, double& out) { out = a.celsius + b.celsius; }
    void on_lonely(fw::Optional<const Reading&> a, fw::Optional<const Reading&> b, fw::Optional<double>& out) {
        if (a) out = a->celsius;   // degrade, report, or drop
    }
};

FW_REGISTER_ALGORITHM_CLASS(PairBlock,
    OUTPUTS(("out", double)),
    ON_SYNC((("a", Reading), ("b", Reading)), &PairBlock::on_pair, EMITS("out")),
    SYNC_TIMEOUT(200ms, &PairBlock::on_lonely, EMITS("out")),
    OPTIONS(SYNC_EXACT));
```

Ports inside `ON_SYNC` need no `sync`, but the whole group is wrapped in one more pair of parentheses. Without `SYNC_TIMEOUT` there is no timeout; unmatched data is discarded according to the queue policy and counted in the statistics.

### Several sync groups

A block can have several `ON_SYNC` clauses. Each is a group of its own, with its own matching, queues, timeout and statistics:

```cpp
class StereoOdometry {
public:
    void on_images(const fw::Image& left, const fw::Image& right, fw::Optional<Pose>& pose);
    void on_wheels(const Wheel& wheel, const Gyro& gyro, fw::Optional<Pose>& pose);
    void on_still(fw::Optional<const Wheel&> wheel, fw::Optional<const Gyro&> gyro);

private:
    Filter filter_;   // one state, updated by both groups
};

FW_REGISTER_ALGORITHM_CLASS(StereoOdometry,
    OUTPUTS(("pose", Pose)),
    ON_SYNC((("left", fw::Image), ("right", fw::Image)), &StereoOdometry::on_images, EMITS("pose"), SYNC_EXACT),
    ON_SYNC((("wheel", Wheel), ("gyro", Gyro)), &StereoOdometry::on_wheels, EMITS("pose"), SYNC_SLOP(5ms)),
    SYNC_TIMEOUT(200ms, &StereoOdometry::on_still));
```

- Each group can give its own `SYNC_EXACT` or `SYNC_SLOP(t)` in its `ON_SYNC`. A group that gives neither uses the one in `OPTIONS`; with none there either, matching is approximate with no limit.
- With two or more `ON_SYNC` clauses, a `SYNC_TIMEOUT` comes right after the `ON_SYNC` whose group it waits for. A group without one never times out.
- A port belongs to one group: a value is matched once.
- Whichever group is complete first is handled first, and one handler runs at a time, so member variables need no lock.

Write a block this way when both groups update **the same state**: the filter above is updated in the order in which the two kinds of pairs become complete. Split into two blocks, the state would have to be a shared resource, and scheduling would decide the order of the updates. When the groups share no state, two blocks are simpler and can run at the same time.
