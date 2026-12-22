"""Manifest of ROS boundary blocks, a view type and the framework's built-in blocks.

usage: check_manifest_ros.py <sample_ros manifest> <built-in manifest>
"""

import json
import pathlib
import sys

failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


m = json.loads(pathlib.Path(sys.argv[1]).read_text())
blocks = {b["name"]: b for b in m["blocks"]}
check(
    sorted(blocks)
    == [
        "GoAhead",
        "JsCmd",
        "JsWave",
        "Notes",
        "PoseCount",
        "PoseGlobal",
        "PoseTally",
        "StatusTally",
        "WheelJs",
        "flatten",
        "imu_out",
        "imu_serial",
        "js_in",
        "js_out",
        "odom_out",
        "pose_burst",
        "pose_crash",
        "pose_drip",
        "pose_in",
        "pose_offset",
        "pose_ok",
        "pose_out",
        "pose_relay",
        "scan_in",
        "slow_relay",
        "tf_pub",
        "trigger_in",
        "trigger_out",
    ],
    f"blocks: {sorted(blocks)}",
)
check(blocks["pose_ok"].get("bt_kind") == "condition", "a BT condition in the manifest: {}".format(blocks["pose_ok"]))
types = {t["name"]: t for t in m["types"]}
check(
    types["sample/Pose2"]
    == {
        "name": "sample/Pose2",
        "wire": None,
        "stamped": False,
        "view": "geometry_msgs/msg/Point",
        "cpp": "sample::Pose2",
        "file": "algorithms/boundary.cpp",
        "public_header": None,
        "enum": None,
    },
    "view type: {}".format(types.get("sample/Pose2")),
)
check(
    types["geometry_msgs/msg/PoseStamped"]["cpp"] is None and types["geometry_msgs/msg/PoseStamped"]["file"] is None,
    ".msg types: C++ name and header follow from the ID",
)
check(
    types["geometry_msgs/msg/PoseStamped"]["wire"] == "geometry_msgs/msg/PoseStamped"
    and types["geometry_msgs/msg/PoseStamped"]["stamped"],
    "stamped .msg type",
)
check(blocks["flatten"]["ros"] is None, "algorithm has no ros")

s = blocks["scan_in"]
check(
    s["kind"] == "ros_input" and s["ros"] == {"defaults": {}, "tf_output": False, "service_error_reply": False},
    "scan_in: {}".format(s["ros"]),
)
check(blocks["pose_out"]["kind"] == "ros_output" and not blocks["pose_out"]["ros"]["tf_output"], "pose_out")
check(blocks["tf_pub"]["kind"] == "ros_output" and blocks["tf_pub"]["ros"]["tf_output"], "tf_pub")
ti = blocks["trigger_in"]
check(
    ti["kind"] == "ros_service_in"
    and ti["ros"]["service_error_reply"]
    and ti["calls"][0]["name"] == "call"
    and ti["calls"][0]["request"] == "std_srvs/srv/Trigger_Request",
    f"trigger_in: {ti}",
)
to = blocks["trigger_out"]
check(
    to["kind"] == "ros_service_out" and not to["ros"]["service_error_reply"] and to["serves"][0]["name"] == "serve",
    "trigger_out",
)

# A filesystem plugin: COALESCE on a write port, ON_FILE_CHANGED as watches_file
n = blocks["Notes"]
check(
    n["kind"] == "fs_plugin" and n["prefix"] == "notes" and n["one_instance"] is False and n["watches_file"] is True,
    f"Notes: { {k: n.get(k) for k in ('kind', 'prefix', 'one_instance', 'watches_file')} }",
)
check(
    [(i["name"], i["coalesce"]) for i in n["inputs"]] == [("line", True), ("mark", False)],
    "Notes coalesce: {}".format(n["inputs"]),
)
check(
    all(b["watches_file"] is False for name, b in blocks.items() if name != "Notes")
    and all(i["coalesce"] is False for name, b in blocks.items() if name != "Notes" for i in b["inputs"]),
    "no other block watches a file or coalesces",
)

b = json.loads(pathlib.Path(sys.argv[2]).read_text())
check(b["package"] == "fw" and b["libraries"][0]["path"] == "lib/libfw_tf.so", "built-in header")
bb = {x["name"]: x for x in b["blocks"]}
check({"tf_in", "tf_buffer"} <= set(bb), f"built-in blocks: {sorted(bb)}")
check(
    all(x["watches_file"] is False and all(i["coalesce"] is False for i in x["inputs"]) for x in bb.values()),
    "built-in blocks carry watches_file and coalesce too",
)
tf = bb["tf_in"]["ros"]["defaults"]
check(
    tf["tf"]
    == {
        "topic": "/tf",
        "stamp": None,
        "qos": {"reliability": "reliable", "depth": 100, "durability": "volatile"},
        "static": False,
    }
    and tf["tf_static"]["qos"]["durability"] == "transient_local",
    f"tf_in defaults: {tf}",
)
check(
    bb["tf_in"]["source"]["file"].startswith("/") and bb["tf_in"]["source"]["file"].endswith("src/ros/tf.cpp"),
    "built-in source stays absolute",
)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
