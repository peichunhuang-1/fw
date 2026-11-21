[fw documentation](../README.md) › Concepts

# Cycles and feedback

Feedback is common in robot systems: scan matching depends on the current pose, and the correction it computes in turn corrects the pose. fw allows cycles in a graph but requires them to follow a few rules, which guarantee that a cycle neither triggers endlessly nor leaves its blocks waiting for each other at startup.

The `est` box of `ekf_nav` contains such a cycle:

```text
ekf ─ state ─► deskew.pose (latest)        deskew ─ scan ─► match ─ corr ─► ekf.corr (trigger)
```

```yaml
edges:
  - ekf.state   -> [deskew.pose, kfr.state, tfm.state]
  - lidar.cloud -> deskew.cloud
  - deskew.scan -> [match.scan, paint.scan]
  - match.corr  -> ekf.corr
```

The cycle is valid because `deskew.pose` is a `latest` port: a pose update does not trigger `deskew`, so the cycle is cut there. And because the port declares `INIT(ekf_nav::EkfState{})`, `deskew` can run when the first point cloud arrives even if the EKF has not output anything yet, so `deskew` waiting for a pose while the pose correction waits for `deskew` cannot occur.

The rules checked at load time are listed below. On a violation, both `fw check` and `fw launch` report an error and name the connections of the cycle:

| Rule | Purpose |
|---|---|
| R1 A cycle has at least one connection to a `latest` port | Prevents endless triggering |
| R2 A `latest` port on a cycle has an `INIT`, or the handler reading it declares it `fw::Optional` | Prevents waiting for each other at startup |
| R3 A `sync` port must not be on a cycle | Data on a cycle can never be aligned |
| R5 A warning when a `trigger` connection on a cycle has queue depth 1 | Feedback events may be replaced by newer events |

These checks work per handler. The EKF's `on_corr` only updates state and sends no output (it has no `EMITS`), so the connection `match.corr -> ekf.corr` ends at `on_corr` and does not continue through the EKF into another cycle. This is one of the reasons blocks with several handlers must declare `USES` and `EMITS`.

Feedback data is always out of date: a correction is computed from an earlier pose. Outputs inherit the triggering input's timestamp, from which the receiver can tell which moment a correction refers to; how to handle it is up to the algorithm.
