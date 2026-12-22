"""A project saved by a Windows editor: with \\r\\n line ends, or with a byte order mark, every command reads the same
project as from the files with \\n, and an edit leaves each file with the line ends it had.

usage: check_line_ends.py <fw> <build dir> <scratch dir> <source dir>
"""

import concurrent.futures
import copy
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

from checks import check, finish

fw, build_dir, scratch, source = [os.path.abspath(a) for a in sys.argv[1:5]]
fixtures = pathlib.Path(source, "tests", "fixtures")
SOURCES = {".yaml", ".hpp", ".cpp", ".xml", ".msg", ".txt"}
MARK = b"\xef\xbb\xbf"

shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
env = dict(os.environ, AMENT_PREFIX_PATH=prefix + ":" + os.environ.get("AMENT_PREFIX_PATH", ""))
for component in ("fw_sample_ros", "fw_rules"):
    r = subprocess.run(
        ["cmake", "--install", build_dir, "--component", component, "--prefix", prefix], capture_output=True, text=True
    )
    check(r.returncode == 0, f"install {component}: {r.stderr}")


def project(name, saved):
    """The ekf_nav project and a graph of the sample blocks, each file as saved() writes it"""
    root = pathlib.Path(scratch, name, "ekf_nav")
    shutil.copytree(fixtures / "ekf_nav", root)
    shutil.copytree(fixtures / "rules" / "rover", root / "robots" / "rover")
    (root / "graphs" / "sample.graph.yaml").write_text(
        "version: 1\nros_distro: humble\nboxes:\n  front:\n    blocks:\n"
        "      pin:   { ros: pose_in, topics: { pose: /line_ends/in } }  # from outside\n"
        "      relay: { algorithm: pose_relay }\n"
        "      pout:  { ros: pose_out, topics: { pose: /line_ends/out } }\n"
        "edges:\n  - pin.pose -> relay.pose\n  - relay.out -> pout.pose\n"
    )
    for p in root.rglob("*"):
        if p.is_file() and p.suffix in SOURCES:
            p.write_bytes(saved(p, p.read_bytes().replace(b"\r\n", b"\n")))
    return root


unix = project("unix", lambda p, text: text)
windows = project("windows", lambda p, text: text.replace(b"\n", b"\r\n"))
# rosidl takes no byte order mark in a .msg
marked = project("marked", lambda p, text: text if p.suffix == ".msg" else MARK + text)


def run(root, *args, stdin=None):
    r = subprocess.run([fw, *args], cwd=root, env=env, input=stdin, capture_output=True, text=True, timeout=120)
    return r


def said(root, args):
    """What a command answers, without what is each copy's own: its folder, its files' sha256, a line end in a text"""
    r = run(root, *args)
    text = f"{r.returncode}\n{r.stdout}\n{r.stderr}".replace(str(root.parent), "")
    return re.sub(r"[0-9a-f]{64}", "sha256", text).replace("\\r\\n", "\\n")


def files(*patterns):
    return [str(p.relative_to(unix)) for pattern in patterns for p in sorted(unix.rglob(pattern))]


# ---- reading ----
commands = [
    ["types", "--json"],
    ["manifest"],
    ["packages", "--json"],
    ["robots", "list"],
    ["docs", "list", "--json"],
    ["spec", "list", "--json"],
]
for f in files("*.graph.yaml"):
    commands += [["check", "--json", f], ["check", f], ["launch", "--no-run", f]]
for f in files("*.tree.yaml"):
    commands += [["check", "--tree", "--json", f], ["bt", "export", f]]
commands += [["spec", "show", f] for f in files("*.cpp", "*.hpp", "*.msg")]


def same_answer(args):
    want = said(unix, args)
    return [
        (args, name, want, got)
        for name, root in (("\\r\\n", windows), ("a mark", marked))
        if (got := said(root, args)) != want
    ]


with concurrent.futures.ThreadPoolExecutor(8) as pool:
    for args, how, want, got in (x for found in pool.map(same_answer, commands) for x in found):
        other = [b for a, b in zip(want.splitlines(), got.splitlines()) if a != b][:1]
        check(False, f"fw {' '.join(args)} answers otherwise of files with {how}: {str(other)[:400]}")
for name in ("unix", "windows", "marked"):  # what fw launch --no-run and fw docs wrote
    for folder in ("out", ".fw"):
        shutil.rmtree(pathlib.Path(scratch, name, "ekf_nav", folder), ignore_errors=True)


# ---- editing ----
def snapshot(root):
    return {str(p.relative_to(root)): p.read_bytes() for p in sorted(root.rglob("*")) if p.is_file()}


saved = {root: snapshot(root) for root in (unix, windows)}


def restore(root):
    for f, text in snapshot(root).items():
        if f not in saved[root]:
            (root / f).unlink()
        elif text != saved[root][f]:
            (root / f).write_bytes(saved[root][f])


def extended(spec):
    """One more field, or one more input"""
    new = copy.deepcopy(spec)
    if new["kind"] in ("params", "hardware", "msg"):
        new["fields"].append({k: v for k, v in new["fields"][0].items() if k != "key"} | {"name": "extra"})
    elif new["kind"] == "type":
        new.setdefault("fields", []).append({"name": "extra", "type": {"id": "fw/float64"}})
    else:
        new.setdefault("inputs", []).append({"name": "extra", "type": {"id": "fw/float64"}, "role": "latest"})
    return new, []


def renamed(spec):
    """The first port or field under another name, everywhere"""
    part = next((p for p in ("outputs", "inputs", "fields") if spec.get(p)), None)
    if not part:
        return None, []
    new = copy.deepcopy(spec)
    old = new[part][0]["name"]
    new[part][0]["name"] = old + "_r"
    for h in new.get("handlers", []):
        for key in ("emits", "triggers"):
            if key in h:
                h[key] = [old + "_r" if x == old else x for x in h[key]]
        for use in h.get("uses", []):
            if isinstance(use, dict) and use.get("port") == old:
                use["port"] = old + "_r"
    return new, ["--rename", f"{old}={old}_r"]


def compare(what):
    a, b = snapshot(unix), snapshot(windows)
    check(set(a) == set(b), f"{what}: other files: {sorted(set(a) ^ set(b))}")
    for f in sorted(set(a) & set(b)):
        if a[f] == saved[unix].get(f) and b[f] == saved[windows].get(f):
            continue
        check(b[f].replace(b"\r\n", b"\n") == a[f], f"{what}: {f} is another edit with \\r\\n")
        if f in saved[windows]:
            check(b"\n" not in b[f].replace(b"\r\n", b""), f"{what}: {f} has \\n among its \\r\\n")
        own = f'#include "{f}"'.encode()
        check(own not in a[f] or own in saved[unix].get(f, b""), f"{what}: {f} includes itself")


applied = 0
for item in json.loads(run(unix, "spec", "list", "--json").stdout)["items"]:
    target = f"{item['file']}#{item['name']}"
    spec = json.loads(run(unix, "spec", "show", target, "--json").stdout)["items"][0]["spec"]
    for change in (extended, renamed):
        new, options = change(spec)
        if not new:
            continue
        done = [
            run(root, "spec", "apply", target, "--json", *options, stdin=json.dumps(new)) for root in (unix, windows)
        ]
        what = f"{change.__name__} {target}"
        check(done[0].returncode == done[1].returncode, f"{what}: exit {done[0].returncode}, {done[1].returncode}")
        if done[0].returncode == 0:
            applied += 1
            compare(what)
            restore(unix)
            restore(windows)
check(applied >= 40, f"only {applied} edits were applied")

for args in (
    ["lift", "--kind", "algorithm", "--input", "x=geometry_msgs/msg/PoseStamped", "--output", "y=sensor_msgs/msg/Imu"],
    ["Correction", "--kind", "adapter", "--to", "geometry_msgs/msg/PoseStamped"],
):
    done = [run(root, "scaffold", *args) for root in (unix, windows)]
    check([r.returncode for r in done] == [0, 0], f"scaffold {args[0]}: {done[0].stderr} {done[1].stderr}")
    compare(f"scaffold {args[0]}")
    restore(unix)
    restore(windows)

print(f"{len(commands)} commands, {applied} edits")
finish()
