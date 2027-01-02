"""Manifest and fw_add_blocks(): the generated JSON, determinism, the ABI error,
and the installed layout.

usage: check_manifest.py <fw> <sample lib> <sample manifest> <bad-abi lib> <build dir> <scratch dir>
"""

import json
import os
import pathlib
import shutil
import subprocess
import sys

from checks import check, finish

fw, lib, manifest_path, bad_lib, build_dir, scratch = sys.argv[1:7]


with open(manifest_path, "rb") as f:
    raw = f.read()
m = json.loads(raw)

check(m["fw_manifest"] == 2 and m["package"] == "fw_sample", "header")
check(m["cmake"] == {"package": "fw_sample", "types_target": "fw_sample::types"}, "cmake: {}".format(m.get("cmake")))
check("subgraphs" in m and "trees" in m and "graphs" in m and "docs" in m, "manifest v2 asset keys")
# A sub-graph's interface: what a parent graph connects to, as the file writes it
check(m["subgraphs"] == ["double_scale.subgraph.yaml"], "subgraphs: {}".format(m["subgraphs"]))
check(
    m["subgraph_interfaces"]
    == [
        {
            "path": "double_scale.subgraph.yaml",
            "description": "two scale stages; the first sets the second's gain",
            "blocks": {"first": "algorithm: scale", "second": "algorithm: scale"},
            "ports": {"inputs": {"value": ["first.x", "second.x"]}, "outputs": {"scaled": ["second.y"]}},
        }
    ],
    "subgraph_interfaces: {}".format(m.get("subgraph_interfaces")),
)
check(m["abi"]["version"] == 16 and m["abi"]["arch"] in ("arm64", "amd64"), "abi")
lib_name = os.path.basename(lib)
check(
    m["libraries"]
    == [
        {
            "path": "lib/fw_sample/" + lib_name,
            "blocks": ["Arm", "Encoder", "Planner", "positive", "scale", "tally", "ticker"],
            "validators": ["sample"],
        }
    ],
    "libraries: {}".format(m["libraries"]),
)
blocks = {b["name"]: b for b in m["blocks"]}
check(
    [b["name"] for b in m["blocks"]] == ["Arm", "Encoder", "Planner", "positive", "scale", "tally", "ticker"],
    "blocks sorted by name",
)

# A plain function block
s = blocks["scale"]
# __LINE__ inside a multi-line macro call: GCC and Clang may report its first or its last line
check(
    s["kind"] == "algorithm"
    and s["bt_kind"] == "none"
    and s["source"]["file"] == "algorithms/math/scale.cpp"
    and 7 <= s["source"]["line"] <= 10,
    "scale source: {}".format(s["source"]),
)
check(
    s["inputs"]
    == [
        {
            "name": "x",
            "type": "fw/int32",
            "trigger": "trigger",
            "inout": False,
            "queue": {"depth": 4, "policy": "drop_newest"},
            "coalesce": False,
            "max_wait_ns": None,
            "init": False,
            "params": None,
            "generic": False,
            "watchdog_ns": None,
        },
        {
            "name": "gain",
            "type": "fw/float64",
            "trigger": "latest",
            "inout": False,
            "queue": None,
            "coalesce": False,
            "max_wait_ns": None,
            "init": True,
            "params": None,
            "generic": False,
            "watchdog_ns": None,
        },
    ],
    "scale inputs: {}".format(s["inputs"]),
)
check(
    s["outputs"] == [{"name": "y", "type": "fw/float64", "stream": 8, "guaranteed": False, "generic": False}],
    "scale outputs",
)
check(
    s["prefix"] is None and s["one_instance"] is False and s["watches_file"] is False and m["params"] == [],
    "no filesystem plugins, no parameter structures",
)
check(s["resources"] == [] and s["handlers"][0]["resources"] == [], "no resources")
check(
    s["options"]
    == {
        "reentrant": False,
        "threads": 2,
        "restart_process": False,
        "sync_exact": False,
        "sync_slop_ns": None,
        "max_wait_ns": "unbounded",
    },
    "scale options: {}".format(s["options"]),
)
check(s["ros"] is None and s["calls"] == [] and s["serves"] == [], "scale has no ROS / calls")
check(
    len(s["handlers"]) == 1
    and s["handlers"][0]["triggers"] == ["x"]
    and s["handlers"][0]["emits"] == ["y"]
    and s["handlers"][0]["uses"] == [{"port": "gain", "optional": False}],
    "scale shorthand handler",
)

# A class with ON, CALLS, ON_PERIOD, SERVES and a lifecycle callback
p = blocks["Planner"]
check(p["source"]["file"] == "algorithms/planner/planner.cpp", "planner source")
check(
    p["calls"]
    == [
        {
            "name": "plan",
            "request": "sample/Plan_Request",
            "response": "sample/Plan_Response",
            "max_inflight": 2,
            "timeout_ns": 500000000,
            "max_wait_ns": None,
        }
    ],
    "calls: {}".format(p["calls"]),
)
check(
    p["serves"]
    == [{"name": "reset", "request": "sample/Reset_Request", "response": "sample/Reset_Response", "max_wait_ns": None}],
    "serves",
)
check([i["name"] for i in p["inputs"]] == ["map", "goal"], "planner inputs keep declaration order")
h = {x["name"]: x for x in p["handlers"]}
check(set(h) == {"on_goal", "on_reply", "on_tick", "on_reset", "on_configure"}, f"handler names: {list(h)}")
g = h["on_goal"]
check(
    g["kind"] == "data"
    and g["triggers"] == ["goal"]
    and g["uses"] == [{"port": "map", "optional": True}]
    and g["calls"] == ["plan"]
    and g["emits"] == [],
    f"on_goal: {g}",
)
check(
    h["on_reply"]["kind"] == "reply" and h["on_reply"]["call_port"] == "plan" and h["on_reply"]["emits"] == ["path"],
    "on_reply",
)
check(h["on_tick"]["period"] == {"period_ns": 100000000, "catchup": True}, "on_tick period")
check(h["on_reset"]["kind"] == "serve" and h["on_reset"]["serve_port"] == "reset", "on_reset")
check(h["on_configure"]["kind"] == "configure", "on_configure")
check(
    [i for i in p["inputs"] if i["name"] == "goal"][0]["max_wait_ns"] == 50000000 and g["period"] is None,
    "goal port: MAX_WAIT of its ON handler",
)

# A driver
t = blocks["ticker"]
check(
    t["kind"] == "driver"
    and t["inputs"] == []
    and t["outputs"] == [{"name": "tick", "type": "fw/int32", "stream": None, "guaranteed": False, "generic": False}],
    "ticker",
)

# An actuator: an algorithm with SAFE_STOP
a = blocks["Arm"]
check(
    a["kind"] == "algorithm"
    and [o["name"] for o in a["outputs"]] == ["out"]
    and a["source"]["file"] == "algorithms/arm/arm.cpp",
    "Arm: {}".format(a["kind"]),
)
check(
    [(i["name"], i["watchdog_ns"]) for i in a["inputs"]] == [("joint", 250000000), ("estop", None)],
    "Arm inputs: {}".format(a["inputs"]),
)
ah = {x["name"]: x for x in a["handlers"]}
check(ah["on_joint"]["kind"] == "data" and not ah["on_joint"]["emergency"], "Arm on_joint")
check(
    ah["on_estop"]["kind"] == "data" and ah["on_estop"]["emergency"] and ah["on_estop"]["triggers"] == ["estop"],
    "Arm on_estop",
)
check(
    ah["safe_stop"]["kind"] == "safe_stop"
    and ah["safe_stop"]["triggers"] == []
    and ah["safe_stop"]["emits"] == ["out"],
    "Arm safe_stop: {}".format(ah["safe_stop"]),
)

# A device, collected from devices/
e = blocks["Encoder"]
check(
    e["kind"] == "device"
    and e["source"]["file"] == "devices/encoder/encoder.cpp"
    and [i["name"] for i in e["inputs"]] == ["cmd"]
    and [o["name"] for o in e["outputs"]] == ["angle"],
    "Encoder: {}".format(e["kind"]),
)
check(
    len(e["handlers"]) == 2
    and e["handlers"][0]["kind"] == "period"
    and e["handlers"][0]["name"] == "read"
    and e["handlers"][0]["period"] == {"period_ns": 5000000, "catchup": False}
    and e["handlers"][1]["kind"] == "data"
    and e["handlers"][1]["triggers"] == ["cmd"],
    "Encoder handlers: {}".format(e["handlers"]),
)

# Port types
types = {x["name"]: x for x in m["types"]}
check(list(types) == sorted(types), "types sorted")
# The C++ name and registration file: relative to the package when it is in it
check(
    types["sample/Path"]
    == {
        "name": "sample/Path",
        "wire": None,
        "stamped": False,
        "view": None,
        "cpp": "sample::Path",
        "file": "types/plan.hpp",
        "public_header": "fw_sample/types/plan.hpp",
        "enum": None,
    },
    "Path type: {}".format(types.get("sample/Path")),
)
check(
    types["sample/Counts"]["cpp"] == "sample::Counts"
    and types["sample/Counts"]["file"] == "algorithms/tally/tally.cpp",
    "a type registered in a .cpp: {}".format(types.get("sample/Counts")),
)
check(
    types["fw/int32"]["cpp"] == "std::int32_t"
    and types["fw/int32"]["file"].endswith("fw/type_id.hpp")
    and os.path.isabs(types["fw/int32"]["file"]),
    "a type registered outside the package: as is",
)
check("sample/Plan_Request" not in types, "call types stay on their ports")

# Deterministic: the same library gives the same bytes
again = os.path.join(scratch, "again.json")
os.makedirs(scratch, exist_ok=True)
r = subprocess.run(
    [
        fw,
        "manifest",
        "--package",
        "fw_sample",
        "--source-dir",
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "sample_pkg"),
        "-o",
        again,
        lib,
    ],
    capture_output=True,
    text=True,
)
check(r.returncode == 0, f"second run: {r.stderr}")
with open(again, "rb") as f:
    check(f.read() == raw, "deterministic output")

# A library with another ABI fails
bad_out = os.path.join(scratch, "bad.json")
r = subprocess.run(
    [fw, "manifest", "--package", "bad", "--source-dir", ".", "-o", bad_out, bad_lib], capture_output=True, text=True
)
check(
    r.returncode == 1 and "rejected" in r.stderr and "gcc99" in r.stderr and not os.path.exists(bad_out),
    f"ABI mismatch: rc={r.returncode} {r.stderr}",
)
r = subprocess.run([fw, "manifest", "--package", "x", "-o", bad_out], capture_output=True, text=True)
check(r.returncode == 2 and "usage" in r.stderr, "usage error")

# Installed layout
prefix = os.path.join(scratch, "install")
shutil.rmtree(prefix, ignore_errors=True)
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample", "--prefix", prefix], capture_output=True, text=True
)
check(r.returncode == 0, f"install: {r.stderr}")
check(os.path.isfile(os.path.join(prefix, "lib", "fw_sample", lib_name)), "installed library")
installed = os.path.join(prefix, "share", "fw_sample", "fw_manifest.json")
check(os.path.isfile(installed) and pathlib.Path(installed).read_bytes() == raw, "installed manifest")
marker = os.path.join(prefix, "share", "ament_index", "resource_index", "fw_blocks", "fw_sample")
check(os.path.isfile(marker) and os.path.getsize(marker) == 0, "ament index marker")

# fw types: the installed package, fw's types and the ROS environment's .msg
msg_dir = os.path.join(scratch, "ros", "share", "fake_msgs", "msg")
os.makedirs(msg_dir, exist_ok=True)
pathlib.Path(msg_dir, "PoseTF2D.msg").write_text("float64 x\n")
pathlib.Path(msg_dir, "notes.txt").write_text("not a message\n")
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "algorithms"), exist_ok=True)
pathlib.Path(project, "package.xml").write_text('<package format="3">\n  <name> fw_sample </name>\n</package>\n')
env = dict(os.environ, AMENT_PREFIX_PATH=prefix + ":" + os.path.join(scratch, "ros"))


# A file resource's validator: its package's library is loaded for it, with no block of the package in the graph
for validator, known in (("sample", True), ("another", False)):
    graph = pathlib.Path(project, "graphs", "validate.graph.yaml")
    graph.parent.mkdir(exist_ok=True)
    graph.write_text(f"""version: 1
ros_distro: humble
boxes:
  main:
    resources:
      db: {{ plugin: "data://run.db", backup_on_open: true, keep: 3, after_crash: restore_last_clean,
            validate: {validator} }}
    blocks:
      compare: {{ algorithm: fw/Compare }}
""")
    r = subprocess.run([fw, "check", str(graph)], capture_output=True, text=True, env=env)
    check(
        ("'db' (box 'main') is used by no block" in r.stdout + r.stderr)
        and ((f"validate: {validator} is not registered" in r.stdout + r.stderr) != known),
        f"validate: {validator}: {r.stdout}{r.stderr}",
    )


def fw_types(cwd, *args):
    r = subprocess.run([fw, "types", "--json", *args], capture_output=True, text=True, cwd=cwd, env=env)
    check(r.returncode == 0, f"fw types: {r.stderr}")
    return json.loads(r.stdout) if r.returncode == 0 else {"types": [], "errors": []}


t = fw_types(os.path.join(project, "algorithms"))  # the project is the package.xml above
check(t["fw_types"] == 1 and t["errors"] == [], "fw types header: {}".format(t.get("errors")))
ids = [x["id"] for x in t["types"]]
check(len(ids) == len(set(ids)), "each type once")
ty = {x["id"]: x for x in t["types"]}
check(
    ty.get("fw/bool")
    == {"id": "fw/bool", "source": "fw", "group": "fw", "wire": None, "cpp": "bool", "header": None, "enum": None},
    "fw/bool: {}".format(ty.get("fw/bool")),
)
check(
    ty.get("fw/Imu", {}).get("wire") == "sensor_msgs/msg/Imu"
    and ty["fw/Imu"]["cpp"] == "fw::Imu"
    and ty["fw/Imu"]["header"] == "fw/ros/msgs/sensor.hpp",
    "fw/Imu: {}".format(ty.get("fw/Imu")),
)
check(
    ty.get("sample/Path")
    == {
        "id": "sample/Path",
        "source": "package",
        "group": "fw_sample",
        "wire": None,
        "cpp": "sample::Path",
        "header": "types/plan.hpp",
        "enum": None,
    },
    "the project's own type: {}".format(ty.get("sample/Path")),
)
check(
    ty.get("sample/Counts", {}).get("header") is None and ty["sample/Counts"]["cpp"] == "sample::Counts",
    "registered in a .cpp: no header: {}".format(ty.get("sample/Counts")),
)
check(
    ty.get("fake_msgs/msg/PoseTF2D")
    == {
        "id": "fake_msgs/msg/PoseTF2D",
        "source": "ros",
        "group": "fake_msgs",
        "wire": "fake_msgs/msg/PoseTF2D",
        "cpp": "fake_msgs::msg::PoseTF2D",
        "header": "fake_msgs/msg/pose_tf2_d.hpp",
        "enum": None,
    },
    "a .msg of the environment: {}".format(ty.get("fake_msgs/msg/PoseTF2D")),
)
check(not any(i.startswith("fake_msgs/msg/notes") for i in ids), "only .msg files")
other = os.path.join(scratch, "other")
os.makedirs(other, exist_ok=True)
pathlib.Path(other, "package.xml").write_text("<package><name>other</name></package>\n")
ty = {x["id"]: x for x in fw_types(scratch, "--root", other)["types"]}
check(
    ty.get("sample/Path", {}).get("header") == "fw_sample/types/plan.hpp"
    and ty.get("sample/Path", {}).get("cmake_package") == "fw_sample"
    and ty.get("sample/Path", {}).get("cmake_target") == "fw_sample::types",
    "another package's type exposes its installed public_header and cmake target: {}".format(ty.get("sample/Path")),
)
r = subprocess.run([fw, "types", "--bogus"], capture_output=True, text=True, env=env)
check(r.returncode == 2 and "fw types" in r.stderr, "fw types usage")

shutil.rmtree(scratch, ignore_errors=True)
finish()
