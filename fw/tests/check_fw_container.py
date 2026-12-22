"""fw_container, fw check and the merged fw manifest: a two-box graph file run as two processes, found
through the ament index; an orderly stop on SIGINT; graph and library errors.

usage: check_fw_container.py <fw> <fw_container> <build dir> <scratch dir>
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
from geometry_msgs.msg import PoseStamped
from rclpy.qos import QoSProfile

fw, fw_container, build_dir, scratch = sys.argv[1:5]
# FW_TEST_PROFILE=prod (ctest <name>_shm): the boxes run over the shared memory link
PROFILE = ["--profile", os.environ["FW_TEST_PROFILE"]] if os.environ.get("FW_TEST_PROFILE") else []
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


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

# A project with a graph
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
pathlib.Path(project, "package.xml").write_text("<package/>")
graph = os.path.join(project, "graphs", "e2e.graph.yaml")
pathlib.Path(graph).write_text("""version: 1
ros_distro: humble
boxes:
  front:
    blocks:
      pin:   { ros: pose_in, topics: { pose: /fwtest/in } }
      relay: { algorithm: pose_relay }
  back:
    blocks:
      pout:  { ros: pose_out, topics: { pose: /fwtest/out } }
edges:
  - pin.pose -> relay.pose
  - relay.out -> pout.pose
""")

# fw check
r = subprocess.run([fw, "check", graph], capture_output=True, text=True, env=env)
check(r.returncode == 0 and "ok (2 box(es), 3 block(s))" in r.stdout, f"fw check: {r.returncode} {r.stdout} {r.stderr}")

# The merged manifest
r = subprocess.run([fw, "manifest"], capture_output=True, text=True, env=env)
check(r.returncode == 0, f"fw manifest: {r.stderr}")
if r.returncode == 0:
    merged = json.loads(r.stdout)
    pkgs = {p["package"]: p for p in merged["packages"]}
    check(merged["fw_manifest"] == 1 and "fw_sample_ros" in pkgs, f"merged packages: {list(pkgs)}")
    builtin = {b["name"]: b for b in merged["builtin"]}
    check("fw/Gate" in builtin and builtin["fw/Gate"]["outputs"][0]["type"] == "T", f"built-in blocks: {list(builtin)}")

# Two processes, data through both
procs = [
    subprocess.Popen(
        [fw_container] + PROFILE + ["--graph", graph, "--box", b, "--autostart"],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    for b in ("front", "back")
]
rclpy.init()
node = rclpy.create_node("fw_container_test")
got = []
node.create_subscription(PoseStamped, "/fwtest/out", lambda m: got.append(m), QoSProfile(depth=10))
pub = node.create_publisher(PoseStamped, "/fwtest/in", QoSProfile(depth=10))
end = time.time() + 30
k = 0
while not got and time.time() < end and all(p.poll() is None for p in procs):
    m = PoseStamped()
    m.header.frame_id = "map"
    m.header.stamp.sec = 100 + k
    m.pose.position.z = 5.0
    pub.publish(m)
    k += 1
    rclpy.spin_once(node, timeout_sec=0.1)
check(
    got and got[0].pose.position.z == 6.0 and got[0].header.frame_id == "map", f"data through front and back: {got[:1]}"
)
print(f"received {len(got)} message(s) through front and back after {k} sent", flush=True)
node.destroy_node()
rclpy.shutdown()

for p in procs:
    if p.poll() is None:
        p.send_signal(signal.SIGINT)
for p, b in zip(procs, ("front", "back")):
    try:
        out, _ = p.communicate(timeout=20)
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
    check(p.returncode == 0, f"box {b} exit {p.returncode}:\n{out}")

# Errors: graph (with line:col), unknown block type, unknown box, duplicate block names across packages
bad = os.path.join(project, "graphs", "bad.graph.yaml")
pathlib.Path(bad).write_text("version: 1\nros_distro: humble\nboxes:\n  front:\n    worker: 2\n")
r = subprocess.run(
    [fw_container] + PROFILE + ["--graph", bad, "--box", "front"], capture_output=True, text=True, env=env
)
check(
    r.returncode == 1
    and "bad.graph.yaml:5:5: unknown key 'worker' in box 'front' (did you mean 'workers'?)" in r.stderr,
    f"bad graph: {r.returncode} {r.stderr}",
)
missing = os.path.join(project, "graphs", "missing.graph.yaml")
pathlib.Path(missing).write_text(
    "version: 1\nros_distro: humble\nboxes:\n  a:\n    blocks:\n      x: { algorithm: no_such_block }\n"
)
r = subprocess.run([fw, "check", missing], capture_output=True, text=True, env=env)
check(
    r.returncode == 1
    and "block type 'no_such_block' is in no package's manifest (searched: " in r.stderr
    and "fw_sample_ros" in r.stderr,
    f"missing block: {r.stderr}",
)
r = subprocess.run(
    [fw_container] + PROFILE + ["--graph", graph, "--box", "nope"], capture_output=True, text=True, env=env
)
check(r.returncode == 1 and "no box 'nope'" in r.stderr, f"unknown box: {r.stderr}")
r = subprocess.run([fw_container] + PROFILE + ["--graph", graph], capture_output=True, text=True, env=env)
check(r.returncode == 2 and "usage" in r.stderr, "usage")

dup = os.path.join(scratch, "dup")
os.makedirs(os.path.join(dup, "share", "ament_index", "resource_index", "fw_blocks"))
os.makedirs(os.path.join(dup, "share", "other_pkg"))
open(os.path.join(dup, "share", "ament_index", "resource_index", "fw_blocks", "other_pkg"), "w").close()
shutil.copy(
    os.path.join(prefix, "share", "fw_sample_ros", "fw_manifest.json"),
    os.path.join(dup, "share", "other_pkg", "fw_manifest.json"),
)
env2 = dict(env)
env2["AMENT_PREFIX_PATH"] = dup + ":" + env["AMENT_PREFIX_PATH"]
r = subprocess.run([fw, "manifest"], capture_output=True, text=True, env=env2)
check(r.returncode == 1 and "block 'pose_relay' is registered by two packages" in r.stderr, f"duplicate: {r.stderr}")

shutil.rmtree(scratch, ignore_errors=True)
print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
