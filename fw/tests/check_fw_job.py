"""mode: job (§4.3 EOS) through fw launch: two boxes that end by themselves (exit 0), a job whose block ends in
error (exit 4) and stops the other box with it, and fw check's warning about a source that never ends.

usage: check_fw_job.py <fw> <fw_container> <build dir> <scratch dir>
"""

import os
import re
import shutil
import subprocess
import sys

fw, fw_container, build_dir, scratch = sys.argv[1:5]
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
env["PATH"] = os.path.dirname(fw_container) + ":" + env["PATH"]
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").write("<package/>")


def graph(name, text):
    path = os.path.join(project, "graphs", name + ".graph.yaml")
    open(path, "w").write(text)
    return path


def launch(path):
    p = subprocess.run([fw, "launch", path], capture_output=True, text=True, env=env, timeout=120)
    return p.returncode, p.stdout + p.stderr


# Two boxes end by themselves
ok = graph("ok", """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    blocks:
      burst: { driver: pose_burst }
      relay: { algorithm: pose_relay }
  back:
    blocks:
      out:   { ros: pose_out, topics: { pose: /fwjob/out } }
      tally: { algorithm: PoseTally }
edges:
  - burst.pose -> [relay.pose, tally.pose]
  - relay.out -> out.pose
""")
rc, log = launch(ok)
print("ok job: fw launch exit %d" % rc, flush=True)
check(rc == 0, "the job ends by itself, exit 0:\n" + log[-3000:])
check(re.search(r"fw_container_front-\d\]: process has finished cleanly", log) and
      re.search(r"fw_container_back-\d\]: process has finished cleanly", log), "both boxes exit 0:\n" + log[-3000:])
check("every block has ended (EOS)" in log, "EOS reached:\n" + log[-3000:])
check("tallied 20 poses" in log, "nothing is lost across boxes, however the boxes start (§4.3):\n" + log[-3000:])

# A receiver that never comes: the job does not start, and says who is missing
alone = graph("alone", """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    connect_timeout: 1s
    blocks:
      burst: { driver: pose_burst }
  back:
    blocks:
      tally: { algorithm: PoseTally }
edges:
  - burst.pose -> tally.pose
""")
r = subprocess.run([fw_container, "--graph", alone, "--box", "front", "--autostart"], capture_output=True, text=True,
                   env=env, timeout=60)
check(r.returncode == 1 and "not ready within connect_timeout: back (/fw/front/burst/pose)" in r.stderr,
      "a missing receiver: %d\n%s" % (r.returncode, r.stderr[-3000:]))

# A block ends in error: its box exits 4, and the other box (a ROS input: it never ends) is stopped with it
bad = graph("bad", """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    blocks:
      burst: { driver: pose_burst }
      count: { algorithm: PoseCount }
  waiter:
    blocks:
      in:    { ros: pose_in, topics: { pose: /fwjob/in } }
      relay: { algorithm: pose_relay }
      out:   { ros: pose_out, topics: { pose: /fwjob/back } }
edges:
  - burst.pose -> count.pose
  - in.pose -> relay.pose
  - relay.out -> out.pose
""")
r = subprocess.run([fw, "check", bad], capture_output=True, text=True, env=env)
check("never sends EOS and triggers blocks: the job does not end by itself" in r.stderr, "job warning:\n" + r.stderr)
rc, log = launch(bad)
print("failing job: fw launch exit %d" % rc, flush=True)
check(rc == 4, "fw launch exits with the worst box exit code, 4:\n" + log[-3000:])
check("fw launch: box 'front' exited with 4" in log, "and names the box:\n" + log[-3000:])
check(re.search(r"fw_container_front-\d\]: process has died \[pid \d+, exit code 4", log),
      "the failing box exits 4:\n" + log[-3000:])
check("ON_EOS not called: latest input 'ref' has no value" in log, "the reason is shown:\n" + log[-3000:])
check(re.search(r"fw_container_waiter-\d\]: process has finished cleanly", log),
      "the other box is stopped (normally) with it:\n" + log[-3000:])

# A behavior block (§4.13): its tree ticks per pose, its status crosses boxes (fw_msgs/msg/BtStatus), EOS ends it
os.makedirs(os.path.join(project, "graphs", "trees"), exist_ok=True)
open(os.path.join(project, "graphs", "trees", "check.tree.yaml"), "w").write("""version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32, policy: drop_oldest } }
root:
  pose_ok: { pose: "{pose}" }
""")
tree = graph("tree", """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    blocks:
      burst: { driver: pose_burst }
      nav:   { tree: trees/check.tree.yaml }
  back:
    blocks:
      st: { algorithm: StatusTally }
edges:
  - burst.pose -> nav.pose
  - nav.status -> st.s
""")
rc, log = launch(tree)
print("tree job: fw launch exit %d" % rc, flush=True)
check(rc == 0, "the tree's job ends by itself, exit 0:\n" + log[-3000:])
check("tallied 20 tree results, last tick 20" in log, "every tick's status crossed boxes:\n" + log[-3000:])

shutil.rmtree(scratch, ignore_errors=True)
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
