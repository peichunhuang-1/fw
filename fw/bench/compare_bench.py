#!/usr/bin/env python3
"""Compares two bench_report.json files (run_bench.py) metric by metric.

    bench/compare_bench.py <before.json> <after.json> [--threshold PCT] [--only REGEX] [--all] [--fail-on-regression]
                           [--json]

Every number under a case's metrics is a metric, named bench/case/path.to.number. A metric whose name says lower is
better (…_ns, …_kb, cpu…, overruns, late_starts, skipped, minflt, majflt, nivcsw, drops, errors) regressed when it
grew by more than the threshold (default 10%), improved when it shrank by as much; a throughput (msgs_per_s) the
other way round. Counts (count, windows, injected) are shown but never judged. Values under the noise floor (1 µs for …_ns, 64 kB for …_kb) are not judged either.

The hosts' fingerprints are compared first: different CPU, governor, kernel, PREEMPT_RT, build type or a container on
one side only make the comparison of little worth, and it says so. --fail-on-regression exits 1 when a metric
regressed (for CI); a report whose calibration failed is refused (exit 2).
"""

import argparse
import json
import re
import sys

LOWER_IS_BETTER = re.compile(
    r"(_ns|_kb|_bytes|cpu[a-z_]*|overruns|late_starts|skipped|minflt|majflt|nivcsw|drops?|errors?|allocs[a-z_]*|leak[a-z_]*)$"
)
HIGHER_IS_BETTER = re.compile(r"(^|\.)msgs_per_s$")
NOT_JUDGED = re.compile(
    r"(^|\.)(count|windows|injected|period_ns|window_ns|abs_threshold_ns|burned_ns|sigma|t_ns|tid|"
    r"found_ns|first_after_ns|pass|max_error_pct)$"
)
ENV_KEYS = [
    "cpu_model",
    "cpu_count",
    "cpu_governors",
    "kernel",
    "preempt_rt",
    "isolcpus",
    "nohz_full",
    "build_type",
    "container",
    "cap_sys_nice",
    "compiler_version",
    "glibc",
    "ros_distro",
    "host_id",
]


def flatten(prefix, v, out):
    if isinstance(v, bool):
        return
    if isinstance(v, (int, float)):
        out[prefix] = float(v)
    elif isinstance(v, dict):
        for k, x in v.items():
            if k in ("events",):  # burst events are a time line, not a metric
                continue
            flatten(f"{prefix}.{k}" if prefix else k, x, out)


def metrics(report):
    out, skipped = {}, {}
    for b in report.get("benches", []):
        r = b.get("result")
        if not r:
            continue
        for c in r.get("cases", []):
            key = f"{b['name']}/{c.get('name')}"
            if "skipped" in c:
                skipped[key] = c["skipped"]
                continue
            m = {}
            flatten("", c.get("metrics", {}), m)
            for k, v in m.items():
                out[f"{key}/{k}"] = v
    return out, skipped


def judge(name, before, after, threshold):
    leaf = name.rsplit("/", 1)[-1]
    if HIGHER_IS_BETTER.search(leaf):
        before, after = -before, -after
    elif NOT_JUDGED.search(leaf) or not LOWER_IS_BETTER.search(leaf.rsplit(".", 1)[-1]):
        return "info"
    floor = 1000 if leaf.endswith("_ns") else 64 if leaf.endswith("_kb") else 0
    if max(abs(before), abs(after)) < floor:
        return "noise"
    if before == 0:
        return "regressed" if after > 0 and after > floor else "same"
    change = (after - before) / abs(before) * 100
    if change > threshold:
        return "regressed"
    if change < -threshold:
        return "improved"
    return "same"


def fmt(v):
    if abs(v) >= 1e6:
        return f"{v:.4g}"
    return f"{v:.6g}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("before")
    ap.add_argument("after")
    ap.add_argument("--threshold", type=float, default=10.0, help="percent (default 10)")
    ap.add_argument("--only", help="only metrics whose name matches this regular expression")
    ap.add_argument("--all", action="store_true", help="show unchanged and unjudged metrics too")
    ap.add_argument("--fail-on-regression", action="store_true")
    ap.add_argument("--json", action="store_true", help="print the comparison as JSON")
    a = ap.parse_args()

    reports = []
    for path in (a.before, a.after):
        with open(path) as f:
            r = json.load(f)
        if r.get("schema") != "fw-bench-report/1":
            print(f"compare_bench: {path} is not a run_bench.py report (schema {r.get('schema')!r})", file=sys.stderr)
            return 2
        if not r.get("calibration", {}).get("ok"):
            print(f"compare_bench: {path}: its calibration failed; its numbers are not compared", file=sys.stderr)
            return 2
        reports.append(r)
    b, a2 = reports

    env_diff = []
    in_containers = all(r.get("env", {}).get("container") for r in reports)
    for k in ENV_KEYS:
        if k == "host_id" and in_containers:  # every container has a name of its own: the rest tells hosts apart
            continue
        x, y = b.get("env", {}).get(k), a2.get("env", {}).get(k)
        if x != y:
            env_diff.append((k, x, y))
    if b.get("profile") != a2.get("profile"):
        env_diff.append(("profile", b.get("profile"), a2.get("profile")))

    mb, sb = metrics(b)
    ma, sa = metrics(a2)
    only = re.compile(a.only) if a.only else None
    rows = []
    for name in sorted(set(mb) | set(ma)):
        if only and not only.search(name):
            continue
        if name not in mb or name not in ma:
            rows.append(
                {
                    "metric": name,
                    "before": mb.get(name),
                    "after": ma.get(name),
                    "verdict": "added" if name not in mb else "removed",
                }
            )
            continue
        v = judge(name, mb[name], ma[name], a.threshold)
        change = None if mb[name] == 0 else (ma[name] - mb[name]) / abs(mb[name]) * 100
        rows.append({"metric": name, "before": mb[name], "after": ma[name], "change_pct": change, "verdict": v})
    regressed = [r for r in rows if r["verdict"] == "regressed"]
    improved = [r for r in rows if r["verdict"] == "improved"]

    if a.json:
        print(
            json.dumps(
                {
                    "env_diff": [{"key": k, "before": x, "after": y} for k, x, y in env_diff],
                    "skipped_before": sb,
                    "skipped_after": sa,
                    "threshold_pct": a.threshold,
                    "rows": rows,
                    "regressed": len(regressed),
                    "improved": len(improved),
                },
                indent=1,
            )
        )
    else:
        print(
            f"before: {b['env'].get('fw_commit', '?')[:10]} {b.get('created')}   "
            f"after: {a2['env'].get('fw_commit', '?')[:10]} {a2.get('created')}   threshold {a.threshold:g}%"
        )
        if env_diff:
            print("hosts differ (the comparison is of little worth):")
            for k, x, y in env_diff:
                print(f"  {k}: {x!r} -> {y!r}")
        for k in sorted(set(sb) | set(sa)):
            if sb.get(k) != sa.get(k):
                print(f"  {k}: skipped {sb.get(k)!r} -> {sa.get(k)!r}")
        width = max([len(r["metric"]) for r in rows] + [10])
        for r in rows:
            if not a.all and r["verdict"] in ("same", "info", "noise"):
                continue
            ch = "" if r.get("change_pct") is None else f"{r['change_pct']:+.1f}%"
            bv = "-" if r["before"] is None else fmt(r["before"])
            av = "-" if r["after"] is None else fmt(r["after"])
            print(f"  {r['metric']:<{width}}  {bv:>12} -> {av:>12}  {ch:>9}  {r['verdict']}")
        print(f"{len(regressed)} regressed, {len(improved)} improved, {len(rows)} metrics")
    return 1 if (a.fail_on_regression and regressed) else 0


if __name__ == "__main__":
    sys.exit(main())
