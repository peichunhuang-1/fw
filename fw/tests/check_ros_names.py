"""What ros2 topic list and ros2 service list show of a running graph: its ROS boundaries, what the user publishes with a
tap, and ROS's own names; nothing of fw's. Exactly these names, so that a new topic or service of fw's is noticed here.
The hidden ones are there when asked for, and ros2 lifecycle still works.

usage: check_ros_names.py <fw> <fw_container> <build dir> <scratch dir>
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
from fw_msgs.msg import BtTrace
from geometry_msgs.msg import PoseStamped
from rclpy.topic_or_service_is_hidden import topic_or_service_is_hidden

fw, fw_container, build_dir, scratch = sys.argv[1:5]
PROD = os.environ.get("FW_TEST_PROFILE") == "prod"  # ctest ros_names_shm: the boxes run over the shared memory link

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

graphs = pathlib.Path(scratch, "project", "graphs")
(graphs / "trees").mkdir(parents=True)
(graphs.parent / "package.xml").write_text("<package/>")
(graphs / "trees" / "check.tree.yaml").write_text("""version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32, policy: drop_oldest } }
root:
  pose_ok: { pose: "{pose}" }
""")
graph = graphs / "names.graph.yaml"
graph.write_text("""version: 1
ros_distro: humble
boxes:
  front:
    blocks:
      pin:  { ros: pose_in, topics: { pose: /names/in } }
      fast: { algorithm: pose_relay }
      nav:  { tree: trees/check.tree.yaml }
  back:
    blocks:
      pout: { ros: pose_out, topics: { pose: /names/out } }
      st:   { algorithm: StatusTally }
edges:
  - pin.pose -> [fast.pose, nav.pose]
  - fast.out -> pout.pose
  - nav.status -> st.s
taps:
  - { output: fast.out, publish: true }
  - { trace: nav, publish: true }
  - { key: nav/pose, publish: true }
""")

log_path = os.path.join(scratch, "launch.log")
with open(log_path, "w") as log:
    proc = subprocess.Popen(
        [fw, "launch", *(["--profile", "prod"] if PROD else []), str(graph)], env=env, stdout=log, stderr=log
    )

rclpy.init()
node = rclpy.create_node("fw_names_test", start_parameter_services=False)
pub = node.create_publisher(PoseStamped, "/names/in", 10)
out, tapped, traces, keys = [], [], [], []
node.create_subscription(PoseStamped, "/names/out", out.append, 10)
node.create_subscription(PoseStamped, "/fw/tap/front/fast/out", tapped.append, 10)
node.create_subscription(BtTrace, "/fw/tap/front/nav/bt/trace", traces.append, 10)
node.create_subscription(PoseStamped, "/fw/tap/front/nav/key/pose", keys.append, 10)
end = time.time() + 40
k = 0
while time.time() < end and proc.poll() is None and not (out and tapped and traces and keys):
    m = PoseStamped()
    m.header.stamp.sec = 100 + k
    k += 1
    pub.publish(m)
    rclpy.spin_once(node, timeout_sec=0.1)
check(
    out and tapped and traces and keys,
    f"data arrives on the boundary ({len(out)}) and on each published tap (output {len(tapped)}, trace {len(traces)}, "
    f"key {len(keys)}):\n" + pathlib.Path(log_path).read_text()[-3000:],
)

ROS_OWN = {"/rosout", "/parameter_events", "/diagnostics"}
TOPICS = ROS_OWN | {
    "/names/in",
    "/names/out",
    "/fw/tap/front/fast/out",
    "/fw/tap/front/nav/bt/trace",
    "/fw/tap/front/nav/bt/tree_info",
    "/fw/tap/front/nav/bt/checkpoint",
    "/fw/tap/front/nav/key/pose",
}
HIDDEN_TOPICS = {
    "/_fw/front/flow",
    "/front/_fw/transition_event",
    "/back/_fw/transition_event",
    # Over the shared memory link nothing of a connection is on DDS
    *(() if PROD else ("/_fw/front/fast/out", "/_fw/front/nav/status")),
}
SERVICES = {f"/{b}/{s}" for b in ("front", "back") for s in ("change_state", "get_state", "get_available_transitions")}
HIDDEN_SERVICES = {f"/{b}/_fw/{s}" for b in ("front", "back") for s in ("get_available_states", "get_transition_graph")}


def listed(names_and_types):
    names = {n for n, _ in names_and_types}
    hidden = {n for n in names if topic_or_service_is_hidden(n)}
    return names - hidden, hidden


def settled(ask, want):
    """What ask() lists, once it is what is wanted or after 15 s: names are discovered one by one"""
    end = time.time() + 15
    while True:
        got = listed(ask())
        if got == want or time.time() > end:
            return got
        rclpy.spin_once(node, timeout_sec=0.1)


for what, ask, want in (
    ("topics", node.get_topic_names_and_types, (TOPICS, HIDDEN_TOPICS)),
    ("services", node.get_service_names_and_types, (SERVICES, HIDDEN_SERVICES)),
):
    got = settled(ask, want)
    for kind, g, w in zip(("shown", "hidden"), got, want):
        check(g == w, f"{kind} {what}: more than expected {sorted(g - w)}, missing {sorted(w - g)}")


def ros2(*args):
    """A ros2 command, as at a terminal; without the daemon, which would outlive the test"""
    r = subprocess.run(["ros2", *args], env=env, capture_output=True, text=True, timeout=60)
    return r.stdout.strip()


# What a person types. ros2 asks the services under their own names: hiding one it needs makes it wait for ever
state = ros2("lifecycle", "get", "/front", "--no-daemon", "--spin-time", "3")
check(state == "active [3]", f"ros2 lifecycle get: {state}")
for step, want in (("deactivate", "inactive [2]"), ("activate", "active [3]")):
    said = ros2("lifecycle", "set", "/front", step, "--no-daemon", "--spin-time", "3")
    state = ros2("lifecycle", "get", "/front", "--no-daemon", "--spin-time", "3")
    check("successful" in said and state == want, f"ros2 lifecycle set {step}: {said!r}, then {state!r}")
shown = ros2("topic", "list", "--no-daemon", "--spin-time", "3").splitlines()
check(not [t for t in shown if "_fw" in t] and "/names/in" in shown, f"ros2 topic list: {shown}")
asked = ros2("topic", "list", "--include-hidden-topics", "--no-daemon", "--spin-time", "3").splitlines()
check("/_fw/front/flow" in asked, f"ros2 topic list --include-hidden-topics: {asked}")

node.destroy_node()
rclpy.shutdown()
proc.send_signal(signal.SIGINT)
try:
    proc.wait(40)
except subprocess.TimeoutExpired:
    proc.kill()
check(proc.returncode == 0, f"the graph stops cleanly: {proc.returncode}")
shutil.rmtree(scratch, ignore_errors=True)
finish()
