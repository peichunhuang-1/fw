#!/usr/bin/env python3
"""Runs fw's benchmark suite and writes one bench_report.json.

    bench/run_bench.py [--build <dir>] [--profile quick|standard|soak] [--suite <name>]... [-o bench_report.json]
                       [--allow-debug] [--soak-hours H] [--list]

Every report carries the host's fingerprint (CPU, governor, kernel and PREEMPT_RT, isolcpus / nohz_full, memory,
compiler, glibc, ROS distro, fw's commit and ABI tag, container, CAP_SYS_NICE and memlock limits), so two reports
are only compared when their hosts agree (compare_bench.py says when they do not). bench_calibrate runs first: when
the instruments fail their own check on this host, the report says so (calibration.ok false) and run_bench exits 2.

A benchmark is a program in the build folder. One that prints "BENCH_JSON {...}" (or writes the file named by
FW_BENCH_JSON, as bench_common.hpp's Report does) is read as structured results; the older ones (bench_hot, bench_tap,
bench_fusion) are kept as text. A suite whose program is not built yet is reported as skipped, with why.

Profiles: quick (about 10 minutes, before and after a change), standard (20-30 minutes, before a release),
soak (1-24 hours, --soak-hours).

In a container, give it what the suites measure: realtime scheduling and memory locking for bench_group_rt's G3-G8
(and bench_ros2_control's; without them those cases are reported skipped), and /dev/shm for bench_crossbox's multi-MB shared memory rings:

    docker run --cap-add SYS_NICE --ulimit rtprio=99 --ulimit memlock=-1 --shm-size=1g ...

bench_crossbox needs ROS 2 and fw_msgs sourced (fw/docker/test.sh's environment).
"""

import argparse
import datetime
import hashlib
import json
import os
import platform
import re
import resource
import shutil
import subprocess
import sys
import tempfile
import time

SCHEMA = "fw-bench-report/1"
HERE = os.path.dirname(os.path.abspath(__file__))
FW_ROOT = os.path.dirname(HERE)

# name -> (program, args per profile, the suite it belongs to, whether it writes a report as JSON)
# A profile missing from the args map does not run that benchmark.
SUITES = {
    "calibrate": (
        "bench_calibrate",
        {"quick": ["--seconds", "3"], "standard": ["--seconds", "10"], "soak": ["--seconds", "10"]},
        "calibration",
        True,
    ),
    # Suite 1: stability and real-time
    "group_rt": (
        "bench_group_rt",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite1",
        True,
    ),
    # The same loop under ros2_control, to compare with group_rt (built only with ros2_control installed)
    "ros2_control": (
        "bench_ros2_control",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite1",
        True,
    ),
    "intrabox": (
        "bench_intrabox",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite1",
        True,
    ),
    "crossbox": (
        "bench_crossbox",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite1",
        True,
    ),
    # Suite 2: memory
    "memory_audit": (
        "bench_memory_audit",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite2",
        True,
    ),
    "memory_soak": ("bench_memory_soak", {"soak": []}, "suite2", True),
    # Suite 3 and 4: CPU
    "cpu_preload": (
        "bench_cpu_preload",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite3",
        True,
    ),
    "cpu_sustained": (
        "bench_cpu_sustained",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite3",
        True,
    ),
    "cpu_burst": (
        "bench_cpu_burst",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"], "soak": ["--profile", "soak"]},
        "suite4",
        True,
    ),
    "codec": (
        "bench_codec",
        {"quick": ["--profile", "quick"], "standard": ["--profile", "standard"]},
        "suite3",
        True,
    ),
    # One question each, answered in text
    "hot": ("bench_hot", {"standard": []}, "text", False),
    "tap": ("bench_tap", {"standard": []}, "text", False),
    "fusion": ("bench_fusion", {"standard": []}, "text", False),
}


def sh(cmd, default=""):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=20).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return default


def read(path, default=""):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


def cmake_cache(build):
    out = {}
    for line in read(os.path.join(build, "CMakeCache.txt")).splitlines():
        m = re.match(r"^([A-Za-z_0-9]+):[A-Z_]+=(.*)$", line)
        if m:
            out[m.group(1)] = m.group(2)
    return out


def cpu_model():
    if sys.platform.startswith("linux"):
        for line in read("/proc/cpuinfo").splitlines():
            if line.startswith("model name") or line.startswith("Model"):
                return line.split(":", 1)[1].strip()
    if sys.platform == "darwin":
        return sh(["sysctl", "-n", "machdep.cpu.brand_string"])
    return platform.processor()


def mem_total_kb():
    for line in read("/proc/meminfo").splitlines():
        if line.startswith("MemTotal:"):
            return int(line.split()[1])
    if sys.platform == "darwin":
        v = sh(["sysctl", "-n", "hw.memsize"])
        return int(v) // 1024 if v.isdigit() else None
    return None


def governors():
    gov = set()
    base = "/sys/devices/system/cpu"
    try:
        for d in os.listdir(base):
            if re.match(r"cpu\d+$", d):
                g = read(os.path.join(base, d, "cpufreq/scaling_governor"))
                if g:
                    gov.add(g)
    except OSError:
        pass
    return sorted(gov)


def capabilities():
    """CAP_SYS_NICE (bit 23) and CAP_IPC_LOCK (bit 14) in the effective set, on Linux"""
    for line in read("/proc/self/status").splitlines():
        if line.startswith("CapEff:"):
            eff = int(line.split()[1], 16)
            return {"cap_sys_nice": bool(eff >> 23 & 1), "cap_ipc_lock": bool(eff >> 14 & 1)}
    return {"cap_sys_nice": None, "cap_ipc_lock": None}


def limit(which):
    try:
        soft, hard = resource.getrlimit(which)

        def f(v):
            return None if v == resource.RLIM_INFINITY else v

        return {"soft": f(soft), "hard": f(hard)}
    except (ValueError, OSError):
        return None


def in_container():
    if os.path.exists("/.dockerenv") or os.path.exists("/run/.containerenv"):
        return True
    cg = read("/proc/1/cgroup")
    return any(k in cg for k in ("docker", "kubepods", "containerd", "lxc"))


def abi_version():
    m = re.search(r"#define FW_ABI_VERSION\s+([0-9]+)", read(os.path.join(FW_ROOT, "include", "fw", "descriptor.hpp")))
    return int(m.group(1)) if m else None


def fingerprint(build, cache):
    cmdline = read("/proc/cmdline")
    kernel_v = platform.version()

    def git(*a):
        return sh(["git", "-C", FW_ROOT, *a])

    compiler = cache.get("CMAKE_CXX_COMPILER", "")
    libc = platform.libc_ver()
    return {
        "host_id": hashlib.sha256(platform.node().encode()).hexdigest()[:12],  # tells hosts apart without naming them
        "os": platform.system(),
        "arch": platform.machine(),
        "cpu_model": cpu_model(),
        "cpu_count": os.cpu_count(),
        "cpu_governors": governors(),
        "kernel": platform.release(),
        "kernel_version": kernel_v,
        "preempt_rt": "PREEMPT_RT" in kernel_v or read("/sys/kernel/realtime") == "1",
        "isolcpus": (re.search(r"isolcpus=(\S+)", cmdline) or [None, None])[1],
        "nohz_full": (re.search(r"nohz_full=(\S+)", cmdline) or [None, None])[1],
        "mem_total_kb": mem_total_kb(),
        "compiler": compiler,
        "compiler_version": sh([compiler, "--version"]).splitlines()[0] if compiler and shutil.which(compiler) else "",
        "glibc": libc[1] if libc[0] == "glibc" else None,
        "build_type": cache.get("CMAKE_BUILD_TYPE", ""),
        "build_dir": os.path.abspath(build),
        "ros_distro": os.environ.get("ROS_DISTRO"),
        "fw_commit": git("rev-parse", "HEAD"),
        "fw_dirty": bool(git("status", "--porcelain", "--untracked-files=no")),
        "fw_abi_version": abi_version(),
        "container": in_container(),
        **capabilities(),
        "rlimit_memlock": limit(resource.RLIMIT_MEMLOCK),
        "rlimit_rtprio": limit(getattr(resource, "RLIMIT_RTPRIO", -1)) if hasattr(resource, "RLIMIT_RTPRIO") else None,
        "python": platform.python_version(),
    }


def run_one(build, name, program, args, timeout):
    exe = os.path.join(build, program)
    entry = {"name": name, "program": program, "args": args}
    if not os.path.exists(exe):
        entry["skipped"] = "not built (" + program + ")"
        return entry
    with tempfile.NamedTemporaryFile(prefix="fw_bench_", suffix=".json", delete=False) as tf:
        json_path = tf.name
    env = dict(os.environ, FW_BENCH_JSON=json_path)
    env["PATH"] = build + os.pathsep + env.get("PATH", "")  # fw_container starts fw_agent from the PATH
    t0 = time.monotonic()
    try:
        p = subprocess.run([exe, *args], capture_output=True, text=True, timeout=timeout, env=env, cwd=build)
        entry["exit_code"] = p.returncode
        out = p.stdout
        entry["stderr_tail"] = p.stderr[-4000:]
    except subprocess.TimeoutExpired as e:
        entry["exit_code"] = None
        entry["timeout_s"] = timeout
        out = e.stdout.decode() if isinstance(e.stdout, bytes) else (e.stdout or "")
    entry["wall_s"] = round(time.monotonic() - t0, 3)
    result = None
    text = read(json_path)
    os.unlink(json_path)
    if text:
        result = json.loads(text)
    else:
        for line in out.splitlines():
            if line.startswith("BENCH_JSON "):
                result = json.loads(line[len("BENCH_JSON ") :])
    if result is not None:
        entry["result"] = result
    entry["stdout"] = "\n".join(line for line in out.splitlines() if not line.startswith("BENCH_JSON "))[-20000:]
    return entry


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.path.join(FW_ROOT, "build"), help="the build folder (default fw/build)")
    ap.add_argument("--profile", choices=["quick", "standard", "soak"], default="quick")
    ap.add_argument("--suite", action="append", default=[], help="run only these benchmarks (repeatable); see --list")
    ap.add_argument("-o", "--out", default="bench_report.json")
    ap.add_argument("--allow-debug", action="store_true", help="write a report from a build that is not Release")
    ap.add_argument("--soak-hours", type=float, default=1.0)
    ap.add_argument("--timeout", type=float, default=None, help="per benchmark, seconds (default by profile)")
    ap.add_argument("--list", action="store_true", help="list the benchmarks and exit")
    a = ap.parse_args()

    if a.list:
        for name, (prog, args, suite, _structured) in SUITES.items():
            built = os.path.exists(os.path.join(a.build, prog))
            print(f"{name:14} {suite:12} {prog:22} profiles: {','.join(args):22} {'built' if built else 'not built'}")
        return 0

    cache = cmake_cache(a.build)
    if not cache:
        print(f"run_bench: {a.build} is not a CMake build folder (no CMakeCache.txt)", file=sys.stderr)
        return 1
    build_type = cache.get("CMAKE_BUILD_TYPE", "")
    release = build_type in ("Release", "RelWithDebInfo")
    if not release and not a.allow_debug:
        print(
            f"run_bench: {a.build} is a '{build_type or 'no build type'}' build; benchmark numbers come from a Release "
            "build (cmake -DCMAKE_BUILD_TYPE=Release). --allow-debug writes the report anyway, marked release: false.",
            file=sys.stderr,
        )
        return 1

    unknown = [s for s in a.suite if s not in SUITES]
    if unknown:
        print("run_bench: unknown benchmark " + ", ".join(unknown) + " (see --list)", file=sys.stderr)
        return 1
    names = a.suite or [n for n, (_, args, _, _) in SUITES.items() if a.profile in args]
    if "calibrate" not in names:
        names.insert(0, "calibrate")  # the instruments are checked first, always

    timeout = a.timeout or {"quick": 600, "standard": 3600, "soak": a.soak_hours * 3600 + 600}[a.profile]
    report = {
        "schema": SCHEMA,
        "created": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "profile": a.profile,
        "release": release,
        "env": fingerprint(a.build, cache),
        "benches": [],
    }
    print(
        f"run_bench: profile {a.profile}, {len(names)} benchmark(s), build {a.build} ({build_type or 'no build type'})"
    )
    for name in names:
        prog, args, suite, structured = SUITES[name]
        bargs = list(args.get(a.profile, args.get("standard", [])))
        if a.profile == "soak" and name == "memory_soak":
            bargs += ["--hours", str(a.soak_hours)]
        print(f"== {name} ({prog} {' '.join(bargs)})", flush=True)
        entry = run_one(a.build, name, prog, bargs, timeout)
        entry["suite"] = suite
        if "skipped" in entry:
            print("   skipped: " + entry["skipped"])
        else:
            for line in entry.get("stdout", "").splitlines()[-30:]:
                print("   " + line)
            if structured and "result" not in entry:
                entry["error"] = "printed no BENCH_JSON result"
                print("   error: " + entry["error"])
            if entry.get("exit_code") not in (0, None) and name != "calibrate":
                entry.setdefault("error", f"exit code {entry['exit_code']}")
        report["benches"].append(entry)

    cal = next((b for b in report["benches"] if b["name"] == "calibrate"), None)
    cal_ok = bool(cal and cal.get("exit_code") == 0 and "result" in cal)
    report["calibration"] = {
        "ok": cal_ok,
        "why": None if cal_ok else (cal or {}).get("skipped") or "bench_calibrate failed its checks",
    }
    with open(a.out, "w") as f:
        json.dump(report, f, indent=1, sort_keys=False)
        f.write("\n")
    print(f"run_bench: wrote {a.out}" + ("" if cal_ok else " (calibration FAILED: numbers are not trustworthy here)"))
    return 0 if cal_ok else 2


if __name__ == "__main__":
    sys.exit(main())
