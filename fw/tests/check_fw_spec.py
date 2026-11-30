#!/usr/bin/env python3
"""fw spec and fw scaffold --spec (block editor plan 1.2; fw_spec 1.0, docs/plans/2026-11-30-plan-block-editor-spec.md).
  check_fw_spec.py <fw> <scratch dir>
- fw spec schema: the JSON Schema has every object, and a key's kinds and whether it is written;
- a spec is read strictly (BE2): a key not in the schema, of another kind, or not written yet is an error at its path;
- fw spec check writes nothing, and gives the spec as fw reads it and what fw derives;
- the rules are the flags' own, said for the spec at the path they are about;
- the same block or struct from the flags and from the spec is the same file, and the same CMakeLists.txt and
  package.xml (one generator, BE4).
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

FW = sys.argv[1]
SCRATCH = Path(sys.argv[2])
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


def project(where):
    """A new project, always named proj (its package and namespace), in a folder of its own"""
    parent = SCRATCH / where
    if parent.exists():
        shutil.rmtree(parent)
    parent.mkdir(parents=True)
    r = run("new", "proj", "--path", str(parent))
    assert r.returncode == 0, r.stderr
    return parent / "proj"


def spec(kind, name, **rest):
    return json.dumps({"fw_spec": "1.0", "kind": kind, "name": name, **rest})


def files(root):
    return {str(p.relative_to(root)): p.read_bytes() for p in sorted(root.rglob("*")) if p.is_file()}


def checked(text, cwd):
    r = run("spec", "check", "--json", cwd=cwd, stdin=text)
    return r.returncode, json.loads(r.stdout)


def problem(text, cwd):
    """The path and the message of the first problem fw spec check finds"""
    code, out = checked(text, cwd)
    check(code == 1, f"a problem gives exit 1: {text}")
    return (out["problems"][0]["path"], out["problems"][0]["message"]) if out["problems"] else (None, None)


T = lambda i: {"id": i}  # noqa: E731

# ---- fw spec schema ----
r = run("spec", "schema", "--json")
check(r.returncode == 0, "fw spec schema --json runs")
schema = json.loads(r.stdout)
check(schema["$schema"].endswith("2020-12/schema") and schema["x-fw-version"] == "1.0", "a JSON Schema of fw_spec 1.0")
for o in ("spec", "type", "cpp", "input", "output", "resource", "call", "serve", "handler", "use", "period", "options", "queue",
          "hints", "field", "group", "view", "constant", "duration", "value", "field_type"):
    check(o in schema["$defs"], f"the schema has {o}")
for o, d in schema["$defs"].items():
    for k, p in d.get("properties", {}).items():
        check("description" in p and "x-fw-clause" in p and isinstance(p.get("x-fw-written"), bool), f"{o}.{k} has its notes")
        if o == "spec":
            check(set(p["x-fw-kinds"]) <= set(schema["x-fw-kinds"]), f"spec.{k}'s kinds are kinds")
check(schema["$defs"]["spec"]["required"] == ["fw_spec", "kind", "name"], "a spec must have fw_spec, kind and name")
check(schema["$defs"]["input"]["properties"]["coalesce"]["x-fw-written"] is False, "COALESCE is not written yet")
check(schema["$defs"]["input"]["properties"]["queue"]["x-fw-written"] is True, "QUEUE is written (1.4)")
check(schema["$defs"]["input"]["properties"]["watchdog"]["x-fw-written"] is True, "WATCHDOG is written")
text = run("spec", "schema").stdout
for kind in schema["x-fw-kinds"]:
    check(f"  {kind}" in text, f"fw spec schema lists {kind}")
check("calls*" in text, "fw spec schema marks what is not written yet")

# ---- Reading strictly: the first problem, at its path ----
p = project("strict")
before = files(p)
cases = [
    ("{", "", "not JSON"),
    ("[]", "", "a JSON object"),
    (json.dumps({"kind": "algorithm", "name": "X"}), "/fw_spec", "'fw_spec' is missing"),
    (json.dumps({"fw_spec": "2.0", "kind": "algorithm", "name": "X"}), "/fw_spec", "reads fw_spec 1"),
    (json.dumps({"fw_spec": 1.0, "kind": "algorithm", "name": "X"}), "/fw_spec", "expected a string"),
    (json.dumps({"fw_spec": "1.0", "name": "X"}), "/kind", "'kind' is missing"),
    (spec("widget", "X"), "/kind", "unknown kind 'widget'"),
    (spec("fs_plugin", "X"), "/kind", "a fs_plugin is not written by this fw yet"),
    (spec("algorithm", "X", inputz=[]), "/inputz", "unknown key 'inputz'"),
    (spec("driver", "X", form="class"), "/form", "'form' does not apply to a driver"),
    (spec("algorithm", "X", calls=[]), "/calls", "'calls' is not written by this fw yet"),
    (spec("algorithm", "X", inputs=[{"name": "a", "coalesce": True}]), "/inputs/0/coalesce", "'coalesce' is not written"),
    (spec("algorithm", "X", inputs=[{"name": "a", "type": {"cpp": "double"}}]), "/inputs/0/type/cpp", "'cpp' is not written"),
    (spec("algorithm", "X", inputs=[{"name": "a", "type": {}}]), "/inputs/0/type", "given by its ID"),
    (spec("algorithm", "X", inputs=[{"type": T("fw/float64")}]), "/inputs/0", "'name' is missing"),
    (spec("algorithm", "X", inputs=[{"name": 3}]), "/inputs/0/name", "expected a string"),
    (spec("algorithm", "X", inputs=[{"name": "9a"}]), "/inputs/0/name", "cannot be a port's name"),
    (spec("algorithm", "X", inputs=[{"name": "a", "role": "bogus"}]), "/inputs/0/role", "trigger, latest, sync or inout"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], outputs=[{"name": "a"}]), "/outputs/0/name", "port 'a' is given twice"),
    (spec("algorithm", "X", inputs={"name": "a"}), "/inputs", "expected a list"),
    (spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 0, "policy": "drop_oldest"}}]), "/inputs/0/queue/depth", "one or more"),
    (spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 2, "policy": "drop_all"}}]), "/inputs/0/queue/policy", "drop_oldest or drop_newest"),
    (spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 2}}]), "/inputs/0/queue", "'policy' is missing"),
    (spec("algorithm", "X", inputs=[{"name": "a", "max_wait": "forever"}]), "/inputs/0/max_wait", "a duration in ns"),
    (spec("algorithm", "X", inputs=[{"name": "a", "init": [1]}]), "/inputs/0/init", "expected a value"),
    (spec("algorithm", "X", outputs=[{"name": "o", "stream": 0}]), "/outputs/0/stream", "one or more"),
    (spec("algorithm", "X", period={"period": 0}), "/period/period", "a duration in ns above 0"),
    (spec("algorithm", "X", period={"period": "1s"}), "/period/period", "a duration in ns above 0"),
    (spec("algorithm", "X", handlers=[{"kind": "data", "triggers": ["a"]}]), "/handlers/0", "a data handler other than one fw writes"),
    (spec("algorithm", "X", inputs=[{"name": "e"}], handlers=[{"kind": "emergency", "triggers": ["f"]}]), "/handlers/0/triggers/0", "'f' is not an input"),
    (spec("algorithm", "X", inputs=[{"name": "cmd"}, {"name": "e"}], outputs=[{"name": "o", "device": True}],
          handlers=[{"kind": "emergency", "triggers": ["e"], "method": "stop"}]), "/handlers/0", "fw writes on_e on e"),
    (spec("params", "P", fields=[{"name": "x", "type": "int64"}]), "/fields/0/type", "a int64 field is not written by this fw yet"),
    (spec("params", "P", fields=[{"name": "x", "type": "float64", "default": "0.5"}]), "/fields/0/default", "a float64's value is a number"),
    (spec("params", "P", fields=[{"name": "x", "type": "int32", "default": 1.5}]), "/fields/0/default", "a whole number"),
    (spec("params", "P", fields=[{"name": "x", "type": "float64", "min": 0}]), "/fields/0/min", "'min' is not written"),
    (spec("params", "P", fields=[{"name": "x", "type": "float64", "init": 1}]), "/fields/0/init", "init is a type's"),
    (spec("type", "T", fields=[{"name": "x", "type": "float64", "default": 1}]), "/fields/0/default", "its first value is init"),
    (spec("hardware", "H", fields=[{"name": "r", "type": "float64"}]), "/fields/0", "names its unit"),
    (spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "furlong"}]), "/fields/0/unit", "there is no unit 'furlong'"),
    (spec("hardware", "H", fields=[{"name": "ok", "type": "bool", "unit": "m"}]), "/fields/0/unit", "UNIT applies to numbers"),
    (spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "m", "default": 1}]), "/fields/0/default", "no default"),
    (spec("type", "T", adapter=True), "/adapter", "give wire"),
    (spec("type", "T", wire=T("bad")), "/wire/id", "is not a .msg type"),
]
for text, path, why in cases:
    got_path, got = problem(text, p)
    check(got_path == path and got is not None and why in got, f"{why}: at {path}, got {got_path}: {got}")
check(files(p) == before, "fw spec check writes nothing")

# ---- The flags' rules, said for the spec where they are about ----
rules = [
    (spec("algorithm", "X", inputs=[{"name": "a", "role": "sync"}]), "/inputs/0", "a sync input is paired with another"),
    (spec("algorithm", "X", form="function", inputs=[{"name": "a", "role": "trigger"}, {"name": "b", "role": "trigger"}]), "/form", "2 things start it"),
    (spec("algorithm", "X", form="class"), "/form", "there is none to start it"),
    (spec("algorithm", "X", period={"period": 100000000}, inputs=[{"name": "a"}, {"name": "b"}]), "/period/period", "give its inputs the role latest"),
    (spec("algorithm", "X", inputs=[{"name": "cmd"}], outputs=[{"name": "o", "device": True}], period={"period": 1000000000}),
     "/period/period", "run by its commands, not by a period"),
    (spec("algorithm", "X", form="function", inputs=[{"name": "cmd"}], outputs=[{"name": "o", "device": True}]), "/form", "is a class"),
    (spec("algorithm", "X", inputs=[{"name": "p", "role": "latest"}], outputs=[{"name": "o", "device": True}]), "/inputs", "needs a command"),
    (spec("algorithm", "X", inputs=[{"name": "cmd"}, {"name": "p", "role": "latest", "watchdog": 1000}], outputs=[{"name": "o", "device": True}]),
     "/inputs/1/watchdog", "'p' is latest"),
    (spec("algorithm", "X", inputs=[{"name": "cmd", "watchdog": 1000}]), "/inputs/0/watchdog", "give an output device: true"),
    (spec("driver", "X", outputs=[{"name": "o", "device": True}]), "/outputs/0", "an algorithm's output"),
    (spec("driver", "X", params=T("fw/int32"), outputs=[{"name": "o"}]), "/params", "PARAMS(T) needs a structure declared with FW_PARAMS"),
    (spec("device", "X", inputs=[{"name": "a", "role": "sync"}], outputs=[{"name": "s"}]), "/inputs/0", "'a' is sync"),
    (spec("device", "X", inputs=[{"name": "p", "role": "latest"}]), "/outputs", "a device reads (an output)"),
    (spec("bt_action", "X", inputs=[{"name": "a", "role": "trigger"}]), "/inputs/0", "a BT leaf's inputs are latest"),
    (spec("bt_condition", "X", outputs=[{"name": "o"}]), "/outputs", "'outputs' does not apply to a bt_condition"),
    (spec("bt_condition", "X", resources=[{"name": "m", "access": "write"}]), "/resources/0", "a condition writes nothing"),
    (spec("bt_action", "X", inputs=[{"name": "children"}]), "/inputs/0", "reserved word"),
    (spec("algorithm", "X", inputs=[{"name": "i", "role": "inout"}]), "/inputs/0", "inout is a BT leaf's port"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], file="algorithms/Y/Y.cpp"), "/file", "fw writes it at algorithms/X/X.cpp"),
    (spec("params", "P", namespace="other"), "/namespace", "the package's namespace, proj"),
    (spec("type", "T", id="proj/U"), "/id", "has the ID proj/T"),
    # Each option where the registration takes it (block editor plan 1.4; register.hpp, ports.md)
    (spec("algorithm", "X", inputs=[{"name": "a", "role": "trigger"}, {"name": "p", "role": "latest", "queue": {"depth": 2, "policy": "drop_oldest"}}]),
     "/inputs/1/queue", "QUEUE is a trigger or sync input's; 'p' is latest"),
    (spec("algorithm", "X", inputs=[{"name": "a"}, {"name": "b", "queue": {"depth": 2, "policy": "drop_oldest"}}]),
     "/inputs/1/queue", "'b' is given no role"),
    (spec("algorithm", "X", inputs=[{"name": "a", "role": "trigger", "init": 1}]), "/inputs/0/init", "INIT applies to latest ports"),
    (spec("algorithm", "X", inputs=[{"name": "a", "role": "trigger"}, {"name": "p", "role": "latest", "max_wait": 1000}]),
     "/inputs/1/max_wait", "MAX_WAIT on a port is an algorithm's trigger input's"),
    (spec("device", "X", inputs=[{"name": "cmd", "queue": {"depth": 2, "policy": "drop_oldest"}}]), "/inputs/0/queue", "QUEUE on a device's input is not written"),
    (spec("bt_action", "X", inputs=[{"name": "a", "queue": {"depth": 2, "policy": "drop_oldest"}}]), "/inputs/0/queue", "'a' is latest"),
    (spec("bt_action", "X", inputs=[{"name": "i", "role": "inout", "init": 1}]), "/inputs/0", "an inout port's options are not written"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], resources=[{"name": "m", "access": "write", "nonblocking": True}]),
     "/resources/0/nonblocking", "NONBLOCKING applies to read resources"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], resources=[{"name": "f", "type": {"id": "fw/File"}, "access": "read", "nonblocking": True}]),
     "/resources/0/nonblocking", "NONBLOCKING does not apply to fw::File"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], resources=[{"name": "m", "type": {"id": "fw/float64"}, "access": "read_write"}]),
     "/resources/0/access", "read_write is for fw::File"),
    (spec("algorithm", "X", inputs=[{"name": "a"}], resources=[{"name": "f", "type": {"id": "fw/File"}, "access": "write"}]),
     "/resources/0/access", "a fw::File is read or read_write"),
]
for text, path, why in rules:
    got_path, got = problem(text, p)
    check(got_path == path and got is not None and why in got, f"{why}: at {path}, got {got_path}: {got}")
run("scaffold", "X", "--kind", "algorithm", "--input", "a", cwd=p)
got_path, got = problem(spec("algorithm", "X", inputs=[{"name": "a"}]), p)
check(got_path == "/name" and "the project has a block X already" in got, f"an existing block: {got_path}: {got}")

# ---- fw spec check: the spec as fw reads it, and what fw derives ----
code, out = checked(spec("algorithm", "Two", inputs=[{"name": "a", "type": T("fw/float64"), "role": "trigger"},
                                                     {"name": "b", "type": T("fw/float64"), "role": "trigger"}],
                         outputs=[{"name": "o", "type": T("sensor_msgs/msg/Imu")}]), p)
check(code == 0 and out["problems"] == [], f"a spec it writes: {out}")
check(out["spec"]["form"] == "class" and out["derived"]["form"] == {"value": "class", "forced_by": "2 things start it"},
      f"two triggers make it a class, and say why: {out['derived']}")
check(out["derived"]["writes"] == ["algorithms/Two/Two.cpp"] and out["derived"]["build"] == ["sensor_msgs"], f"the file and the packages: {out['derived']}")
check(not (p / "algorithms" / "Two").exists(), "fw spec check writes nothing")
code, out = checked(spec("algorithm", "One", inputs=[{"name": "a", "type": T("fw/float64")}], outputs=[{"name": "o", "type": T("fw/float64")}]), p)
check(out["spec"]["inputs"][0]["role"] == "trigger" and out["spec"]["form"] == "function", f"the only input triggers a function: {out['spec']}")
code, out = checked(spec("algorithm", "Act", inputs=[{"name": "cmd", "type": T("fw/float64"), "watchdog": 200000000}],
                         outputs=[{"name": "out", "type": T("fw/float64"), "device": True}]), p)
check(out["derived"]["actuator"] and out["derived"]["form"]["forced_by"].startswith("it writes a device"), f"an actuator: {out['derived']}")
check(out["spec"]["inputs"][0]["watchdog"] == 200000000, f"a watchdog in ns: {out['spec']}")
code, out = checked(spec("params", "Gains", fields=[{"name": "k", "type": "float64", "default": 3}]), p)
check(out["spec"]["fields"] == [{"name": "k", "type": "float64", "default": 3.0}] and out["spec"]["namespace"] == "proj",
      f"a params spec as fw reads it: {out['spec']}")
r = run("spec", "check", cwd=p, stdin=spec("algorithm", "Q", inputs=[{"name": "a"}]))
check(r.returncode == 0 and "it writes algorithms/Q/Q.cpp" in r.stdout, f"fw spec check without --json: {r.stdout}{r.stderr}")
r = run("spec", "check", cwd=p, stdin=spec("algorithm", "Q", bad=1))
check(r.returncode == 1 and "/bad: unknown key 'bad'" in r.stderr, f"a problem without --json: {r.stderr}")

# ---- The flags and the spec: the same files ----
pairs = [
    (["Filt", "--kind", "algorithm", "--input", "a=fw/float64", "--output", "o=sensor_msgs/msg/Imu"],
     spec("algorithm", "Filt", inputs=[{"name": "a", "type": T("fw/float64")}], outputs=[{"name": "o", "type": T("sensor_msgs/msg/Imu")}])),
    (["Two", "--kind", "algorithm", "--input", "a=fw/float64", "--input", "b=fw/int32"],
     spec("algorithm", "Two", inputs=[{"name": "a", "type": T("fw/float64")}, {"name": "b", "type": T("fw/int32")}])),
    (["Cls", "--kind", "algorithm", "--class", "--input", "a=fw/float64:trigger", "--input", "s1=fw/float64:sync", "--input", "s2=fw/float64:sync",
      "--input", "p=fw/int32:latest", "--resource", "m=fw/float64:read", "--output", "o=fw/float64", "--period", "20ms"],
     spec("algorithm", "Cls", form="class", inputs=[{"name": "a", "type": T("fw/float64"), "role": "trigger"},
                                                   {"name": "s1", "type": T("fw/float64"), "role": "sync"},
                                                   {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                                                   {"name": "p", "type": T("fw/int32"), "role": "latest"}],
          resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}], outputs=[{"name": "o", "type": T("fw/float64")}],
          period={"period": 20000000})),
    (["Tick", "--kind", "algorithm", "--input", "p=fw/int32:latest", "--resource", "m=fw/float64:write", "--period", "2s"],
     spec("algorithm", "Tick", inputs=[{"name": "p", "type": T("fw/int32"), "role": "latest"}],
          resources=[{"name": "m", "type": T("fw/float64"), "access": "write"}], period={"period": 2000000000})),
    (["Motors", "--kind", "algorithm", "--input", "cmd=fw/float64", "--input", "hw=fw/int32:latest", "--output", "out=fw/float64:device",
      "--output", "log=fw/string", "--emergency", "estop=fw/bool", "--watchdog", "cmd=50ms"],
     spec("algorithm", "Motors", inputs=[{"name": "cmd", "type": T("fw/float64"), "watchdog": 50000000},
                                        {"name": "hw", "type": T("fw/int32"), "role": "latest"},
                                        {"name": "estop", "type": T("fw/bool")}],
          outputs=[{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
          handlers=[{"kind": "emergency", "method": "on_estop", "triggers": ["estop"]}])),
    (["Bus", "--kind", "device", "--input", "params=fw/int32:latest", "--input", "cmd=fw/float64", "--output", "s=sensor_msgs/msg/JointState",
      "--period", "10ms"],
     spec("device", "Bus", inputs=[{"name": "params", "type": T("fw/int32"), "role": "latest"}, {"name": "cmd", "type": T("fw/float64")}],
          outputs=[{"name": "s", "type": T("sensor_msgs/msg/JointState")}], period={"period": 10000000})),
    (["Gen", "--kind", "driver", "--input", "params=proj::GenParams", "--output", "o=nav_msgs/msg/Odometry", "--period", "50ms"],
     spec("driver", "Gen", params=T("proj::GenParams"), outputs=[{"name": "o", "type": T("nav_msgs/msg/Odometry")}], hints={"loop_period": 50000000})),
    (["Leaf", "--kind", "bt_action", "--input", "a=fw/float64", "--inout", "i=fw/int32", "--output", "o=fw/float64", "--resource", "m=fw/float64:read"],
     spec("bt_action", "Leaf", inputs=[{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
          outputs=[{"name": "o", "type": T("fw/float64")}], resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}])),
    (["LeafC", "--kind", "bt_action", "--class", "--input", "a=fw/float64"],
     spec("bt_action", "LeafC", form="class", inputs=[{"name": "a", "type": T("fw/float64"), "role": "latest"}])),
    (["Go", "--kind", "bt_stateful", "--input", "a=fw/float64", "--output", "o=geometry_msgs/msg/Twist"],
     spec("bt_stateful", "Go", inputs=[{"name": "a", "type": T("fw/float64")}], outputs=[{"name": "o", "type": T("geometry_msgs/msg/Twist")}])),
    (["Ok", "--kind", "bt_condition", "--input", "a=fw/float64", "--resource", "m=fw/float64:read"],
     spec("bt_condition", "Ok", inputs=[{"name": "a", "type": T("fw/float64")}], resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}])),
    (["Gains", "--kind", "params", "--field", "k:double=3", "--field", "n:int=-4", "--field", "on:bool=true", "--field", "s:string=a \"b\"", "--field", "req:double"],
     spec("params", "Gains", fields=[{"name": "k", "type": "float64", "default": 3}, {"name": "n", "type": "int32", "default": -4},
                                     {"name": "on", "type": "bool", "default": True}, {"name": "s", "type": "string", "default": "a \"b\""},
                                     {"name": "req", "type": "float64"}])),
    (["Pose2", "--kind", "type", "--field", "x:double=0.5", "--field", "id:int"],
     spec("type", "Pose2", fields=[{"name": "x", "type": "float64", "init": 0.5}, {"name": "id", "type": "int32"}])),
    (["Wheels", "--kind", "type", "--to", "sensor_msgs/msg/JointState", "--field", "left:double"],
     spec("type", "Wheels", wire=T("sensor_msgs/msg/JointState"), adapter=True, fields=[{"name": "left", "type": "float64"}])),
    (["Geom", "--kind", "hardware", "--field", "r:double:m", "--field", "n:int:1", "--field", "ok:bool"],
     spec("hardware", "Geom", fields=[{"name": "r", "type": "float64", "unit": "m"}, {"name": "n", "type": "int32", "unit": "1"},
                                      {"name": "ok", "type": "bool"}])),
]
for flags, text in pairs:
    a, b = project("by_flags"), project("by_spec")
    ra = run("scaffold", *flags, cwd=a)
    rb = run("scaffold", "--spec", "-", cwd=b, stdin=text)
    check(ra.returncode == 0 and rb.returncode == 0, f"{flags[0]}: both written: {ra.stderr}{rb.stderr}")
    check(ra.stdout.replace(str(a), "P") == rb.stdout.replace(str(b), "P"), f"{flags[0]}: the same output: {ra.stdout!r} {rb.stdout!r}")
    fa, fb = files(a), files(b)
    check(fa == fb, f"{flags[0]}: the same files: {sorted(k for k in set(fa) | set(fb) if fa.get(k) != fb.get(k))}")
    # Once written, the same spec is refused at its name
    code, out = checked(text, b)
    check(code == 1 and out["problems"][0]["path"] == "/name", f"{flags[0]}: written, the name is taken: {out['problems']}")

# A spec from a file, and a duration in C++ as written (only the build checks it)
q = project("from_file")
f = q / "x.json"
f.write_text(spec("algorithm", "Lit", inputs=[{"name": "p", "type": T("fw/int32"), "role": "latest"}], period={"period": {"cpp": "kPeriod"}}))
r = run("scaffold", "--spec", str(f), cwd=q)
check(r.returncode == 0 and "PERIOD(kPeriod)" in (q / "algorithms/Lit/Lit.cpp").read_text(), f"{{cpp}} is written as given: {r.stderr}")
r = run("scaffold", "--spec", str(q / "missing.json"), cwd=q)
check(r.returncode == 1 and "cannot read" in r.stderr, f"a spec file that is not there: {r.stderr}")
r = run("scaffold", "--spec", "-", "--kind", "algorithm", cwd=q, stdin="{}")
check(r.returncode == 2, "--spec with other flags is a usage error")
r = run("scaffold", "--spec", "-", cwd=q, stdin=spec("algorithm", "Bad", inputz=1))
check(r.returncode == 1 and "fw scaffold: /inputz: unknown key 'inputz'" in r.stderr, f"fw scaffold --spec says the problem: {r.stderr}")

print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
