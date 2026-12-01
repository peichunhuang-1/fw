#!/usr/bin/env python3
"""Oracle 1 (BE3, block editor plan 1.8b): what fw scaffold --spec writes, built, is what fw spec check said.
  check_fw_spec_build.py <fw> <scratch dir> <fw's build folder>
- fw is installed from its build folder into the scratch dir, where a project finds it (find_package(fw));
- every spec of the corpus (spec_cases.py) is written into one project of fw new, which colcon builds once: blocks
  of every kind, params, hardware, types and enums, and the project's own messages (rosidl: the permanent build of
  1.6d's messages, spec §2.4). A spec whose files fw writes with a TODO_ is left out (BE12: it stops the build until
  the name is replaced);
- the build loads each library to write the package's manifest (fw_add_blocks), so a block that does not register
  fails it;
- each block's entry in that manifest is what fw spec check gave as derived.manifest (manifest_view, spec §4), for
  all it gives; a params or hardware structure a block's port takes is in the manifest's params, with its fields.
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # spec_cases.py is imported from the source tree: no __pycache__ there
from spec_cases import FILES, SPECS, manifest_differences  # noqa: E402

FW, SCRATCH, BUILD = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


def done():
    print(f"{len(failures)} failure(s)" if failures else "ok")
    sys.exit(1 if failures else 0)


if SCRATCH.exists():
    shutil.rmtree(SCRATCH)
SCRATCH.mkdir(parents=True)
prefix = SCRATCH / "fw"
r = subprocess.run(["cmake", "--install", BUILD, "--prefix", str(prefix), "--component", "Unspecified"], capture_output=True, text=True)
check(r.returncode == 0, f"fw installed: {r.stderr[-2000:]}")
if failures:
    done()
env = dict(os.environ)
for var in ("CMAKE_PREFIX_PATH", "AMENT_PREFIX_PATH"):
    env[var] = str(prefix) + (":" + env[var] if env.get(var) else "")
env.setdefault("MAKEFLAGS", f"-j{os.cpu_count() or 2}")

# ---- The corpus, in one project; what fw spec check says of each block before it is written ----
ws = SCRATCH / "ws"
(ws / "src").mkdir(parents=True)
r = run("new", "proj", "--path", str(ws / "src"))
check(r.returncode == 0, f"fw new: {r.stderr}")
p = ws / "src" / "proj"
for path, text in FILES.items():
    (p / path).write_text(text)
views, structs, left_out = {}, [], []
for s in SPECS:
    text = json.dumps({"fw_spec": "1.0", **s})
    c = json.loads(run("spec", "check", "--json", cwd=p, stdin=text).stdout)
    errors = [x for x in c["problems"] if x["severity"] == "error"]
    check(not errors, f"{s['name']}: checked: {errors}")
    if errors:
        continue
    w = run("scaffold", "--spec", "-", cwd=p, stdin=text)
    check(w.returncode == 0, f"{s['name']}: written: {w.stderr}")
    written = [p / f for f in c["derived"]["writes"]]
    if any("TODO_" in f.read_text() for f in written if f.suffix in (".cpp", ".hpp")):
        for f in written:
            f.unlink()
        left_out.append(s["name"])
    elif "manifest" in c["derived"]:
        views[s["name"]] = c["derived"]["manifest"]
    elif s["kind"] in ("params", "hardware"):
        structs.append(s)
check(len(views) >= 40, f"{len(views)} blocks built (left out with a TODO_: {left_out})")

# ---- Built once, loaded ----
r = subprocess.run(["colcon", "build", "--base-paths", "src", "--event-handlers", "console_cohesion+"], cwd=ws, env=env,
                   capture_output=True, text=True, timeout=1500)
check(r.returncode == 0, "colcon build: " + "\n".join((r.stdout + r.stderr).splitlines()[-80:]))
manifest_path = ws / "build" / "proj" / "fw_manifest.json"
check(manifest_path.exists(), "the package's manifest is written")
if failures:
    done()
manifest = json.loads(manifest_path.read_text())

# ---- Oracle 1: each block as derived.manifest says ----
blocks = {b["name"]: b for b in manifest["blocks"]}
for name, view in views.items():
    b = blocks.get(name)
    check(b is not None, f"{name} is in the built manifest")
    if b is not None:
        d = manifest_differences(view, b)
        check(not d, f"{name}: derived.manifest / the built manifest: " + "; ".join(d))
# The manifest's params are the structures a block's port takes
params = {x["type"]: x for x in manifest["params"]}
used = {i["params"] for b in manifest["blocks"] for i in b["inputs"] if i["params"]}
structs = [s for s in structs if "proj::" + s["name"] in used]
check(structs, "a params structure of the corpus is a block's port")
for s in structs:
    x = params.get("proj::" + s["name"])
    check(x is not None and x["hardware"] == (s["kind"] == "hardware") and sorted(f["key"] for f in x["fields"]) ==
          sorted(f.get("key", f["name"]) for f in s["fields"]), f"{s['name']} is in the manifest's params: {x}")
print(f"{len(views)} blocks and {len(structs)} params structures a port takes built and compared; left out with a TODO_: {left_out}")
done()
