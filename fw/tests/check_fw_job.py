"""mode: job through fw launch: two boxes that end by themselves (exit 0), a job whose block ends in
error (exit 4) and stops the other box with it, and fw check's warning about a source that never ends.

usage: check_fw_job.py <fw> <fw_container> <build dir> <scratch dir>
"""

import fcntl
import json
import os
import pathlib
import re
import shutil
import socket
import struct
import subprocess
import sys
import time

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
env["PATH"] = os.path.dirname(fw_container) + ":" + env["PATH"]
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
pathlib.Path(project, "package.xml").write_text("<package/>")


def graph(name, text):
    path = os.path.join(project, "graphs", name + ".graph.yaml")
    pathlib.Path(path).write_text(text)
    return path


def launch(path):
    p = subprocess.run([fw, "launch"] + PROFILE + [path], capture_output=True, text=True, env=env, timeout=120)
    return p.returncode, p.stdout + p.stderr


# Two boxes end by themselves
ok = graph(
    "ok",
    """version: 1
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
""",
)
rc, log = launch(ok)
print(f"ok job: fw launch exit {rc}", flush=True)
check(rc == 0, "the job ends by itself, exit 0:\n" + log[-3000:])
check(
    re.search(r"fw_container_front-\d\]: process has finished cleanly", log)
    and re.search(r"fw_container_back-\d\]: process has finished cleanly", log),
    "both boxes exit 0:\n" + log[-3000:],
)
check("every block has ended (EOS)" in log, "EOS reached:\n" + log[-3000:])
check("tallied 20 poses" in log, "nothing is lost across boxes, however the boxes start:\n" + log[-3000:])

# A receiver that never comes: the job does not start, and says who is missing
alone = graph(
    "alone",
    """version: 1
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
""",
)
r = subprocess.run(
    [fw_container] + PROFILE + ["--graph", alone, "--box", "front", "--autostart"],
    capture_output=True,
    text=True,
    env=env,
    timeout=60,
)
# Under prod the line goes on with ", shared memory)"
check(
    r.returncode == 1 and "not ready within connect_timeout: back (/fw/front/burst/pose" in r.stderr,
    f"a missing receiver: {r.returncode}\n{r.stderr[-3000:]}",
)

# A block ends in error: its box exits 4, and the other box (a ROS input: it never ends) is stopped with it
bad = graph(
    "bad",
    """version: 1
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
""",
)
r = subprocess.run([fw, "check", bad], capture_output=True, text=True, env=env)
check("never sends EOS and triggers blocks: the job does not end by itself" in r.stderr, "job warning:\n" + r.stderr)
rc, log = launch(bad)
print(f"failing job: fw launch exit {rc}", flush=True)
check(rc == 4, "fw launch exits with the worst box exit code, 4:\n" + log[-3000:])
check("fw launch: box 'front' exited with 4" in log, "and names the box:\n" + log[-3000:])
check(
    re.search(r"fw_container_front-\d\]: process has died \[pid \d+, exit code 4", log),
    "the failing box exits 4:\n" + log[-3000:],
)
check("ON_EOS not called: latest input 'ref' has no value" in log, "the reason is shown:\n" + log[-3000:])
check(
    re.search(r"fw_container_waiter-\d\]: process has finished cleanly", log),
    "the other box is stopped (normally) with it:\n" + log[-3000:],
)

# A behavior block: its tree ticks per pose, its status crosses boxes (fw_msgs/msg/BtStatus), EOS ends it
os.makedirs(os.path.join(project, "graphs", "trees"), exist_ok=True)
pathlib.Path(project, "graphs", "trees", "check.tree.yaml").write_text("""version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 32, policy: drop_oldest } }
root:
  pose_ok: { pose: "{pose}" }
""")
tree = graph(
    "tree",
    """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    tap_record: true
    blocks:
      burst: { driver: pose_burst }
      nav:   { tree: trees/check.tree.yaml }
  back:
    blocks:
      st: { algorithm: StatusTally }
edges:
  - burst.pose -> nav.pose
  - nav.status -> st.s
taps:
  - { trace: nav, record: true, checkpoint: 5s }
""",
)
rc, log = launch(tree)
print(f"tree job: fw launch exit {rc}", flush=True)
check(rc == 0, "the tree's job ends by itself, exit 0:\n" + log[-3000:])
check("tallied 20 tree results, last tick 20" in log, "every tick's status crossed boxes:\n" + log[-3000:])

# Its recording: one session of this launch, read back by fw rec and fw bt trace
runs = os.path.join(project, "out", "runs")
sessions = sorted(os.listdir(runs)) if os.path.isdir(runs) else []
check(len(sessions) == 1 and sessions[0].endswith("_tree"), f"one session, the others were empty: {sessions}")
sid = sessions[0] if sessions else "none"
files = os.listdir(os.path.join(runs, sid)) if sessions else []
check(
    f"fw: session {sid}, recording to " in log and f"see it with: fw rec show {sid}" in log,
    "fw launch says where it records, and at the end what:\n" + log[-3000:],
)
check(len(files) == 1 and re.fullmatch(r"front-[0-9a-f]{8}\.mcap", files[0]), f"the front box's recording: {files}")


def fw_run(*args):
    return subprocess.run([fw, *args], capture_output=True, text=True, env=env, timeout=60, cwd=project)


r = fw_run("rec", "list", "--json")
listed = json.loads(r.stdout) if r.returncode == 0 else {}
s0 = (listed.get("sessions") or [{}])[0]
check(
    s0.get("session") == sid
    and s0.get("boxes") == {"front": 1}
    and s0.get("state") == "done"
    and s0.get("graph") == "tree"
    and s0.get("changed") is False,
    f"fw rec list: {r.stdout} {r.stderr}",
)
r = fw_run("rec", "show", sid[:15])
check(
    r.returncode == 0
    and "graph/tree.graph.yaml" in r.stdout
    and "graphs/trees/check.tree.yaml" in r.stdout
    and "changed" not in r.stdout
    and "/fw/tap/front/nav/_checkpoint" in r.stdout,
    "fw rec show:\n" + r.stdout + r.stderr,
)
mcap = os.path.join(runs, sid, files[0]) if files else "none"
r = fw_run("bt", "trace", mcap, "--json")
t = (json.loads(r.stdout) if r.returncode == 0 else [{}])[0]
check(
    t.get("block") == "nav"
    and t.get("box") == "front"
    and t.get("tick_seq") == 20
    and t.get("known") is True
    and t.get("checked", 0) >= 3
    and t.get("mismatched") == 0
    and t.get("tree") == "trees/check.tree.yaml"
    and [n["kind"] for n in t.get("nodes", [])] == ["pose_ok"],
    f"fw bt trace: {r.stdout} {r.stderr}",
)
r = fw_run("bt", "trace", mcap, "--at", "4.5")
check(
    r.returncode == 0 and "front/nav  tick 5 " in r.stdout and "pose_ok" in r.stdout,
    "fw bt trace --at:\n" + r.stdout + r.stderr,
)
check(
    fw_run("rec", "note", sid, "the tree job").returncode == 0 and "the tree job" in fw_run("rec", "list").stdout,
    "fw rec note",
)

# Every place's recordings: the project's, FW_RUNTIME_DIR's and the package's runtime folder
check(s0.get("location") == project and s0.get("location_kind") == "project", f"the session's place: {s0}")
elsewhere = os.path.join(scratch, "elsewhere")  # FW_RUNTIME_DIR
xdg = os.path.join(scratch, "xdg")  # its fw/<package>: what ros2 launch of the installed package records into
shutil.rmtree(elsewhere, ignore_errors=True)
shutil.rmtree(xdg, ignore_errors=True)
shutil.copytree(os.path.join(runs, sid), os.path.join(elsewhere, "out", "runs", "20260101-000000_env"))
pkg = re.search(r"<name>([^<]+)</name>", pathlib.Path(project, "package.xml").read_text())
pkg = pkg.group(1) if pkg else os.path.basename(project)
shutil.copytree(os.path.join(runs, sid), os.path.join(xdg, "fw", pkg, "out", "runs", "20260101-000001_inst"))
shutil.copytree(os.path.join(runs, sid), os.path.join(xdg, "fw", "other_pkg", "out", "runs", "20260101-000002_other"))
# fw/assets is the shared robots' and worlds' folder, not a package: --all leaves it out
shutil.copytree(os.path.join(runs, sid), os.path.join(xdg, "fw", "assets", "out", "runs", "20260101-000003_assets"))
env_places = dict(env, FW_RUNTIME_DIR=elsewhere, XDG_DATA_HOME=xdg)


def rec_json(*args, e=env_places):
    r = subprocess.run(
        [fw, "rec", "list", "--json", *args], capture_output=True, text=True, env=e, timeout=60, cwd=project
    )
    return {s["session"]: s for s in json.loads(r.stdout)["sessions"]} if r.returncode == 0 else {"error": r.stderr}


got = rec_json()
check(
    set(got) == {sid, "20260101-000000_env", "20260101-000001_inst"}
    and got["20260101-000000_env"]["location_kind"] == "env"
    and got["20260101-000000_env"]["location"] == elsewhere
    and got["20260101-000001_inst"]["location_kind"] == "installed"
    and got[sid]["location_kind"] == "project",
    f"fw rec list finds every place's: {got}",
)
check(
    set(rec_json("--all")) == {sid, "20260101-000000_env", "20260101-000001_inst", "20260101-000002_other"},
    "--all: every package's too, not the assets folder's",
)
check(set(rec_json("--runtime-dir", elsewhere)) == {"20260101-000000_env"}, "--runtime-dir: only that folder's")
r = subprocess.run(
    [fw, "rec", "show", "20260101-000001"], capture_output=True, text=True, env=env_places, timeout=60, cwd=project
)
check(
    r.returncode == 0 and os.path.join(xdg, "fw", pkg, "out", "runs", "20260101-000001_inst") in r.stdout,
    "fw rec show finds the installed package's, as the end of a run says: " + r.stdout + r.stderr,
)
r = subprocess.run([fw, "rec", "list"], capture_output=True, text=True, env=env_places, timeout=60, cwd=project)
check(
    r.returncode == 0 and " IN" in r.stdout.splitlines()[0] and elsewhere in r.stdout,
    "the table says where: " + r.stdout,
)

# fw rec mv: a new name in the same place; what the first name told is kept in session.yaml
r = fw_run("rec", "mv", sid, "first_tree_run")
moved = os.path.join(runs, "first_tree_run")
check(
    r.returncode == 0
    and os.path.isdir(moved)
    and not os.path.exists(os.path.join(runs, sid))
    and "graph: tree" in pathlib.Path(moved, "session.yaml").read_text(),
    "fw rec mv: " + r.stdout + r.stderr,
)
got = rec_json(e=env)
check(
    got.get("first_tree_run", {}).get("graph") == "tree" and got["first_tree_run"]["start"] == s0.get("start"),
    f"renamed, its graph and start as before: {got}",
)
check(fw_run("rec", "show", "first_tree_run").returncode == 0, "found by its new name")
check(fw_run("rec", "mv", "first_tree_run", "a/b").returncode == 2, "a name is one folder")
os.makedirs(os.path.join(runs, "taken"))
pathlib.Path(runs, "taken", "x.txt").write_text("x")
r = fw_run("rec", "mv", "first_tree_run", "taken")
check(r.returncode == 1 and "there already" in r.stderr, "not onto another: " + r.stderr)
shutil.rmtree(os.path.join(runs, "taken"))
# One still being recorded (its .partial locked by the box) is not renamed or removed
live_dir = os.path.join(runs, "20260101-000003_live")
os.makedirs(live_dir)
shutil.copy(os.path.join(moved, files[0]), os.path.join(live_dir, files[0] + ".partial"))
held = open(os.path.join(live_dir, files[0] + ".partial"), "rb")
fcntl.flock(held, fcntl.LOCK_EX)
r = fw_run("rec", "mv", "20260101-000003_live", "x")
check(
    r.returncode == 1 and "still being recorded" in r.stderr and os.path.isdir(live_dir),
    "mv refuses a recording: " + r.stderr,
)
r = fw_run("rec", "rm", "20260101-000003_live", "--yes")
check(r.returncode == 1 and os.path.isdir(live_dir), "rm refuses a recording: " + r.stdout)
held.close()
shutil.rmtree(live_dir)
sid = "first_tree_run"
r = fw_run("rec", "prune", "--keep", "0")
check(
    r.returncode == 0 and "would remove" in r.stdout and os.path.isdir(os.path.join(runs, sid)),
    "prune without --yes: " + r.stdout,
)
r = fw_run("rec", "rm", sid, "--yes")
check(r.returncode == 0 and not os.path.exists(os.path.join(runs, sid)), "fw rec rm: " + r.stdout + r.stderr)

# Streamed live: while a graph runs, a client of fw_agent (as the viewer is) watches the tree's trace
# and a ROS-typed output; each comes as its channel line, then binary frames of CDR
drip = graph(
    "drip",
    """version: 1
ros_distro: humble
mode: job
boxes:
  front:
    blocks:
      drip: { driver: pose_drip }
      nav:  { tree: trees/check.tree.yaml }
edges:
  - drip.pose -> nav.pose
""",
)


def agent_socket():
    d = os.path.join(env["XDG_RUNTIME_DIR"], "fw") if env.get("XDG_RUNTIME_DIR") else f"/tmp/fw-{os.getuid()}"
    return os.path.join(d, "agent.sock")


class Watcher:
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(agent_socket())
        self.s.settimeout(0.2)
        self.buf = b""
        self.lines, self.frames = [], []

    def send(self, m):
        self.s.sendall((json.dumps(m) + "\n").encode())

    def read(self, until, limit=10.0):
        end = time.time() + limit
        while time.time() < end:
            while self.buf:
                if self.buf[0] == 0:
                    if len(self.buf) < 5:
                        break
                    n = struct.unpack_from("<I", self.buf, 1)[0]
                    if len(self.buf) < 5 + n:
                        break
                    ch, t = struct.unpack_from("<Iq", self.buf, 5)
                    self.frames.append((ch, t, self.buf[17 : 5 + n]))
                    self.buf = self.buf[5 + n :]
                else:
                    nl = self.buf.find(b"\n")
                    if nl < 0:
                        break
                    self.lines.append(json.loads(self.buf[:nl]))
                    self.buf = self.buf[nl + 1 :]
            if until():
                return True
            try:
                d = self.s.recv(65536)
                if not d:
                    return until()
                self.buf += d
            except TimeoutError:
                pass
        return until()

    def reply(self):
        self.read(lambda: any("op" not in line for line in self.lines))
        for i, line in enumerate(self.lines):
            if "op" not in line:
                return self.lines.pop(i)
        return {}


p = subprocess.Popen(
    [fw, "launch"] + PROFILE + [drip], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env
)
box = None
w = None
end = time.time() + 30
while time.time() < end and box is None:
    try:
        w = w or Watcher()
        w.send({"op": "subscribe"})
        r = w.reply()
        for b in r.get("boxes", []):
            if b["graph"].endswith("drip.graph.yaml") and any(t["kind"] == "trace" for t in b.get("tappable", [])):
                box = b
    except OSError:
        w = None
    if box is None:
        time.sleep(0.2)
check(box is not None, "the drip graph's box is listed with what it can stream")
if box:
    kinds = {(t["kind"], t["name"]) for t in box["tappable"]}
    check(("trace", "nav") in kinds and ("output", "drip.pose") in kinds, "tappable: {}".format(box["tappable"]))
    for kind, name in [("trace", "nav"), ("output", "drip.pose")]:
        w.send({"op": "stream", "pid": box["pid"], "kind": kind, "name": name, "on": True})
        r = w.reply()
        check(r.get("ok") is True, f"stream {kind} {name}: {r}")

    def chans():
        return {line["id"]: line for line in w.lines if line.get("op") == "channel"}

    def by(topic):
        return [f for f in w.frames if chans().get(f[0], {}).get("topic") == topic]

    w.read(lambda: len(by("/fw/tap/front/nav/_trace")) >= 5 and len(by("/fw/tap/front/drip/pose")) >= 5)
    c = {line["topic"]: line for line in chans().values()}
    check(
        set(c)
        >= {
            "/fw/tap/front/nav/_trace",
            "/fw/tap/front/nav/_checkpoint",
            "/fw/tap/front/nav/_tree_info",
            "/fw/tap/front/drip/pose",
        },
        f"the channels: {sorted(c)}",
    )
    pose = c.get("/fw/tap/front/drip/pose", {})
    check(
        pose.get("type") == "geometry_msgs/msg/PoseStamped"
        and "Header header" in pose.get("schema", "")
        and "MSG: std_msgs/Header" in pose.get("schema", "")
        and pose.get("encoding") == "cdr",
        f"the pose channel says its type and its .msg definition: {pose}",
    )
    check(c.get("/fw/tap/front/nav/_trace", {}).get("trace") is True, "the trace's channel is a trace")
    check(
        len(by("/fw/tap/front/nav/_checkpoint")) >= 1 and len(by("/fw/tap/front/nav/_tree_info")) >= 1,
        "the trace begins with tree info and a checkpoint",
    )
    poses = by("/fw/tap/front/drip/pose")
    # CDR: 4-byte encapsulation, header stamp sec int32, nanosec uint32, frame_id string, then the pose's doubles
    check(
        len(poses) >= 5 and all(f[2][:2] == b"\x00\x01" and f[1] > 0 for f in poses),
        "the pose frames are CDR (little-endian)",
    )
    secs = [struct.unpack_from("<i", f[2], 4)[0] for f in poses]
    check(secs == sorted(secs) and len(set(secs)) == len(secs), f"the poses in order: {secs}")
    w.send({"op": "stream", "pid": box["pid"], "kind": "output", "name": "drip.pose", "on": False})
    check(w.reply().get("ok") is True, "stream off")
if w:
    w.s.close()
try:
    out, _ = p.communicate(timeout=60)
except subprocess.TimeoutExpired:
    p.kill()
    out, _ = p.communicate()
check(p.returncode == 0, "the drip job ends by itself:\n" + out[-3000:])

shutil.rmtree(scratch, ignore_errors=True)
print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
