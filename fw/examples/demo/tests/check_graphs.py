"""Each graph of this project, run with fw launch, and what it wrote compared with what it should have written.

Run it with the project built and sourced:  python3 tests/check_graphs.py <this folder>
It works in a copy of the project, on a ROS domain of its own.
"""

import contextlib
import json
import math
import os
import pathlib
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import rclpy
from std_msgs.msg import Float64
from std_srvs.srv import Trigger

failures = []


def check(cond, what):
    print(("ok:   " if cond else "FAIL: ") + what, flush=True)
    if not cond:
        failures.append(what)


scratch = pathlib.Path(tempfile.mkdtemp(prefix="demo_graphs_"))
project = scratch / "demo"
shutil.copytree(
    sys.argv[1], project, ignore=shutil.ignore_patterns("build", "install", "log", ".fw", "bags", "data", "out")
)
os.environ["ROS_DOMAIN_ID"] = str(random.randint(1, 101))
env = dict(os.environ, XDG_RUNTIME_DIR=str(scratch / "run"))
(scratch / "run").mkdir(mode=0o700)


def numbers(name):
    return [float(line) for line in (project / "csv" / name).read_text().split()]


def averages(values, window):
    last = [values[max(0, i + 1 - window) : i + 1] for i in range(len(values))]
    return [sum(x) / len(x) for x in last]


def close(got, want):
    return len(got) == len(want) and all(abs(a - b) < 1e-9 for a, b in zip(got, want))


def job(graph):
    """Runs a graph that ends by itself."""
    r = subprocess.run(
        ["fw", "launch", f"graphs/{graph}.graph.yaml"],
        cwd=project,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=60,
    )
    check(r.returncode == 0, f"{graph}: ends by itself, exit 0" + ("" if r.returncode == 0 else f"\n{r.stdout}"))


@contextlib.contextmanager
def running(graph, crash=None):
    """Runs a graph until the end of the block, and stops it as Ctrl-C does; crash(): the process to kill instead."""
    log = scratch / f"{graph}.log"
    with log.open("w") as out:
        p = subprocess.Popen(
            ["fw", "launch", f"graphs/{graph}.graph.yaml"],
            cwd=project,
            env=env,
            stdout=out,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        try:
            yield
        finally:
            if crash:
                os.kill(crash(), signal.SIGKILL)
            else:
                os.killpg(p.pid, signal.SIGINT)
            try:
                rc = p.wait(30)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                rc = p.wait()
                check(False, f"{graph}: did not stop within 30 s")
    said = f"\n{log.read_text()}"
    if crash:
        check(rc != 0, f"{graph}: fw launch says that its box crashed: exit {rc}" + ("" if rc else said))
    else:
        check(rc == 0, f"{graph}: stops cleanly" + ("" if rc == 0 else f", not with {rc}{said}"))


def until(what, ready, seconds=30):
    end = time.monotonic() + seconds
    while not ready():
        if time.monotonic() > end:
            check(False, f"{what}: not within {seconds} s")
            return False
        time.sleep(0.05)
    return True


def lines(path):
    return path.read_text().count("\n") if path.exists() else 0


sine = [math.sin(2 * math.pi * i / 100) for i in range(200)]  # config/sine.yaml

# Chapters 02 and 04: every value of the driver, and the average of the last five
job("average")
check(close(numbers("sine.csv"), sine), "average: the 200 values of the sine")
check(close(numbers("average.csv"), averages(sine, 5)), "average: the average of the last 5 of them")

# Chapter 03: the motor is behind its target and never faster than it can
with running("motor"):
    partial = project / "csv" / "motor_speed.csv.partial"
    until("motor: 400 reads", lambda: lines(partial) >= 400)
speed = numbers("motor_speed.csv")
check(len(speed) >= 400 and speed[0] == 0, "motor: it starts at rest")
check(1.3 < max(speed) < 1.5 and -1.5 < min(speed) < -1.3, f"motor: below 1.5 rad/s: {min(speed)} to {max(speed)}")

# Chapter 05: a recording in place of the driver gives the same average, to the last digit
job("record")
(project / "bags").mkdir()
shutil.copy(project / "out" / "sine.mcap", project / "bags" / "sine.mcap")
job("replay")
check(
    numbers("replayed.csv") == numbers("recorded.csv") and close(numbers("recorded.csv"), sine), "replay: every value"
)
check(numbers("replayed_average.csv") == numbers("average.csv"), "replay: the same average as with the driver")

# Chapter 06: a file of numbers in, their average out; a new window and a new file while it runs
given = numbers("input.csv")
partial = project / "csv" / "smooth.csv.partial"
with running("smooth"):
    if until("smooth: the average of the file", lambda: lines(partial) == len(given)):
        (project / "csv" / "input.csv").write_text("100\n200\n")
        until("smooth: the average of the new file", lambda: lines(partial) == len(given) + 2)
check(
    close(numbers("smooth.csv"), averages([*given, 100, 200], 5)),
    f"smooth: the average of the file, then of what was saved over it: {numbers('smooth.csv')}",
)

# Chapter 07: the tree counts the values above its limit, and nothing else
job("threshold")
above = sum(x > 0.5 for x in numbers("sine.csv"))
check(numbers("total.csv") == list(range(1, above + 1)) and above > 50, f"threshold: {above} values above 0.5")

# Chapter 08: what others publish comes in, the average goes out, and a service starts it over
rclpy.init()
node = rclpy.create_node("demo_check")
means = []
node.create_subscription(Float64, "/mean", lambda m: means.append(m.data), 10)
values = node.create_publisher(Float64, "/value", 10)
reset = node.create_client(Trigger, "/reset_average")


def spin_until(what, ready, seconds=30):
    def turn():
        rclpy.spin_once(node, timeout_sec=0.05)
        return ready()

    return until(what, turn, seconds)


def send(x):
    """Publishes a value and waits for its average."""
    had = len(means)
    values.publish(Float64(data=float(x)))
    return means[-1] if spin_until(f"ros: the average after {x}", lambda: len(means) > had) else None


def through():
    """Publishes zeros until an average comes back. A subscriber can miss what is sent in its first moments."""
    values.publish(Float64(data=0.0))
    for _ in range(4):
        rclpy.spin_once(node, timeout_sec=0.05)
    return len(means) > 0


def start_over():
    """Calls the reset service; its answer."""
    answer = reset.call_async(Trigger.Request())
    return answer.result() if spin_until("ros: the answer of the reset", answer.done) else None


with running("ros"):
    there = spin_until(
        "ros: its topics and service",
        lambda: (
            values.get_subscription_count() == 1 and node.count_publishers("/mean") == 1 and reset.service_is_ready()
        ),
    )
    if there and until("ros: an average", through):
        values.publish(Float64(data=1000.0))  # the last of these: the averages of all the zeros come before its own
        spin_until("ros: the average after 1000", lambda: means[-1] > 0)
        r = start_over()
        check(r is not None and r.success, f"ros: the reset: {r}")
        got = [send(x) for x in (1, 2, 6)]
        check(got == [1, 1.5, 3], f"ros: the averages of 1, 2, 6: {got}")
        r = start_over()
        check(r is not None and r.message == "3 value(s) cleared", f"ros: the reset says how many it cleared: {r}")
        check(send(10) == 10, "ros: after the reset it starts over")
node.destroy_node()
rclpy.shutdown()

# Chapter 09: the log grows from run to run; after a crash that cut it off, the last good copy is used
log = project / "data" / "log.csv"
job("log")
job("log")
rows = [line.split(",") for line in log.read_text().splitlines()]
check([len(r) for r in rows] == [2] * 400, f"log: two runs of 200 rows: {len(rows)}")
check(close([float(r[1]) for r in rows], sine * 2), "log: the values")
times = [tuple(int(x) for x in r[0].split(".")) for r in rows]
check(all(a < b for a, b in zip(times, times[1:])), "log: each later than the one before")
good = log.read_text()
state = project / "data" / "log.csv.backups" / "state.json"  # fw's: who has the file open
with running("log", crash=lambda: json.loads(state.read_text())["pid"]):
    until("log: a row of a third run", lambda: lines(log) > 400)
with log.open("a") as f:
    f.write("12.000000001,0.")  # what a crash in the middle of a write leaves
job("log")
after = log.read_text()
check(
    after.startswith(good) and after.count("\n") == 600, f"log: goes on from the last good copy: {after.count(chr(10))}"
)

# Chapter 10: a block that reports: one line when the value goes outside its limits, one when it is back
said = scratch / "range.log"
with running("range"):
    until("range: outside twice", lambda: said.read_text().count("reports degraded") >= 2)
reports = re.findall(r"block 'check' reports (\w+)", said.read_text())
check(
    len(reports) >= 3 and reports == (["degraded", "ok"] * len(reports))[: len(reports)],
    f"range: in turn outside and back: {reports}",
)
check("reports degraded: the value is outside its limits" in said.read_text(), "range: with its message")

shutil.rmtree(scratch, ignore_errors=True) if not failures else print(f"logs: {scratch}")
sys.exit(1 if failures else 0)
