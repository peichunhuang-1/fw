"""The sim target end to end (sim-protocol.md), with the mock world tools/fw_sim_mock.py: fw check under both targets;
fw_container --target sim connects to the world, says hello, runs in the robot's namespace, and its bridges stand in
for a device and a driver (whose hardware calls abort): the world's joints reach the graph, a command goes through the
actuator to the world, ground truth exists only in the world, a reset of the world (the box stops, says ready and
runs again at start), SAFE_STOP sends the world a stop when the box stops,
and bye. Without a world, with an instance it does not have, and when the world's clock stands still, it does not
start. fw launch --target sim writes the launch arguments.

usage: check_fw_sim.py <fw> <fw_container> <build dir> <scratch dir> <source dir>
"""

import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import time

import rclpy
from checks import check, finish
from nav_msgs.msg import Odometry
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from sensor_msgs.msg import Imu, JointState
from std_msgs.msg import String

fw, fw_container, build_dir, scratch, source = sys.argv[1:6]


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
# The robot: robots: names it; the blocks bound to the world make the sim target
robots = f"robots:\n  rover: {{ kind: rover, path: {robot} }}"
pathlib.Path(graph).write_text(f"""version: 1
ros_distro: humble
{robots}
boxes:
  ctl:
    blocks:
      cmd_in:     {{ ros: js_in, topics: {{ js: {{ topic: /fwsim/cmd, stamp: header_or_receive }} }} }}
      act:        {{ algorithm: JsCmd }}
      wheels:     {{ device: WheelJs, sim: {{ speeds: joints, cmd: wheels }} }}
      seen:       {{ ros: js_out, topics: {{ js: /fwsim/speeds }} }}
      imu:        {{ driver: imu_serial, sim: {{ imu: imu }} }}
      imu_seen:   {{ ros: imu_out, topics: {{ imu: /fwsim/imu }} }}
      truth:      {{ sim: {{ pose: truth/base_link }}, targets: [sim] }}
      truth_seen: {{ ros: odom_out, topics: {{ odom: /fwsim/truth }}, targets: [sim] }}
edges:
  - cmd_in.js -> act.cmd
  - act.out -> wheels.cmd
  - wheels.speeds -> seen.js
  - imu.imu -> imu_seen.imu
  - truth.pose -> truth_seen.odom
""")

# fw check: both targets; a binding to a sensor the robot does not have
r = subprocess.run([fw, "check", graph], capture_output=True, text=True, env=env)
check(r.returncode == 0, f"fw check: {r.returncode} {r.stdout} {r.stderr}")
r = subprocess.run([fw, "check", graph, "--target", "sim"], capture_output=True, text=True, env=env)
check(r.returncode == 0, f"fw check --target sim: {r.returncode} {r.stderr}")
bad = os.path.join(project, "graphs", "bad.graph.yaml")
pathlib.Path(bad).write_text(pathlib.Path(graph).read_text().replace("sim: { imu: imu }", "sim: { imu: joints }"))
r = subprocess.run([fw, "check", bad], capture_output=True, text=True, env=env)
check(
    r.returncode == 1
    and "sim target: 'imu.imu' has the type 'sensor_msgs/msg/Imu' (.msg form sensor_msgs/msg/Imu) and "
    "the world's 'joints' is sensor_msgs/msg/JointState"
    in r.stderr,
    f"fw check, wrong type: {r.returncode} {r.stderr}",
)

# What only the real target finds says so: a block on both targets fed by one only in the world has nothing feeding
# it under real (a system whose sensors are the world's, like diffbot_slam)
half = os.path.join(project, "graphs", "half.graph.yaml")
pathlib.Path(half).write_text(
    pathlib.Path(graph)
    .read_text()
    .replace(
        "truth_seen: { ros: odom_out, topics: { odom: /fwsim/truth }, targets: [sim] }",
        "truth_seen: { ros: odom_out, topics: { odom: /fwsim/truth } }",
    )
)
r = subprocess.run([fw, "check", half], capture_output=True, text=True, env=env)
real_only = [line for line in r.stderr.splitlines() if "truth_seen" in line]
check(
    real_only and all("real target: " in line for line in real_only) and "sim target: " not in r.stderr,
    f"fw check, real only: {r.returncode} {r.stderr}",
)
# --json: which target found it is a field, not a prefix: the editor shows the current target's
r = subprocess.run([fw, "check", "--json", half], capture_output=True, text=True, env=env)
doc = json.loads(r.stdout)
mine = [d for d in doc["diagnostics"] if "truth_seen" in d["message"]]
check(
    mine
    and all(d["targets"] == ["real"] and "target: " not in d["message"] for d in mine)
    and doc["targets_checked"] == ["real", "sim"],
    "fw check --json, real only: {}".format(doc["diagnostics"]),
)
both = [d for d in doc["diagnostics"] if "truth_seen" not in d["message"]]
check(all(d["targets"] == ["real", "sim"] for d in both), f"fw check --json, found by both: {both}")
r = subprocess.run([fw, "check", "--json", bad], capture_output=True, text=True, env=env)
doc = json.loads(r.stdout)
wrong = [d for d in doc["diagnostics"] if "the world's 'joints'" in d["message"]]
check(
    wrong and wrong[0]["targets"] == ["sim"] and not wrong[0]["message"].startswith("sim target: "),
    "fw check --json, sim only: {}".format(doc["diagnostics"]),
)
r = subprocess.run([fw, "check", "--json", "--target", "real", half], capture_output=True, text=True, env=env)
doc = json.loads(r.stdout)
check(
    all(d["targets"] == ["real"] for d in doc["diagnostics"]),
    "fw check --json --target real: {}".format(doc["diagnostics"]),
)

# fw check --json: the world for the editor's world node (the robot's resources) and the ports a binding may name
r = subprocess.run([fw, "check", "--json", graph], capture_output=True, text=True, env=env)
sim = json.loads(r.stdout).get("sim") if r.stdout else None
check(
    sim is not None
    and sim["name"] == "rover"
    and sim["mode"] == "realtime"
    and sim["robot"] == os.path.join(robot, "robot.yaml"),
    f"fw check --json: the world: {r.stdout[-800:]} {r.stderr}",
)
if sim:
    res = {x["name"]: x for x in sim["resources"]}
    check(
        res.get("imu", {}).get("type") == "sensor_msgs/msg/Imu"
        and res.get("wheels", {}).get("actuator") is True
        and "truth/base_link" in res,
        "fw check --json: the robot's resources: {}".format(sim["resources"]),
    )
    ports = {(b, p["port"]): p for b, ps in sim["ports"].items() for p in ps}
    check(
        ports.get(("wheels", "cmd"), {}).get("dir") == "input"
        and ports.get(("wheels", "speeds"), {}).get("wire") == "sensor_msgs/msg/JointState"
        and ports.get(("imu", "imu"), {}).get("dir") == "output"
        and "act" not in sim["ports"]
        and "truth" not in sim["ports"],
        "fw check --json: the ports a binding may name: {}".format(sim["ports"]),
    )
pathlib.Path(bad).write_text(pathlib.Path(graph).read_text().replace(robots, ""))
r = subprocess.run([fw, "check", "--json", bad], capture_output=True, text=True, env=env)
check(r.stdout and json.loads(r.stdout).get("sim", 0) is None, f"fw check --json: no sim: {r.stdout[-300:]}")

# fw check --json: a FW_HARDWARE input field by field as the robot fills it, for the editor's
# mapping: what each field reads and the value it gets, or why none, and the entries that would fill it
hw_graph = os.path.join(project, "graphs", "hw.graph.yaml")
pathlib.Path(hw_graph).write_text(f"""version: 1
ros_distro: humble
{robots}
boxes:
  ctl:
    blocks:
      go: {{ algorithm: GoAhead, hardware: {{ track: tracks }} }}
edges:
  - robot://rover/hardware -> go.hw
""")
r = subprocess.run([fw, "check", "--json", hw_graph], capture_output=True, text=True, env=env)
doc = json.loads(r.stdout) if r.stdout else {}
ports = [h for h in doc.get("hardware") or [] if h["block"] == "go" and h["port"] == "hw"]
fields = {f["field"]: f for h in ports for f in h["fields"]}
check(
    len(ports) == 1
    and ports[0]["type"] == "RoverGeometry"
    and ports[0]["robot"] == "rover"
    and sorted(fields) == ["track", "wheel_radius"],
    "fw check --json: go.hw's fields: {} {}".format(doc.get("hardware"), r.stderr[-300:]),
)
radius, track = fields.get("wheel_radius", {}), fields.get("track", {})
check(
    radius.get("entry") == "wheel_radius"
    and radius.get("mapped") is False
    and radius.get("value") == "0.06"
    and radius.get("unit") == "m"
    and radius.get("fits") == [{"entry": "track", "value": "0.34"}, {"entry": "wheel_radius", "value": "0.06"}],
    f"fw check --json: the same name, in the field's unit, and what fits: {radius}",
)
check(
    track.get("entry") == "tracks"
    and track.get("mapped") is True
    and track.get("value") == ""
    and track.get("problem") == "the robot has no 'tracks'"
    and track.get("closest") == "track",
    f"fw check --json: a mapping to an entry the robot has not, with the one near it: {track}",
)
# and its error, told at the port it fills, on the block's line
check(
    any(
        d["message"] == "go.hw: hardware: track: robot 'rover' has no 'tracks' (closest: track)"
        and d["ports"] == ["go.hw"]
        and d["blocks"] == ["go"]
        and d["line"] == 8
        for d in doc.get("diagnostics", [])
    ),
    f"fw check --json: and its error, at go.hw: {[(d['message'], d['blocks'], d['ports'], d['line']) for d in doc.get('diagnostics', [])]}",
)

# fw launch --target sim: the launch arguments
r = subprocess.run(
    [fw, "launch", graph, "--target", "sim", "--instance", "r1", "--no-run"], capture_output=True, text=True, env=env
)
launch = os.path.join(project, "graphs", "rover.launch.py")
text = pathlib.Path(launch).read_text() if os.path.isfile(launch) else ""
check(
    r.returncode == 0
    and "TARGET = 'sim'" in text
    and "INSTANCE = 'r1'" in text
    and "'--target', LaunchConfiguration('target'), '--instance', LaunchConfiguration('instance')" in text,
    f"fw launch --target sim: {r.returncode} {r.stderr}\n{text}",
)

box = [fw_container, "--graph", graph, "--box", "ctl", "--autostart", "--target", "sim"]


def run_box(extra=(), timeout=40):
    p = subprocess.run(box + list(extra), capture_output=True, text=True, env=env, timeout=timeout)
    return p.returncode, p.stdout + p.stderr


# No world
code, out = run_box()
check(
    code == 1 and "cannot start in the simulated world: no simulated world within 10 s" in out,
    f"no world: {code} {out}",
)

# fw sim world: no world, said with where it looked
r = subprocess.run([fw, "sim", "world", graph, "--timeout", "2"], capture_output=True, text=True, env=env)
check(
    r.returncode == 1
    and "no simulated world within 2 s" in r.stdout
    and f"ROS_DOMAIN_ID {env['ROS_DOMAIN_ID']}" in r.stdout,
    f"fw sim world, no world: {r.returncode} {r.stdout} {r.stderr}",
)

mock = [
    sys.executable,
    os.path.join(source, "tools", "fw_sim_mock.py"),
    "--robot",
    os.path.join(robot, "robot.yaml") + ":r1",
]
world_log = os.path.join(scratch, "world.log")
world = subprocess.Popen(
    mock, env=env, stdin=subprocess.PIPE, stdout=open(world_log, "w"), stderr=subprocess.STDOUT, text=True
)
try:
    rclpy.init()
    node = rclpy.create_node("fw_sim_test")
    got = {"speeds": [], "imu": [], "truth": [], "cmd": [], "hello": [], "status": []}
    node.create_subscription(JointState, "/fwsim/speeds", lambda m: got["speeds"].append(m), QoSProfile(depth=50))
    node.create_subscription(Imu, "/fwsim/imu", lambda m: got["imu"].append(m), QoSProfile(depth=50))
    node.create_subscription(Odometry, "/fwsim/truth", lambda m: got["truth"].append(m), QoSProfile(depth=50))
    node.create_subscription(JointState, "/r1/wheels/cmd", lambda m: got["cmd"].append(m), QoSProfile(depth=50))
    latched = QoSProfile(depth=100, reliability=ReliabilityPolicy.RELIABLE, durability=DurabilityPolicy.TRANSIENT_LOCAL)
    node.create_subscription(String, "/fw_sim/hello", lambda m: got["hello"].append(json.loads(m.data)), latched)
    node.create_subscription(
        String, "/fw_sim/status", lambda m: got["status"].append(json.loads(m.data)), QoSProfile(depth=100)
    )
    cmd = node.create_publisher(JointState, "/fwsim/cmd", QoSProfile(depth=10))

    def spin_until(pred, seconds):
        end = time.time() + seconds
        while time.time() < end and not pred():
            rclpy.spin_once(node, timeout_sec=0.05)
        return pred()

    # An instance the world does not have
    code, out = run_box(["--instance", "r9"])
    check(code == 1 and "the world has no robot 'r9' (it has r1 (rover))" in out, f"wrong instance: {code} {out}")

    # A run: the world's only rover
    box_log = os.path.join(scratch, "box.log")
    # fw sim world: the world, its clock, and that the graph may run in it with every topic it binds there
    r = subprocess.run([fw, "sim", "world", graph], capture_output=True, text=True, env=env)
    check(
        r.returncode == 0
        and "world 'mock': proto 1, realtime" in r.stdout
        and "r1 (rover): imu," in r.stdout
        and "truth/base_link" in r.stdout
        and "x real time" in r.stdout
        and "can run in it, driving r1" in r.stdout
        and "/r1/wheels/cmd" in r.stdout
        and "the world subscribes" in r.stdout
        and "NOT" not in r.stdout,
        f"fw sim world: {r.returncode} {r.stdout} {r.stderr}",
    )
    r = subprocess.run([fw, "sim", "world", graph, "--json"], capture_output=True, text=True, env=env)
    probe = json.loads(r.stdout) if r.stdout.startswith("{") else {}
    check(
        r.returncode == 0
        and probe.get("ok") is True
        and probe.get("instance") == "r1"
        and probe["world"]["op"] == "world"
        and probe["clock"]["count"] > 0
        and {t["resource"] for t in probe["topics"]} == {"joints", "wheels", "imu", "truth/base_link"},
        f"fw sim world --json: {r.returncode} {r.stdout[-600:]}",
    )
    # The robot named only: the world says what it has
    named = os.path.join(project, "graphs", "named.graph.yaml")
    pathlib.Path(named).write_text(pathlib.Path(graph).read_text().replace(robots, "robots:\n  rover: { kind: rover }"))
    r = subprocess.run([fw, "check", named], capture_output=True, text=True, env=env)
    check(r.returncode == 0, f"fw check, robot named only: {r.returncode} {r.stderr}")
    r = subprocess.run([fw, "sim", "world", named], capture_output=True, text=True, env=env)
    check(
        r.returncode == 0
        and "can run in it, driving r1" in r.stdout
        and "/r1/wheels/cmd" in r.stdout
        and "NOT" not in r.stdout,
        f"fw sim world, robot named only: {r.returncode} {r.stdout}",
    )
    pathlib.Path(named).write_text(
        pathlib.Path(graph)
        .read_text()
        .replace(robots, "robots:\n  rover: { kind: rover }")
        .replace("sim: { imu: imu }", "sim: { imu: imu2 }")
    )
    r = subprocess.run([fw, "sim", "world", named], capture_output=True, text=True, env=env)
    check(
        r.returncode == 1 and "the world's 'r1' has no 'imu2' (block 'imu')" in r.stdout,
        f"fw sim world, robot named only, a resource the world lacks: {r.stdout}",
    )
    r = subprocess.run([fw, "sim", "world", graph, "--instance", "r9"], capture_output=True, text=True, env=env)
    check(
        r.returncode == 1 and "cannot run in it: the world has no robot 'r9'" in r.stdout,
        f"fw sim world --instance: {r.stdout}",
    )
    # The project's own robot, of the same name and not the one the world loaded: no box starts, until it is synced
    own = os.path.join(project, "robots", "rover")
    shutil.copytree(robot, own)
    yaml_file = pathlib.Path(own, "robot.yaml")
    yaml_file.write_text(yaml_file.read_text().replace("frame: imu_link,   rate: 200", "frame: imu_old, rate: 50"))
    shutil.copytree(robot, os.path.join(scratch, "assets", "robots", "rover"))
    own_env = {**env, "FW_ASSETS_DIR": os.path.join(scratch, "assets")}
    own_graph = os.path.join(project, "graphs", "own.graph.yaml")
    pathlib.Path(own_graph).write_text(
        pathlib.Path(graph).read_text().replace(robots, "robots:\n  rover: { kind: rover, path: ../robots/rover }")
    )
    why = "sensors.imu.frame is imu_old in the file, imu_link in the world; sensors.imu.rate is 50 in the file, 200 in"
    r = subprocess.run([a if a != graph else own_graph for a in box], capture_output=True, text=True, env=own_env)
    check(
        r.returncode != 0 and why in r.stdout + r.stderr and "fw robots sync rover --to-shared" in r.stdout + r.stderr,
        f"a box of another robot of the same name does not start: {r.returncode} {(r.stdout + r.stderr)[-800:]}",
    )
    world_of = [fw, "sim", "world", own_graph]
    r = subprocess.run(world_of, capture_output=True, text=True, env=own_env)
    check(r.returncode == 1 and why in r.stdout, f"fw sim world, another robot: {r.returncode} {r.stdout}")
    sync = [fw, "robots", "sync", "rover", "--from-shared", "--force", "--root", project]
    r = subprocess.run(sync, capture_output=True, text=True, env=own_env)
    check(r.returncode == 0, f"fw robots sync: {r.stdout} {r.stderr}")
    r = subprocess.run(world_of, capture_output=True, text=True, env=own_env)
    check(r.returncode == 0 and "can run in it, driving r1" in r.stdout, f"fw sim world, synced: {r.stdout}")
    proc = subprocess.Popen(box, env=env, stdout=open(box_log, "w"), stderr=subprocess.STDOUT, text=True)
    check(
        spin_until(lambda: got["speeds"] and got["imu"] and got["truth"], 30),
        f"the world's data through the bridges: { {k: len(v) for k, v in got.items()} }",
    )
    check(
        spin_until(
            lambda: any(
                h["op"] == "hello" and h["box"] == "ctl" and h["ns"] == "r1" and h["node"] == "/r1/ctl"
                for h in got["hello"]
            ),
            5,
        ),
        "hello: {}".format(got["hello"]),
    )
    check(got["truth"] and got["truth"][0].child_frame_id == "base_link", "ground truth")

    def send(v):
        m = JointState()
        m.name = ["fl", "fr", "rl", "rr"]
        m.velocity = [v] * 4
        cmd.publish(m)

    check(
        spin_until(lambda: (send(1.5), any(c.velocity and c.velocity[0] == 1.5 for c in got["cmd"]))[1], 10),
        "a command reaches the world: {}".format([list(c.velocity) for c in got["cmd"]][-5:]),
    )
    # Sent on, as a controller does: this test seeing the box's command does not mean the world's subscription has
    # matched the box's publisher yet, and a command sent before that is lost
    check(
        spin_until(
            lambda: (send(1.5), any(s.velocity and abs(s.velocity[0] - 1.5) < 1e-6 for s in got["speeds"][-20:]))[1], 10
        ),
        "the world's joints follow it: {}\n{}".format(
            [list(s.velocity) for s in got["speeds"]][-3:], pathlib.Path(world_log).read_text()[-1500:]
        ),
    )

    # The world starts over: the box stops (SAFE_STOP's zeros reach the world), says ready, and runs again at start
    n = len(got["cmd"])
    world.stdin.write("reset\n")
    world.stdin.flush()
    check(
        spin_until(
            lambda: any(
                s.get("op") == "ready" and s.get("box") == "ctl" and s.get("epoch") == 1 for s in got["status"]
            ),
            10,
        ),
        "ready for the reset: {}".format(got["status"]),
    )
    # Waited for: the box sends its SAFE_STOP values, then ready, but on two topics, and this node takes one message of
    # each topic in turn; the zero can still be queued behind the earlier commands when ready is taken
    check(
        spin_until(lambda: any(c.velocity and c.velocity[0] == 0 for c in got["cmd"][n:]), 5),
        f"SAFE_STOP at the reset: {[list(c.velocity) for c in got['cmd'][n:]]}",
    )
    check(
        spin_until(lambda: "started again (epoch 1)" in pathlib.Path(box_log).read_text(), 15),
        "the box started again:\n" + pathlib.Path(box_log).read_text(),
    )
    check("start" in pathlib.Path(world_log).read_text(), "the world started")
    n = len(got["cmd"])
    check(
        spin_until(lambda: (send(2.5), any(c.velocity and c.velocity[0] == 2.5 for c in got["cmd"][n:]))[1], 10),
        "a command after the reset: {}".format([list(c.velocity) for c in got["cmd"][n:]][-5:]),
    )
    check(proc.poll() is None, "the box runs on after the reset")

    # Stop: SAFE_STOP's zero velocities reach the world, then bye
    n = len(got["cmd"])
    proc.send_signal(signal.SIGINT)
    try:
        proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    out = pathlib.Path(box_log).read_text()
    check(proc.returncode == 0, f"orderly stop: {proc.returncode}\n{out}")
    check(
        spin_until(lambda: any(c.velocity and c.velocity[0] == 0 for c in got["cmd"][n:]), 5),
        f"SAFE_STOP reaches the world: {[list(c.velocity) for c in got['cmd'][n:]]}",
    )
    check(
        spin_until(lambda: any(h["op"] == "bye" and h["box"] == "ctl" for h in got["hello"]), 5),
        "bye: {}".format(got["hello"]),
    )

    # The world paused: /clock stands still, the box does not start
    world.stdin.write("pause\n")
    world.stdin.flush()
    time.sleep(1)
    code, out = run_box()
    check(
        code == 1 and "the world's /clock has not moved for 5 s: the world is paused" in out,
        f"paused world: {code} {out}",
    )
    node.destroy_node()
    rclpy.shutdown()
finally:
    try:
        world.stdin.write("quit\n")
        world.stdin.flush()
        world.wait(timeout=10)
    except Exception:
        world.kill()

finish()
