"""Manifest (§4.9) and fw_add_blocks() (§5 project structure): the generated JSON, determinism, the ABI error,
and the installed layout.

usage: check_manifest.py <fw> <sample lib> <sample manifest> <bad-abi lib> <build dir> <scratch dir>
"""

import json
import os
import shutil
import subprocess
import sys

fw, lib, manifest_path, bad_lib, build_dir, scratch = sys.argv[1:7]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


with open(manifest_path, "rb") as f:
    raw = f.read()
m = json.loads(raw)

check(m["fw_manifest"] == 1 and m["package"] == "fw_sample", "header")
check(m["abi"]["version"] == 9 and m["abi"]["arch"] in ("arm64", "amd64"), "abi")
lib_name = os.path.basename(lib)
check(m["libraries"] == [{"path": "lib/fw_sample/" + lib_name, "blocks": ["Planner", "positive", "scale", "tally", "ticker"]}],
      "libraries: %s" % m["libraries"])
blocks = {b["name"]: b for b in m["blocks"]}
check([b["name"] for b in m["blocks"]] == ["Planner", "positive", "scale", "tally", "ticker"], "blocks sorted by name")

# A plain function block
s = blocks["scale"]
# __LINE__ inside a multi-line macro call: GCC and Clang may report its first or its last line
check(s["kind"] == "algorithm" and s["bt_kind"] == "none" and s["source"]["file"] == "algorithms/math/scale.cpp"
      and 7 <= s["source"]["line"] <= 10,
      "scale source: %s" % s["source"])
check(s["inputs"] == [
    {"name": "x", "type": "fw/int32", "trigger": "trigger", "inout": False, "queue": {"depth": 4, "policy": "drop_newest"},
     "max_wait_ns": None, "init": False, "params": None, "generic": False},
    {"name": "gain", "type": "fw/float64", "trigger": "latest", "inout": False, "queue": None, "max_wait_ns": None, "init": True,
     "params": None, "generic": False},
], "scale inputs: %s" % s["inputs"])
check(s["outputs"] == [{"name": "y", "type": "fw/float64", "stream": 8, "guaranteed": False, "generic": False}], "scale outputs")
check(s["prefix"] is None and s["one_instance"] is False and m["params"] == [], "no filesystem plugins, no parameter structures")
check(s["resources"] == [] and s["handlers"][0]["resources"] == [], "no resources")
check(s["options"] == {"reentrant": False, "threads": 2, "restart_process": False, "sync_exact": False, "sync_slop_ns": None,
                       "max_wait_ns": "unbounded"}, "scale options: %s" % s["options"])
check(s["ros"] is None and s["calls"] == [] and s["serves"] == [], "scale has no ROS / calls")
check(len(s["handlers"]) == 1 and s["handlers"][0]["triggers"] == ["x"] and s["handlers"][0]["emits"] == ["y"]
      and s["handlers"][0]["uses"] == [{"port": "gain", "optional": False}], "scale shorthand handler")

# A class with ON, CALLS, ON_PERIOD, SERVES and a lifecycle callback
p = blocks["Planner"]
check(p["source"]["file"] == "algorithms/planner/planner.cpp", "planner source")
check(p["calls"] == [{"name": "plan", "request": "sample/Plan_Request", "response": "sample/Plan_Response",
                      "max_inflight": 2, "timeout_ns": 500000000, "max_wait_ns": None}], "calls: %s" % p["calls"])
check(p["serves"] == [{"name": "reset", "request": "sample/Reset_Request", "response": "sample/Reset_Response",
                       "max_wait_ns": None}], "serves")
check([i["name"] for i in p["inputs"]] == ["map", "goal"], "planner inputs keep declaration order")
h = {x["name"]: x for x in p["handlers"]}
check(set(h) == {"on_goal", "on_reply", "on_tick", "on_reset",
                 "on_configure"}, "handler names: %s" % list(h))
g = h["on_goal"]
check(g["kind"] == "data" and g["triggers"] == ["goal"] and g["uses"] == [{"port": "map", "optional": True}]
      and g["calls"] == ["plan"] and g["emits"] == [], "on_goal: %s" % g)
check(h["on_reply"]["kind"] == "reply" and h["on_reply"]["call_port"] == "plan"
      and h["on_reply"]["emits"] == ["path"], "on_reply")
check(h["on_tick"]["period"] == {"period_ns": 100000000, "catchup": True}, "on_tick period")
check(h["on_reset"]["kind"] == "serve" and h["on_reset"]["serve_port"] == "reset", "on_reset")
check(h["on_configure"]["kind"] == "configure", "on_configure")
check([i for i in p["inputs"] if i["name"] == "goal"][0]["max_wait_ns"] == 50000000
      and g["period"] is None, "goal port: MAX_WAIT of its ON handler")

# A driver
t = blocks["ticker"]
check(t["kind"] == "driver" and t["inputs"] == [] and t["outputs"] == [{"name": "tick", "type": "fw/int32",
                                                                          "stream": None, "guaranteed": False, "generic": False}], "ticker")

# Port types
types = {x["name"]: x for x in m["types"]}
check(list(types) == sorted(types), "types sorted")
check(types["sample/Path"] == {"name": "sample/Path", "wire": None, "stamped": False, "view": None, "enum": None}, "Path type")
check("sample/Plan_Request" not in types, "call types stay on their ports")

# Deterministic: the same library gives the same bytes
again = os.path.join(scratch, "again.json")
os.makedirs(scratch, exist_ok=True)
r = subprocess.run([fw, "manifest", "--package", "fw_sample", "--source-dir",
                    os.path.join(os.path.dirname(os.path.abspath(__file__)), "sample_pkg"), "-o", again, lib],
                   capture_output=True, text=True)
check(r.returncode == 0, "second run: %s" % r.stderr)
with open(again, "rb") as f:
    check(f.read() == raw, "deterministic output")

# A library with another ABI fails (F4)
bad_out = os.path.join(scratch, "bad.json")
r = subprocess.run([fw, "manifest", "--package", "bad", "--source-dir", ".", "-o", bad_out, bad_lib],
                   capture_output=True, text=True)
check(r.returncode == 1 and "rejected" in r.stderr and "gcc99" in r.stderr and not os.path.exists(bad_out),
      "ABI mismatch: rc=%d %s" % (r.returncode, r.stderr))
r = subprocess.run([fw, "manifest", "--package", "x", "-o", bad_out], capture_output=True, text=True)
check(r.returncode == 2 and "usage" in r.stderr, "usage error")

# Installed layout
prefix = os.path.join(scratch, "install")
shutil.rmtree(prefix, ignore_errors=True)
r = subprocess.run(["cmake", "--install", build_dir, "--component", "fw_sample", "--prefix", prefix],
                   capture_output=True, text=True)
check(r.returncode == 0, "install: %s" % r.stderr)
check(os.path.isfile(os.path.join(prefix, "lib", "fw_sample", lib_name)), "installed library")
installed = os.path.join(prefix, "share", "fw_sample", "fw_manifest.json")
check(os.path.isfile(installed) and open(installed, "rb").read() == raw, "installed manifest")
marker = os.path.join(prefix, "share", "ament_index", "resource_index", "fw_blocks", "fw_sample")
check(os.path.isfile(marker) and os.path.getsize(marker) == 0, "ament index marker")

shutil.rmtree(scratch, ignore_errors=True)
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
