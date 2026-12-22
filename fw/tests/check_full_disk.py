"""A full disk: each command that writes files says what it cannot write, exit code 1, and leaves the project as it was.

usage: check_full_disk.py <fw> <build dir> <scratch dir> <source dir>

The disk is not full: the commands run with a limit of 0 bytes to a file (RLIMIT_FSIZE), so that every write fails
after the file is opened, as on a full disk. Then without it: the same commands do write.
"""

import json
import os
import pathlib
import resource
import shutil
import signal
import subprocess
import sys

from checks import check, finish

fw, build_dir, scratch, source = [os.path.abspath(a) for a in sys.argv[1:5]]
fixtures = pathlib.Path(source, "tests", "fixtures")

shutil.rmtree(scratch, ignore_errors=True)
prefix, home = os.path.join(scratch, "install"), os.path.join(scratch, "home")
os.makedirs(home)
env = dict(os.environ, HOME=home, AMENT_PREFIX_PATH=prefix + ":" + os.environ.get("AMENT_PREFIX_PATH", ""))
env.pop("XDG_DATA_HOME", None)
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample_ros", "--prefix", prefix],
    capture_output=True,
    text=True,
)
check(r.returncode == 0, f"install fw_sample_ros: {r.stderr}")

root = pathlib.Path(scratch, "ekf_nav")
shutil.copytree(fixtures / "ekf_nav", root)
(root / "graphs" / "nav_live.graph.yaml").unlink()  # it drives a robot that is not here
(root / "graphs" / "sample.graph.yaml").write_text(
    "version: 1\nros_distro: humble\nboxes:\n  front:\n    blocks:\n"
    "      pin:   { ros: pose_in, topics: { pose: /full_disk/in } }  # from outside\n"
    "      relay: { algorithm: pose_relay }\n"
    "      pout:  { ros: pose_out, topics: { pose: /full_disk/out } }\n"
    "edges:\n  - pin.pose -> relay.pose\n  - relay.out -> pout.pose\n"
)
(root / "nav.xml").write_text('<root BTCPP_format="4"><BehaviorTree ID="home"><AlwaysSuccess/></BehaviorTree></root>\n')
(root / "graphs" / "trees" / "home.tree.yaml").write_text("version: 1\nroot:\n  AlwaysFailure: {}\n")
(root / ".devcontainer").mkdir(exist_ok=True)
(root / ".devcontainer" / "devcontainer.json").write_text('{\n  "name": "nav",\n  "image": "x"\n}\n')
(root / ".claude" / "skills" / "fw").mkdir(parents=True, exist_ok=True)
(root / ".claude" / "skills" / "fw" / "SKILL.md").write_text("an earlier version's\n")


def full():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))


def run(args, stdin, limit=None):
    return subprocess.run(
        [fw, *args], cwd=root, env=env, input=stdin, capture_output=True, text=True, timeout=120, preexec_fn=limit
    )


def snapshot():
    return {str(p.relative_to(root)): p.read_bytes() for p in sorted(root.rglob("*")) if p.is_file()}


# An edit of several files: a port's new name, in the C++ and in the graphs that use it
target = "algorithms/Ekf/Ekf.cpp#Ekf"
shown = run(["spec", "show", target, "--json"], None)
check(shown.returncode == 0, f"spec show {target}: {shown}")
spec = json.loads(shown.stdout)["items"][0]["spec"]
port = spec["outputs"][0]["name"]
renamed = json.dumps(spec).replace(f'"{port}"', '"renamed"')

for args, stdin in (
    (["scaffold", "lift", "--kind", "algorithm", "--input", "x=geometry_msgs/msg/PoseStamped"], None),
    (["scaffold", "Gains", "--kind", "params", "--field", "kp:double=0.5"], None),
    (["scaffold", "Correction", "--kind", "adapter", "--to", "geometry_msgs/msg/PoseStamped"], None),
    (["spec", "apply", target, "--rename", f"{port}=renamed"], renamed),
    (["bt", "import", "nav.xml", "graphs/trees", "--force"], None),
    (["bt", "export", "graphs/trees/home.tree.yaml", "-o", "home.xml"], None),
    (["launch", "--no-run", "graphs/sample.graph.yaml"], None),
    (["launch", "--no-run", "-o", "sample.launch.py", "graphs/sample.graph.yaml"], None),
    (["docs", "generate"], None),
    (["robots", "migrate"], None),
    (["skill", "--update"], None),
    (["new", "other"], None),
):
    what = "fw " + " ".join(args)
    before = snapshot()
    r = run(args, stdin, full)
    after = snapshot()
    check(r.returncode == 1 and "cannot write" in r.stderr, f"{what} on a full disk: {r}")
    changed = sorted(f for f in set(before) | set(after) if before.get(f) != after.get(f))
    if args[0] == "new":  # its folders are kept for git with empty files
        changed = [f for f in changed if not f.endswith(".gitkeep")]
        shutil.rmtree(root / "other", ignore_errors=True)
    check(not changed, f"{what} on a full disk changed {changed}")
    r = run(args, stdin)
    now = snapshot()
    check(r.returncode == 0 and now != before, f"{what} with room on the disk: {r}")
    if args[0] == "spec":
        check(len([f for f in before if now.get(f) != before[f]]) > 1, f"{what} is to change more than one file")
    left = [f for f in now if f.endswith(".fw-new")]
    check(not left, f"{what} left {left}")

finish()
