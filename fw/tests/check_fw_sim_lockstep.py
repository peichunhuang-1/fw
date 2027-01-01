"""The sim target's lockstep (sim-protocol.md), with the mock world tools/fw_sim_mock.py: two boxes, the commands of
one crossing to the other, its actuator writing the world through a device bridge, whose reads come back. The world
steps only once both boxes are done, so two runs give the same readings, message for message, also when one machine
is slower and uneven, and when the world opened in realtime and took lockstep from the boxes' hello. A reset in
lockstep starts the steps over, and nothing of one epoch comes in the next: the actuators' stop values arrive before
the world starts over, and so does a reading that is late when it resets; also when it resets again as soon as it has
started. A message the world sent and that never arrives holds its step for step_timeout, is reported lost, and the
run goes on. A world that subscribes to the boxes' done and commands only after their hello loses neither: a box's
first done waits for them.

Lockstep waits for the world and the boxes, not for an observer: what a box sends before DDS matched this node is lost
to it. So the box keeps its readings for whoever comes later (transient_local), and this node comes later in every run,
once they have begun (docs/plans/issues/2027-01-01-sim-observer-misses-first-messages.md).

usage: check_fw_sim_lockstep.py <fw> <fw_container> <build dir> <scratch dir> <source dir>
"""

import os
import pathlib
import shutil
import signal
import subprocess
import sys
import time

import rclpy
from checks import check, finish
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from sensor_msgs.msg import Imu, JointState

fw, fw_container, build_dir, scratch, source = sys.argv[1:6]
N = 120  # readings compared between the runs


shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample_ros", "--prefix", prefix],
    capture_output=True,
    text=True,
)
check(r.returncode == 0, f"install: {r.stderr}")
env = dict(os.environ)
env["AMENT_PREFIX_PATH"] = prefix + ":" + env.get("AMENT_PREFIX_PATH", "")
env["PATH"] = os.path.dirname(fw_container) + ":" + env["PATH"]
os.makedirs(os.path.join(scratch, "run"))
env["XDG_RUNTIME_DIR"] = os.path.join(scratch, "run")
env["FW_AGENT_BIN"] = os.path.join(build_dir, "fw_agent")

robot = os.path.join(source, "tests", "fixtures", "sim", "rover")
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
pathlib.Path(project, "package.xml").write_text("<package/>")
graph = os.path.join(project, "graphs", "rover.graph.yaml")
graph_text = f"""version: 1
ros_distro: humble
robots:
  rover: {{ kind: rover, path: {robot} }}
sim: {{ mode: lockstep }}
boxes:
  plan:
    blocks:
      wave: {{ algorithm: JsWave }}
  ctl:
    blocks:
      act:      {{ algorithm: JsCmd }}
      wheels:   {{ device: WheelJs, sim: {{ speeds: joints, cmd: wheels }} }}
      seen:     {{ ros: js_out, topics: {{ js: {{ topic: /fwsim/speeds, qos: {{ durability: transient_local, depth: 10000 }} }} }} }}
      imu:      {{ driver: imu_serial, sim: {{ imu: imu }} }}
      imu_seen: {{ ros: imu_out, topics: {{ imu: /fwsim/imu }} }}
edges:
  - wave.out -> act.cmd
  - act.out -> wheels.cmd
  - wheels.speeds -> seen.js
  - imu.imu -> imu_seen.imu
"""
pathlib.Path(graph).write_text(graph_text)
# For the world that subscribes late: the boxes wait for it far longer than it takes
graph_late = os.path.join(project, "graphs", "rover_late.graph.yaml")
pathlib.Path(graph_late).write_text(
    graph_text.replace("sim: { mode: lockstep }", "sim: { mode: lockstep, step_timeout: 10s }")
)

for g in (graph, graph_late):
    r = subprocess.run([fw, "check", g], capture_output=True, text=True, env=env)
    check(r.returncode == 0, f"fw check {g}: {r.returncode} {r.stderr}")

rclpy.init()
node = rclpy.create_node("fw_sim_lockstep_test")
got = {"speeds": [], "imu": []}
KEPT = QoSProfile(depth=10000, reliability=ReliabilityPolicy.RELIABLE, durability=DurabilityPolicy.TRANSIENT_LOCAL)
node.create_subscription(Imu, "/fwsim/imu", lambda m: got["imu"].append(m), QoSProfile(depth=1000))


def spin_until(pred, seconds):
    end = time.time() + seconds
    while time.time() < end and not pred():
        rclpy.spin_once(node, timeout_sec=0.02)
    return pred()


def stamp(m):
    return m.header.stamp.sec * 1000000000 + m.header.stamp.nanosec


def readings(msgs):
    return [(stamp(m), tuple(round(p, 9) for p in m.position)) for m in msgs[:N]]


def differ(x, y, tag):
    """Why the readings of run a and of run `tag` differ: where they part, the stamps of both runs, and the end of the
    logs of both runs' world and ctl box. CI keeps the whole logs (the artifact ctest-logs-<arch>)."""

    def back(r):
        return [i for i in range(1, len(r)) if r[i][0] < r[i - 1][0]]

    first = next((i for i, (p, q) in enumerate(zip(x, y)) if p != q), min(len(x), len(y)))
    out = [
        f"they part at reading {first} of {len(x)}/{len(y)}: {list(zip(x, y))[first : first + 5]}",
        f"stamps (ms) a: {[r[0] // 1000000 for r in x]}",
        f"stamps (ms) {tag}: {[r[0] // 1000000 for r in y]}",
        f"stamps going back: a {back(x)}, {tag} {back(y)}",
    ]
    for t in ("a", tag):
        for n in ("world", "ctl"):
            path = os.path.join(scratch, f"{t}.{n}.log")
            out.append(
                "-- {} (end):\n{}".format(
                    os.path.basename(path), pathlib.Path(path).read_text()[-1500:] if os.path.exists(path) else "(none)"
                )
            )
    return "\n".join(out)


def start_over(tag, world, how):
    """Resets the running world: the first N readings of the new epoch. how: "reset"; "reset twice", the second as soon
    as the first has started; "reset unseen", when a step's joint states are still on their way and the boxes have not
    seen that step."""

    def tell(command):
        world.stdin.write(command + "\n")
        world.stdin.flush()

    late = how == "reset unseen"
    if late:
        tell("late /r1/joints 0.3")
    # Readings of the steps before the reset may still be queued here (not yet spun) when it is sent: the new
    # epoch starts at the first reading whose stamp goes back
    last = stamp(got["speeds"][-1])
    got["speeds"].clear()
    tell(how)

    def new_epoch():
        prev = last
        for i, m in enumerate(got["speeds"]):
            if stamp(m) < prev:
                return got["speeds"][i:]
            prev = stamp(m)
        return []

    if late:
        check(spin_until(new_epoch, 30), f"{tag}: a reading after the reset ({how})")
        tell("late /r1/joints 0")
    check(
        spin_until(lambda: len(new_epoch()) >= N, 90),
        f"{tag}: readings again after the reset ({how}): {len(new_epoch())}",
    )
    return readings(new_epoch())


def run(tag, resets=(), jitter=False, drop=None, opens="lockstep", late=0, unmatched=False):
    """One run: the world (opening in `opens`; it runs in the mode of the launch that connects) and both boxes; the
    first N readings, and the first N after each of the resets (start_over). late: the world subscribes to done that
    many seconds after both boxes' hello, and to the commands as long after that (fw_sim_mock.py --subscribe-late).
    unmatched: a subscription to /r1/joints that the ROS graph shows and DDS never matches (it asks transient_local of a
    volatile publisher): the world waits step_timeout for it before its first data, says so, and goes on"""
    for v in got.values():
        v.clear()
    blind = (
        node.create_subscription(
            JointState, "/r1/joints", lambda m: None, QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)
        )
        if unmatched
        else None
    )
    logs = {n: os.path.join(scratch, f"{tag}.{n}.log") for n in ("world", "plan", "ctl")}
    world = subprocess.Popen(
        [
            sys.executable,
            os.path.join(source, "tools", "fw_sim_mock.py"),
            "--mode",
            opens,
            "--robot",
            os.path.join(robot, "robot.yaml") + ":r1",
        ]
        + (["--drop", drop] if drop else [])
        + (["--subscribe-late", str(late)] if late else []),
        env=env,
        stdin=subprocess.PIPE,
        stdout=open(logs["world"], "w"),
        stderr=subprocess.STDOUT,
        text=True,
    )
    if unmatched:  # the world sees the subscription in the graph before the boxes come (as fast as they may be)
        spin_until(lambda: node.count_publishers("/r1/joints") > 0, 10)
        time.sleep(1.0)
    benv = dict(env, FW_SESSION="lockstep-" + tag)  # one launch: the world waits for both of its boxes
    if jitter:
        benv["FW_SIM_TEST_JITTER"] = "1"
    boxes = [
        subprocess.Popen(
            [fw_container, "--graph", graph_late if late else graph, "--box", b, "--autostart", "--target", "sim"],
            env=benv,
            stdout=open(logs[b], "w"),
            stderr=subprocess.STDOUT,
            text=True,
        )
        for b in ("plan", "ctl")
    ]
    after, seen = [], None
    try:
        # The first readings have gone out: the box's other output is ten messages on
        check(spin_until(lambda: len(got["imu"]) >= 10, 90), f"{tag}: imu through the driver's bridge")
        seen = node.create_subscription(JointState, "/fwsim/speeds", lambda m: got["speeds"].append(m), KEPT)
        check(
            spin_until(lambda: len(got["speeds"]) >= N, 90),
            f"{tag}: {len(got['speeds'])} readings through the device bridge\n{''.join(pathlib.Path(log).read_text()[-2000:] for log in logs.values())}",
        )
        first = readings(got["speeds"])
        check(any(any(p != 0 for p in r[1]) for r in first), f"{tag}: the wheels moved: {first[-3:]}")
        for how in resets:
            after.append(start_over(tag, world, how))
        for b in boxes:
            check(b.poll() is None, f"{tag}: box still runs")
    finally:
        for b in boxes:
            b.send_signal(signal.SIGINT)
        for b in boxes:
            try:
                b.wait(timeout=30)
            except subprocess.TimeoutExpired:
                b.kill()
        for sub in (seen, blind):
            if sub:
                node.destroy_subscription(sub)
        try:
            world.stdin.write("quit\n")
            world.stdin.flush()
            world.wait(timeout=10)
        except Exception:
            world.kill()
    text = {n: pathlib.Path(line).read_text() for n, line in logs.items()}
    if drop:  # a lost message: the box waits step_timeout, says so, and goes on
        check(
            "message(s) on /r1/joints did not arrive within 2000 ms; going on without them" in text["ctl"],
            "{}: the box reports the lost message:\n{}".format(tag, text["ctl"][-1500:]),
        )
        check(
            "ctl lost {'/r1/joints': 1}" in text["world"],
            "{}: the world hears of it:\n{}".format(tag, text["world"][-1500:]),
        )
    else:
        check(
            "lost" not in text["world"] and "did not arrive" not in text["ctl"] + text["plan"] + text["world"],
            "{}: nothing lost:\n{}".format(tag, text["world"][-1500:]),
        )
    check(all(b.returncode == 0 for b in boxes), f"{tag}: orderly stop: {[b.returncode for b in boxes]}")
    if opens != "lockstep":  # the boxes' hello switched it
        check(
            f"mode: {opens} -> lockstep" in text["world"],
            "{}: the world took the graph's mode:\n{}".format(tag, text["world"][-1500:]),
        )
    # Step 1 carries the epoch's first data: the world sends it once its publishers matched every subscription the
    # graph shows (sim-protocol.md); one that never matches holds it step_timeout (sent before DDS
    # matched the box's subscription, the first joints would be lost)
    check(
        ("not matched: /r1/joints" in text["world"]) == unmatched,
        "{}: the world waits for its publishers to match before its first data:\n{}".format(tag, text["world"][-1500:]),
    )
    if late:  # the boxes waited for the world's subscriptions, not for step_timeout to run out
        check(
            "subscribed to the commands (--subscribe-late)" in text["world"],
            "{}: the world subscribed late:\n{}".format(tag, text["world"][-1500:]),
        )
        check(
            "does not subscribe" not in text["plan"] + text["ctl"],
            "{}: the boxes saw the world's subscriptions:\n{}".format(tag, (text["plan"] + text["ctl"])[-1500:]),
        )
    return first, after


a, (a_after,) = run("a", ["reset"])
b, (b_after,) = run("b", ["reset"], jitter=True, opens="realtime")  # a slower, uneven machine, a world that opened
# in realtime and took the graph's lockstep from its hello: the same results
check(len(a) == N and a == b, "the same readings in both runs:\n{}".format(differ(a, b, "b")))
check(
    len(a_after) == N and a_after == b_after,
    f"the same readings after the reset in both runs: {[x for x in zip(a_after, b_after) if x[0] != x[1]][:5]}",
)
check(a_after[:20] == a[:20], f"after a reset the world runs as from its start: {a_after[:3]} {a[:3]}")
# A reading on its way while the world resets, and a reset right after the start of another
f, (f_late, f_twice) = run("f", ["reset unseen", "reset twice"])
check(f == a, "the same readings in a third run:\n{}".format(differ(a, f, "f")))
check(f_late == a_after, "the same readings when one was late at the reset:\n{}".format(differ(a_after, f_late, "f")))
check(f_twice == a_after, "the same readings after two resets at once:\n{}".format(differ(a_after, f_twice, "f")))
run("c", drop="/r1/joints:40")  # every 40th joint state is lost on the way
# A world slow to subscribe to the boxes' done and commands (DDS announces a world's publishers and its subscriptions
# apart): a first done sent before that is lost, and the world waits for it for good
d, _ = run("d", late=1.0)
check(d == a, "the same readings when the world subscribes late:\n{}".format(differ(a, d, "d")))

e, _ = run("e", unmatched=True)
check(e == a, "the same readings when a subscription never matches:\n{}".format(differ(a, e, "e")))

node.destroy_node()
rclpy.shutdown()
finish()
