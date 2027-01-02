"""The commands about what runs: fw ps, fw stop, fw stats, fw tap, fw crashes, on graphs that fw launch started, one
that it did not, two at once and none; and fw build. What a command changes is looked at from outside: a topic, a
process.

usage: check_fw_running.py <fw> <fw_container> <build dir> <scratch dir>
"""

import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import time

import rclpy
from checks import check, finish
from fw_msgs.msg import BtTrace
from geometry_msgs.msg import Point, PoseStamped

fw, fw_container, build_dir, scratch = sys.argv[1:5]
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
SOCKET = pathlib.Path(scratch, "run", "fw", "agent.sock")

project = pathlib.Path(scratch, "project")
graphs = project / "graphs"
(graphs / "trees").mkdir(parents=True)
(project / "package.xml").write_text("<package><name>running</name></package>")
(graphs / "trees" / "check.tree.yaml").write_text("""version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32, policy: drop_oldest } }
root:
  pose_ok: { pose: "{pose}" }
""")
one = graphs / "one.graph.yaml"
one.write_text("""version: 1
ros_distro: humble
boxes:
  front:
    blocks:
      pin:  { ros: pose_in, topics: { pose: /run1/in } }
      fast: { algorithm: pose_relay }
      nav:  { tree: trees/check.tree.yaml }
      mark: { algorithm: pose_mark }
    resources:
      spot: { type: sample/Pose2 }
  back:
    tap_record: true
    blocks:
      pout: { ros: pose_out, topics: { pose: /run1/out } }
      fin:  { algorithm: pose_relay }
      st:   { algorithm: StatusTally }
edges:
  - pin.pose -> [fast.pose, nav.pose, mark.pose]
  - fast.out -> [pout.pose, fin.pose]
  - nav.status -> st.s
  - spot -> mark.spot
""")
two = graphs / "two.graph.yaml"
two.write_text("""version: 1
ros_distro: humble
boxes:
  only:
    on_crash: report
    blocks:
      pin:   { ros: pose_in, topics: { pose: /run2/in } }
      relay: { algorithm: pose_crash }
      pout:  { ros: pose_out, topics: { pose: /run2/out } }
edges:
  - pin.pose -> relay.pose
  - relay.out -> pout.pose
""")
ONE, TWO = os.path.realpath(one), os.path.realpath(two)


def run(*args, cwd=None, extra=None):
    return subprocess.run(
        [fw, *map(str, args)],
        cwd=cwd or project,
        env={**env, **(extra or {})},
        capture_output=True,
        text=True,
        timeout=90,
    )


def says(what, r, code, *parts, err=()):
    """The exit code, and each part in the output (err: on stderr)"""
    bad = [p for p in parts if p not in r.stdout] + [p for p in err if p not in r.stderr]
    check(r.returncode == code and not bad, f"{what}: exit {r.returncode}, without {bad}:\n{r.stdout}{r.stderr}")


# ---- nothing runs ----
says("ps, no agent", run("ps"), 0, "no graph runs")
says("ps --json, no agent", run("ps", "--json"), 0, '"boxes":[]')
says("stop, nothing runs", run("stop"), 1, err=["no graph runs"])
says("stop a graph that does not run", run("stop", one), 1, err=["does not run"])
says("stats, nothing runs", run("stats"), 1, err=["no graph runs"])
says("tap, nothing runs", run("tap"), 1, err=["no graph runs"])
check(not SOCKET.exists(), "looking does not start fw_agent")

# ---- arguments ----
for args, why in (
    (["ps", "x"], "fw ps"),
    (["stop", "--timeout", "soon"], "it takes seconds"),
    (["stop", "--timeout", "0"], "it takes seconds"),
    (["stop", "a", "b"], "fw stop"),
    (["stats", "--box"], "--box"),
    (["tap", "--record", "yes", "--output", "a.b"], "--record is on or off"),
    (["tap", "--publish", "1", "--output", "a.b"], "--publish is on or off"),
    (["tap", "--record", "on"], "say what to tap"),
    (["tap", "--output", "a.b"], "say what to change"),
    (["tap", "--output", "a.b", "--trace", "t", "--record", "on"], "at a time"),
    (["tap", "--output", "a.b", "--record", "on", "--period", "1s"], "--period goes with --resource"),
    (["tap", "--resource", "a", "--record", "on", "--period", "often"], "it takes a time"),
    (["crashes", "--clear"], "name the graph"),
):
    says(" ".join(args), run(*args), 2, err=[why])

# ---- a graph that runs ----
rclpy.init()
node = rclpy.create_node("fw_running_test")
pubs = {n: node.create_publisher(PoseStamped, f"/run{n}/in", 10) for n in (1, 2)}
out = {1: [], 2: []}
node.create_subscription(PoseStamped, "/run1/out", out[1].append, 10)
node.create_subscription(PoseStamped, "/run2/out", out[2].append, 10)
tapped, traces, keys, spots = [], [], [], []
node.create_subscription(PoseStamped, "/fw/tap/front/fast/out", tapped.append, 10)
node.create_subscription(BtTrace, "/fw/tap/front/nav/bt/trace", traces.append, 10)
node.create_subscription(PoseStamped, "/fw/tap/front/nav/key/pose", keys.append, 10)
node.create_subscription(Point, "/fw/tap/front/spot", spots.append, 10)
sent = 0


def feed(seconds, until=lambda: False, n=1, z=0.0):
    """Sends a pose every 50 ms; true once until() is"""
    global sent
    end = time.time() + seconds
    while time.time() < end:
        m = PoseStamped()
        sent += 1
        m.header.stamp.sec = sent
        m.pose.position.x = float(sent)
        m.pose.position.z = z
        pubs[n].publish(m)
        rclpy.spin_once(node, timeout_sec=0.05)
        if until():
            return True
    return until()


def launch(path):
    log = open(os.path.join(scratch, path.name + ".log"), "a")
    return subprocess.Popen([fw, "launch", str(path)], env=env, stdout=log, stderr=log)


def boxes():
    return json.loads(run("ps", "--json").stdout)["boxes"]


def has_boxes(path, names, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        mine = [b for b in boxes() if b["graph"] == path]
        if sorted(b["box"] for b in mine) == sorted(names):
            return mine
        time.sleep(0.2)
    return []


p1 = launch(one)
mine = has_boxes(ONE, ["front", "back"])
check(len(mine) == 2 and all(b["launch_pid"] == p1.pid for b in mine), f"ps --json lists both boxes: {mine}")
check(feed(30, lambda: bool(out[1])), "data flows through the graph")
says("ps", run("ps"), 0, ONE, "front", "back", f"fw launch {p1.pid}")

# ---- stats ----
feeder = subprocess.Popen(  # data while fw stats looks
    ["ros2", "topic", "pub", "-r", "20", "/run1/in", "geometry_msgs/msg/PoseStamped", "{header: {stamp: {sec: 7}}}"],
    env=env,
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
    start_new_session=True,
)
time.sleep(3)
r = run("stats")
says("stats", r, 0, ONE, "box front", "box back", "active, health ok", "fast.pose", "/_fw/front/fast/out", "/run1/in")
m = re.search(r"fast\.pose\s+([\d.]+) /s\s+(\d+)", r.stdout)
check(m and 10 < float(m.group(1)) < 30 and int(m.group(2)) > 0, f"stats: about 20 /s arrive at fast.pose:\n{r.stdout}")
r = run("stats", one, "--box", "back")
says("stats --box", r, 0, "box back")
check("box front" not in r.stdout, f"stats --box back: only that box:\n{r.stdout}")
says("stats of no box", run("stats", one, "--box", "middle"), 1, err=["no box 'middle' runs; there is: back, front"])
r = run("stats", "--json")
s = json.loads(r.stdout)
check(
    r.returncode == 0
    and s["graph"] == ONE
    and [b["box"] for b in s["boxes"]] == ["back", "front"]
    and all(0.5 < b["seconds"] < 3 and b["before"] and b["stats"]["box_health"] == "ok" for b in s["boxes"]),
    f"stats --json: {r.stdout[:600]}",
)
os.killpg(feeder.pid, signal.SIGINT)
feeder.wait()


# ---- taps ----
def switches(kind, name):
    """What fw tap lists of it: record, publish, both or -"""
    m = re.search(rf"^  --{kind}\s+{re.escape(name)}\s+\S+\s+(.*)$", run("tap", one).stdout, re.M)
    return m.group(1).strip() if m else None


def becomes(kind, name, want):
    end = time.time() + 10
    while time.time() < end:
        if switches(kind, name) == want:
            return True
        time.sleep(0.3)
    return False


says("tap lists", run("tap"), 0, "box front", "--output    fast.out", "--trace     nav", "--key       nav/pose")
check(switches("output", "fast.out") == "-", "nothing is tapped yet")
for kind, name, got in (("output", "fast.out", tapped), ("trace", "nav", traces), ("key", "nav/pose", keys)):
    says(
        f"tap --{kind} publish on", run("tap", one, f"--{kind}", name, "--publish", "on"), 0, "publish on", "record off"
    )
    check(feed(10, lambda got=got: bool(got)), f"the {kind} arrives on its topic")
    check(becomes(kind, name, "publish"), f"fw tap says the {kind} is published")
    says(f"tap --{kind} publish off", run("tap", one, f"--{kind}", name, "--publish", "off"), 0, "publish off")
    check(becomes(kind, name, "-"), f"fw tap says the {kind} is off")
    got.clear()
    feed(1.0)
    got.clear()  # what was under way
    feed(1.0)
    check(not got, f"the {kind} no longer arrives: {len(got)}")

says("tap a resource without a period", run("tap", "--resource", "spot", "--publish", "on"), 1, err=["fw tap: "])
says(
    "tap a resource",
    run("tap", "--resource", "spot", "--publish", "on", "--period", "200ms"),
    0,
    "resource spot",
    "publish on",
)
check(feed(10, lambda: len(spots) >= 2), "the resource is sampled on its topic")
check(spots and 0 < spots[-1].x <= sent, f"with its value: {[s.x for s in spots]}")
says("tap the resource off", run("tap", "--resource", "spot", "--publish", "off"), 0, "publish off")

# The switch that is not named stays: back records (tap_record), and then publishes too
says("tap record on", run("tap", "--output", "fin.out", "--record", "on"), 0, "record on, publish off")
check(becomes("output", "fin.out", "record"), "recorded")
says("tap publish on beside it", run("tap", "--output", "fin.out", "--publish", "on"), 0, "record on, publish on")
check(becomes("output", "fin.out", "record, publish"), "both are on")
says("tap record off", run("tap", "--output", "fin.out", "--record", "off"), 0, "record off, publish on")
check(becomes("output", "fin.out", "publish"), "only publish is left")
says("tap record where nothing records", run("tap", "--output", "fast.out", "--record", "on"), 1, err=["tap_record"])
for kind, name in (("output", "fast.nothing"), ("trace", "fast"), ("key", "nav/none"), ("resource", "none")):
    says(f"tap --{kind} {name}", run("tap", f"--{kind}", name, "--publish", "on"), 1, err=["can be tapped", name])
check("taps:" not in one.read_text(), "fw tap does not change the graph file")

# ---- two graphs, and a crash ----
p2 = launch(two)
check(has_boxes(TWO, ["only"]), "the second graph runs")
for c in ("stop", "stats", "tap"):
    says(f"{c}, two graphs run", run(c), 1, err=["several graphs run", ONE, TWO])
says("stats of a graph by a relative path", run("stats", "graphs/one.graph.yaml"), 0, "box front")
says("no crash yet", run("crashes", two), 0, "no crash is recorded")
check(feed(30, lambda: bool(out[2]), n=2), "data flows through the second graph")
feed(1, n=2, z=-1.0)  # pose_crash ends its process
end = time.time() + 20
while time.time() < end and "box only" not in run("crashes", two).stdout:
    feed(0.3, n=2, z=-1.0)
says("crashes", run("crashes"), 0, "box only", TWO)
says("crashes of the other graph", run("crashes", one), 0, "no crash is recorded")
c = json.loads(run("crashes", "--json").stdout)["crashes"]
check(c and c[0]["graph"] == TWO and abs(time.time() - c[0]["time"]) < 120, f"crashes --json: {c}")
says("crashes --clear of the other graph", run("crashes", one, "--clear"), 0, "cleared")
says("it took no other's", run("crashes"), 0, "box only")
says("crashes --clear", run("crashes", two, "--clear"), 0, "cleared")
says("cleared", run("crashes"), 0, "no crash is recorded")
p2.wait(40)

# ---- a box that fw launch did not start ----
alone = subprocess.Popen(
    [fw_container, "--graph", str(two), "--box", "only", "--autostart"],
    env=env,
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
)
check(has_boxes(TWO, ["only"]), "the lone box runs")
says("ps says so", run("ps"), 0, "not started by fw launch")
says("stop refuses it", run("stop", two), 1, err=["was not started by fw launch", "nothing was stopped"])
check(alone.poll() is None, "and leaves it")
alone.send_signal(signal.SIGINT)
alone.wait(30)

# ---- stop ----
t0 = time.time()
says("stop", run("stop"), 0, f"stopped {ONE}")
check(p1.wait(5) == 0, f"fw launch ended as on Ctrl-C: {p1.returncode}")
check(not has_boxes(ONE, ["front", "back"], timeout=1), "no box of it is left")
says("stop again", run("stop", one), 1, err=["does not run"])

p1 = launch(one)
check(len(has_boxes(ONE, ["front", "back"])) == 2, "it runs again")
says("stop --no-wait", run("stop", one, "--no-wait"), 0, "stopping")
check(p1.wait(40) == 0, f"and it stops: {p1.returncode}")
p1 = launch(one)
check(len(has_boxes(ONE, ["front", "back"])) == 2, "and again")
says("stop --timeout", run("stop", "--timeout", "0.001"), 1, err=["still runs after 0.001 s"])
check(p1.wait(40) == 0, f"it was asked to, all the same: {p1.returncode}")
node.destroy_node()
rclpy.shutdown()

# ---- fw build, with a colcon that says what it was asked ----
tools = pathlib.Path(scratch, "tools")
tools.mkdir()
(tools / "colcon").write_text('#!/bin/sh\necho "colcon $* in $(pwd)"\nexit ${COLCON_EXIT:-0}\n')
(tools / "colcon").chmod(0o755)
with_colcon = {"PATH": f"{tools}:{env['PATH']}"}
ASKED = "colcon build --packages-select running in "
says("build in the project", run("build", cwd=graphs, extra=with_colcon), 0, ASKED + os.path.realpath(project) + "\n")
ws = pathlib.Path(scratch, "ws")
shutil.copytree(project, ws / "src" / "running", ignore=shutil.ignore_patterns("out", ".fw"))
(ws / "install").mkdir()
(ws / "install" / "setup.bash").write_text("")
inner = ws / "src" / "running"
says("build in a workspace", run("build", "--root", inner, extra=with_colcon), 0, ASKED + os.path.realpath(ws) + "\n")
says(
    "build --workspace",
    run("build", "--root", inner, "--workspace", scratch, extra=with_colcon),
    0,
    ASKED + os.path.realpath(scratch) + "\n",
)
r = run("build", extra={**with_colcon, "COLCON_EXIT": "3"})
check(r.returncode == 3, f"build's exit code is colcon's: {r.returncode}")
says("build outside a project", run("build", cwd="/", extra=with_colcon), 1, err=["no package.xml"])
says("build without colcon", run("build", extra={"PATH": "/nonexistent"}), 127, err=["colcon is not on the PATH"])
says(
    "build --workspace nowhere", run("build", "--workspace", "/nonexistent", extra=with_colcon), 1, err=["/nonexistent"]
)

shutil.rmtree(scratch, ignore_errors=True)
finish()
