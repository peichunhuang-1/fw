"""fw launch (§5): the generated launch file, a run through ros2 launch with data across two boxes, an orderly stop
that outlasts launch's default 5 s (the box's stop_timeout governs), and a graph changed after generation.

usage: check_fw_launch.py <fw> <fw_container> <build dir> <scratch dir>
"""

import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time

import rclpy
from geometry_msgs.msg import PoseStamped
from rclpy.qos import QoSProfile

fw, fw_container, build_dir, scratch = sys.argv[1:5]
# FW_TEST_PROFILE=prod (ctest <name>_shm): the boxes run over the shared memory link (§4.3 同機快速連線)
PROFILE = ["--profile", os.environ["FW_TEST_PROFILE"]] if os.environ.get("FW_TEST_PROFILE") else []
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
r = subprocess.run(["cmake", "--install", build_dir, "--component", "fw_sample_ros", "--prefix", prefix],
                   capture_output=True, text=True)
check(r.returncode == 0, "install: %s" % r.stderr)
env = dict(os.environ)
env["AMENT_PREFIX_PATH"] = prefix + ":" + env.get("AMENT_PREFIX_PATH", "")
env["PATH"] = os.path.dirname(fw_container) + ":" + env["PATH"]  # the launch file finds fw_container on the PATH
# This test's own fw_agent (the boxes start it): not one another test left running in the shared folder
os.makedirs(os.path.join(scratch, "run"))
env["XDG_RUNTIME_DIR"] = os.path.join(scratch, "run")
env["FW_AGENT_BIN"] = os.path.join(build_dir, "fw_agent")

project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").write("<package/>")
graph = os.path.join(project, "graphs", "e2e.graph.yaml")
graph_text = """version: 1
ros_distro: humble
boxes:
  front:
    stop_timeout: 15s
    blocks:
      pin:  { ros: pose_in, topics: { pose: /fwl/in } }
      fast: { algorithm: pose_relay }
      slow: { algorithm: slow_relay }
      sout: { ros: pose_out, topics: { pose: /fwl/slow } }
  back:
    blocks:
      pout: { ros: pose_out, topics: { pose: /fwl/out } }
edges:
  - pin.pose -> [fast.pose, slow.pose]
  - fast.out -> pout.pose
  - slow.out -> sout.pose
"""
open(graph, "w").write(graph_text)
launch = os.path.join(project, "graphs", "e2e.launch.py")

# A graph with an error: nothing is written
bad = os.path.join(project, "graphs", "bad.graph.yaml")
open(bad, "w").write("version: 1\nros_distro: humble\nboxes:\n  a:\n    worker: 2\n")
r = subprocess.run([fw, "launch"] + PROFILE + [bad, "--no-run"], capture_output=True, text=True, env=env)
check(r.returncode == 1 and "unknown key 'worker'" in r.stderr and not os.path.exists(
    os.path.join(project, "graphs", "bad.launch.py")), "bad graph: %d %s" % (r.returncode, r.stderr))

# The launch file
r = subprocess.run([fw, "launch"] + PROFILE + [graph, "--no-run"], capture_output=True, text=True, env=env)
check(r.returncode == 0 and os.path.isfile(launch), "fw launch --no-run: %d %s %s" % (r.returncode, r.stdout, r.stderr))
text = open(launch).read() if os.path.isfile(launch) else ""
check("_box('back', '10.0', session)" in text and "_box('front', '20.0', session)" in text, "stop seconds:\n" + text)
check(scratch not in text and "'e2e.graph.yaml'" in text, "no absolute path:\n" + text)

# A run: fw launch hands over to ros2 launch
proc = subprocess.Popen([fw, "launch"] + PROFILE + [graph], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
rclpy.init()
node = rclpy.create_node("fw_launch_test")
out, slow = [], []
node.create_subscription(PoseStamped, "/fwl/out", lambda m: out.append(m), QoSProfile(depth=10))
node.create_subscription(PoseStamped, "/fwl/slow", lambda m: slow.append(time.time()), QoSProfile(depth=50))
pub = node.create_publisher(PoseStamped, "/fwl/in", QoSProfile(depth=10))


def send(k):
    m = PoseStamped()
    m.header.stamp.sec = 100 + k
    pub.publish(m)


end = time.time() + 30
k = 0
while not out and time.time() < end and proc.poll() is None:
    send(k)
    k += 1
    rclpy.spin_once(node, timeout_sec=0.1)
check(bool(out), "data through front and back")

# The control channel (§4.11): what the extension host does, on the agent's socket
sock_path = env["XDG_RUNTIME_DIR"] + "/fw/agent.sock"


def connect():
    s = socket.socket(socket.AF_UNIX)
    s.connect(sock_path)
    s.settimeout(10)
    return s, s.makefile("r")


def ask(request):
    agent.sendall((json.dumps(request) + "\n").encode())
    while True:
        m = json.loads(agent_in.readline())
        if "op" not in m:
            return m


def next_stats(pid, what):
    end = time.time() + 15
    while time.time() < end:
        m = json.loads(agent_in.readline())
        if m.get("op") == "stats" and m["pid"] == pid and what(m):
            return m
    return None


# A box joins the agent on its own, after its data may already flow (a hello can wait for an agent that is still
# starting, and this test's agent may not listen yet): asked again until both are there
end = time.time() + 15
while True:
    try:
        agent, agent_in = connect()
    except OSError:
        if time.time() > end:
            raise
        time.sleep(0.2)
        continue
    listed = ask({"op": "subscribe"})["boxes"]
    mine = [b for b in listed if b["graph"] == os.path.realpath(graph)]
    if len(mine) >= 2 or time.time() > end:
        break
    agent.close()
    time.sleep(0.2)
check(sorted(b["box"] for b in mine) == ["back", "front"], "the boxes of this graph: %s" % listed)
check(all(b["launch_pid"] == proc.pid for b in mine), "launch_pid is fw launch's: %d %s" % (proc.pid, mine))
check(all(b["sha256"] == hashlib.sha256(graph_text.encode()).hexdigest() for b in mine), "sha256: %s" % mine)
front = next((b["pid"] for b in mine if b["box"] == "front"), 0)
m = next_stats(front, lambda m: m["state"] == "active")
check(m and m["stats"]["box_health"] == "ok" and any(h["handler"] for h in m["stats"]["handlers"]), "stats: %s" % m)
r = ask({"op": "tap", "pid": front, "output": "fast.out", "record": False, "publish": True})
check(r.get("ok") is True, "tap: %s" % r)
m = next_stats(front, lambda m: any(t["block"] == "fast" and t["publish"] for t in m["stats"]["taps"]))
check(m is not None, "the tap shows in the statistics")
r = ask({"op": "tap", "pid": front, "output": "fast.out", "record": True, "publish": False})
check(r.get("ok") is False and "tap_record" in r.get("error", ""), "a refused tap says why: %s" % r)
ask({"op": "tap", "pid": front, "output": "fast.out", "record": False, "publish": False})
agent.close()

for i in range(4):  # the slow relay's queue: about 6 s of work when the stop is asked
    send(1000 + i)
    rclpy.spin_once(node, timeout_sec=0.05)
end = time.time() + 0.3  # long enough to arrive; a longer wait eats into the 6 s (1 s left 4.98 s, too close to 5)
while time.time() < end:
    rclpy.spin_once(node, timeout_sec=0.05)
t0 = time.time()
proc.send_signal(signal.SIGINT)
end = t0 + 40
while proc.poll() is None and time.time() < end:
    rclpy.spin_once(node, timeout_sec=0.05)
if proc.poll() is None:
    proc.kill()
log = proc.communicate()[0]
check(proc.returncode == 0, "fw launch exits 0 when every box stopped cleanly: %s" % proc.returncode)
after = [t - t0 for t in slow if t > t0]
print("slow outputs after SIGINT at %s s" % ["%.1f" % a for a in after], flush=True)
check(after and after[-1] > 5.0, "the front box drained past launch's default 5 s: %s" % after)
check(re.search(r"fw_container_front-\d\]: process has finished cleanly", log) and
      re.search(r"fw_container_back-\d\]: process has finished cleanly", log), "both boxes stopped cleanly:\n" + log[-3000:])
check("created 1 thread" not in log and "thread(s) in its constructor" not in log,
      "no thread warning from the executor's own threads:\n" + log[-3000:])
node.destroy_node()
rclpy.shutdown()

# A run's launch file is under .fw/launch/, not among the graphs; the one beside the graph is --no-run's above
ran = os.path.join(project, ".fw", "launch")
# Under it the graph's folder in the project, so that graphs of one name in two folders do not share a file
check(os.path.isfile(os.path.join(ran, "graphs", "e2e.launch.py")) and open(os.path.join(ran, ".gitignore")).read() == "*\n",
      "the run's launch file: %s" % ([os.path.join(d, f) for d, _, fs in os.walk(ran) for f in fs] if os.path.isdir(ran) else "no .fw/launch"))
check(not os.path.exists(os.path.join(project, "graphs", "__pycache__")), "nothing of the run is left among the graphs")

# Sessions (§6 M9 R1, S1-10): the launch made out/runs/<session> and, as nothing was recorded, removed it at exit
runs = os.path.join(project, "out", "runs")
check(os.path.isdir(runs) and os.listdir(runs) == [], "an empty session folder is removed: %s" %
      (os.listdir(runs) if os.path.isdir(runs) else "no out/runs"))

# fw launch itself ended from outside (§5 fw launch): SIGTERM, the terminal closed (SIGHUP), or it was killed (SIGKILL,
# which it cannot forward: the child asks for SIGINT at its parent's death, Linux only). The graph stops with it:
# ros2 launch gets SIGINT each time, since on SIGTERM it leaves its processes running.
def boxes_running():
    r = subprocess.run(["pgrep", "-f", "fw_container.*" + re.escape(project)], capture_output=True, text=True)
    return len(r.stdout.split())


for sig in [signal.SIGTERM, signal.SIGHUP] + ([signal.SIGKILL] if sys.platform.startswith("linux") else []):
    p2 = subprocess.Popen([fw, "launch"] + PROFILE + [graph], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    end = time.time() + 30
    while time.time() < end and boxes_running() < 2:
        time.sleep(0.2)
    check(boxes_running() >= 2, "the graph runs again before %s" % sig.name)
    time.sleep(1.0)
    p2.send_signal(sig)
    end = time.time() + 40
    while time.time() < end and (p2.poll() is None or boxes_running() > 0):
        time.sleep(0.2)
    left = boxes_running()
    check(p2.poll() is not None and left == 0, "%s to fw launch stops the graph (%d box process(es) left)" % (sig.name, left))
    if p2.poll() is None:
        p2.kill()
    subprocess.run(["pkill", "-KILL", "-f", "fw_container.*" + re.escape(project)])
    time.sleep(0.5)

# Ctrl-C at a terminal: the terminal signals its foreground group, which ros2 launch and the boxes are not in. ros2
# launch must pass on the SIGINT fw launch forwards, not take it as delivered and wait for its timeout to end them.
import pty
import select

pid, tty = pty.fork()
if pid == 0:
    os.execve(fw, [fw, "launch"] + PROFILE + [graph], env)
seen = b""


def read_tty(seconds):
    global seen
    end = time.time() + seconds
    while time.time() < end:
        if select.select([tty], [], [], 0.2)[0]:
            try:
                seen += os.read(tty, 65536)
            except OSError:  # the terminal's other side closed: fw launch ended
                return False
    return True


end = time.time() + 30
while time.time() < end and boxes_running() < 2:
    read_tty(0.2)
check(boxes_running() >= 2, "the graph runs at a terminal")
read_tty(1.0)
os.write(tty, b"\x03")
end = time.time() + 40
while time.time() < end and read_tty(0.2):
    pass
try:
    os.waitpid(pid, os.WNOHANG)
except ChildProcessError:
    pass
left = boxes_running()
text = seen.decode(errors="replace")
check(left == 0 and "escalating" not in text and text.count("process has finished cleanly") == 2,
      "Ctrl-C at a terminal stops the boxes by SIGINT (%d left):\n%s" % (left, text[-2500:]))
subprocess.run(["pkill", "-KILL", "-f", "fw_container.*" + re.escape(project)])
time.sleep(0.5)

# The graph changed after the launch file was written: the boxes refuse to start
open(graph, "w").write(graph_text + "# changed\n")
r = subprocess.run(["ros2", "launch", launch], capture_output=True, text=True, env=env, timeout=60)
check("changed since its launch file was generated; regenerate it with `fw launch" in r.stdout + r.stderr,
      "stale launch file:\n" + (r.stdout + r.stderr)[-3000:])

shutil.rmtree(scratch, ignore_errors=True)
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
