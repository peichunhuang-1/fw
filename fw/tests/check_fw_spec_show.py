#!/usr/bin/env python3
"""fw spec show and fw spec list (block editor plan 1.3–1.6).
  check_fw_spec_show.py <fw> <scratch dir> <fw's source folder> <tests/rules_pkg's built fw_manifest.json> <compiler>
                        <fw's include folder> <tests/sample_ros_pkg's built fw_manifest.json>
- oracle 2: what fw scaffold --spec writes reads back (fw spec show) as fw spec check gave the spec, for every kind
  fw writes; and fw spec check takes back the spec it gave;
- oracle 3: tests/rules_pkg's and tests/sample_ros_pkg's sources, read by fw spec show, are what their built manifests
  have;
- what it does not read says why (a macro of the project's own, #if, a later step), and what is not a registration
  (a comment, a string, a #define) is not one; an include guard is not an #if;
- where each part is; #<name>; --stdin-files; fw spec list; a file's alias (using) keeps its spelling.
"""
import json
import os
import re
import shutil
import yaml
import subprocess
import sys
from pathlib import Path

FW, SCRATCH, SOURCE, RULES_MANIFEST, CXX, INCLUDE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]), sys.argv[5], sys.argv[6]
SAMPLE_ROS_MANIFEST = Path(sys.argv[7])
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


def project(where):
    parent = SCRATCH / where
    if parent.exists():
        shutil.rmtree(parent)
    parent.mkdir(parents=True)
    r = run("new", "proj", "--path", str(parent))
    assert r.returncode == 0, r.stderr
    return parent / "proj"


def ros_includes():
    out = []
    for prefix in os.environ.get("AMENT_PREFIX_PATH", "").split(":"):
        d = os.path.join(prefix, "include")
        if prefix and os.path.isdir(d):
            out += [os.path.join(d, x) for x in sorted(os.listdir(d)) if os.path.isdir(os.path.join(d, x))]
    return out


def compiles(path, root):
    r = subprocess.run([CXX, "-std=c++17", "-fsyntax-only", "-I", INCLUDE, "-I", str(root), *["-I" + i for i in ros_includes()], str(path)],
                       capture_output=True, text=True, timeout=180)
    return r.returncode == 0, r.stderr[-1500:]


def shown(path, cwd, *more):
    r = run("spec", "show", str(path), "--json", *more, cwd=cwd)
    return (json.loads(r.stdout)["items"] if r.returncode == 0 else None), r


def norm(spec):
    """Ports by name, handlers by kind and method, fields by name; hints are not read back (spec §0.1)"""
    s = dict(spec)
    s.pop("hints", None)
    for k in ("inputs", "outputs", "resources", "fields"):
        if k in s:
            s[k] = {p["name"]: p for p in s[k]}
    if "handlers" in s:
        s["handlers"] = {(h["kind"], h["method"]): h for h in s["handlers"]}
    return s


T = lambda i: {"id": i}  # noqa: E731

# ---- Oracle 2: written, then read back as fw spec check gave it ----
SPECS = [
    {"kind": "params", "name": "Gains", "fields": [{"name": "k", "type": "float64", "default": 3}, {"name": "n", "type": "int32", "default": -4},
                                                   {"name": "on", "type": "bool", "default": True}, {"name": "s", "type": "string", "default": "a \"b\""},
                                                   {"name": "req", "type": "float64"}]},
    {"kind": "algorithm", "name": "Fn", "inputs": [{"name": "a", "type": T("fw/float64")}], "outputs": [{"name": "o", "type": T("sensor_msgs/msg/Imu")}]},
    {"kind": "algorithm", "name": "Todo", "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "b", "type": T("fw/int32")}],
     "resources": [{"name": "m", "type": T("fw/float64")}]},
    {"kind": "algorithm", "name": "Tick", "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}], "period": {"period": 2000000000}},
    {"kind": "algorithm", "name": "Cls", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger"},
                                                                      {"name": "s1", "type": T("fw/float64"), "role": "sync"},
                                                                      {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                                                                      {"name": "p", "type": T("fw/int32"), "role": "latest"}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}], "outputs": [{"name": "o", "type": T("fw/float64")}],
     "period": {"period": 20000000}},
    {"kind": "algorithm", "name": "Two", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger"},
                                                    {"name": "b", "type": T("geometry_msgs/msg/Twist"), "role": "trigger"}],
     "outputs": [{"name": "o", "type": T("fw/string")}]},
    {"kind": "algorithm", "name": "Motors", "inputs": [{"name": "cmd", "type": T("fw/float64"), "watchdog": 50000000},
                                                       {"name": "hw", "type": T("fw/int32"), "role": "latest"}, {"name": "estop", "type": T("fw/bool")}],
     "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}], "handlers": [{"kind": "emergency", "triggers": ["estop"]}]},
    {"kind": "device", "name": "Bus", "inputs": [{"name": "params", "type": T("fw/int32"), "role": "latest"}, {"name": "cmd", "type": T("fw/float64")}],
     "outputs": [{"name": "s", "type": T("sensor_msgs/msg/JointState")}], "period": {"period": 10000000}},
    {"kind": "device", "name": "Sink", "inputs": [{"name": "cmd", "type": T("fw/float64")}]},
    {"kind": "driver", "name": "Gen", "params": T("proj::Gains"), "outputs": [{"name": "o", "type": T("nav_msgs/msg/Odometry")}], "hints": {"loop_period": 50000000}},
    {"kind": "bt_action", "name": "Leaf", "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
     "outputs": [{"name": "o", "type": T("fw/float64")}], "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}]},
    {"kind": "bt_action", "name": "LeafC", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64")}], "outputs": [{"name": "o", "type": T("fw/float64")}]},
    {"kind": "bt_stateful", "name": "Go", "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
     "outputs": [{"name": "o", "type": T("geometry_msgs/msg/Twist")}], "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}]},
    {"kind": "bt_condition", "name": "Ok", "inputs": [{"name": "a", "type": T("fw/float64")}], "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}]},
    {"kind": "bt_condition", "name": "OkC", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64")}]},
    # The ports' options (block editor plan 1.4)
    {"kind": "algorithm", "name": "Opts", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger", "queue": {"depth": 4, "policy": "drop_oldest"},
                                                      "max_wait": 20000000},
                                                     {"name": "p", "type": T("fw/float64"), "role": "latest", "init": 0.5},
                                                     {"name": "q", "type": T("fw/string"), "role": "latest", "init": "a \"b\"\n"}],
     "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 8}], "resources": [{"name": "m", "type": T("fw/float64"), "access": "read", "nonblocking": True}]},
    {"kind": "algorithm", "name": "OptsC", "form": "class",
     "inputs": [{"name": "a", "type": T("fw/int32"), "role": "trigger", "queue": {"depth": 16, "policy": "drop_newest"}, "max_wait": "unbounded"},
                {"name": "s1", "type": T("fw/float64"), "role": "sync", "queue": {"depth": 2, "policy": "drop_oldest"}},
                {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                {"name": "p", "type": T("fw/int32"), "role": "latest", "init": {"cpp": "std::int32_t{3}"}}],
     "outputs": [{"name": "o", "type": T("fw/int32"), "stream": 2}],
     "resources": [{"name": "db", "type": T("fw/File"), "access": "read_write"}, {"name": "ro", "type": T("fw/File"), "access": "read"}]},
    {"kind": "algorithm", "name": "OptsAct", "inputs": [{"name": "cmd", "type": T("fw/float64"), "queue": {"depth": 1, "policy": "drop_oldest"}, "watchdog": 100000000},
                                                        {"name": "hw", "type": T("fw/int32"), "role": "latest", "init": 0}],
     "outputs": [{"name": "out", "type": T("fw/float64"), "device": True, "stream": 4}]},
    {"kind": "device", "name": "OptsDev", "inputs": [{"name": "params", "type": T("fw/int32"), "role": "latest", "init": 7}],
     "outputs": [{"name": "s", "type": T("fw/float64"), "stream": 32}]},
    {"kind": "driver", "name": "OptsGen", "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 200}]},
    {"kind": "bt_condition", "name": "OptsOk", "inputs": [{"name": "a", "type": T("fw/float64"), "init": 1.5}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "read", "nonblocking": True}]},
    # Handlers as given (block editor plan 1.4b): methods, uses (optional), emits, MAX_WAIT, catchup, SYNC_TIMEOUT, the
    # end of the data and the lifecycle; fw's own for a start source none takes; operator(); an input's optional (1.1)
    {"kind": "algorithm", "name": "Hand", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger"}, {"name": "b", "type": T("fw/int32"), "role": "trigger"},
                                                     {"name": "s1", "type": T("fw/float64"), "role": "sync"}, {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                                                     {"name": "p", "type": T("fw/int32"), "role": "latest"}, {"name": "q", "type": T("fw/string"), "role": "latest"}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
     "outputs": [{"name": "o", "type": T("fw/float64")}, {"name": "x", "type": T("geometry_msgs/msg/Twist")}],
     "handlers": [{"kind": "data", "triggers": ["a"], "method": "take", "uses": [{"port": "p", "optional": True}], "emits": ["o"], "max_wait": 5000000},
                  {"kind": "sync", "uses": [{"port": "q"}], "emits": ["x"], "max_wait": "unbounded"},
                  {"kind": "sync_timeout", "method": "lonely", "timeout": 200000000, "emits": ["x"]},
                  {"kind": "period", "period": 20000000, "catchup": True, "uses": [{"port": "m"}], "emits": ["o"]},
                  {"kind": "eos", "emits": ["o", "x"]}, {"kind": "configure", "uses": [{"port": "p", "optional": True}, {"port": "m"}]},
                  {"kind": "activate"}, {"kind": "deactivate", "method": "pause"}, {"kind": "cleanup", "uses": [{"port": "m"}]}]},
    {"kind": "algorithm", "name": "Op", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "p", "type": T("fw/int32"), "role": "latest", "optional": True}],
     "resources": [{"name": "m", "type": T("fw/float64"), "access": "read"}], "outputs": [{"name": "o", "type": T("fw/float64")}],
     "handlers": [{"kind": "activate"}, {"kind": "eos", "uses": [{"port": "p", "optional": True}], "emits": ["o"]}]},
    {"kind": "algorithm", "name": "OpTimer", "form": "class", "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}],
     "outputs": [{"name": "o", "type": T("fw/int32")}], "period": {"period": 10000000, "catchup": True}},
    {"kind": "algorithm", "name": "FnOpt", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger"}, {"name": "p", "type": T("fw/int32"), "role": "latest", "optional": True}],
     "outputs": [{"name": "o", "type": T("fw/float64")}]},
    {"kind": "algorithm", "name": "FnTimer", "inputs": [{"name": "p", "type": T("fw/int32"), "role": "latest"}], "period": {"period": 3000000000, "catchup": True}},
    {"kind": "algorithm", "name": "ActH", "inputs": [{"name": "cmd", "type": T("fw/float64"), "watchdog": 100000000}, {"name": "hw", "type": T("fw/int32"), "role": "latest"},
                                                     {"name": "estop", "type": T("fw/bool")}],
     "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
     "handlers": [{"kind": "data", "triggers": ["cmd"], "method": "drive", "uses": [{"port": "hw"}], "emits": ["out", "log"], "max_wait": 1000000},
                  {"kind": "emergency", "triggers": ["estop"], "uses": [{"port": "hw"}]}, {"kind": "safe_stop", "method": "stop_now", "uses": [{"port": "hw"}]},
                  {"kind": "activate", "uses": [{"port": "hw", "optional": True}]}]},
    {"kind": "algorithm", "name": "ActOp", "form": "class", "inputs": [{"name": "cmd", "type": T("fw/float64")}, {"name": "hw", "type": T("fw/int32"), "role": "latest", "optional": True}],
     "outputs": [{"name": "out", "type": T("fw/float64"), "device": True}]},
    {"kind": "device", "name": "DevH", "inputs": [{"name": "params", "type": T("fw/int32"), "role": "latest"}, {"name": "cmd", "type": T("fw/float64")}],
     "outputs": [{"name": "s", "type": T("fw/float64")}], "period": {"period": 5000000, "catchup": True},
     "handlers": [{"kind": "read", "uses": [{"port": "params", "optional": True}]}, {"kind": "data", "triggers": ["cmd"], "method": "send", "uses": [{"port": "params"}]},
                  {"kind": "activate", "method": "connect", "uses": [{"port": "params"}]}, {"kind": "deactivate"}]},
    {"kind": "bt_action", "name": "LeafH", "form": "class", "inputs": [{"name": "a", "type": T("fw/float64")}, {"name": "b", "type": T("fw/int32")},
                                                                    {"name": "i", "type": T("fw/int32"), "role": "inout"}],
     "outputs": [{"name": "o", "type": T("fw/float64")}],
     "handlers": [{"kind": "tick", "method": "step", "uses": [{"port": "b"}, {"port": "a", "optional": True}, {"port": "i"}], "emits": ["o"]},
                  {"kind": "configure", "uses": [{"port": "a", "optional": True}]}]},
    {"kind": "bt_stateful", "name": "GoH", "inputs": [{"name": "a", "type": T("fw/float64")}], "resources": [{"name": "m", "type": T("fw/float64"), "access": "write"}],
     "outputs": [{"name": "o", "type": T("geometry_msgs/msg/Twist")}],
     "handlers": [{"kind": "start", "uses": [{"port": "a"}, {"port": "m"}], "emits": ["o"]}, {"kind": "running", "uses": [{"port": "a"}]},
                  {"kind": "halted", "method": "stop", "uses": [{"port": "a"}]}, {"kind": "cleanup", "uses": [{"port": "m"}]}]},
    {"kind": "bt_condition", "name": "OkOpt", "inputs": [{"name": "a", "type": T("fw/float64"), "optional": True}]},
    # Calls, serves and options (block editor plan 1.4c)
    {"kind": "algorithm", "name": "Svc", "inputs": [{"name": "x", "type": T("fw/int32")}, {"name": "p", "type": T("fw/float64"), "role": "latest"}],
     "outputs": [{"name": "o", "type": T("fw/float64")}],
     "calls": [{"name": "flip", "srv": T("std_srvs/srv/SetBool"), "max_inflight": 4, "timeout": 2000000000}],
     "serves": [{"name": "reset", "srv": T("std_srvs/srv/Trigger")}],
     "handlers": [{"kind": "data", "triggers": ["x"], "uses": [{"port": "p"}, {"port": "flip"}], "emits": ["o"]},
                  {"kind": "reply", "call": "flip", "method": "flipped", "uses": [{"port": "p", "optional": True}], "emits": ["o"], "max_wait": 3000000},
                  {"kind": "serve", "serve": "reset", "uses": [{"port": "flip"}], "max_wait": "unbounded"}],
     "options": {"threads": 2, "restart_process": True, "max_wait": "unbounded"}},
    {"kind": "algorithm", "name": "SvcFill", "inputs": [{"name": "a", "type": T("fw/float64")}], "outputs": [{"name": "o", "type": T("fw/float64")}],
     "calls": [{"name": "ask", "srv": T("std_srvs/srv/Trigger")}], "handlers": [{"kind": "data", "triggers": ["a"], "uses": [{"port": "ask"}], "emits": ["o"]}]},
    {"kind": "algorithm", "name": "OptFn", "inputs": [{"name": "s1", "type": T("fw/float64"), "role": "sync"}, {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                                                      {"name": "p", "type": T("fw/int32"), "role": "latest"}],
     "outputs": [{"name": "o", "type": T("fw/float64")}], "options": {"threads": 3, "reentrant": True, "sync_exact": True}},
    {"kind": "algorithm", "name": "OptCls", "inputs": [{"name": "a", "type": T("fw/float64"), "role": "trigger"}, {"name": "s1", "type": T("fw/float64"), "role": "sync"},
                                                       {"name": "s2", "type": T("fw/float64"), "role": "sync"}],
     "options": {"sync_slop": 50000000, "max_wait": 10000000}},
    {"kind": "bt_action", "name": "OptBt", "inputs": [{"name": "a", "type": T("fw/float64")}], "outputs": [{"name": "o", "type": T("fw/float64")}], "options": {"threads": 2}},
    # The ROS boundary and mcap drivers (block editor plan 1.5a)
    {"kind": "ros_input", "name": "RosIn", "outputs": [{"name": "scan", "type": T("sensor_msgs/msg/LaserScan"), "stream": 4}, {"name": "flag", "type": T("fw/Bool")}]},
    {"kind": "ros_output", "name": "RosOut", "inputs": [{"name": "pose", "type": T("geometry_msgs/msg/PoseStamped")},
                                                       {"name": "odom", "type": T("nav_msgs/msg/Odometry"), "role": "trigger"}]},
    {"kind": "tf_output", "name": "TfOut", "inputs": [{"name": "base", "type": T("geometry_msgs/msg/TransformStamped")}]},
    {"kind": "ros_service_in", "name": "SrvIn", "srv": T("std_srvs/srv/SetBool"), "on_error": "refused"},
    {"kind": "ros_service_in", "name": "SrvInBare", "srv": T("std_srvs/srv/Trigger")},
    {"kind": "ros_service_out", "name": "SrvOut", "srv": T("std_srvs/srv/Trigger")},
    {"kind": "mcap_driver", "name": "Bag", "outputs": [{"name": "imu", "type": T("sensor_msgs/msg/Imu"), "stream": 800},
                                                      {"name": "fix", "type": T("sensor_msgs/msg/NavSatFix")}]},
    # Filesystem plugins (block editor plan 1.5b)
    {"kind": "fs_plugin", "name": "Words", "prefix": "vocab", "outputs": [{"name": "words", "type": T("fw/string"), "guaranteed": True}],
     "handlers": [{"kind": "configure"}, {"kind": "file_changed", "method": "reload"}]},
    {"kind": "fs_plugin", "name": "Traj", "prefix": "traj", "one_instance": True, "params": T("proj::Gains"),
     "inputs": [{"name": "n", "type": T("fw/int32"), "queue": {"depth": 1, "policy": "drop_oldest"}, "coalesce": True},
                {"name": "pose", "type": T("geometry_msgs/msg/Pose"), "queue": {"depth": 64, "policy": "drop_newest"}}],
     "handlers": [{"kind": "data", "triggers": ["n"], "method": "write_n", "max_wait": 5000000}, {"kind": "eos"}, {"kind": "configure"}, {"kind": "cleanup"}]},
    {"kind": "fs_plugin", "name": "SrvPlug", "prefix": "svc", "serves": [{"name": "save", "srv": T("std_srvs/srv/Trigger")}],
     "outputs": [{"name": "o", "type": T("fw/float64"), "stream": 4}]},
    {"kind": "fs_plugin", "name": "FillPlug", "prefix": "fill", "inputs": [{"name": "a", "type": T("fw/float64"), "queue": {"depth": 8, "policy": "drop_newest"}}]},
    # File validators (block editor plan 1.5c)
    {"kind": "file_validator", "name": "sqlite", "function": "sqlite_ok"},
    {"kind": "file_validator", "name": "site-db"},
    {"kind": "type", "name": "Pose2", "fields": [{"name": "x", "type": "float64", "init": 0.5}, {"name": "id", "type": "int32"},
                                                 {"name": "on", "type": "bool"}, {"name": "tag", "type": "string"}]},
    {"kind": "type", "name": "Wheels", "wire": T("sensor_msgs/msg/JointState"), "fields": [{"name": "left", "type": "float64"}]},
    {"kind": "hardware", "name": "Geom", "fields": [{"name": "r", "type": "float64", "unit": "m"}, {"name": "n", "type": "int32", "unit": "1"},
                                                    {"name": "ok", "type": "bool"}]},
    # Fields (block editor plan 1.6a, fw_spec 1.2): every number, lists of N and lists, C arrays as spelled, C++ only,
    # .msg and project types, a FW_PARAMS struct; list values
    {"kind": "type", "name": "Many", "fields": [
        {"name": "i8", "type": "int8", "init": -128}, {"name": "u16", "type": "uint16", "init": 65535}, {"name": "i64", "type": "int64", "init": -5},
        {"name": "u64", "type": "uint64", "init": 18446744073709551615}, {"name": "f", "type": "float32", "init": 0.5},
        {"name": "v", "type": "float32[]"}, {"name": "m", "type": "float64[3]", "init": [1, 2, 3]}, {"name": "mm", "type": "int32[2][]"},
        {"name": "c", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1, 0, 0, 0, 1, 0, 0, 0, 1]},
        {"name": "c2", "type": {"id": "int32[3][2]", "cpp": "int[2][3]"}},
        {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}, "init": 4}, {"name": "l", "type": {"cpp": "long"}, "init": {"cpp": "3L"}},
        {"name": "g", "type": "geometry_msgs/msg/Point"}, {"name": "pose", "type": "proj/Pose2"}, {"name": "gains", "type": "proj::Gains"},
        {"name": "names", "type": "string[2]", "init": ["a", "b \"c\""]}, {"name": "flags", "type": "bool[]", "init": [True, False]}]},
    {"kind": "params", "name": "Wide", "fields": [
        {"name": "i8", "type": "int8", "default": -3}, {"name": "u32", "type": "uint32", "default": 4000000000}, {"name": "f", "type": "float32", "default": 1.5},
        {"name": "ks", "type": "float64[]", "default": [1, 2]}, {"name": "arr", "type": "int32[3]", "default": [1, 2, 3]}, {"name": "grid", "type": "float64[2][]"},
        {"name": "tags", "type": "string[]", "default": ["x"]}, {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}, "default": 2}]},
    {"kind": "hardware", "name": "Rig", "fields": [{"name": "offsets", "type": "float64[]", "unit": "m"}, {"name": "ids", "type": "uint8", "unit": "1"},
                                                   {"name": "label", "type": "string"}]},
    # A parameter's options (1.6b): RANGE, UNIT, DESC, KEY, GROUP with its options, another FW_PARAMS struct; a group's
    # fields are put together
    {"kind": "params", "name": "Tuned", "fields": [
        {"name": "speed", "type": "float64", "default": 1.5, "min": 0, "max": 5, "unit": "m/s", "desc": "the \"top\" speed", "group": "motion"},
        {"name": "verbose", "type": "bool", "default": False, "key": "verbose_log", "group": "debug"},
        {"name": "gains", "type": "proj::Gains"}, {"name": "ks", "type": "float64[]", "default": [0.5, 1], "min": -1, "max": 1, "group": "motion"}],
     "groups": [{"name": "debug", "persist": "never", "apply_immediate": True}]},
    {"kind": "hardware", "name": "Rig2", "fields": [{"name": "r", "type": "float64", "unit": "m", "desc": "wheel radius", "key": "wheel_radius"}]},
    # A type's view, cow, tile and store; an enum (1.6c): a COW map of checked tiles, with a view and a store, and the enum
    # as a member
    {"kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL", "OFF"]},
    {"kind": "type", "name": "Cell", "tile": "checked", "fields": [{"name": "hits", "type": "uint16[64]"}, {"name": "seen", "type": "bool"}]},
    {"kind": "type", "name": "Loose", "tile": "unchecked", "fields": [{"name": "names", "type": "string[]"}]},
    {"kind": "type", "name": "Map", "cow": True, "store": True, "view": {"msg": T("geometry_msgs/msg/Point"), "fn": "map_view"},
     "fields": [{"name": "res", "type": "float64", "init": 0.2}, {"name": "mode", "type": "proj/Mode", "init": {"cpp": "Mode::AUTO"}},
                {"name": "fill", "type": "proj/Cell"}, {"name": "tiles", "type": {"cpp": "fw::TiledMap<std::int64_t, Cell>"}}]},
    {"kind": "type", "name": "Saved", "store": True, "fields": [{"name": "n", "type": "uint64"}]},
    # Messages of the project's own (1.6d): constants, bounded types, another package's message, this package's
    {"kind": "msg", "name": "Status", "constants": [{"name": "MODE_AUTO", "type": "int32", "value": 0}, {"name": "NAME", "type": "string", "value": "nav"},
                                                    {"name": "GAIN", "type": "float64", "value": 0.5}, {"name": "ON", "type": "bool", "value": True}],
     "fields": [{"name": "x", "type": "float64"}, {"name": "pose", "type": "geometry_msgs/Pose"}, {"name": "counts", "type": "uint64[]"},
                {"name": "label", "type": "string<=16"}, {"name": "few", "type": "int32[<=4]"}, {"name": "three", "type": "float32[3]"}]},
    {"kind": "msg", "name": "Wrapper", "fields": [{"name": "status", "type": "Status"}, {"name": "history", "type": "Status[]"},
                                                  {"name": "stamp", "type": "builtin_interfaces/Time"}]},
    # A port's type as spelled (1.6a): fw's spelling of its ID is not kept; a service struct of the project's own by its C++
    {"kind": "algorithm", "name": "Spelt", "inputs": [{"name": "a", "type": {"id": "fw/float64", "cpp": "double"}},
                                                      {"name": "b", "type": {"id": "fw/int32", "cpp": "int"}, "role": "latest"}],
     "outputs": [{"name": "o", "type": {"cpp": "proj::Pose2"}}], "calls": [{"name": "add", "srv": {"cpp": "proj::AddSrv"}}],
     "handlers": [{"kind": "data", "triggers": ["a"], "uses": [{"port": "add"}], "emits": ["o"]}]},
]
p = project("oracle2")
# A service struct of the project's own (§4.3), which Spelt calls by its C++
(p / "types" / "add_srv.hpp").write_text("""#pragma once
#include "fw/fw.hpp"
namespace proj {
struct AddSrv {
    struct Request {
        int a = 0;
    };
    struct Response {
        int sum = 0;
    };
};
}  // namespace proj
FW_REGISTER_TYPE(proj::AddSrv::Request, "proj/AddSrv_Request")
FW_REGISTER_TYPE(proj::AddSrv::Response, "proj/AddSrv_Response")
""")
for s in SPECS:
    text = json.dumps({"fw_spec": "1.0", **s})
    c = json.loads(run("spec", "check", "--json", cwd=p, stdin=text).stdout)
    check(c["problems"] == [], f"{s['name']}: checked: {c['problems']}")
    if c["problems"]:
        continue
    again = json.loads(run("spec", "check", "--json", cwd=p, stdin=json.dumps(c["spec"])).stdout)
    check(again["problems"] == [] and again["spec"] == c["spec"], f"{s['name']}: fw spec check takes back its spec: {again['problems']}")
    w = run("scaffold", "--spec", "-", cwd=p, stdin=text)
    check(w.returncode == 0, f"{s['name']}: written: {w.stderr}")
    items, r = shown(c["derived"]["writes"][0], p)
    item = next((i for i in items or [] if i["name"] == s["name"]), None)
    check(item is not None and item["readable"], f"{s['name']}: read back: {r.stderr} {item and item['why']}")
    written = p / c["derived"]["writes"][0]
    for fn, sig in c["derived"].get("signatures", {}).items():
        check(sig in written.read_text(), f"{s['name']}: fw spec check's signature of {fn} is the one written: {sig}")
    for each in c["derived"]["writes"]:  # a type's header, and its .cpp for a view and a store (1.6c); a .msg is built in msg_build.sh
        if each.endswith((".hpp", ".cpp")) and "TODO_" not in (p / each).read_text():
            ok, err = compiles(p / each, p)
            check(ok, f"{s['name']}: what fw writes compiles ({each}): {err}")
    if item and item["readable"]:
        a, b = norm(c["spec"]), norm(item["spec"])
        check(a == b, f"{s['name']}: read back as fw spec check gave it: " +
              "; ".join(f"{k}: {a.get(k)} / {b.get(k)}" for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)))

# The project's messages in its build (1.6d), as ekf_nav has them: msg_build.sh builds this for real
cmake, xml = (p / "CMakeLists.txt").read_text(), (p / "package.xml").read_text()
check("rosidl_generate_interfaces(${PROJECT_NAME}\n  msg/Status.msg\n  msg/Wrapper.msg\n  DEPENDENCIES geometry_msgs builtin_interfaces)\n"
      "rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)" in cmake and "${own_msgs_target}" in cmake and
      all(f"find_package({x} REQUIRED)" in cmake for x in ("rosidl_default_generators", "geometry_msgs", "builtin_interfaces")) and
      cmake.index("find_package(builtin_interfaces REQUIRED)") < cmake.index("rosidl_generate_interfaces("), f"the messages in CMakeLists.txt: {cmake}")
check(all(x in xml for x in ("<buildtool_depend>rosidl_default_generators</buildtool_depend>", "<exec_depend>rosidl_default_runtime</exec_depend>",
                             "<member_of_group>rosidl_interface_packages</member_of_group>", "<depend>geometry_msgs</depend>", "<depend>builtin_interfaces</depend>")),
      f"the messages in package.xml: {xml}")

# An enum fw writes is a type before the project is built (fw types reads FW_ENUM as it reads FW_REGISTER_TYPE, 1.6c)
rows = {t["id"]: t for t in json.loads(run("types", "--json", cwd=p).stdout).get("types", [])}
check(rows.get("proj/Mode", {}).get("enum") == ["AUTO", "MANUAL", "OFF"] and rows["proj/Mode"].get("header") == "types/mode.hpp",
      f"fw types lists the enum, not built: {rows.get('proj/Mode')}")

# ---- Oracle 3: tests/rules_pkg's and tests/sample_ros_pkg's sources as their manifests have them ----
def params_compared(spec, mp):
    """A params or hardware spec and its manifest entry, side by side (block editor plan 1.6a, 1.6b): each field's YAML
    key, FieldType, group, default, RANGE, unit and DESC, then the named groups' options. A default in C++ is compared as
    being there only."""
    mine, theirs = [], []
    for f, m in zip(spec.get("fields", []), mp["fields"] + [None] * len(spec.get("fields", []))):
        d = f.get("default")
        md = None if m is None or m["default"] is None else yaml.safe_load(m["default"])
        if isinstance(d, dict):
            d, md = "C++", "C++" if md is not None else None
        mine.append((f.get("key", f["name"]), f["type"] if isinstance(f["type"], str) else f["type"].get("id"), f.get("group", ""), d,
                     f.get("min"), f.get("max"), f.get("unit", ""), f.get("desc", "")))
        if m is not None:
            theirs.append((m["key"], m["type"], m["group"], md, m["min"], m["max"], m["unit"], m["desc"]))
    theirs += [(m["key"],) for m in mp["fields"][len(mine):]]
    return ((mine, [(g["name"], g["persist"], g["apply_immediate"]) for g in spec.get("groups", [])]),
            (theirs, [(g["name"], g["persist"], g["apply_immediate"]) for g in mp["groups"] if g["name"]]))


HANDLER = {"data": "data", "sync": "data", "sync_timeout": "data", "emergency": "data", "reply": "reply", "serve": "serve", "period": "period", "eos": "eos", "configure": "configure",
           "activate": "activate", "deactivate": "deactivate", "cleanup": "cleanup", "read": "period", "safe_stop": "safe_stop",
           "tick": "bt_tick", "start": "bt_start", "running": "bt_running", "halted": "bt_halted"}
BOUNDARY = ("ros_input", "ros_output", "tf_output", "ros_service_in", "ros_service_out", "mcap_driver")
read_blocks = read_params = read_types = read_plugins = 0
for pkg, manifest_path in (("rules_pkg", RULES_MANIFEST), ("sample_ros_pkg", SAMPLE_ROS_MANIFEST)):
    manifest = json.loads(manifest_path.read_text())
    blocks = {b["name"]: b for b in manifest["blocks"]}
    types = {t["name"]: t for t in manifest.get("types", [])}
    q = project("oracle3_" + pkg)
    subs = ("algorithms", "drivers", "devices", "types", "filesystem")
    for sub in subs:
        if (q / sub).exists():
            shutil.rmtree(q / sub)
        if (SOURCE / "tests" / pkg / sub).exists():
            shutil.copytree(SOURCE / "tests" / pkg / sub, q / sub)
    for f in [f for ext in ("*.cpp", "*.hpp") for sub in subs for f in sorted((q / sub).rglob(ext))]:
        items, r = shown(f.relative_to(q), q)
        check(items is not None, f"{f.name}: shown: {r.stderr}")
        for it in items or []:
            if not it["readable"]:
                check(re.search(r"block editor plan (1\.|2a)", it["why"] or ""), f"{it['name']}: not read for a later step: {it['why']}")
                continue
            spec = it["spec"]
            if spec["kind"] in ("params", "hardware"):
                # Its fields as the manifest's params have them (block editor plan 1.6a): each YAML key and its FieldType
                cpp = (spec["namespace"] + "::" if spec.get("namespace") else "") + spec["name"]
                mp = next((x for x in manifest.get("params", []) if x["type"] == cpp), None)
                check(mp is not None and mp["hardware"] == (spec["kind"] == "hardware"), f"{cpp} is in the manifest's params")
                if mp is not None:
                    mine, theirs = params_compared(spec, mp)
                    check(mine == theirs, f"{cpp}: {mine} / {theirs}")
                    read_params += 1
                continue
            if spec["kind"] == "type":
                # The manifest's types are its ports' and resources'; a service's request and response are its calls'
                served = {t for x in manifest["blocks"] for c in x["calls"] + x["serves"] for t in (c["request"], c["response"])}
                check(spec["id"] in types or spec["id"] in served, f"type {spec['id']} is in the manifest")
                # Its view, and as a resource its cow and store (block editor plan 1.6c)
                if spec["id"] in types:
                    check(spec.get("view", {}).get("msg", {}).get("id") == types[spec["id"]]["view"], f"type {spec['id']}: view")
                    read_types += 1
                for m in (x for b_ in manifest["blocks"] for x in b_["resources"] if x["type"] == spec["id"]):
                    check((m["cow"], m["store"]) == (spec.get("cow", False), spec.get("store", False)), f"type {spec['id']}: cow and store as a resource")
                continue
            b = blocks.get(spec["name"])
            check(b is not None, f"{spec['name']} is in the manifest")
            if b is None:
                continue
            read_blocks += 1
            name = spec["name"]
            # A type is compared when show gives its ID; one it gives only as C++ is not (BE3: what can be read)
            ids = {x["name"]: x.get("type", {}).get("id") for k in ("inputs", "outputs", "resources") for x in spec.get(k, [])}
            known = lambda n, t: t if ids.get(n) else None  # noqa: E731
            ins = {(i["name"], i.get("type", {}).get("id"), i.get("role")) for i in spec.get("inputs", [])}
            mins = {(i["name"], known(i["name"], i["type"]), "inout" if i["inout"] else i["trigger"]) for i in b["inputs"] if not (spec["kind"] in ("driver", "mcap_driver", "fs_plugin") and i["name"] == "params")}
            check(ins == mins, f"{name}: inputs {sorted(ins, key=str)} / {sorted(mins, key=str)}")
            if spec["kind"] in ("driver", "fs_plugin"):
                mp = [i for i in b["inputs"] if i["name"] == "params"]
                check((spec.get("params", {}).get("id")) == (mp[0]["type"] if mp else None), f"{name}: params")
            outs = {(o["name"], o.get("type", {}).get("id")) for o in spec.get("outputs", [])}
            check(outs == {(o["name"], known(o["name"], o["type"])) for o in b["outputs"]}, f"{name}: outputs {outs}")
            res = {(x["name"], x.get("type", {}).get("id"), x.get("access") in ("write", "read_write")) for x in spec.get("resources", [])}
            check(res == {(x["name"], known(x["name"], x["type"]), x["write"]) for x in b["resources"]}, f"{name}: resources")
            for i in spec.get("inputs", []):
                mi = next(x for x in b["inputs"] if x["name"] == i["name"])
                check(i.get("watchdog") == mi["watchdog_ns"], f"{name}.{i['name']}: watchdog")
                check(i.get("queue") == mi["queue"], f"{name}.{i['name']}: queue {i.get('queue')} / {mi['queue']}")
                if "max_wait" in i:
                    check(i["max_wait"] == mi["max_wait_ns"], f"{name}.{i['name']}: max_wait {i['max_wait']} / {mi['max_wait_ns']}")
                check(("init" in i) == mi["init"], f"{name}.{i['name']}: init")
                check(i.get("coalesce", False) == mi["coalesce"], f"{name}.{i['name']}: coalesce")  # block editor plan 1.7
            for o in spec.get("outputs", []):
                mo = next(x for x in b["outputs"] if x["name"] == o["name"])
                check(o.get("stream") == mo["stream"], f"{name}.{o['name']}: stream {o.get('stream')} / {mo['stream']}")
            for x in spec.get("resources", []):
                mx = next(y for y in b["resources"] if y["name"] == x["name"])
                check(x.get("nonblocking", False) == mx["nonblocking"], f"{name}.{x['name']}: nonblocking")
                check((x.get("type", {}).get("id") == "fw/File") == mx["file"], f"{name}.{x['name']}: a fw::File")
            # A filesystem plugin (block editor plan 1.7, BE13): PREFIX, ONE_INSTANCE, and ON_FILE_CHANGED as watches_file.
            # Its lifecycle callbacks are in its own thunk table, not the manifest's handlers (spec §4): not compared
            check((spec.get("prefix"), spec.get("one_instance", False)) == (b["prefix"], b["one_instance"]), f"{name}: prefix, one_instance")
            check(any(h["kind"] == "file_changed" for h in spec.get("handlers", [])) == b["watches_file"], f"{name}: watches_file")
            hooks = ("configure", "activate", "deactivate", "cleanup", "file_changed") if spec["kind"] == "fs_plugin" else ()
            read_plugins += spec["kind"] == "fs_plugin"
            if "handlers" in spec:
                for h in (h for h in spec["handlers"] if h["kind"] not in hooks):
                    mh = next((x for x in b["handlers"] if x["name"] == h["method"] and x["kind"] == HANDLER[h["kind"]]), None)
                    check(mh is not None, f"{name}: handler {h['kind']} {h['method']} is in the manifest")
                    if mh is None:
                        continue
                    check(h.get("triggers", []) == mh["triggers"], f"{name}.{h['method']}: triggers")
                    used = {u["port"] for u in h.get("uses", [])}
                    check(used == {u["port"] for u in mh["uses"]} | set(mh["resources"]) | set(mh["calls"]), f"{name}.{h['method']}: uses {used}")
                    check(h.get("call") == mh["call_port"] and h.get("serve") == mh["serve_port"], f"{name}.{h['method']}: its call or serve port")
                    # SAFE_STOP sends the outputs that write devices; a device's ON_READ sends every output (no EMITS)
                    emits = ({o["name"] for o in spec.get("outputs", []) if o.get("device")} if h["kind"] == "safe_stop"
                             else {o["name"] for o in spec.get("outputs", [])} if h["kind"] == "read" else set(h.get("emits", [])))
                    check(emits == set(mh["emits"]), f"{name}.{h['method']}: emits")
                    check((h["kind"] == "emergency") == mh["emergency"], f"{name}.{h['method']}: emergency")
                    # A use's optional (a latest input's; the manifest calls an inout port optional too), MAX_WAIT on its
                    # first trigger port, SYNC_TIMEOUT, catchup (block editor plan 1.4b)
                    latest = {i["name"] for i in spec.get("inputs", []) if i.get("role") == "latest"}
                    check({u["port"]: u.get("optional", False) for u in h.get("uses", []) if u["port"] in latest} ==
                          {u["port"]: u["optional"] for u in mh["uses"] if u["port"] in latest}, f"{name}.{h['method']}: optional {h.get('uses')} / {mh['uses']}")
                    if "max_wait" in h:  # on its first trigger port, its call port or its serve port
                        port = (h.get("triggers") or [h.get("call") or h.get("serve")])[0]
                        first = next(x for x in b["inputs"] + b["calls"] + b["serves"] if x["name"] == port)
                        check(h["max_wait"] == first["max_wait_ns"], f"{name}.{h['method']}: max_wait {h['max_wait']} / {first['max_wait_ns']}")
                    check(h.get("timeout") == mh["sync_timeout_ns"], f"{name}.{h['method']}: sync_timeout")
                    if h["kind"] == "period":
                        check(h.get("catchup", False) == mh["period"]["catchup"], f"{name}.{h['method']}: catchup")
                # A class whose trigger inputs are in INPUTS has operator() too, which the spec does not list (spec §1.1)
                check(len([h for h in spec["handlers"] if h["kind"] not in hooks]) == len([x for x in b["handlers"] if x["name"] != "operator()"]),
                      f"{name}: as many handlers as the manifest")
            # Calls, serves and options (block editor plan 1.4c): a .srv's request and response are <id>_Request and
            # <id>_Response; a call's MAX_INFLIGHT is 1 and its TIMEOUT 1 s when not given
            # The ROS boundary and mcap drivers (block editor plan 1.5a): the manifest's kind, TF, a ROS service's port
            if spec["kind"] in BOUNDARY:
                check(b["kind"] == {"tf_output": "ros_output", "mcap_driver": "driver"}.get(spec["kind"], spec["kind"]), f"{name}: kind {b['kind']}")
                check((b.get("ros") or {}).get("tf_output", False) == (spec["kind"] == "tf_output"), f"{name}: TF")
                if spec["kind"].startswith("ros_service"):
                    port = b["calls"] if spec["kind"] == "ros_service_in" else b["serves"]
                    srv = spec["srv"].get("id", "")
                    check(len(port) == 1 and (port[0]["request"], port[0]["response"]) == (srv + "_Request", srv + "_Response"), f"{name}: srv {srv}")
                    check((b.get("ros") or {}).get("service_error_reply", False) == ("on_error" in spec), f"{name}: on_error")
            for key in ("calls", "serves") if not spec["kind"].startswith("ros_service") else ():
                mine, theirs = {c["name"]: c for c in spec.get(key, [])}, {c["name"]: c for c in b[key]}
                check(set(mine) == set(theirs), f"{name}: {key} {sorted(mine)} / {sorted(theirs)}")
                for n_, c in mine.items():
                    m = theirs.get(n_)
                    if m is None:
                        continue
                    if c["srv"].get("id"):
                        check((m["request"], m["response"]) == (c["srv"]["id"] + "_Request", c["srv"]["id"] + "_Response"), f"{name}.{n_}: srv")
                    if key == "calls":
                        check(c.get("max_inflight", 1) == m["max_inflight"] and c.get("timeout", 1000000000) == m["timeout_ns"], f"{name}.{n_}: MAX_INFLIGHT, TIMEOUT")
            o, mo = spec.get("options", {}), b["options"]
            check((o.get("threads", 1), o.get("reentrant", False), o.get("restart_process", False), o.get("sync_exact", False), o.get("sync_slop"), o.get("max_wait")) ==
                  (mo["threads"], mo["reentrant"], mo["restart_process"], mo["sync_exact"], mo["sync_slop_ns"], mo["max_wait_ns"]), f"{name}: options {o} / {mo}")
            # A function's or operator()'s one handler: its latest inputs' optional (fw_spec 1.1), its period's catchup
            one = next((x for x in b["handlers"] if x["name"] in (name, "operator()")), None)
            if one is not None:
                latest = {i["name"]: i.get("optional", False) for i in spec.get("inputs", []) if i.get("role") == "latest"}
                check(latest == {u["port"]: u["optional"] for u in one["uses"] if u["port"] in latest}, f"{name}: the inputs' optional {latest} / {one['uses']}")
                if "period" in spec:
                    check(spec["period"].get("catchup", False) == one["period"]["catchup"], f"{name}: the period's catchup")
check(read_blocks >= 10, f"rules_pkg: {read_blocks} blocks read and compared")
check(read_params >= 2, f"sample_ros_pkg: {read_params} params and hardware structs read and compared")
check(read_types >= 2, f"{read_types} types read and compared")
check(read_plugins >= 1, f"sample_ros_pkg: {read_plugins} filesystem plugins read and compared (block editor plan 1.7)")

# ---- What is read, what is not and why; what is not a registration ----
r_ = project("reasons")
(r_ / "algorithms" / "x").mkdir(parents=True)
(r_ / "algorithms" / "x" / "x.cpp").write_text('''#include "fw/fw.hpp"
// FW_REGISTER_ALGORITHM(InComment, INPUTS(("a", double, trigger)));
static const char* s = "FW_REGISTER_ALGORITHM(InString, INPUTS((\\"a\\", double, trigger)))";
#define MY_PORTS INPUTS(("a", double, trigger))
#define MY_BLOCK(n) \\
    FW_REGISTER_ALGORITHM(n, INPUTS(("a", double, trigger)))
namespace {
void plain(const double& a, double& o) { o = a; }
void macroed(const double& a) {}
void hidden(const double& a) {}
void queued(const double& a) {}
}  // namespace
FW_REGISTER_ALGORITHM(plain,
    INPUTS(("a", double, trigger)),
    OUTPUTS(("o", double)));
FW_REGISTER_ALGORITHM(macroed, MY_PORTS);
#if defined(SOMETHING)
FW_REGISTER_ALGORITHM(hidden, INPUTS(("a", double, trigger)));
#endif
FW_REGISTER_ALGORITHM(queued, INPUTS(("a", double, trigger, QUEUE(4, drop_oldest))));
FW_REGISTER_FS_PLUGIN(Plug, PREFIX("p"), OUTPUTS(("w", double)));
''')
items, r = shown("algorithms/x/x.cpp", r_)
got = {i["name"]: i for i in items or []}
check(set(got) == {"plain", "macroed", "hidden", "queued", "Plug"}, f"the registrations, not a comment, a string or a #define: {sorted(got)}")
check(got.get("plain", {}).get("readable") is True, "plain is read")
check("macro" in (got.get("macroed", {}).get("why") or ""), f"a macro of the project's own: {got.get('macroed', {}).get('why')}")
check("#if" in (got.get("hidden", {}).get("why") or ""), f"inside #if: {got.get('hidden', {}).get('why')}")
check(got.get("queued", {}).get("readable") is True, f"queued is read: {got.get('queued', {}).get('why')}")
check(got.get("Plug", {}).get("readable") is True and got["Plug"]["spec"]["prefix"] == "p", f"a fs plugin is read (1.5b): {got.get('Plug', {}).get('why')}")
where = got.get("plain", {}).get("where", {})
check(where.get("") == {"line": 13, "col": 1} and where.get("/inputs/0") == {"line": 14, "col": 12} and where.get("/outputs/0") == {"line": 15, "col": 13},
      f"where its parts are: {where}")
(r_ / "types" / "guarded.hpp").write_text('''#ifndef PROJ_GUARDED_HPP
#define PROJ_GUARDED_HPP
#include "fw/fw.hpp"
namespace proj {
struct Guarded {
    double x = 0;
};
}  // namespace proj
FW_REGISTER_TYPE(proj::Guarded, "proj/Guarded")
#endif
''')
(r_ / "types" / "notguard.hpp").write_text('''#ifndef SOMETHING_ELSE
#include "fw/fw.hpp"
namespace proj { struct Hidden { double x = 0; }; }
FW_REGISTER_TYPE(proj::Hidden, "proj/Hidden")
#endif
''')
(r_ / "types" / "mode.hpp").write_text('''#pragma once
#include "fw/fw.hpp"
namespace proj { enum class Mode { A, B }; }
FW_ENUM(proj::Mode, "proj/Mode", A, B)
''')
items, _ = shown("types/guarded.hpp", r_)
check(items and items[0]["readable"] and items[0]["spec"]["id"] == "proj/Guarded", f"an include guard is not an #if: {items}")
items, _ = shown("types/notguard.hpp", r_)
check(items and "#if" in (items[0]["why"] or ""), f"#ifndef with no #define is an #if: {items}")
items, _ = shown("types/mode.hpp", r_)
check(items and items[0]["readable"] and items[0]["spec"]["values"] == ["A", "B"] and items[0]["spec"]["id"] == "proj/Mode", f"FW_ENUM (1.6c): {items}")
(r_ / "types" / "level.hpp").write_text('''#pragma once
#include <cstdint>
#include "fw/fw.hpp"
namespace proj { enum class Level : std::uint8_t { LOW, HIGH }; enum class Code { OK = 0, BAD = 3 }; enum class Part { X, Y }; }
FW_ENUM(proj::Level, "proj/Level", LOW, HIGH)
FW_ENUM(proj::Code, "proj/Code", OK, BAD)
FW_ENUM(proj::Part, "proj/Part", X)
''')
items, _ = shown("types/level.hpp", r_)
why = {i["name"]: i["why"] or "" for i in items or []}
check("underlying type" in why.get("Level", "") and "a value of its own" in why.get("Code", "") and "FW_ENUM lists X" in why.get("Part", ""),
      f"an enum a spec cannot say says why: {why}")
(r_ / "types" / "cows.hpp").write_text('''#pragma once
#include <cstdint>
#include "fw/fw.hpp"
namespace proj {
struct Swapped {
    double res = 0;
    std::uint64_t version = 0;
};
struct Short {
    double res = 0;
    std::uint64_t version = 0;
};
}  // namespace proj
FW_COW_TYPE(proj::Swapped, version, res);
FW_REGISTER_TYPE(proj::Swapped, "proj/Swapped")
FW_COW_TYPE(proj::Short, res);
FW_REGISTER_TYPE(proj::Short, "proj/Short")
''')
items, _ = shown("types/cows.hpp", r_)
why = {i["name"]: i["why"] or "" for i in items or []}
check(all("lists every member, in order" in why.get(n, "") for n in ("Swapped", "Short")), f"a FW_COW_TYPE that does not list every member in order says why: {why}")
(r_ / "msg").mkdir(exist_ok=True)
(r_ / "msg" / "Note.msg").write_text("# a note\nstring text  # what it says\nint32 LIMIT=3  # at most\n")
(r_ / "msg" / "Defaulted.msg").write_text("float64 x 1.0\n")
(r_ / "msg" / "Unquoted.msg").write_text("string NAME=nav\n")
items, _ = shown("msg/Note.msg", r_)
check(items and items[0]["readable"] and items[0]["spec"]["fields"] == [{"name": "text", "type": "string"}] and
      items[0]["spec"]["constants"] == [{"name": "LIMIT", "type": "int32", "value": 3}] and items[0]["where"].get("/constants/0") == {"line": 3, "col": 1},
      f"a .msg with comments (1.6d): {items}")
for name, why in (("Defaulted", "has a default value"), ("Unquoted", "a string constant's value is a string")):
    items, _ = shown(f"msg/{name}.msg", r_)
    check(items and not items[0]["readable"] and why in (items[0]["why"] or ""), f"msg/{name}.msg says why: {items}")

# fw's own tests' filesystem plugins (block editor plan 1.5b; no package with a manifest has one): each is read, or
# says why (a macro of the test's own)
pl = project("plugins")
(pl / "algorithms" / "t").mkdir(parents=True)
for name in ("test_working_set", "test_sources", "test_reload", "test_eos_fuzz", "test_plugin_writes"):
    shutil.copy(SOURCE / "tests" / (name + ".cpp"), pl / "algorithms" / "t" / (name + ".cpp"))
plugins = {}
for f in sorted((pl / "algorithms" / "t").glob("*.cpp")):
    items, r = shown(f.relative_to(pl), pl)
    for it in items or []:
        if it["kind"] == "fs_plugin":
            plugins[it["name"]] = it
check(len(plugins) == 10 and all(i["readable"] or "a macro of the project's own" in (i["why"] or "") for i in plugins.values()),
      f"fw's tests' plugins: {[(n, i['why']) for n, i in plugins.items() if not i['readable']]}")
mp = (plugins.get("MapPlugin") or {}).get("spec") or {}
check(mp.get("prefix") == "maps" and mp.get("one_instance") is True and mp.get("params", {}).get("id") == "WsParams" and
      [(i["name"], i.get("coalesce", False)) for i in mp.get("inputs", [])] == [("focus", True), ("edits", False)] and
      [h["kind"] for h in mp.get("handlers", [])] == ["data", "data", "eos", "configure", "cleanup"], f"MapPlugin as written: {mp}")
check([(h["kind"], h["method"]) for h in ((plugins.get("Watched") or {}).get("spec") or {}).get("handlers", [])] == [("configure", "on_configure"), ("file_changed", "on_changed")],
      "Watched's ON_FILE_CHANGED")
# fw's own tests' file validators (block editor plan 1.5c; the manifest has none)
shutil.copy(SOURCE / "tests" / "test_files.cpp", pl / "algorithms" / "t" / "test_files.cpp")
items, r = shown("algorithms/t/test_files.cpp", pl)
check([(i["name"], i["readable"] and i["spec"]["function"]) for i in items or [] if i["kind"] == "file_validator"] == [("not_x", "not_x"), ("never", "never")],
      f"test_files.cpp's validators: {[(i['name'], i['why']) for i in items or [] if i['kind'] == 'file_validator']}")

# fw's own tests' enums (block editor plan 1.6c; no package with a manifest has one)
for name in ("test_bt_register", "test_bt_tree"):
    shutil.copy(SOURCE / "tests" / (name + ".cpp"), pl / "algorithms" / "t" / (name + ".cpp"))
enums = {}
for name in ("test_bt_register", "test_bt_tree"):
    items, r = shown(f"algorithms/t/{name}.cpp", pl)
    enums.update({(name, i["name"]): (i["readable"] and i["spec"]["values"], i["why"]) for i in items or [] if i["kind"] == "enum"})
check(enums == {("test_bt_register", "Mode"): (["IDLE_", "TRACK", "LOST"], None), ("test_bt_tree", "Mode"): (["IDLE", "TRACK", "LOST"], None)},
      f"fw's tests' FW_ENUMs: {enums}")

# #<name>, a name it does not have, and the unsaved text
items, _ = shown("algorithms/x/x.cpp#queued", r_)
check(items and [i["name"] for i in items] == ["queued"], "#<name> shows that one")
_, r = shown("algorithms/x/x.cpp#nothing", r_)
check(r.returncode == 1 and "no nothing" in r.stderr, f"a name it does not register: {r.stderr}")
unsaved = 'FW_REGISTER_ALGORITHM(fresh, INPUTS(("b", double, trigger)));\n'
items, r = shown("algorithms/x/x.cpp", r_, "--stdin-files")
check(items is None and r.returncode == 1, "--stdin-files reads its JSON")
r = run("spec", "show", "algorithms/x/x.cpp", "--json", "--stdin-files", cwd=r_, stdin=json.dumps({"files": {"algorithms/x/x.cpp": unsaved}}))
check(r.returncode == 0 and [i["name"] for i in json.loads(r.stdout)["items"]] == ["fresh"], f"the unsaved text: {r.stdout}{r.stderr}")
r = run("spec", "show", "../outside.cpp", cwd=r_)
check(r.returncode == 1 and "not in the project" in r.stderr, f"a file outside the project: {r.stderr}")

# fw spec list: the project's registrations and structs
r = run("spec", "list", "--json", cwd=r_)
listed = {(i["kind"], i["name"]): i for i in json.loads(r.stdout)["items"]}
check(("algorithm", "plain") in listed and listed[("algorithm", "plain")]["readable"] and listed[("algorithm", "plain")]["built"] is False,
      f"fw spec list has plain, read, not built: {listed.get(('algorithm', 'plain'))}")
check(("type", "Guarded") in listed and "built" not in listed[("type", "Guarded")], "a struct has no built")
check(("enum", "Mode") in listed and listed[("enum", "Mode")]["readable"], "an enum is listed and read (1.6c)")
check(("msg", "Note") in listed and listed[("msg", "Note")]["readable"] and not listed[("msg", "Defaulted")]["readable"], "a msg is listed and read (1.6d)")
text = run("spec", "list", cwd=r_).stdout
check("algorithms/x/x.cpp:16: algorithm macroed  not read:" in text, f"fw spec list's text: {text}")

# ---- ekf_nav: a file's alias (using) keeps its spelling, with the ID it names ----
nav = SCRATCH / "nav"
if nav.exists():
    shutil.rmtree(nav)
shutil.copytree(SOURCE / "examples" / "ekf_nav", nav, ignore=shutil.ignore_patterns("build", "install", "log"))
items, r = shown("algorithms/GoTo/GoTo.cpp", nav)
spec = items[0]["spec"] if items and items[0]["readable"] else {}
pose = next((i for i in spec.get("inputs", []) if i["name"] == "pose"), {})
check(pose.get("type") == {"id": "geometry_msgs/msg/PoseWithCovarianceStamped", "cpp": "PoseWithCovarianceStamped"},
      f"GoTo's pose: the alias and its ID: {pose} {r.stderr} {items and items[0]['why']}")
goal = next((i for i in spec.get("inputs", []) if i["name"] == "goal"), {})
check(goal.get("type") == {"id": "ekf_nav/Goal"}, f"GoTo's goal: ekf_nav::Goal is fw's spelling of ekf_nav/Goal: {goal}")
r = run("spec", "list", "--json", cwd=nav)
listed = json.loads(r.stdout)["items"]
# ekf_nav's types (block editor plan 1.6a): a C array as spelled, members declared together, lists, types of the project
fields = {}
for path in ("types/ekf_state.hpp", "types/pose_graph.hpp", "types/scan.hpp", "types/motors.hpp"):
    items, r = shown(path, nav)
    for it in items or []:
        fields[it["name"]] = {f["name"]: f for f in it["spec"]["fields"]} if it["readable"] else it["why"]
check(fields.get("EkfState", {}).get("cov") == {"name": "cov", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1, 0, 0, 0, 1, 0, 0, 0, 1]} and
      fields["EkfState"].get("updates") == {"name": "updates", "type": "uint64", "init": 0}, f"EkfState: {fields.get('EkfState')}")
check(isinstance(fields.get("KeyPose"), dict) and [(n, f["type"], f["init"]) for n, f in fields["KeyPose"].items()] ==
      [("id", "uint64", 0), ("x", "float64", 0), ("y", "float64", 0), ("yaw", "float64", 0)], f"KeyPose: {fields.get('KeyPose')}")
check(isinstance(fields.get("LoopProblem"), dict) and fields["LoopProblem"]["poses"]["type"] == {"id": "ekf_nav/KeyPose[]", "cpp": "std::vector<KeyPose>"},
      f"LoopProblem: {fields.get('LoopProblem')}")
check(isinstance(fields.get("Scan"), dict) and fields["Scan"]["xy"]["type"] == "float32[]" and fields["Scan"]["at"]["type"] == {"id": "ekf_nav/EkfState", "cpp": "EkfState"},
      f"Scan: {fields.get('Scan')}")
check(isinstance(fields.get("MotorCommand"), dict) and fields["MotorCommand"]["speed"]["type"] == {"id": "ekf_nav/WheelSpeeds", "cpp": "WheelSpeeds"},
      f"MotorCommand: {fields.get('MotorCommand')}")
items, r = shown("types/pose_graph.hpp#PoseGraph", nav)
check(items and items[0]["readable"] and items[0]["spec"].get("store") is True, f"PoseGraph's store (1.6c): {items}")
items, r = shown("types/grid.hpp", nav)
grid = items[0]["spec"] if items and items[0]["readable"] else {}
check(grid.get("cow") is True and grid.get("view") == {"msg": {"id": "ekf_nav/msg/GridSummary"}, "fn": "ekf_nav::grid_summary"} and
      [(f["name"], f["type"]) for f in grid.get("fields", [])] == [("resolution", "float64"), ("version", "uint64"), ("tiles", {"cpp": "fw::TiledMap<std::int64_t, Tile>"})],
      f"Grid: FW_COW_TYPE, VIEW (1.6c): {grid or (items and items[0]['why'])}")
# ekf_nav's parameters (block editor plan 1.6b): RANGE, a DEFAULT; DESC and UNIT of FW_HARDWARE
items, r = shown("params/ekf_params.hpp", nav)
ek = items[0]["spec"] if items and items[0]["readable"] else {}
check([(f["name"], f.get("min"), f.get("max"), f.get("default")) for f in ek.get("fields", [])] ==
      [("q_pos", 0, 10, None), ("q_yaw", 0, 10, None), ("r_odom", 0.0001, 100, None), ("r_gps", 0.0001, 1000, None), ("corr_gain", 0, 1, 0.2)],
      f"EkfParams' RANGEs: {ek or (items and items[0]['why'])}")
items, r = shown("params/drive_geometry.hpp", nav)
dg = items[0]["spec"] if items and items[0]["readable"] else {}
check([(f["name"], f.get("unit"), f.get("desc")) for f in dg.get("fields", [])] ==
      [("wheel_radius", "m", "wheel radius"), ("track", "m", "between the wheels' contact points"), ("max_speed", "rad/s", "the motors' top speed at a wheel")],
      f"DriveGeometry's UNIT and DESC: {dg or (items and items[0]['why'])}")
# ekf_nav's messages (1.6d): read, and what fw writes from what show gives is the same .msg
q = project("nav_msgs_again")
for name in ("EkfStatus", "GridSummary"):
    items, r = shown(f"msg/{name}.msg", nav)
    m = items[0]["spec"] if items and items[0]["readable"] else None
    w = run("scaffold", "--spec", "-", cwd=q, stdin=json.dumps(m)) if m else None
    again = [x for x in (q / "msg" / f"{name}.msg").read_text().splitlines() if not x.startswith("#")] if w and w.returncode == 0 else None
    check(again == (nav / "msg" / f"{name}.msg").read_text().splitlines(), f"ekf_nav's {name}.msg, read and written again: {again} {items and items[0]['why']}")
check(len(listed) > 40 and all(i["readable"] for i in listed),
      "every ekf_nav registration and message is read (1.6d): " + str([(i["name"], i["why"]) for i in listed if not i["readable"]]))

print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
