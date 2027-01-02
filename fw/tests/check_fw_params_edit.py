"""fw params edit: values written into a file of config/ and taken out of it, with nothing that runs; its --json, which
the editor's form of a config file writes with, does the same to a text on stdin.

usage: check_fw_params_edit.py <fw> <scratch dir>
"""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import yaml
from checks import check, finish

fw, scratch = sys.argv[1:3]
shutil.rmtree(scratch, ignore_errors=True)
project = Path(scratch) / "project"
runtime = Path(scratch) / "runtime"
(project / "config" / "sensors").mkdir(parents=True)
(project / "package.xml").write_text(
    '<package format="3"><name>p</name><version>0.0.1</version><description>d</description>'
    '<maintainer email="a@b.c">m</maintainer><license>x</license></package>\n'
)
env = {k: v for k, v in os.environ.items() if k != "FW_RUNTIME_DIR"}


def run(*args, stdin=None, **more):
    return subprocess.run(
        [fw, "params", "edit", *args],
        cwd=project,
        env={**env, **more},
        input=stdin,
        capture_output=True,
        text=True,
        timeout=60,
    )


FILE = """# EKF noise
q_pos: 0.01   # m
q_yaw: 0.001

# of the wheels
r_odom: 0.05
left:
  # the gains
  kp: 3   # per rad
  limits: [1, 2]
mode: "slow"
"""
# What is written, what the file then is, and its edits for --json
CASES = [
    ("a number", ["r_odom=0.1"], FILE.replace("0.05", "0.1")),
    ("a number below zero", ["/q_yaw=-0.5"], FILE.replace("0.001", "-0.5")),
    ("a key in a map", ["left/kp=4.5"], FILE.replace("kp: 3 ", "kp: 4.5 ")),
    ("a list", ["left/limits=[3, 4, 5]"], FILE.replace("[1, 2]", "[3, 4, 5]")),
    ("a text", ["mode=fast"], FILE.replace('"slow"', "fast")),
    ("several", ["q_pos=1", "q_yaw=2"], FILE.replace("0.01 ", "1 ").replace("0.001", "2")),
    ("one that the file does not have", ["r_gps=2.5"], FILE + "r_gps: 2.5\n"),
    ("one of a map that the file does not have", ["right/kp=2"], FILE + "right:\n  kp: 2\n"),
    ("out, with the comment after it", ["q_pos="], FILE.replace("q_pos: 0.01   # m\n", "")),
    ("out, with the comment above it", ["r_odom="], FILE.replace("# of the wheels\nr_odom: 0.05\n", "")),
    ("out of a map", ["left/kp="], FILE.replace("  # the gains\n  kp: 3   # per rad\n", "")),
    ("out, where the file does not have it", ["r_gps=", "left/ki=", "none/ki="], FILE),
    ("as it is", ["r_odom=0.05"], FILE),
]
at = project / "config" / "ekf.yaml"
for about, args, want in CASES:
    at.write_text(FILE)
    r = run("config://ekf.yaml", *args)
    check(r.returncode == 0 and at.read_text() == want, f"{about}: {r}\n{at.read_text()}")
    check(("nothing to change" in r.stdout) == (want == FILE), f"{about}: {r.stdout}")
    edits = [dict(zip(("key", "value"), a.split("=", 1))) for a in args]
    edits = [{"key": "/" + e["key"].lstrip("/"), "value": e["value"] or None} for e in edits]
    for text, ends in ((FILE, want), (FILE.replace("\n", "\r\n"), want.replace("\n", "\r\n"))):
        r = run("--json", stdin=json.dumps({"text": text, "edits": edits}))
        check(r.returncode == 0 and json.loads(r.stdout) == {"text": ends, "notes": []}, f"{about}, --json: {r}")

# A part of a file, a file that is not there yet, and a comment that cannot stay, which is told
at.write_text(FILE)
r = run("config://ekf.yaml#/left", "kp=7")
check(r.returncode == 0 and at.read_text() == FILE.replace("kp: 3 ", "kp: 7 "), f"#/left: {r}")
r = run("config://sensors/deep/wheel.yaml", "rate=50", "left/kp=1")
made = project / "config" / "sensors" / "deep" / "wheel.yaml"
check(r.returncode == 0 and made.read_text() == "rate: 50\nleft:\n  kp: 1\n", f"a new file: {r}")
at.write_text("# EKF noise\nq: 1\n")
r = run("config://ekf.yaml", "q=")
check(r.returncode == 0 and at.read_text() == "# EKF noise\n", f"the last one out: {r}\n{at.read_text()}")
r = run("config://ekf.yaml", "left/kp=2")
check(r.returncode == 0 and yaml.safe_load(at.read_text()) == {"left": {"kp": 2}}, f"and one in: {r}\n{at.read_text()}")
at.write_text("gains:\n  - 1  # p\n  - 2\n")
r = run("config://ekf.yaml", "gains=[3, 4]")
check(r.returncode == 0 and r.stdout.startswith("note: ") and at.read_text() == "gains: [3, 4]\n", f"a block list: {r}")

# The runtime folder's copy, where the package's own may not be written to
at.write_text(FILE)
(runtime / "config").mkdir(parents=True)
r = run("config://ekf.yaml", "q_yaw=9", FW_RUNTIME_DIR=str(runtime))
copy = runtime / "config" / "ekf.yaml"
check(r.returncode == 0 and copy.read_text() == FILE.replace("0.001", "9") and at.read_text() == FILE, f"runtime: {r}")

# Refused: said in one line, and the file is as it was
for args, why in [
    (["config://ekf.yaml", "left=3", "left/kp=1"], "left"),
    (["config://ekf.yaml", "q_pos=[1, 2"], "ekf.yaml"),
    (["config://../ekf.yaml", "q_pos=1"], "names no file of config/"),
    (["data://ekf.yaml", "q_pos=1"], "is not a config:// URI"),
]:
    r = run(*args)
    check(r.returncode == 1 and why in r.stderr and len(r.stderr.splitlines()) == 1, f"{args}: {r}")
    check(at.read_text() == FILE, f"{args}: the file was written: {at.read_text()}")
for args, why in [
    ([], "name the file"),
    (["config://ekf.yaml"], "name the file"),
    (["config://ekf.yaml", "q_pos"], "is not <key>=<value>"),
    (["config://ekf.yaml", "=1"], "is not <key>=<value>"),
    (["config://ekf.yaml#left", "kp=1"], "config://ekf.yaml#/<key>"),
    (["--json", "config://ekf.yaml"], "--json takes everything on stdin"),
]:
    r = run(*args)
    check(r.returncode == 2 and why in r.stderr, f"{args}: {r}")
for stdin in ("", "{}", '{"text": "a: 1\\n", "edits": [{"key": "/a", "value": 2}]}', '{"text": "a: [", "edits": []}'):
    r = run("--json", stdin=stdin)
    empty = stdin.endswith("[]}")  # no edit: the text is not read
    check(r.returncode == 0 and ("error" in json.loads(r.stdout)) != empty, f"--json, {stdin!r}: {r}")

finish()
