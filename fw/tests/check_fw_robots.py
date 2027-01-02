#!/usr/bin/env python3
"""fw robots diff and sync: a project's robot against the shared one of its name, and each copied over the other.

usage: check_fw_robots.py <fw> <scratch dir>
"""

import json
import os
import pathlib
import shutil
import stat
import subprocess
import sys

fw = sys.argv[1]
scratch = pathlib.Path(sys.argv[2])
shutil.rmtree(scratch, ignore_errors=True)
project, assets = scratch / "project", scratch / "assets"
mine, shared = project / "robots/rover", assets / "robots/rover"
mine.mkdir(parents=True)
(assets / "robots").mkdir(parents=True)
(project / "package.xml").write_text("<package format='3'><name>p</name></package>\n")
# No name and mail of the machine's: fw commits all the same. Folders of another owner (a mount) are git's business
home = scratch / "home"
home.mkdir()
env = {**os.environ, "FW_ASSETS_DIR": str(assets), "HOME": str(home), "GIT_CONFIG_NOSYSTEM": "1"}


def robots(*args, cwd=project, expect=0, **more):
    r = subprocess.run([fw, "robots", *args], cwd=cwd, env=env, capture_output=True, text=True, timeout=60, **more)
    assert r.returncode == expect, (args, r)
    return r


def diff(*args, expect=0):
    return json.loads(robots("diff", *args, "--json", expect=expect).stdout)["robots"]


def sync(*args, expect=0):
    j = json.loads(robots("sync", *args, "--json", expect=expect).stdout)
    assert j["fw_robots_sync"] == 1 and bool(j["error"]) == (expect != 0), j
    return j


def git(where, *args):
    me = ["-c", "user.name=t", "-c", "user.email=t@t"]
    r = subprocess.run(["git", "-C", where, *me, *args], env=env, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, (args, r)
    return r.stdout


def rover(rate=200, comment=""):
    return (
        f"fw_robot: 1{comment}\nname: rover\nmodel: urdf/rover.urdf\n"
        f"sensors:\n  imu: {{ kind: imu, frame: imu_link, rate: {rate} }}\n"
    )


# ---- no shared robot of that name yet
(mine / "robot.yaml").write_text(rover())
(mine / "urdf").mkdir()
(mine / "urdf/rover.urdf").write_text("<robot name='rover'/>\n")
(mine / "meshes").mkdir()
(mine / "meshes/wheel.stl").write_bytes(bytes(range(256)) * 4)
(mine / "tool.sh").write_text("#!/bin/sh\n")
(mine / "tool.sh").chmod(0o750)
(mine / ".gitignore").write_text("*.tmp\n")
d = diff(expect=1)
assert [(r["name"], r["state"], r["folder"]) for r in d] == [("rover", "not_shared", str(mine))], d
assert "fw robots sync rover --to-shared\n" in robots("diff", expect=1).stdout
assert "not shared yet" in robots("list").stdout

would = sync("rover", "--to-shared", "--dry-run")
assert would["done"] is False and not shared.exists() and not list((assets / "robots").iterdir()), would
assert would["written"] == ["meshes/wheel.stl", "robot.yaml", "tool.sh", "urdf/rover.urdf"] == would["new"], would
old = os.umask(0o077)  # a person's files only they may read: the world is another user
try:
    made = sync("rover", "--to-shared")
finally:
    os.umask(old)
assert made["done"] and made["note"] == "" and made["to"] == str(shared), made
assert (shared / "meshes/wheel.stl").read_bytes() == (mine / "meshes/wheel.stl").read_bytes()
for p in [shared, shared / "meshes", shared / "robot.yaml", shared / "meshes/wheel.stl"]:
    want = 0o005 if p.is_dir() else 0o004
    assert stat.S_IMODE(p.stat().st_mode) & want == want, (p, oct(p.stat().st_mode))
assert os.access(shared / "tool.sh", os.X_OK)
assert not (shared / ".gitignore").exists() and git(shared, "status", "--porcelain") == ""
assert len(git(shared, "log", "--oneline").splitlines()) == 1
assert [p.name for p in (assets / "robots").iterdir()] == ["rover"], "nothing of the making is left"
assert diff()[0]["state"] == "same" and diff()[0]["files"] == []
assert "already has the files" in robots("sync", "rover", "--to-shared").stdout

# ---- the robot changes: what differs, and the sync again and again without a question
(mine / "robot.yaml").write_text(rover(rate=50))
d = diff("rover", expect=1)[0]
assert d["state"] == "different" and d["files"] == ["robot.yaml"], d
assert d["differences"] == [{"path": "sensors.imu.rate", "project": "50", "shared": "200"}], d
said = robots("diff", expect=1).stdout
assert "sensors.imu.rate: 50 | 200" in said and "--to-shared | --from-shared" in said, said
assert "1 difference(s)" in robots("list").stdout
listed = json.loads(robots("list", "--json").stdout)["project"]
assert [(r["name"], r["state"], r["differences"]) for r in listed] == [("rover", "different", 1)], listed
for rate in (50, 60, 70):  # what was there: committed the first time, fw's own copy the next ones
    (mine / "robot.yaml").write_text(rover(rate=rate))
    j = sync("rover", "--to-shared")
    assert j["done"] and j["written"] == ["robot.yaml"] and j["lost"] == [] and j["new"] == [], j
assert git(shared, "status", "--porcelain") == " M robot.yaml\n", "fw leaves the commit to the person"

# a comment is no difference, and the files are still not alike
(mine / "robot.yaml").write_text(rover(rate=70, comment="   # measured"))
d = diff()[0]
assert d["state"] == "same" and d["files"] == ["robot.yaml"], d
# the model is part of the robot; a mesh is not, and is told
(mine / "urdf/rover.urdf").write_text("<robot name='longer'/>\n")
(mine / "meshes/wheel.stl").write_bytes(b"x")
d = diff(expect=1)[0]
assert [x["path"] for x in d["differences"]] == ["urdf/rover.urdf"] and "meshes/wheel.stl" in d["files"], d
assert sync("rover", "--to-shared")["done"] and diff()[0]["files"] == []


# ---- fw check warns of it where the graph has a sim target, and the editor reads the same in robots[].shared
def check(text, *args, expect=0):
    graph = project / "graphs/drive.graph.yaml"
    graph.parent.mkdir(exist_ok=True)
    graph.write_text(f"version: 1\nros_distro: {os.environ['ROS_DISTRO']}\n" + text)
    return subprocess.run([fw, "check", *args, graph], env=env, capture_output=True, text=True, timeout=60)


if os.environ.get("ROS_DISTRO"):
    blocks = "boxes: { main: { blocks: { imu: { sim: { imu: imu }, targets: [sim] } } } }\n"
    own = "robots: { rover: { kind: rover, path: ../robots/rover } }\n"
    assert "warning" not in check(own + blocks).stderr
    (mine / "robot.yaml").write_text(rover(rate=71))
    r = check(own + blocks)
    assert (
        r.returncode == 0 and f"robot 'rover' is not the robot of {shared}, which the simulated world reads" in r.stderr
    )
    assert "sensors.imu.rate is 71 in the project's, 70 in the shared one; fw robots sync rover --to-shared" in r.stderr
    assert "not the robot of" not in check(own + blocks, "--target", "real").stderr
    assert "not the robot of" not in check("robots: { rover: { kind: rover } }\n" + blocks).stderr, "named only"
    said = json.loads(check(own + blocks, "--json").stdout)
    assert [d["code"] for d in said["diagnostics"] if "not the robot of" in d["message"]] == ["robot_differs"], said
    assert said["robots"][0]["shared"] == {
        "state": "different",
        "folder": str(shared),
        "differences": [{"path": "sensors.imu.rate", "project": "71", "shared": "70"}],
        "why": "",
    }, said["robots"]
    (mine / "robot.yaml").write_text((shared / "robot.yaml").read_text())
    assert json.loads(check(own + blocks, "--json").stdout)["robots"][0]["shared"]["state"] == "same"

# ---- a person's own change of the shared robot is not written over
(shared / "robot.yaml").write_text(rover(rate=99))
(shared / "notes.txt").write_text("mine\n")
j = sync("rover", "--to-shared", expect=1)
assert j["lost"] == ["robot.yaml"] and "robot.yaml; commit them first, or --force" in j["error"] and not j["done"], j
assert j["only_there"] == ["notes.txt"], j
assert (shared / "robot.yaml").read_text() == rover(rate=99)
j = sync("rover", "--to-shared", "--dry-run")
assert j["lost"] == ["robot.yaml"] and not j["done"], j
assert "committed nowhere" in robots("sync", "rover", "--to-shared", "--dry-run").stdout
git(shared, "add", "-A")
git(shared, "commit", "-qm", "99")
assert sync("rover", "--to-shared")["done"], "committed: it can be had again"
(shared / "robot.yaml").write_text(rover(rate=98))
assert sync("rover", "--to-shared", "--force")["done"]
assert (shared / "robot.yaml").read_text() == (mine / "robot.yaml").read_text()
assert (shared / "notes.txt").read_text() == "mine\n", "nothing is deleted"

# ---- the other way: into the project
(shared / "robot.yaml").write_text(rover(rate=10))
j = sync("rover", "--from-shared", expect=1)  # the project is in no git: fw cannot give back what it has
assert "robot.yaml" in j["lost"] and (mine / "robot.yaml").read_text() != rover(rate=10), j
git(project, "init", "-q", "-b", "main")
git(project, "add", "-A")
git(project, "commit", "-qm", "all")
j = sync("rover", "--from-shared")
assert j["done"] and j["from"] == str(shared) and j["to"] == str(mine), j
assert (mine / "robot.yaml").read_text() == rover(rate=10) and (mine / ".gitignore").read_text() == "*.tmp\n"
(shared / "robot.yaml").write_text(rover(rate=11))
assert sync("rover", "--from-shared")["done"], "what fw wrote may be written over"
(mine / "robot.yaml").write_text(rover(rate=12))
assert sync("rover", "--from-shared", expect=1)["lost"] == ["robot.yaml"]
# a robot that the project does not have yet
arm = assets / "robots/arm"
arm.mkdir()
(arm / "robot.yaml").write_text("fw_robot: 1\nname: arm\n")
assert sync("arm", "--from-shared")["new"] == ["robot.yaml"]
assert (project / "robots/arm/robot.yaml").is_file() and not (project / "robots/arm/.git").exists()
assert diff("arm")[0]["state"] == "same"

# ---- a folder instead of a name; a robot kept elsewhere in the project
shutil.copytree(mine, project / "more/rover")
assert diff("robots/rover/", expect=1)[0]["folder"] == str(mine)
assert diff("./more/rover", expect=1)[0]["folder"] == str(project / "more/rover")
robots("diff", "./more", expect=2)
robots("diff", "nobody", expect=2)
assert "no robot 'nobody'" in sync("nobody", "--to-shared", expect=1)["error"]
assert sync(str(shared), "--to-shared", expect=1)["error"].endswith("there is nothing to copy")
assert diff(str(shared))[0]["state"] == "shared"

# ---- what cannot be copied
shutil.rmtree(project / "more")
(mine / "robot.yaml").write_text("fw_robot: 1\nname: rover\nsensors: [\n")
assert diff("rover", expect=1)[0]["state"] == "unknown", "a broken robot.yaml: found by its folder"
assert sync("rover", "--to-shared", expect=1)["written"] == []
assert sync("rover", "--from-shared", "--force")["done"], "a broken one is replaced by the shared one"
(mine / "meshes/wheel.stl").write_text("version https://git-lfs.github.com/spec/v1\noid sha256:0\nsize 1\n")
assert "git lfs pull" in sync("rover", "--to-shared", expect=1)["error"]
(mine / "meshes/wheel.stl").write_bytes(b"y")
(mine / "linked").symlink_to(project)
assert "cannot be copied" in sync("rover", "--to-shared", expect=1)["error"]
(mine / "linked").unlink()
(mine / "linked.txt").symlink_to(project / "package.xml")  # a linked file is the file it names
assert sync("rover", "--to-shared")["done"]
assert not (shared / "linked.txt").is_symlink() and "<package" in (shared / "linked.txt").read_text()
# the folder of the shared robot cannot be written
if os.geteuid() == 0:
    for p in [scratch, *scratch.rglob("*")]:
        os.chmod(p, stat.S_IMODE(p.stat().st_mode) | (0o055 if p.is_dir() else 0o044))
    (mine / "robot.yaml").write_text(rover(rate=1))
    r = robots("sync", "./robots/rover", "--to-shared", "--force", expect=1, user=65534)
    assert f"cannot write {shared}: Permission denied" in r.stderr, r

# ---- no robots root, no project, and arguments
env["FW_ASSETS_DIR"] = str(scratch / "none")
d = diff("arm", expect=1)[0]
assert d["state"] == "unknown" and "no robots folder" in d["why"], d
assert "no robots folder" in sync("arm", "--from-shared", expect=1)["error"]
assert sync("arm", "--to-shared")["done"] and (scratch / "none/robots/arm/robot.yaml").is_file(), "fw makes the folder"
robots("sync", "arm", expect=2)
robots("sync", "--to-shared", expect=2)
robots("sync", "arm", "--to-shared", "--from-shared", expect=2)
robots("sync", "arm", "--to-shared", cwd=scratch, expect=1)
robots("diff", cwd=scratch, expect=2)
(project / "robots/arm/robot.yaml").unlink()
(mine / "robot.yaml").unlink()
assert robots("diff").stdout.startswith("the project has no robot of its own")
print("ok")
