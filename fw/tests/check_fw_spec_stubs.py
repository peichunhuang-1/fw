#!/usr/bin/env python3
"""fw spec apply, for every kind of block that has code: what it writes into the block's class or function compiles.
  check_fw_spec_stubs.py <fw> <scratch dir> <c++ compiler> <fw's include dir>

Each block of spec_cases.py is written by fw scaffold and then changed one step after another, as the Symbol Editor
does: a new output, a new latest input, a new trigger input and its handler, every handler under a new name (its new
method is fw's), the lifecycle handlers. The file compiles in the end; when it does not, each step is compiled to name
the first bad one.
"""

import copy
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from checks import check, compiles, finish, ros_includes
from spec_cases import FILES, SPECS

FW, SCRATCH, CXX, INCLUDE = sys.argv[1], Path(sys.argv[2]), sys.argv[3], sys.argv[4]

LEAVES = ("bt_action", "bt_stateful", "bt_condition")
WITH_CODE = ("algorithm", "device", "fs_plugin", *LEAVES)
FLOAT = {"id": "fw/float64"}


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


def show(target, cwd):
    r = run("spec", "show", target, "--json", cwd=cwd)
    items = json.loads(r.stdout)["items"] if r.returncode == 0 else []
    return items[0]["spec"] if items and items[0]["readable"] else None


# ---- The steps: each takes the block's spec and gives it back changed, or None where the step is not for its kind ----
def new_output(spec):
    if spec["kind"] == "bt_condition" or spec["kind"] == "fs_plugin":
        return None
    spec.setdefault("outputs", []).append({"name": "extra_out", "type": FLOAT})
    if spec["kind"] == "device":
        return spec  # its ON_READ sends through its context
    for h in spec.get("handlers", []):
        if h["kind"] in ("data", "sync", "sync_timeout", "period", "tick", "start", "running", "halted"):
            h.setdefault("emits", []).append("extra_out")
    return spec


def new_input(spec):
    if spec["kind"] == "fs_plugin":
        return None
    spec.setdefault("inputs", []).append({"name": "extra_in", "type": FLOAT, "role": "latest"})
    for h in spec.get("handlers", []):
        if h["kind"] in ("data", "sync", "sync_timeout", "period", "tick", "start", "running", "halted", "read"):
            may_be_missing = h["kind"] == "halted"
            h.setdefault("uses", []).append({"port": "extra_in", **({"optional": True} if may_be_missing else {})})
    return spec


def new_trigger(spec):
    if spec["kind"] not in ("algorithm", "device", "fs_plugin") or not spec.get("handlers"):
        return None
    if spec["kind"] == "algorithm" and not any(h["kind"] in ("data", "sync", "period") for h in spec["handlers"]):
        return None  # operator(): its inputs have no handlers of their own
    queue = {"queue": {"depth": 8, "policy": "drop_oldest"}} if spec["kind"] == "fs_plugin" else {}
    spec.setdefault("inputs", []).append({"name": "extra_cmd", "type": FLOAT, "role": "trigger", **queue})
    spec["handlers"].append({"kind": "data", "method": "on_extra_cmd", "triggers": ["extra_cmd"]})
    return spec


def renamed_handlers(spec):
    if not spec.get("handlers"):
        return None  # a function: it has its block's name
    for h in spec["handlers"]:
        h["method"] += "_again"
    return spec


def lifecycle(spec):
    if spec["kind"] not in ("algorithm", "device") or not spec.get("handlers"):
        return None
    has = {h["kind"] for h in spec["handlers"]}
    for kind in ("configure", "activate", "deactivate", "cleanup"):
        if kind not in has:
            spec["handlers"].append({"kind": kind, "method": f"on_{kind}_new"})
    return spec


STEPS = (new_output, new_input, new_trigger, renamed_handlers, lifecycle)


def changed(case):
    """The messages of what is wrong with one block (its own project: the blocks run side by side)."""
    name = case["name"]
    parent = SCRATCH / name
    parent.mkdir(parents=True)
    r = run("new", "proj", "--path", str(parent))
    if r.returncode != 0:
        return [f"{name}: fw new: {r.stderr}"]
    p = parent / "proj"
    for rel, text in FILES.items():
        (p / rel).write_text(text)
    # The types of this project that the block's ports name
    for other in SPECS:
        if other["kind"] in ("params", "hardware", "type", "enum", "service"):
            run("scaffold", "--spec", "-", "--json", cwd=p, stdin=json.dumps({"fw_spec": "1.3", **other}))
    r = run("scaffold", "--spec", "-", "--json", cwd=p, stdin=json.dumps({"fw_spec": "1.3", **case}))
    if r.returncode != 0:
        return [f"{name}: fw scaffold: {r.stderr} {r.stdout}"]
    rel = json.loads(r.stdout)["wrote"][0]
    target = f"{rel}#{name}"

    def compiled():
        return compiles(CXX, p / rel, INCLUDE, p, *ros_includes())

    ok, err = compiled()
    if not ok:
        if "TODO_" in (p / rel).read_text():
            return None  # a decision fw leaves to the user (TODO_...): it does not compile before any step
        return [f"{name}: as fw scaffold writes it: {err[-1500:]}"]
    texts = []
    for step in STEPS:
        spec = show(target, p)
        if spec is None:
            return [f"{name}: fw spec show does not read it before {step.__name__}"]
        spec = step(copy.deepcopy(spec))
        if spec is None:
            continue
        r = run("spec", "apply", target, "--json", cwd=p, stdin=json.dumps(spec))
        if r.returncode != 0:
            return [f"{name}: {step.__name__}: fw spec apply: {r.stdout} {r.stderr}"]
        texts.append((step.__name__, (p / rel).read_text()))
        # What was asked is there; fw may add what the block then needs (a device's ON_READ, for its first output)
        again = show(target, p)
        asked = {(h["kind"], h["method"]) for h in spec.get("handlers", [])}
        if again is None or not asked <= {(h["kind"], h["method"]) for h in again.get("handlers", [])}:
            return [f"{name}: {step.__name__}: fw spec show does not read back what was asked: {again}"]
    if compiled()[0]:
        return []
    for step, text in texts:
        (p / rel).write_text(text)
        ok, err = compiled()
        if not ok:
            return [f"{name} ({case['kind']}): does not compile after {step}:\n{err[-2500:]}\n{text}"]
    return [f"{name}: compiles after each step, not at the end"]


shutil.rmtree(SCRATCH, ignore_errors=True)
SCRATCH.mkdir(parents=True)
cases = [s for s in SPECS if s["kind"] in WITH_CODE]
with ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
    results = list(pool.map(changed, cases))
undecided = [c["name"] for c, wrong in zip(cases, results) if wrong is None]
for wrong in results:
    for w in wrong or []:
        check(False, w)
kinds = {c["kind"] for c, wrong in zip(cases, results) if wrong is not None}
check(kinds == set(WITH_CODE), f"every kind of block with code was changed and compiled, not only {sorted(kinds)}")
print(f"{len(cases)} blocks changed; left to the user by fw itself (TODO_): {undecided}")
finish()
