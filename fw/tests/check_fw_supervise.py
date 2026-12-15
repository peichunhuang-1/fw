"""fw_container's outer process (§5 行程框監看, M4 S8) and fw params end to end (§4.8): on_crash restart with its
backoff and max_restarts (exit 5), on_crash report, SIGINT forwarded, the inner process ends when the outer one is
SIGKILLed, with --exit-with-parent the box stops in order when what started it is SIGKILLed (ros2 launch),
a lifecycle deactivate past stop_timeout comes back inactive, a cleanup of a RESTART_PROCESS box comes
back unconfigured; a parameter set through fw_agent reaches a running box.

usage: check_fw_supervise.py <fw> <fw_container> <build dir> <scratch dir>
"""

import os
import shutil
import signal
import subprocess
import sys
import threading
import time

import rclpy
from geometry_msgs.msg import PoseStamped
from lifecycle_msgs.srv import ChangeState, GetState
from rclpy.qos import QoSProfile

fw, fw_container, build_dir, scratch = [os.path.abspath(a) for a in sys.argv[1:5]]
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
# This test's own fw_agent (the boxes and fw params start it): not one another test left running in the shared folder
os.makedirs(os.path.join(scratch, "run"))
env["XDG_RUNTIME_DIR"] = os.path.join(scratch, "run")
env["FW_AGENT_BIN"] = os.path.join(build_dir, "fw_agent")

# No fw_agent to start: fw params says so (it used to abort on the missing answer)
nowhere = dict(env, XDG_RUNTIME_DIR=os.path.join(scratch, "run_none"), FW_AGENT_BIN=os.path.join(scratch, "no_agent"))
os.makedirs(nowhere["XDG_RUNTIME_DIR"])
os.makedirs(os.path.join(scratch, "noagent", "graphs"))
open(os.path.join(scratch, "noagent", "package.xml"), "w").write("<package/>")
r = subprocess.run([fw, "params", "diff"], cwd=os.path.join(scratch, "noagent"), env=nowhere, capture_output=True, text=True)
check(r.returncode == 1 and "cannot start" in r.stderr, "params without fw_agent: %d %s" % (r.returncode, r.stderr))

project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
os.makedirs(os.path.join(project, "config"))
open(os.path.join(project, "package.xml"), "w").write("<package/>")


def graph(name, box_keys, blocks, edges):
    path = os.path.join(project, "graphs", name + ".graph.yaml")
    text = "version: 1\nros_distro: humble\nboxes:\n  %s:\n" % name
    for k in box_keys:
        text += "    %s\n" % k
    text += "    blocks:\n" + "".join("      %s\n" % b for b in blocks)
    text += "edges:\n" + "".join("  - %s\n" % e for e in edges)
    open(path, "w").write(text)
    return path


def relay_graph(name, box_keys, relay="pose_crash"):
    return graph(name, box_keys,
                 ["pin:  { ros: pose_in, topics: { pose: /%s/in } }" % name, "c:    { algorithm: %s }" % relay,
                  "pout: { ros: pose_out, topics: { pose: /%s/out } }" % name],
                 ["pin.pose -> c.pose", "c.out -> pout.pose"])


class Box:
    """One fw_container (the outer process), its output collected as it comes"""

    def __init__(self, graph_path, box, autostart=True, launcher=False):
        cmd = [fw_container] + PROFILE + ["--graph", graph_path, "--box", box] + (["--autostart"] if autostart else [])
        if launcher:  # started by a shell that stands for ros2 launch, which self.p is then
            cmd = ["sh", "-c", '"$0" "$@" & wait'] + cmd + ["--exit-with-parent"]
        self.p = subprocess.Popen(cmd, env=env, cwd=project, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True)
        self.lines = []
        self.t = threading.Thread(target=self._read, daemon=True)
        self.t.start()

    def _read(self):
        for line in self.p.stdout:
            self.lines.append(line)

    def text(self):
        return "".join(self.lines)

    def wait_for(self, part, timeout=20, count=1):
        end = time.time() + timeout
        while time.time() < end:
            if self.text().count(part) >= count:
                return True
            time.sleep(0.05)
        print("--- waited for %r (%d), output:\n%s" % (part, count, self.text()), flush=True)
        return False

    def wait_exit(self, timeout=20):
        try:
            return self.p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            print("--- did not exit, output:\n%s" % self.text(), flush=True)
            return None

    def inner_pid(self):
        r = subprocess.run(["ps", "-o", "pid=", "--ppid", str(self.p.pid)], capture_output=True, text=True)
        pids = [int(x) for x in r.stdout.split()]
        return pids[0] if pids else None


rclpy.init()
node = rclpy.create_node("fw_supervise_test")


class Topics:
    def __init__(self, name):
        self.got = []
        self.sub = node.create_subscription(PoseStamped, "/%s/out" % name, lambda m: self.got.append(m),
                                            QoSProfile(depth=50))
        self.pub = node.create_publisher(PoseStamped, "/%s/in" % name, QoSProfile(depth=10))

    token = 0

    def send(self, z, token=0):
        m = PoseStamped()
        m.header.frame_id = "map"
        m.header.stamp.sec = int(time.time())  # stamp: header (the default) drops a zero stamp
        m.header.stamp.nanosec = token
        m.pose.position.z = float(z)
        self.pub.publish(m)

    def flows(self, expect_z, timeout=30):
        """Sends z = 0 until a pose with z = expect_z comes back. Each call has its own token (the relayed stamp):
        answers of a process that crashed since may still be queued here"""
        Topics.token += 1
        self.got.clear()
        end = time.time() + timeout
        while time.time() < end:
            self.send(0, Topics.token)
            rclpy.spin_once(node, timeout_sec=0.1)
            if any(abs(m.pose.position.z - expect_z) < 1e-9 and m.header.stamp.nanosec == Topics.token
                   for m in self.got):
                return True
        print("--- no pose with z = %g; got %s" % (expect_z, [m.pose.position.z for m in self.got[-5:]]), flush=True)
        return False


def spin_for(seconds):
    end = time.time() + seconds
    while time.time() < end:
        rclpy.spin_once(node, timeout_sec=0.05)


def lifecycle(box, transition=None, timeout=20):
    """Changes the box's lifecycle state (when transition is given), then returns its state id"""
    if transition is not None:
        cli = node.create_client(ChangeState, "/%s/change_state" % box)
        ok = cli.wait_for_service(timeout_sec=timeout)
        req = ChangeState.Request()
        req.transition.id = transition
        fut = cli.call_async(req)
        rclpy.spin_until_future_complete(node, fut, timeout_sec=timeout)
        node.destroy_client(cli)
        if not ok or not fut.done():
            return None
    cli = node.create_client(GetState, "/%s/get_state" % box)
    ok = cli.wait_for_service(timeout_sec=timeout)
    fut = cli.call_async(GetState.Request())
    rclpy.spin_until_future_complete(node, fut, timeout_sec=timeout)
    node.destroy_client(cli)
    return fut.result().current_state.id if ok and fut.done() and fut.result() else None


def state_becomes(box, want, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        if lifecycle(box, timeout=2) == want:
            return True
        time.sleep(0.2)
    return False


CONFIGURE, CLEANUP, ACTIVATE, DEACTIVATE = 1, 2, 3, 4
UNCONFIGURED, INACTIVE, ACTIVE = 1, 2, 3

# on_crash: restart: back to active after the backoff, twice; the third crash is past max_restarts (exit 5)
g = relay_graph("rst", ["on_crash: restart", "restart_backoff: 500ms", "max_restarts: 2", "restart_window: 1m"])
t = Topics("rst")
b = Box(g, "rst")
check(t.flows(1.0), "restart: data before the crash")
for k in (1, 2):
    t.send(-1)
    check(b.wait_for("crashed (killed by signal 6", count=k), "restart: crash %d seen" % k)
    check(b.wait_for("restarting it in 0.5s, back to active", count=k), "restart: crash %d restarted" % k)
    check(t.flows(1.0), "restart: data after restart %d" % k)
t.send(-1)
check(b.wait_for("after 2 restart(s) within 60s; max_restarts reached"), "restart: max_restarts")
check(b.wait_exit() == 5, "restart: exit 5 after max_restarts (%s)" % b.p.returncode)

# on_crash: report (the default); SIGINT reaches the inner process; a SIGKILLed outer process takes the inner along
g = relay_graph("rep", [])
t = Topics("rep")
b = Box(g, "rep")
check(t.flows(1.0), "report: data")
b.p.send_signal(signal.SIGINT)
check(b.wait_exit() == 0, "SIGINT: exit 0 (%s)" % b.p.returncode)
b = Box(g, "rep")
check(t.flows(1.0), "kill: data")
inner = b.inner_pid()
check(inner is not None, "kill: the inner process")
b.p.kill()
b.wait_exit()
def running(pid):  # an orphan that ended may stay a zombie where nothing reaps it (a container's sleep as pid 1)
    try:
        return open("/proc/%d/stat" % pid).read().split(")")[-1].split()[0] != "Z"
    except OSError:
        return False


end = time.time() + 15
while inner and time.time() < end and running(inner):
    time.sleep(0.1)
check(inner and not running(inner), "kill: the inner process ended with the outer one")

# --exit-with-parent: the launcher SIGKILLed (or ended by a SIGTERM, which ros2 launch does not pass on), the box
# stops in order, as on SIGTERM, rather than run on with no parent
b = Box(g, "rep", launcher=True)
check(t.flows(1.0), "launcher: data")
outer = b.inner_pid()  # the launcher's child is the outer process
r = subprocess.run(["ps", "-o", "pid=", "--ppid", str(outer or 0)], capture_output=True, text=True)
inner = int(r.stdout.split()[0]) if r.stdout.split() else None
check(outer is not None and inner is not None, "launcher: the outer and inner processes")
b.p.kill()
b.wait_exit()
end = time.time() + 20
while time.time() < end and any(x and running(x) for x in (outer, inner)):
    time.sleep(0.1)
check(outer and inner and not running(outer) and not running(inner), "launcher: the box ended with what started it")
check("crashed" not in b.text(), "launcher: it stopped in order, not as a crash")
b = Box(g, "rep")
check(t.flows(1.0), "report: data before the crash")
t.send(-1)
check(b.wait_for("crashed (killed by signal 6") and b.wait_for("on_crash: report, it is not restarted"), "report: logged")
check(b.wait_exit() == 5, "report: exit 5 (%s)" % b.p.returncode)

# A lifecycle deactivate that does not stop within stop_timeout: the process comes back inactive (§5)
g = relay_graph("stk", ["stop_timeout: 1s"])
t = Topics("stk")
b = Box(g, "stk")
check(t.flows(1.0), "stuck: data")
t.send(-2)  # the handler holds for 30 s
spin_for(0.5)
lifecycle("stk", DEACTIVATE)
check(b.wait_for("restarting the process (it comes back inactive"), "stuck: restarted")
check(state_becomes("stk", INACTIVE), "stuck: inactive after the restart")
check(lifecycle("stk", ACTIVATE) == ACTIVE and t.flows(1.0), "stuck: activated again, data")
b.p.send_signal(signal.SIGINT)
check(b.wait_exit() == 0, "stuck: SIGINT exit 0 (%s)" % b.p.returncode)

# RESTART_PROCESS: a cleanup restarts the process, which comes back unconfigured and configures cleanly
g = graph("glb", [], ["pin: { ros: pose_in, topics: { pose: /glb/in } }", "gl:  { algorithm: PoseGlobal }"],
          ["pin.pose -> gl.pose"])
b = Box(g, "glb")
check(state_becomes("glb", ACTIVE), "global: active")
check(lifecycle("glb", DEACTIVATE) == INACTIVE, "global: deactivated")
# The cleanup's own answer: right after it the process restarts, and its services are gone for a moment
cli = node.create_client(ChangeState, "/glb/change_state")
req = ChangeState.Request()
req.transition.id = CLEANUP
fut = cli.call_async(req) if cli.wait_for_service(timeout_sec=20) else None
if fut:
    rclpy.spin_until_future_complete(node, fut, timeout_sec=20)
node.destroy_client(cli)
check(fut is not None and fut.done() and fut.result().success, "global: cleaned up")
check(b.wait_for("restarting the process (it comes back unconfigured"), "global: restarted")
check(state_becomes("glb", UNCONFIGURED), "global: unconfigured after the restart")
check(lifecycle("glb", CONFIGURE) == INACTIVE, "global: configures in the new process")
b.p.send_signal(signal.SIGINT)
check(b.wait_exit() == 0, "global: SIGINT exit 0 (%s)" % b.p.returncode)

# fw params end to end: set through fw_agent reaches the running box; discard goes back to the file's value
open(os.path.join(project, "config", "offset.yaml"), "w").write("dz: 1.0\n")
g = graph("par", [], ["pin:  { ros: pose_in, topics: { pose: /par/in } }", "o:    { algorithm: pose_offset }",
                      "pout: { ros: pose_out, topics: { pose: /par/out } }"],
          ["pin.pose -> o.pose", "o.out -> pout.pose", "config://offset.yaml -> o.offset"])
t = Topics("par")
b = Box(g, "par")
check(t.flows(1.0), "params: the file's value")


def params(*args):
    end = time.time() + 20
    while True:
        r = subprocess.run([fw, "params"] + list(args), cwd=project, env=env, capture_output=True, text=True)
        if r.returncode == 0 or time.time() > end:
            return r
        time.sleep(0.2)  # the box may not have reported its files to the agent yet


r = params("set", "config://offset.yaml#/dz", "5")
check(r.returncode == 0 and "applied" in r.stdout + r.stderr, "params set: %d %s %s" % (r.returncode, r.stdout, r.stderr))
check(t.flows(5.0), "params: the set value reaches the box")
r = params("discard")
check(r.returncode == 0, "params discard: %s %s" % (r.stdout, r.stderr))
check(t.flows(1.0), "params: back to the file's value")
check(open(os.path.join(project, "config", "offset.yaml")).read() == "dz: 1.0\n", "params: the file is unchanged")
b.p.send_signal(signal.SIGINT)
check(b.wait_exit() == 0, "params: SIGINT exit 0 (%s)" % b.p.returncode)

node.destroy_node()
rclpy.shutdown()
shutil.rmtree(scratch, ignore_errors=True)
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
