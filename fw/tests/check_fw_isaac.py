"""A graph in a running simulated world (sim-protocol.md), in stages that follow what the world has built: for the first
runs on real Isaac Sim, where the world is started by hand (the fw_sim extension). Not part of ctest.

  s1  the world, its robot and its /clock: nothing bound; a PERIOD on the world's time
  s2  + the sensors: imu, joints (a block only in the world) and the ground truth of base_link
  s3  + the actuator: a wave of wheel speeds written to wheels through the device WheelJs, read back from joints

Each stage: fw check --target sim, fw sim world (the world as the box will find it), then the box, and what reaches
the outputs. --mock starts tools/fw_sim_mock.py with the rover instead of looking for a world already running.

usage: check_fw_isaac.py --stage s1|s2|s3 --fw <fw> --fw-container <fw_container> --prefix <fw_sample_ros install>
                         --robot <robot.yaml> --source <fw source dir> [--instance r1] [--seconds 10] [--mock]
"""

import argparse
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

GRAPHS = {
    "s1": """
      wave:      { algorithm: JsWave }
      wave_seen: { ros: js_out, topics: { js: /fw_isaac/wave } }
""",
    "s2": """
      imu:        { driver: imu_serial, sim: { imu: imu } }
      imu_seen:   { ros: imu_out, topics: { imu: /fw_isaac/imu } }
      joints:     { sim: { js: joints }, targets: [sim] }
      js_seen:    { ros: js_out, topics: { js: /fw_isaac/joints } }
      truth:      { sim: { pose: truth/base_link }, targets: [sim] }
      truth_seen: { ros: odom_out, topics: { odom: /fw_isaac/truth } }
""",
    "s3": """
      act:        { algorithm: JsCmd }
      wheels:     { device: WheelJs, sim: { speeds: joints, cmd: wheels } }
      speeds:     { ros: js_out, topics: { js: /fw_isaac/speeds } }
""",
}
EDGES = {
    "s1": ["wave.out -> wave_seen.js"],
    "s2": ["imu.imu -> imu_seen.imu", "joints.js -> js_seen.js", "truth.pose -> truth_seen.odom"],
    "s3": ["wave.out -> act.cmd", "act.out -> wheels.cmd", "wheels.speeds -> speeds.js"],
}
# What reaches each output, at least so often per second of the world's time (JsWave: 50/s; the rover's imu 200/s)
EXPECT = {
    "s1": {"/fw_isaac/wave": 25},
    "s2": {"/fw_isaac/imu": 50, "/fw_isaac/joints": 10, "/fw_isaac/truth": 10},
    "s3": {"/fw_isaac/speeds": 25},
}

a = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
a.add_argument("--stage", choices=["s1", "s2", "s3"], required=True)
a.add_argument("--fw", required=True)
a.add_argument("--fw-container", required=True)
a.add_argument("--prefix", required=True, help="where the fw_sample_ros component is installed")
a.add_argument("--robot", required=True, help="the robot.yaml the world built its robot from")
a.add_argument("--source", required=True, help="fw's source folder (for --mock)")
a.add_argument("--instance", help="the world's name for the robot, when it has several")
a.add_argument("--seconds", type=float, default=10, help="how long the box runs (wall seconds)")
a.add_argument("--mock", action="store_true", help="start the mock world instead of using a running one")
args = a.parse_args()

stages = ["s1", "s2", "s3"][: ["s1", "s2", "s3"].index(args.stage) + 1]
failures = []


def check(cond, what):
    print(("ok:   " if cond else "FAIL: ") + what, flush=True)
    if not cond:
        failures.append(what)


scratch = tempfile.mkdtemp(prefix="fw-isaac-")
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").write("<package/>")
graph = os.path.join(project, "graphs", "isaac.graph.yaml")
blocks = "".join(GRAPHS[s] for s in stages)  # each stage keeps the ones before it
edges = [e for s in stages for e in EDGES[s]]
instance = (", instance: %s" % args.instance) if args.instance else ""
open(graph, "w").write("version: 1\nros_distro: humble\nsim: { robot: %s%s }\nboxes:\n  ctl:\n    blocks:%s\nedges:\n%s\n" % (
    os.path.abspath(args.robot), instance, blocks, "\n".join("  - " + e for e in edges)))
print("the graph (%s):\n%s" % (graph, open(graph).read()), flush=True)

env = dict(os.environ)
env["AMENT_PREFIX_PATH"] = args.prefix + ":" + env.get("AMENT_PREFIX_PATH", "")
env["PATH"] = os.path.dirname(os.path.abspath(args.fw_container)) + ":" + env["PATH"]
env.setdefault("XDG_RUNTIME_DIR", os.path.join(scratch, "run"))
os.makedirs(env["XDG_RUNTIME_DIR"], exist_ok=True)
print("ROS_DOMAIN_ID %s, RMW %s" % (env.get("ROS_DOMAIN_ID", "0 (not set)"), env.get("RMW_IMPLEMENTATION", "the default")), flush=True)

r = subprocess.run([args.fw, "check", graph, "--target", "sim"], capture_output=True, text=True, env=env)
check(r.returncode == 0, "fw check --target sim" + ("" if r.returncode == 0 else ":\n" + r.stderr))

world = None
if args.mock:
    world = subprocess.Popen([sys.executable, os.path.join(args.source, "tools", "fw_sim_mock.py"), "--robot",
                              os.path.abspath(args.robot) + ":" + (args.instance or "r1")], env=env, stdin=subprocess.PIPE,
                             stdout=open(os.path.join(scratch, "world.log"), "w"), stderr=subprocess.STDOUT, text=True)

box = None
try:
    r = subprocess.run([args.fw, "sim", "world", graph, "--timeout", "30"], capture_output=True, text=True, env=env)
    print(r.stdout + r.stderr, flush=True)
    check(r.returncode == 0, "fw sim world: the graph may run in the world, and the world serves every topic it binds")
    if r.returncode != 0:
        raise SystemExit

    import rclpy
    from nav_msgs.msg import Odometry
    from rclpy.qos import QoSProfile
    from sensor_msgs.msg import Imu, JointState

    rclpy.init()
    node = rclpy.create_node("fw_isaac_check")
    got = {t: [] for s in stages for t in EXPECT[s]}
    types = {"/fw_isaac/imu": Imu, "/fw_isaac/truth": Odometry}
    for t in got:
        node.create_subscription(types.get(t, JointState), t, lambda m, t=t: got[t].append((time.monotonic(), m)), QoSProfile(depth=1000))

    log = os.path.join(scratch, "ctl.log")
    box = subprocess.Popen([args.fw_container, "--graph", graph, "--box", "ctl", "--autostart", "--target", "sim"], env=env,
                           stdout=open(log, "w"), stderr=subprocess.STDOUT, text=True)
    end = time.monotonic() + args.seconds
    while time.monotonic() < end and box.poll() is None:
        rclpy.spin_once(node, timeout_sec=0.05)
    check(box.poll() is None, "the box runs:\n" + open(log).read()[-3000:])

    def stamp(m):
        s = m.header.stamp if hasattr(m, "header") else None
        return s.sec + s.nanosec * 1e-9 if s else 0.0

    for t, rate in sorted({k: v for s in stages for k, v in EXPECT[s].items()}.items()):
        msgs = got[t]
        if len(msgs) < 2:
            check(False, "%s: %d message(s)" % (t, len(msgs)))
            continue
        span = stamp(msgs[-1][1]) - stamp(msgs[0][1])  # the world's time, when the message is stamped
        if span <= 0:
            span = msgs[-1][0] - msgs[0][0]
        check(len(msgs) / span >= rate, "%s: %d messages in %.1f s (%.0f/s, at least %d/s)" % (t, len(msgs), span, len(msgs) / span, rate))
    if "s3" in stages:  # the wheels follow the wave (-0.3 .. 0.3, steps of 0.1): the world was written and read back
        seen = {round(m.velocity[0], 3) for _, m in got["/fw_isaac/speeds"] if m.velocity}
        check(len(seen & {-0.3, -0.2, -0.1, 0.1, 0.2, 0.3}) >= 4, "the wheels' speeds follow the commands: %s" % sorted(seen))
    node.destroy_node()
    rclpy.shutdown()
except SystemExit:
    pass
finally:
    if box and box.poll() is None:
        box.send_signal(signal.SIGINT)
        try:
            box.wait(timeout=30)
        except subprocess.TimeoutExpired:
            box.kill()
        check(box.returncode == 0, "the box stops in order (exit %s)" % box.returncode)
    if world:
        try:
            world.stdin.write("quit\n")
            world.stdin.flush()
            world.wait(timeout=10)
        except Exception:
            world.kill()

print("\n%s: %s (the files are in %s)" % (args.stage, "FAILED: %d" % len(failures) if failures else "ok", scratch))
if not failures:
    shutil.rmtree(scratch, ignore_errors=True)
sys.exit(1 if failures else 0)
