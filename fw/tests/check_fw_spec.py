#!/usr/bin/env python3
"""fw spec and fw scaffold --spec (fw_spec).
  check_fw_spec.py <fw> <scratch dir>
- fw spec schema: the JSON Schema has every object, and a key's kinds and whether it is written;
- a spec is read strictly: a key not in the schema or of another kind is an error at its path;
  besides the cases by hand, every key of the schema is tried: each object's unknown key, each key's value of
  another JSON type, each required key left out, each spec key on every kind it does not apply to;
- fw spec check writes nothing, and gives the spec as fw reads it and what fw derives;
- the rules are the flags' own, said for the spec at the path they are about;
- the same block or struct from the flags and from the spec is the same file, and the same CMakeLists.txt and
  package.xml (one generator).
"""

import json
import shutil
import subprocess
import sys
from pathlib import Path

from checks import check, finish

FW = sys.argv[1]
SCRATCH = Path(sys.argv[2])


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
CALL = {"name": "c", "srv": T("std_srvs/srv/Trigger")}
WQ = {"depth": 8, "policy": "drop_newest"}

# ---- fw spec schema ----
r = run("spec", "schema", "--json")
check(r.returncode == 0, "fw spec schema --json runs")
schema = json.loads(r.stdout)
check(schema["$schema"].endswith("2020-12/schema") and schema["x-fw-version"] == "1.4", "a JSON Schema of fw_spec 1.4")
for o in (
    "spec",
    "type",
    "cpp",
    "input",
    "output",
    "resource",
    "call",
    "serve",
    "handler",
    "use",
    "period",
    "options",
    "queue",
    "hints",
    "field",
    "group",
    "view",
    "constant",
    "duration",
    "value",
    "field_type",
):
    check(o in schema["$defs"], f"the schema has {o}")
for o, d in schema["$defs"].items():
    for k, p in d.get("properties", {}).items():
        check("description" in p and "x-fw-clause" in p, f"{o}.{k} has its notes")
        for v, note in p.get("x-fw-values", {}).items():
            if "enum" in p and ("x-fw-kinds" in note or "x-fw-when" in note):
                check(v not in p["description"], f"{o}.{k}: its text names {v}, which not every block can have: {p}")
        if o == "spec":
            check(set(p["x-fw-kinds"]) <= set(schema["x-fw-kinds"]), f"spec.{k}'s kinds are kinds")
check(schema["$defs"]["spec"]["required"] == ["fw_spec", "kind", "name"], "a spec must have fw_spec, kind and name")
check(
    all(
        k in schema["$defs"][o]["properties"]
        for o, ks in {
            "spec": ("view", "cow", "tile", "store", "values"),
            "input": ("coalesce", "queue", "watchdog", "optional"),
            "type": ("cpp",),
            "handler": ("catchup", "timeout", "max_wait", "call"),
            "use": ("optional",),
            "options": ("threads",),
        }.items()
        for k in ks
    ),
    "the schema has every option of a port, a handler, a type and an enum",
)
check(
    {"$ref": "#/$defs/type"} in schema["$defs"]["field_type"]["oneOf"]
    and "array" in json.dumps(schema["$defs"]["field_value"])
    and schema["$defs"]["field"]["properties"]["init"]["$ref"] == "#/$defs/field_value",
    "a field's type as {id, cpp}, its value as a JSON array",
)
text = run("spec", "schema").stdout
for kind in schema["x-fw-kinds"]:
    check(f"  {kind}" in text, f"fw spec schema lists {kind}")

# ---- Reading strictly: the first problem, at its path ----
p = project("strict")
before = files(p)
cases = [
    ("{", "", "not JSON"),
    # Strict JSON only (RFC 8259): what yaml-cpp, which read specs before fw 0.4, let through
    ('{"fw_spec": "1.0", "kind": "algorithm", "name": "X",}', "", "not JSON"),
    ("{'fw_spec': '1.0', 'kind': 'algorithm', 'name': 'X'}", "", "not JSON"),
    ('{"fw_spec": "1.0", "kind": "algorithm", "name": "X"} // a note', "", "not JSON"),
    ("[]", "", "a JSON object"),
    (json.dumps({"kind": "algorithm", "name": "X"}), "/fw_spec", "'fw_spec' is missing"),
    (json.dumps({"fw_spec": "2.0", "kind": "algorithm", "name": "X"}), "/fw_spec", "reads fw_spec 1"),
    (json.dumps({"fw_spec": 1.0, "kind": "algorithm", "name": "X"}), "/fw_spec", "expected a string"),
    (json.dumps({"fw_spec": "1.0", "name": "X"}), "/kind", "'kind' is missing"),
    (spec("widget", "X"), "/kind", "unknown kind 'widget'"),
    # File validators
    (spec("file_validator", "X", function=3), "/function", "expected a string"),
    (spec("file_validator", "X", fields=[]), "/fields", "'fields' does not apply to a file_validator"),
    (spec("algorithm", "X", inputz=[]), "/inputz", "unknown key 'inputz'"),
    (spec("driver", "X", form="class"), "/form", "'form' does not apply to a driver"),
    (spec("algorithm", "X", inputs=[{"name": "a", "coalesce": 1}]), "/inputs/0/coalesce", "expected true or false"),
    # Filesystem plugins
    (spec("fs_plugin", "X", prefix=3), "/prefix", "expected a string"),
    (spec("fs_plugin", "X", one_instance="yes"), "/one_instance", "expected true or false"),
    (
        spec("fs_plugin", "X", outputs=[{"name": "o", "guaranteed": 1}]),
        "/outputs/0/guaranteed",
        "expected true or false",
    ),
    (spec("fs_plugin", "X", form="class"), "/form", "'form' does not apply to a fs_plugin"),
    # A type's spelling: written as it is where a key takes one
    (
        spec("algorithm", "X", inputs=[{"name": "a", "type": {"cpp": ""}}]),
        "/inputs/0/type/cpp",
        "a type's C++ is one line",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "type": {"cpp": "int; int"}}]),
        "/inputs/0/type/cpp",
        "a type's C++ is one line",
    ),
    # ... and one not chosen yet: what there is to choose
    (
        spec("algorithm", "X", inputs=[{"name": "a", "type": {"id": ""}}]),
        "/inputs/0/type/id",
        "choose the type it reads",
    ),
    (spec("driver", "X", params={"id": ""}), "/params/id", "choose its parameters' structure"),
    (spec("ros_service_out", "X", srv={"id": ""}), "/srv/id", "choose the service type"),
    (spec("type", "X", wire={"id": ""}), "/wire/id", "choose the .msg it crosses boxes as"),
    (spec("type", "X", view={"msg": {"id": ""}, "fn": "f"}), "/view/msg/id", "choose the .msg a tap records"),
    (spec("type", "X", fields=[{"name": "a", "type": {"id": ""}}]), "/fields/0/type/id", "choose the member's type"),
    (
        spec("ros_service_out", "X", srv={"id": "std_srvs/srv/Trigger", "cpp": "Trigger"}),
        "/srv/cpp",
        "fw writes a ROS service's .srv's C++ itself",
    ),
    (
        spec("type", "T", wire={"id": "sensor_msgs/msg/JointState", "cpp": "J"}, adapter=True),
        "/wire/cpp",
        "fw writes a wire .msg's C++ itself",
    ),
    (spec("algorithm", "X", inputs=[{"name": "a", "type": {}}]), "/inputs/0/type", "given by its ID"),
    (spec("algorithm", "X", inputs=[{"type": T("fw/float64")}]), "/inputs/0", "'name' is missing"),
    (spec("algorithm", "X", inputs=[{"name": 3}]), "/inputs/0/name", "expected a string"),
    (spec("algorithm", "X", inputs=[{"name": "9a"}]), "/inputs/0/name", "cannot be a port's name"),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "role": "bogus"}]),
        "/inputs/0/role",
        "trigger, latest, sync or inout",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], outputs=[{"name": "a"}]),
        "/outputs/0/name",
        "port 'a' is given twice",
    ),
    (spec("algorithm", "X", inputs={"name": "a"}), "/inputs", "expected a list"),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 0, "policy": "drop_oldest"}}]),
        "/inputs/0/queue/depth",
        "one or more",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 2, "policy": "drop_all"}}]),
        "/inputs/0/queue/policy",
        "drop_oldest or drop_newest",
    ),
    (spec("algorithm", "X", inputs=[{"name": "a", "queue": {"depth": 2}}]), "/inputs/0/queue", "'policy' is missing"),
    (spec("algorithm", "X", inputs=[{"name": "a", "max_wait": "forever"}]), "/inputs/0/max_wait", "a duration in ns"),
    (spec("algorithm", "X", inputs=[{"name": "a", "init": [1]}]), "/inputs/0/init", "expected a value"),
    (spec("algorithm", "X", outputs=[{"name": "o", "stream": 0}]), "/outputs/0/stream", "one or more"),
    (spec("algorithm", "X", period={"period": 0}), "/period/period", "a duration in ns above 0"),
    (spec("algorithm", "X", period={"period": "1s"}), "/period/period", "a duration in ns above 0"),
    (
        spec("algorithm", "X", inputs=[{"name": "e"}], handlers=[{"kind": "emergency", "triggers": ["f"]}]),
        "/handlers/0/triggers/0",
        "'f' is not an input",
    ),
    # A handler as given
    (spec("algorithm", "X", handlers=[{"kind": "bogus"}]), "/handlers/0/kind", "unknown handler kind 'bogus'"),
    (
        spec("algorithm", "X", handlers=[{"kind": "data", "triggers": ["a"], "method": "9x"}]),
        "/handlers/0/method",
        "cannot be a method's name",
    ),
    (spec("algorithm", "X", handlers=[{"kind": "data"}]), "/handlers/0", "a data handler names its trigger input"),
    (spec("algorithm", "X", handlers=[{"kind": "period"}]), "/handlers/0", "a period handler gives its period"),
    (
        spec("algorithm", "X", handlers=[{"kind": "data", "triggers": ["a"], "catchup": True}]),
        "/handlers/0/catchup",
        "only a period handler has catchup",
    ),
    (
        spec("algorithm", "X", handlers=[{"kind": "period", "period": 1000, "timeout": 1000}]),
        "/handlers/0/timeout",
        "only a sync_timeout handler has a timeout",
    ),
    (spec("algorithm", "X", handlers=[{"kind": "sync_timeout"}]), "/handlers/0", "gives its timeout"),
    (
        spec("algorithm", "X", handlers=[{"kind": "period", "period": 1000, "max_wait": 1000}]),
        "/handlers/0/max_wait",
        "MAX_WAIT is a data, sync, reply or serve handler's",
    ),
    # Calls, serves and options
    (spec("algorithm", "X", calls=[{"name": "c"}]), "/calls/0", "'srv' is missing"),
    (
        spec("algorithm", "X", calls=[{"name": "c", "srv": T("std_srvs/srv/Trigger"), "max_inflight": 0}]),
        "/calls/0/max_inflight",
        "one call or more",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "c"}], calls=[{"name": "c", "srv": T("std_srvs/srv/Trigger")}]),
        "/calls/0/name",
        "port 'c' is given twice",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "data", "triggers": ["a"], "call": "c"}]),
        "/handlers/0/call",
        "only a reply handler has a call port",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "serve"}]),
        "/handlers/0",
        "a serve handler names its serve port",
    ),
    (spec("algorithm", "X", options={"threads": 0}), "/options/threads", "one thread or more"),
    # The ROS boundary and mcap drivers
    (
        spec("ros_service_in", "X", srv=T("std_srvs/srv/Trigger"), on_error="9x"),
        "/on_error",
        "cannot be a function's name",
    ),
    (
        spec("ros_service_out", "X", srv=T("std_srvs/srv/Trigger"), on_error="f"),
        "/on_error",
        "'on_error' does not apply to a ros_service_out",
    ),
    (spec("ros_input", "X", inputs=[{"name": "a"}]), "/inputs", "'inputs' does not apply to a ros_input"),
    (spec("mcap_driver", "X", handlers=[]), "/handlers", "'handlers' does not apply to a mcap_driver"),
    (
        spec("algorithm", "X", handlers=[{"kind": "eos", "uses": [{"port": "p", "optional": 1}]}]),
        "/handlers/0/uses/0/optional",
        "expected true or false",
    ),
    (
        spec("bt_action", "X", inputs=[{"name": "i", "role": "inout", "optional": True}]),
        "/inputs/0/optional",
        "an inout port is fw::InOut",
    ),
    # Fields: FieldTypes and their values (fw_spec 1.2)
    (spec("type", "T", fields=[{"name": "x", "type": "double"}]), "/fields/0/type", "'double' is not a FieldType"),
    (spec("type", "T", fields=[{"name": "x", "type": "int[]"}]), "/fields/0/type", "'int[]' is not a FieldType"),
    (spec("type", "T", fields=[{"name": "x", "type": "float64[0]"}]), "/fields/0/type", "its sizes are [] or [N]"),
    (spec("type", "T", fields=[{"name": "x", "type": "float64[3"}]), "/fields/0/type", "its sizes are [] or [N]"),
    (
        spec("type", "T", fields=[{"name": "x", "type": {"id": "float64[x]", "cpp": "double"}}]),
        "/fields/0/type/id",
        "its sizes are [] or [N]",
    ),
    (spec("type", "T", fields=[{"name": "x", "type": "a/b::c"}]), "/fields/0/type", "is not a FieldType"),
    (
        spec("params", "P", fields=[{"name": "x", "type": "proj/Thing"}]),
        "/fields/0/type",
        "a FW_PARAMS field is a number, bool, string, a list of them",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": {"cpp": "long"}}]),
        "/fields/0/type",
        "is read from YAML by its type",
    ),
    (
        spec("hardware", "H", fields=[{"name": "x", "type": "float64[3][]", "unit": "m"}]),
        "/fields/0/type",
        "a number, bool, string or a list of numbers",
    ),
    (
        spec("hardware", "H", fields=[{"name": "x", "type": "bool[]"}]),
        "/fields/0/type",
        "a number, bool, string or a list of numbers",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "int32", "default": [1]}]),
        "/fields/0/default",
        "a int32 is one value, not a list",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64[]", "default": 1}]),
        "/fields/0/default",
        "a list's value is a JSON array",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64[2]", "default": [1, 2, 3]}]),
        "/fields/0/default",
        "3 values for 2 of them",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64[][2]", "default": [[1, "a"]]}]),
        "/fields/0/default/0/1",
        "a float64's value is a number",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "int8", "default": 300}]),
        "/fields/0/default",
        "a int8 is a whole number from -128 to 127",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "uint8", "default": -1}]),
        "/fields/0/default",
        "a uint8 is a whole number from 0 to 255",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "int64", "default": 1.5}]),
        "/fields/0/default",
        "a int64 is a whole number",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "uint64", "default": 18446744073709551616}]),
        "/fields/0/default",
        "a uint64 is a whole number from 0 to 18446744073709551615",
    ),
    (
        spec("type", "T", fields=[{"name": "x", "type": {"cpp": "long"}, "init": 1}]),
        "/fields/0/init",
        "takes its value in C++",
    ),
    (
        spec("type", "T", fields=[{"name": "x", "type": "proj/Other", "init": 1}]),
        "/fields/0/init",
        "a value of proj/Other is written in C++",
    ),
    (
        spec("type", "T", fields=[{"name": "x", "type": "float64", "init": {"cpp": ""}}]),
        "/fields/0/init/cpp",
        "C++ as written is not empty",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "default": "0.5"}]),
        "/fields/0/default",
        "a float64's value is a number",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "int32", "default": 1.5}]),
        "/fields/0/default",
        "a whole number",
    ),
    # A parameter's options and groups
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "min": 0}]),
        "/fields/0",
        "RANGE takes both min and max",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "min": "0", "max": 1}]),
        "/fields/0/min",
        "expected a number",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "min": 2, "max": 1}]),
        "/fields/0/min",
        "min (2) is above max (1)",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "string", "min": 0, "max": 1}]),
        "/fields/0/min",
        "RANGE applies to numbers",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "proj::Inner", "min": 0, "max": 1}]),
        "/fields/0/min",
        "RANGE applies to numbers",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "default": 2, "min": 0, "max": 1}]),
        "/fields/0/default",
        "2 is outside RANGE(0, 1)",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "int32[]", "default": [0, 5], "min": 0, "max": 1}]),
        "/fields/0/default/1",
        "5 is outside RANGE(0, 1)",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "desc": "two\nlines"}]),
        "/fields/0/desc",
        "DESC is one line of text",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "key": ""}]),
        "/fields/0/key",
        "a YAML key is not empty",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64"}, {"name": "y", "type": "float64", "key": "x"}]),
        "/fields/1/key",
        "the YAML key 'x' is given twice (field x's)",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "key": "y"}, {"name": "y", "type": "float64"}]),
        "/fields/1/name",
        "the YAML key 'y' is given twice (field x's)",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "group": ""}]),
        "/fields/0/group",
        "a group has a name",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "group": "g"}], groups=[{"name": "h"}]),
        "/groups/0",
        "group 'h' has no field",
    ),
    (
        spec(
            "params",
            "P",
            fields=[{"name": "x", "type": "float64", "group": "g"}],
            groups=[{"name": "g"}, {"name": "g"}],
        ),
        "/groups/1/name",
        "group 'g' is given twice",
    ),
    (
        spec(
            "params",
            "P",
            fields=[{"name": "x", "type": "float64", "group": "g"}],
            groups=[{"name": "g", "persist": "always"}],
        ),
        "/groups/0/persist",
        "PERSIST is ask or never",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "float64", "group": "g"}], groups=[{"persist": "ask"}]),
        "/groups/0",
        "'name' is missing",
    ),
    (
        spec("params", "P", fields=[{"name": "x", "type": "proj::Inner", "default": 1}]),
        "/fields/0/default",
        "a value of proj::Inner is written in C++",
    ),
    (
        spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "m", "min": 0, "max": 1}]),
        "/fields/0/min",
        "a FW_HARDWARE field has no RANGE",
    ),
    (
        spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "m", "group": "g"}]),
        "/fields/0/group",
        "FW_HARDWARE takes FIELDs only: no GROUP",
    ),
    (spec("hardware", "H", groups=[]), "/groups", "'groups' does not apply to a hardware"),
    (
        spec("type", "T", fields=[{"name": "x", "type": "float64", "desc": "d"}]),
        "/fields/0/desc",
        "desc is a parameter's or a FW_HARDWARE field's",
    ),
    (
        spec("type", "T", fields=[{"name": "x", "type": "float64", "unit": "m"}]),
        "/fields/0/unit",
        "a unit is a parameter's or a FW_HARDWARE field's",
    ),
    (spec("params", "P", fields=[{"name": "x", "type": "float64", "init": 1}]), "/fields/0/init", "init is a type's"),
    (
        spec("type", "T", fields=[{"name": "x", "type": "float64", "default": 1}]),
        "/fields/0/default",
        "its first value is init",
    ),
    (spec("hardware", "H", fields=[{"name": "r", "type": "float64"}]), "/fields/0", "names its unit"),
    (
        spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "furlong"}]),
        "/fields/0/unit",
        "there is no unit 'furlong'",
    ),
    (
        spec("hardware", "H", fields=[{"name": "ok", "type": "bool", "unit": "m"}]),
        "/fields/0/unit",
        "UNIT applies to numbers",
    ),
    (
        spec("hardware", "H", fields=[{"name": "r", "type": "float64", "unit": "m", "default": 1}]),
        "/fields/0/default",
        "no default",
    ),
    (spec("type", "T", adapter=True), "/adapter", "give wire"),
    # A message of the project's own: rosidl's names and types
    (spec("msg", "status"), "/name", "cannot be a message's name"),
    (spec("msg", "M", fields=[{"name": "X", "type": "float64"}]), "/fields/0/name", "cannot be a .msg field's name"),
    (spec("msg", "M", fields=[{"name": "a__b", "type": "float64"}]), "/fields/0/name", "cannot be a .msg field's name"),
    (spec("msg", "M", fields=[{"name": "a_", "type": "float64"}]), "/fields/0/name", "cannot be a .msg field's name"),
    (
        spec("msg", "M", fields=[{"name": "a", "type": "float64"}, {"name": "a", "type": "bool"}]),
        "/fields/1/name",
        "field 'a' is given twice",
    ),
    (spec("msg", "M", fields=[{"name": "a", "type": "double"}]), "/fields/0/type", "is not a .msg field's type"),
    (spec("msg", "M", fields=[{"name": "a", "type": "float64[0]"}]), "/fields/0/type", "is not a .msg field's type"),
    (spec("msg", "M", fields=[{"name": "a", "type": "float64[<=]"}]), "/fields/0/type", "is not a .msg field's type"),
    (spec("msg", "M", fields=[{"name": "a", "type": "string<=0"}]), "/fields/0/type", "is not a .msg field's type"),
    (
        spec("msg", "M", fields=[{"name": "a", "type": "geometry_msgs/msg/Pose"}]),
        "/fields/0/type",
        "is not a .msg field's type",
    ),
    (spec("msg", "M", fields=[{"name": "a", "type": {"id": "float64"}}]), "/fields/0/type", "as .msg writes it"),
    (
        spec("msg", "M", fields=[{"name": "a", "type": "float64", "default": 1}]),
        "/fields/0/default",
        "a .msg field's default value",
    ),
    (
        spec("msg", "M", fields=[{"name": "a", "type": "float64", "desc": "d"}]),
        "/fields/0/desc",
        "a parameter's or a FW_HARDWARE field's",
    ),
    (
        spec("msg", "M", fields=[{"name": "a", "type": "Missing"}]),
        "/fields/0/type",
        "msg/Missing.msg is not in this project",
    ),
    (spec("msg", "M", fields=[{"name": "a", "type": "M[]"}]), "/fields/0/type", "a message does not hold itself"),
    (
        spec("msg", "M", constants=[{"name": "mode", "type": "int32", "value": 0}]),
        "/constants/0/name",
        "cannot be a .msg constant's name",
    ),
    (
        spec(
            "msg",
            "M",
            constants=[{"name": "A", "type": "int32", "value": 0}, {"name": "A", "type": "int32", "value": 1}],
        ),
        "/constants/1/name",
        "given twice",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "float64[]", "value": 0}]),
        "/constants/0/type",
        "a constant's type is bool, byte, char, a number or string",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "int8", "value": 300}]),
        "/constants/0/value",
        "a int8 is a whole number from -128 to 127",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "int32", "value": "1"}]),
        "/constants/0/value",
        "a int32 constant's value is a whole number",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "string", "value": 3}]),
        "/constants/0/value",
        "a string constant's value is a string",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "string", "value": 'a"b'}]),
        "/constants/0/value",
        "a string constant's value is a string",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "bool", "value": 1}]),
        "/constants/0/value",
        "a bool constant is true or false",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "float64", "value": "x"}]),
        "/constants/0/value",
        "a float64 constant's value is a number",
    ),
    (
        spec("msg", "M", constants=[{"name": "A", "type": "int32", "value": {"cpp": "1"}}]),
        "/constants/0/value",
        "a number, true or false, or a string",
    ),
    (spec("msg", "M", constants=[{"name": "A", "type": "int32"}]), "/constants/0", "'value' is missing"),
    (spec("msg", "M", namespace="proj"), "/namespace", "'namespace' does not apply to a msg"),
    # A type's view, cow, tile and store; an enum
    (
        spec(
            "type",
            "T",
            view={"msg": T("geometry_msgs/msg/Point"), "fn": "f"},
            wire=T("sensor_msgs/msg/JointState"),
            adapter=True,
        ),
        "/view",
        "VIEW and a wire are both FW_REGISTER_TYPE's third argument",
    ),
    (spec("type", "T", view={"msg": T("proj/Thing"), "fn": "f"}), "/view/msg/id", "proj/Thing is not a .msg type"),
    (
        spec("type", "T", view={"msg": T("geometry_msgs/msg/Point"), "fn": "9x"}),
        "/view/fn",
        "cannot be a function's name",
    ),
    (
        spec("type", "T", view={"msg": T("geometry_msgs/msg/Point"), "fn": "other::f"}),
        "/view/fn",
        "in the type's namespace, proj",
    ),
    (spec("type", "T", view={"msg": T("geometry_msgs/msg/Point")}), "/view", "'fn' is missing"),
    (
        spec("type", "T", view={"msg": {"id": "geometry_msgs/msg/Point", "cpp": "P"}, "fn": "f"}),
        "/view/msg/cpp",
        "fw writes a view's .msg's C++ itself",
    ),
    (spec("type", "T", cow=True), "/cow", "give its fields"),
    (
        spec("type", "T", cow=True, fields=[{"name": "s", "type": "string"}]),
        "/fields/0/type",
        "copied whole on every versioned write",
    ),
    (
        spec("type", "T", cow=True, fields=[{"name": "v", "type": "float64[3][]"}]),
        "/fields/0/type",
        "copied whole on every versioned write",
    ),
    (spec("type", "T", tile="bogus"), "/tile", "checked (FW_TILE_TYPE) or unchecked (FW_TILE_UNCHECKED)"),
    (spec("type", "T", tile="checked"), "/tile", "give its fields"),
    (spec("type", "T", store="yes"), "/store", "expected true or false"),
    (spec("params", "P", cow=True), "/cow", "'cow' does not apply to a params"),
    (spec("enum", "E"), "/values", "an enum has its values"),
    (spec("enum", "E", values=[]), "/values", "1 to 24 names"),
    (spec("enum", "E", values=["9a"]), "/values/0", "cannot be a value's name"),
    (spec("enum", "E", values=["A", "A"]), "/values/1", "'A' is given twice"),
    (spec("enum", "E", values=[f"V{i}" for i in range(25)]), "/values", "1 to 24 names"),
    (spec("enum", "E", values=["A"], fields=[]), "/fields", "'fields' does not apply to a enum"),
    (spec("enum", "E", values=["A"], id="x/E"), "/id", "has the ID proj/E"),
    (spec("type", "T", wire=T("bad")), "/wire/id", "is not a .msg type"),
]
for text, path, why in cases:
    got_path, got = problem(text, p)
    check(got_path == path and got is not None and why in got, f"{why}: at {path}, got {got_path}: {got}")

# ---- Strictly, on every key of the schema ----
# Drawn from fw spec schema --json, so a key the schema gains is tried too: each object's unknown key, each key's
# value of another JSON type, each required key left out, and each spec key on every kind it does not apply to.
D = schema["$defs"]
# What each object must have, to be read up to the key tried
NEEDS = {
    "spec": {},
    "type": {"id": "fw/float64"},
    "cpp": {"cpp": "1"},
    "input": {"name": "a"},
    "output": {"name": "o"},
    "resource": {"name": "m"},
    "call": {"name": "c", "srv": T("std_srvs/srv/Trigger")},
    "serve": {"name": "s", "srv": T("std_srvs/srv/Trigger")},
    "handler": {"kind": "eos"},
    "use": {"port": "a"},
    "period": {"period": 1000000},
    "options": {},
    "queue": {"depth": 1, "policy": "drop_oldest"},
    "hints": {},
    "field": {"name": "x", "type": "float64"},
    "group": {"name": "g"},
    "view": {"msg": T("geometry_msgs/msg/Point"), "fn": "f"},
    "constant": {"name": "A", "type": "int32", "value": 1},
}
check(
    set(NEEDS) == {o for o, d in D.items() if "properties" in d},
    f"every object of the schema is tried: {sorted(o for o, d in D.items() if 'properties' in d)}",
)
# What a key needs besides, to be read: the handler it belongs to, RANGE's other bound; a type's field for init
BESIDES = {
    ("handler", "period"): {"kind": "period"},
    ("handler", "catchup"): {"kind": "period", "period": 1000000},
    ("handler", "timeout"): {"kind": "sync_timeout"},
    ("handler", "sync_exact"): {"kind": "sync"},
    ("handler", "sync_slop"): {"kind": "sync"},
    ("handler", "max_wait"): {"kind": "data", "triggers": ["a"]},
    ("handler", "call"): {"kind": "reply"},
    ("handler", "serve"): {"kind": "serve"},
    ("field", "min"): {"max": 1},
    ("field", "max"): {"min": 0},
}


def place(obj, o, kind=None):
    """A spec with o where the object goes, in a kind it applies to; and o's path"""

    def a(k, **rest):
        return json.dumps({"fw_spec": "1.0", "kind": k, "name": "X", **rest})

    return {
        "spec": lambda: (json.dumps({"fw_spec": "1.0", "kind": kind or "algorithm", "name": "X", **o}), ""),
        "type": lambda: (a("algorithm", inputs=[{"name": "a", "type": o}]), "/inputs/0/type"),
        "cpp": lambda: (a("algorithm", inputs=[{"name": "a", "role": "latest", "init": o}]), "/inputs/0/init"),
        "input": lambda: (a("algorithm", inputs=[o]), "/inputs/0"),
        "output": lambda: (a("algorithm", outputs=[o]), "/outputs/0"),
        "resource": lambda: (a("algorithm", resources=[o]), "/resources/0"),
        "call": lambda: (a("algorithm", calls=[o]), "/calls/0"),
        "serve": lambda: (a("algorithm", serves=[o]), "/serves/0"),
        "handler": lambda: (a("algorithm", form="class", handlers=[o]), "/handlers/0"),
        "use": lambda: (a("algorithm", form="class", handlers=[{"kind": "eos", "uses": [o]}]), "/handlers/0/uses/0"),
        "period": lambda: (a("algorithm", period=o), "/period"),
        "options": lambda: (a("algorithm", options=o), "/options"),
        "queue": lambda: (a("algorithm", inputs=[{"name": "a", "queue": o}]), "/inputs/0/queue"),
        "hints": lambda: (a("driver", hints=o), "/hints"),
        "field": lambda: (a(kind or "params", fields=[o]), "/fields/0"),
        "group": lambda: (a("params", groups=[o]), "/groups/0"),
        "view": lambda: (a("type", view=o), "/view"),
        "constant": lambda: (a("msg", constants=[o]), "/constants/0"),
    }[obj]()


def wrong(prop):
    """A value of another JSON type than the key takes, and what fw says (None: the key's own words, at its path)"""
    ref = prop.get("$ref", "").rsplit("/", 1)[-1]
    kind = prop.get("type")
    if "enum" in prop:
        return "zz", None
    if kind in ("string", "boolean", "integer", "number"):
        return (
            {"string": 3, "boolean": 1, "integer": "x", "number": "x"}[kind],
            {
                "string": "expected a string",
                "boolean": "expected true or false",
                "integer": "expected a whole number",
                "number": "expected a number",
            }[kind],
        )
    if kind == "array":
        return {}, "expected a list"
    if "properties" in D.get(ref, {}):
        return [], "expected an object"
    if ref == "duration":
        return "x", "a duration in ns"
    if ref in ("value", "field_type"):
        return [], None
    if ref == "field_value":
        return {"zz": 1}, "unknown key 'zz'"
    return None, None  # any: derived, which is ignored when read


strict = 0
for obj, d in D.items():
    if "properties" not in d:
        continue
    # A key it does not have
    text, at = place(obj, {**NEEDS[obj], "zz": 1})
    got_path, got = problem(text, p)
    check(got_path == at + "/zz" and got == "unknown key 'zz'", f"{obj}: an unknown key at {at}/zz: {got_path}: {got}")
    strict += 1
    # Each required key left out
    for k in d.get("required", []) if obj != "spec" else []:
        text, at = place(obj, {x: v for x, v in NEEDS[obj].items() if x != k})
        got_path, got = problem(text, p)
        check(got_path == at and got == f"'{k}' is missing", f"{obj}.{k} left out: at {at}, got {got_path}: {got}")
        strict += 1
    # Each key with a value of another type, in a kind it applies to
    for k, prop in d["properties"].items():
        bad, why = wrong(prop)
        if bad is None:
            continue
        kinds = prop.get("x-fw-kinds", ["*"])
        host = "type" if (obj, k) == ("field", "init") else kinds[0] if kinds[0] != "*" else None
        text, at = place(obj, {**NEEDS[obj], **BESIDES.get((obj, k), {}), k: bad}, host)
        got_path, got = problem(text, p)
        where = at + "/" + k
        check(
            got is not None
            and (got_path == where if why != "unknown key 'zz'" else got_path == where + "/zz")
            and (
                why is None
                and "unknown key" not in got
                and "does not apply" not in got
                or why is not None
                and got.startswith(why)
            ),
            f"{obj}.{k} = {json.dumps(bad)}: at {where}, got {got_path}: {got}",
        )
        strict += 1
        if prop.get("type") == "array" and prop.get("items", {}).get("type") == "string":
            text, at = place(obj, {**NEEDS[obj], **BESIDES.get((obj, k), {}), k: [3]}, host)
            got_path, got = problem(text, p)
            check(
                got_path == where + "/0" and got == "expected a string",
                f"{obj}.{k} = [3]: at {where}/0, got {got_path}: {got}",
            )
            strict += 1
# Each spec key on every kind it does not apply to
for k, prop in D["spec"]["properties"].items():
    for kind in schema["x-fw-kinds"]:
        if kind in prop["x-fw-kinds"]:
            continue
        got_path, got = problem(json.dumps({"fw_spec": "1.0", "kind": kind, "name": "X", k: 1}), p)
        check(got_path == "/" + k and got == f"'{k}' does not apply to a {kind}", f"{k} on a {kind}: {got_path}: {got}")
        strict += 1
check(strict > 500, f"{strict} cases tried strictly")
print(f"{strict} cases tried strictly, from the schema")
check(files(p) == before, "fw spec check writes nothing")

# ---- The flags' rules, said for the spec where they are about ----
SYNC4 = [{"name": n, "role": "sync"} for n in "abcd"]
rules = [
    (
        spec("algorithm", "X", inputs=[{"name": "a", "role": "sync"}]),
        "/inputs/0",
        "a sync input is paired with another",
    ),
    (
        spec(
            "algorithm",
            "X",
            form="function",
            inputs=[{"name": "a", "role": "trigger"}, {"name": "b", "role": "trigger"}],
        ),
        "/form",
        "2 things start it",
    ),
    (spec("algorithm", "X", form="class"), "/form", "there is none to start it"),
    (
        spec("algorithm", "X", period={"period": 100000000}, inputs=[{"name": "a"}, {"name": "b"}]),
        "/period/period",
        "give its inputs the role latest",
    ),
    (
        spec("algorithm", "X", form="function", inputs=[{"name": "cmd"}], outputs=[{"name": "o", "device": True}]),
        "/form",
        "is a class",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "p", "role": "latest"}], outputs=[{"name": "o", "device": True}]),
        "/inputs",
        "needs a command",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}, {"name": "p", "role": "latest", "watchdog": 1000}],
            outputs=[{"name": "o", "device": True}],
        ),
        "/inputs/1/watchdog",
        "'p' is latest",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "cmd", "watchdog": 1000}]),
        "/inputs/0/watchdog",
        "give an output device: true",
    ),
    (spec("driver", "X", outputs=[{"name": "o", "device": True}]), "/outputs/0", "an algorithm's output"),
    (
        spec("driver", "X", params=T("fw/int32"), outputs=[{"name": "o"}]),
        "/params",
        "PARAMS(T) needs a structure declared with FW_PARAMS",
    ),
    (spec("device", "X", inputs=[{"name": "a", "role": "sync"}], outputs=[{"name": "s"}]), "/inputs/0", "'a' is sync"),
    (spec("device", "X", inputs=[{"name": "p", "role": "latest"}]), "/outputs", "a device reads (an output)"),
    (spec("bt_action", "X", inputs=[{"name": "a", "role": "trigger"}]), "/inputs/0", "a BT leaf's inputs are latest"),
    (spec("bt_condition", "X", outputs=[{"name": "o"}]), "/outputs", "'outputs' does not apply to a bt_condition"),
    (
        spec("bt_condition", "X", resources=[{"name": "m", "access": "write"}]),
        "/resources/0",
        "a condition writes nothing",
    ),
    (spec("bt_action", "X", inputs=[{"name": "children"}]), "/inputs/0", "reserved word"),
    (spec("algorithm", "X", inputs=[{"name": "i", "role": "inout"}]), "/inputs/0", "inout is a BT leaf's port"),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], file="algorithms/Y/Y.cpp"),
        "/file",
        "fw writes it at algorithms/X/X.cpp",
    ),
    (spec("params", "P", namespace="other"), "/namespace", "the package's namespace, proj"),
    (spec("type", "T", id="proj/U"), "/id", "has the ID proj/T"),
    # Each option where the registration takes it (register.hpp, ports.md)
    (
        spec(
            "algorithm",
            "X",
            inputs=[
                {"name": "a", "role": "trigger"},
                {"name": "p", "role": "latest", "queue": {"depth": 2, "policy": "drop_oldest"}},
            ],
        ),
        "/inputs/1/queue",
        "QUEUE is a trigger or sync input's; 'p' is latest",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}, {"name": "b", "queue": {"depth": 2, "policy": "drop_oldest"}}]),
        "/inputs/1/queue",
        "'b' is given no role",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "role": "trigger", "init": 1}]),
        "/inputs/0/init",
        "INIT applies to latest ports",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a", "role": "trigger"}, {"name": "p", "role": "latest", "max_wait": 1000}],
        ),
        "/inputs/1/max_wait",
        "MAX_WAIT on a port is an algorithm's trigger input's",
    ),
    (
        spec("device", "X", inputs=[{"name": "cmd", "queue": {"depth": 2, "policy": "drop_oldest"}}]),
        "/inputs/0/queue",
        "QUEUE on a device's input is not written",
    ),
    # device.hpp refuses it at load
    (
        spec(
            "device", "X", outputs=[{"name": "s", "type": T("fw/float64")}], period={"period": 1000000, "catchup": True}
        ),
        "/period/catchup",
        "a device's period has no catchup",
    ),
    (
        spec("bt_action", "X", inputs=[{"name": "a", "queue": {"depth": 2, "policy": "drop_oldest"}}]),
        "/inputs/0/queue",
        "'a' is latest",
    ),
    (
        spec("bt_action", "X", inputs=[{"name": "i", "role": "inout", "init": 1}]),
        "/inputs/0",
        "an inout port's options are not written",
    ),
    (
        spec(
            "algorithm", "X", inputs=[{"name": "a"}], resources=[{"name": "m", "access": "write", "nonblocking": True}]
        ),
        "/resources/0/nonblocking",
        "NONBLOCKING applies to read resources",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            resources=[{"name": "f", "type": {"id": "fw/File"}, "access": "read", "nonblocking": True}],
        ),
        "/resources/0/nonblocking",
        "NONBLOCKING does not apply to fw::File",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            resources=[{"name": "m", "type": {"id": "fw/float64"}, "access": "read_write"}],
        ),
        "/resources/0/access",
        "read_write is for fw::File",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            resources=[{"name": "f", "type": {"id": "fw/File"}, "access": "write"}],
        ),
        "/resources/0/access",
        "a fw::File is read or read_write",
    ),
    # Handlers as given (register.hpp, device.hpp): each where the registration takes it
    (
        spec("algorithm", "X", form="function", inputs=[{"name": "a"}], handlers=[{"kind": "eos"}]),
        "/handlers",
        "a function has no handlers",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "b"}], handlers=[{"kind": "data", "triggers": ["a"]}]),
        "/handlers/0/triggers/0",
        "'a' is not an input",
    ),
    (
        spec("device", "X", inputs=[{"name": "cmd"}], handlers=[{"kind": "tick"}]),
        "/handlers/0/kind",
        "a device has no tick handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}],
            outputs=[{"name": "o", "device": True}],
            handlers=[{"kind": "eos"}],
        ),
        "/handlers/0/kind",
        "it has no eos handler",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "reply"}]),
        "/handlers/0",
        "a reply handler names its call port",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "eos"}, {"kind": "eos"}]),
        "/handlers/1",
        "a block has one eos handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "b"}],
            handlers=[{"kind": "data", "triggers": ["a"]}, {"kind": "data", "triggers": ["a"], "method": "x"}],
        ),
        "/handlers/1/triggers/0",
        "'a' has a data handler already",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "p", "role": "latest"}],
            handlers=[{"kind": "data", "triggers": ["p"]}],
        ),
        "/handlers/0/triggers/0",
        "'p' is latest: a data handler's trigger is a trigger input",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}, {"name": "e"}],
            outputs=[{"name": "o", "device": True}],
            handlers=[{"kind": "emergency", "triggers": ["e"]}, {"kind": "data", "triggers": ["e"]}],
        ),
        "/handlers/1/triggers/0",
        "'e' is the emergency's input",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "s1", "role": "sync"}, {"name": "s2", "role": "sync"}],
            handlers=[{"kind": "sync", "triggers": ["s2", "s1"]}],
        ),
        "/handlers/0/triggers",
        "in the order of the inputs",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=SYNC4,
            handlers=[{"kind": "sync", "triggers": ["a", "b"]}, {"kind": "sync", "triggers": ["b", "c", "d"]}],
        ),
        "/handlers/1/triggers/0",
        "'b' is in the group of another sync handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=SYNC4,
            handlers=[{"kind": "sync", "triggers": ["a", "b"]}, {"kind": "sync", "triggers": ["c"]}],
        ),
        "/handlers/1/triggers",
        "'c' is alone in its sync group",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "triggers": ["a", "b", "c"]}]),
        "/inputs/3",
        "'d' is alone in its sync group",
    ),
    (
        spec(
            "algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "triggers": ["a", "b", "c"]}, {"kind": "sync"}]
        ),
        "/handlers/1",
        "'d' is alone in its sync group",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "triggers": [*"abcd"]}, {"kind": "sync"}]),
        "/handlers/1",
        "pair every sync input: this one has none",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync"}, {"kind": "sync", "method": "other"}]),
        "/handlers/1",
        "two sync handlers name no triggers",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "triggers": ["a", "x"]}]),
        "/handlers/0/triggers/1",
        "'x' is not an input",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "triggers": ["a", "a"]}]),
        "/handlers/0/triggers",
        "each of them once",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=SYNC4,
            handlers=[
                {"kind": "sync", "triggers": ["a", "b"]},
                {"kind": "sync", "triggers": ["c", "d"]},
                {"kind": "sync_timeout", "timeout": 1000},
            ],
        ),
        "/handlers/2",
        "names its group: give it the triggers a, b; or c, d",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=SYNC4,
            handlers=[
                {"kind": "sync", "triggers": ["a", "b"]},
                {"kind": "sync_timeout", "triggers": ["b", "c"], "timeout": 1000},
            ],
        ),
        "/handlers/1/triggers",
        "in their order: a, b; or c, d",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=SYNC4,
            handlers=[
                {"kind": "sync", "triggers": ["a", "b"]},
                {"kind": "sync_timeout", "triggers": ["a", "b"], "timeout": 1000},
                {"kind": "sync_timeout", "triggers": ["a", "b"], "timeout": 1, "method": "m"},
            ],
        ),
        "/handlers/2",
        "the group of a, b has a sync_timeout handler already",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync", "sync_exact": True, "sync_slop": 1000}]),
        "/handlers/0/sync_slop",
        "SYNC_EXACT has no slop",
    ),
    (
        spec("algorithm", "X", inputs=SYNC4, handlers=[{"kind": "sync_timeout", "timeout": 1000, "sync_exact": True}]),
        "/handlers/0/sync_exact",
        "how inputs pair is a sync handler's",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "sync_timeout", "timeout": 1000}]),
        "/handlers/0",
        "there is no sync input",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "eos", "triggers": ["a"]}]),
        "/handlers/0/triggers",
        "only a data, sync",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "b"}],
            handlers=[{"kind": "data", "triggers": ["a"], "uses": [{"port": "b"}]}],
        ),
        "/handlers/0/uses/0/port",
        "'b' is trigger: a handler uses latest inputs and resources",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            outputs=[{"name": "o"}],
            handlers=[{"kind": "eos", "uses": [{"port": "o"}]}],
        ),
        "/handlers/0/uses/0/port",
        "'o' is an output: a handler emits it",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "eos", "uses": [{"port": "z"}]}]),
        "/handlers/0/uses/0/port",
        "'z' is not a port",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "p", "role": "latest"}],
            handlers=[{"kind": "eos", "uses": [{"port": "p"}, {"port": "p"}]}],
        ),
        "/handlers/0/uses/1/port",
        "'p' is used twice",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            resources=[{"name": "m", "access": "read"}],
            handlers=[{"kind": "eos", "uses": [{"port": "m", "optional": True}]}],
        ),
        "/handlers/0/uses/0/optional",
        "optional is a latest input's",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}, {"name": "hw", "role": "latest"}],
            outputs=[{"name": "o", "device": True}],
            handlers=[{"kind": "safe_stop", "uses": [{"port": "hw", "optional": False}]}],
        ),
        "/handlers/0/uses/0/optional",
        "SAFE_STOP may come before any command",
    ),
    (
        spec(
            "bt_stateful",
            "X",
            inputs=[{"name": "a"}],
            handlers=[{"kind": "halted", "uses": [{"port": "a", "optional": False}]}],
        ),
        "/handlers/0/uses/0/optional",
        "ON_HALTED is called whether",
    ),
    (
        spec(
            "bt_action",
            "X",
            form="class",
            inputs=[{"name": "i", "role": "inout"}],
            handlers=[{"kind": "configure", "uses": [{"port": "i"}]}],
        ),
        "/handlers/0/uses/0/port",
        "a lifecycle handler cannot use an inout port",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}, {"name": "e"}],
            outputs=[{"name": "o", "device": True}],
            handlers=[{"kind": "emergency", "triggers": ["e"], "emits": ["o"]}],
        ),
        "/handlers/0/emits",
        "an emergency handler returns whether to stop",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "cmd"}],
            outputs=[{"name": "o", "device": True}],
            handlers=[{"kind": "safe_stop", "emits": ["o"]}],
        ),
        "/handlers/0/emits",
        "SAFE_STOP sends the outputs that write a device",
    ),
    (
        spec("device", "X", outputs=[{"name": "s"}], handlers=[{"kind": "read", "emits": ["s"]}]),
        "/handlers/0/emits",
        "a device's read sends every output",
    ),
    (
        spec(
            "device",
            "X",
            inputs=[{"name": "cmd"}],
            outputs=[{"name": "s"}],
            handlers=[{"kind": "data", "triggers": ["cmd"], "emits": ["s"]}],
        ),
        "/handlers/0/emits",
        "a device's data handler writes the hardware",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            outputs=[{"name": "o"}],
            handlers=[{"kind": "activate", "emits": ["o"]}],
        ),
        "/handlers/0/emits",
        "a lifecycle handler sends nothing",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], handlers=[{"kind": "eos", "emits": ["z"]}]),
        "/handlers/0/emits/0",
        "'z' is not an output",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            outputs=[{"name": "o"}],
            handlers=[{"kind": "eos", "emits": ["o", "o"]}],
        ),
        "/handlers/0/emits/1",
        "'o' is emitted twice",
    ),
    (
        spec(
            "device", "X", inputs=[{"name": "cmd"}], handlers=[{"kind": "data", "triggers": ["cmd"], "max_wait": 1000}]
        ),
        "/handlers/0/max_wait",
        "MAX_WAIT is an algorithm's",
    ),
    (
        spec(
            "algorithm",
            "X",
            form="class",
            inputs=[{"name": "a", "role": "trigger", "max_wait": 1000}],
            handlers=[{"kind": "data", "triggers": ["a"], "max_wait": 2000}],
        ),
        "/handlers/0/max_wait",
        "max_wait is given twice: on the input 'a' and on its handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "b"}],
            handlers=[{"kind": "data", "triggers": ["a"], "method": "on_b"}],
        ),
        "/handlers/0/method",
        "'on_b' is the method of another handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "p", "role": "latest"}],
            handlers=[{"kind": "data", "triggers": ["a"]}],
        ),
        "/inputs/1",
        "'p' is used by no handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            outputs=[{"name": "o"}],
            handlers=[{"kind": "data", "triggers": ["a"]}],
        ),
        "/outputs/0",
        "'o' is sent by no handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            resources=[{"name": "m", "access": "read"}],
            handlers=[{"kind": "data", "triggers": ["a"]}],
        ),
        "/resources/0",
        "'m' is used by no handler",
    ),
    (
        spec(
            "device",
            "X",
            inputs=[{"name": "p", "role": "latest"}, {"name": "cmd"}],
            handlers=[{"kind": "data", "triggers": ["cmd"]}],
        ),
        "/inputs/0",
        "'p' is used by no handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}, {"name": "p", "role": "latest", "optional": True}],
            handlers=[{"kind": "data", "triggers": ["a"], "uses": [{"port": "p"}]}],
        ),
        "/inputs/1/optional",
        "an input's optional is the one handler's of a function or of operator()",
    ),
    (spec("algorithm", "X", inputs=[{"name": "a", "optional": True}]), "/inputs/0/optional", "and 'a' is trigger"),
    # Calls, serves and options as the registration takes them
    (
        spec("algorithm", "X", form="function", inputs=[{"name": "a"}], calls=[CALL]),
        "/calls",
        "a function neither calls nor serves",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], calls=[{"name": "c", "srv": T("proj/Plan")}]),
        "/calls/0/srv/id",
        "proj/Plan is not a .srv type",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], calls=[CALL], handlers=[{"kind": "reply", "call": "z"}]),
        "/handlers/0/call",
        "'z' is not a call port",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            calls=[CALL],
            handlers=[{"kind": "reply", "call": "c"}, {"kind": "reply", "call": "c", "method": "again"}],
        ),
        "/handlers/1/call",
        "'c' has a reply handler already",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            serves=[{"name": "s", "srv": T("std_srvs/srv/Trigger")}],
            handlers=[{"kind": "data", "triggers": ["a"], "uses": [{"port": "s"}]}],
        ),
        "/handlers/0/uses/0/port",
        "'s' is a serve port",
    ),
    (
        spec(
            "algorithm", "X", inputs=[{"name": "a"}], calls=[CALL], handlers=[{"kind": "eos", "uses": [{"port": "c"}]}]
        ),
        "/handlers/0/uses/0/port",
        "cannot use a call port",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a"}],
            calls=[CALL],
            handlers=[{"kind": "data", "triggers": ["a"], "uses": [{"port": "c", "optional": True}]}],
        ),
        "/handlers/0/uses/0/optional",
        "a call port is a permission to call",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], calls=[CALL], handlers=[{"kind": "data", "triggers": ["a"]}]),
        "/calls/0",
        "'c' is used by no handler: add it to the uses of the handler that calls it",
    ),
    (
        spec("algorithm", "X", calls=[CALL]),
        "/calls/0",
        "nothing calls 'c': give the block a trigger input, a period or a serve port",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "a", "role": "trigger"}, {"name": "b", "role": "trigger"}],
            options={"reentrant": True},
        ),
        "/options/reentrant",
        "FW_REENTRANT is a block's with one data handler",
    ),
    (
        spec(
            "algorithm",
            "X",
            inputs=[{"name": "s1", "role": "sync"}, {"name": "s2", "role": "sync"}],
            options={"sync_exact": True, "sync_slop": 1000},
        ),
        "/options/sync_slop",
        "SYNC_EXACT has no slop",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], options={"sync_exact": True}),
        "/options/sync_exact",
        "and it has none",
    ),
    (
        spec("bt_action", "X", inputs=[{"name": "a"}], options={"reentrant": True}),
        "/options/reentrant",
        "a BT leaf's OPTIONS hold only THREADS",
    ),
    (
        spec("device", "X", inputs=[{"name": "cmd"}], options={"threads": 2}),
        "/options",
        "'options' does not apply to a device",
    ),
    # The ROS boundary and mcap drivers (ros_io.hpp, service.hpp)
    (spec("ros_service_in", "X"), "/srv", "a ROS service names its .srv"),
    (spec("ros_service_out", "X", srv=T("proj/Plan")), "/srv/id", "proj/Plan is not a .srv type"),
    (spec("ros_input", "X"), "/outputs", "it has the ports of its topics"),
    (spec("ros_output", "X"), "/inputs", "it has the ports of its topics"),
    (
        spec("ros_output", "X", inputs=[{"name": "a", "type": T("std_msgs/msg/Bool"), "role": "latest"}]),
        "/inputs/0/role",
        "a ROS output publishes every message",
    ),
    (
        spec(
            "ros_output",
            "X",
            inputs=[{"name": "a", "type": T("std_msgs/msg/Bool"), "queue": {"depth": 2, "policy": "drop_oldest"}}],
        ),
        "/inputs/0",
        "a ROS output's port options are not written",
    ),
    (
        spec("tf_output", "X", inputs=[{"name": "a", "type": T("geometry_msgs/msg/Pose")}]),
        "/inputs/0/type",
        "a TF output's ports are",
    ),
    (spec("tf_output", "X", inputs=[{"name": "a", "type": T("fw/Pose")}]), "/inputs/0/type", "a TF output's ports are"),
    (
        spec("ros_input", "X", outputs=[{"name": "o", "type": T("fw/float64")}]),
        "/outputs/0/type",
        "fw/float64 has no .msg form",
    ),
    (
        spec("mcap_driver", "X", outputs=[{"name": "o", "type": T("fw/File")}]),
        "/outputs/0/type",
        "fw/File has no .msg form",
    ),
    (
        spec("ros_input", "X", outputs=[{"name": "o", "type": T("std_msgs/msg/Bool"), "device": True}]),
        "/outputs/0",
        "an algorithm's output",
    ),
    # Filesystem plugins (plugin.hpp, registry.cpp)
    (spec("fs_plugin", "X", outputs=[{"name": "o"}]), "/prefix", "a filesystem plugin has its PREFIX"),
    (spec("fs_plugin", "X", prefix="Maps", outputs=[{"name": "o"}]), "/prefix", 'PREFIX("Maps") is not a folder name'),
    (spec("fs_plugin", "X", prefix="bags", outputs=[{"name": "o"}]), "/prefix", "bags:// is built in"),
    (spec("fs_plugin", "X", prefix="p"), "/outputs", "a filesystem plugin has an output, a write port"),
    (
        spec("fs_plugin", "X", prefix="p", inputs=[{"name": "n", "role": "latest", "queue": WQ}]),
        "/inputs/0/role",
        "a plugin's inputs are its write ports",
    ),
    (spec("fs_plugin", "X", prefix="p", inputs=[{"name": "n"}]), "/inputs/0", "the write port 'n' declares its QUEUE"),
    (
        spec("fs_plugin", "X", prefix="p", params=T("proj::Gains"), inputs=[{"name": "params", "queue": WQ}]),
        "/inputs/0/name",
        "the name of the plugin's PARAMS port",
    ),
    (
        spec("fs_plugin", "X", prefix="p", params=T("fw/int32"), outputs=[{"name": "o"}]),
        "/params/id",
        "PARAMS(T) needs a structure declared with FW_PARAMS",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a", "coalesce": True}]),
        "/inputs/0/coalesce",
        "COALESCE is a filesystem plugin's write port's",
    ),
    (
        spec("algorithm", "X", inputs=[{"name": "a"}], outputs=[{"name": "o", "guaranteed": True}]),
        "/outputs/0/guaranteed",
        "GUARANTEED is a filesystem plugin's output's",
    ),
    (
        spec(
            "fs_plugin",
            "X",
            prefix="p",
            inputs=[{"name": "n", "queue": WQ}],
            handlers=[{"kind": "data", "triggers": ["n"], "emits": ["n"]}],
        ),
        "/handlers/0/emits",
        "a filesystem plugin's handlers have no uses or emits",
    ),
    (
        spec("fs_plugin", "X", prefix="p", outputs=[{"name": "o"}], handlers=[{"kind": "eos"}]),
        "/handlers/0/kind",
        "a plugin's ON_EOS goes with its write ports",
    ),
    (
        spec("fs_plugin", "X", prefix="p", outputs=[{"name": "o"}], handlers=[{"kind": "tick"}]),
        "/handlers/0/kind",
        "a filesystem plugin has no tick handler",
    ),
    (
        spec(
            "fs_plugin",
            "X",
            prefix="p",
            outputs=[{"name": "o"}],
            handlers=[{"kind": "file_changed"}, {"kind": "file_changed", "method": "again"}],
        ),
        "/handlers/1",
        "a block has one file_changed handler",
    ),
    # File validators
    (spec("file_validator", "a b"), "/name", "'a b' cannot be a validator's name"),
    (spec("file_validator", "9lives"), "/function", "give the function's name (function): 9lives_ok is not a C++ name"),
    (spec("file_validator", "x", function="9x"), "/function", "'9x' cannot be a function's name"),
]
for text, path, why in rules:
    got_path, got = problem(text, p)
    check(got_path == path and got is not None and why in got, f"{why}: at {path}, got {got_path}: {got}")
run("scaffold", "X", "--kind", "algorithm", "--input", "a", cwd=p)
got_path, got = problem(spec("algorithm", "X", inputs=[{"name": "a"}]), p)
check(got_path == "/name" and "the project has a block X already" in got, f"an existing block: {got_path}: {got}")

# ---- fw spec check: the spec as fw reads it, and what fw derives ----
code, out = checked(
    spec(
        "algorithm",
        "Two",
        inputs=[
            {"name": "a", "type": T("fw/float64"), "role": "trigger"},
            {"name": "b", "type": T("fw/float64"), "role": "trigger"},
        ],
        outputs=[{"name": "o", "type": T("sensor_msgs/msg/Imu")}],
    ),
    p,
)
check(code == 0 and out["problems"] == [], f"a spec it writes: {out}")
check(
    out["spec"]["form"] == "class" and out["derived"]["form"] == {"value": "class", "forced_by": "2 things start it"},
    f"two triggers make it a class, and say why: {out['derived']}",
)
check(
    out["derived"]["writes"] == ["algorithms/Two/Two.cpp"] and out["derived"]["build"] == ["sensor_msgs"],
    f"the file and the packages: {out['derived']}",
)
check(not (p / "algorithms" / "Two").exists(), "fw spec check writes nothing")
code, out = checked(
    spec(
        "algorithm",
        "One",
        inputs=[{"name": "a", "type": T("fw/float64")}],
        outputs=[{"name": "o", "type": T("fw/float64")}],
    ),
    p,
)
check(
    out["spec"]["inputs"][0]["role"] == "trigger" and out["spec"]["form"] == "function",
    f"the only input triggers a function: {out['spec']}",
)
code, out = checked(
    spec(
        "algorithm",
        "Act",
        inputs=[{"name": "cmd", "type": T("fw/float64"), "watchdog": 200000000}],
        outputs=[{"name": "out", "type": T("fw/float64"), "device": True}],
    ),
    p,
)
check(
    out["derived"]["actuator"] and out["derived"]["form"]["forced_by"].startswith("it writes a device"),
    f"an actuator: {out['derived']}",
)
check(out["spec"]["inputs"][0]["watchdog"] == 200000000, f"a watchdog in ns: {out['spec']}")
code, out = checked(spec("params", "Gains", fields=[{"name": "k", "type": "float64", "default": 3}]), p)
check(
    out["spec"]["fields"] == [{"name": "k", "type": "float64", "default": 3.0}] and out["spec"]["namespace"] == "proj",
    f"a params spec as fw reads it: {out['spec']}",
)
# A number is written as the shortest text that reads back the same; a whole number as it is given
q = project("numbers")
r = run(
    "scaffold",
    "--spec",
    "-",
    cwd=q,
    stdin='{"fw_spec": "1.0", "kind": "params", "name": "Num", "fields": ['
    '{"name": "k", "type": "float64", "default": 1.50, "min": 0.10, "max": 1e1}, '
    '{"name": "n", "type": "int32", "default": 12}]}',
)
written = files(q).get("params/num.hpp", b"").decode()
check(
    r.returncode == 0
    and "1.5" in written
    and "1.50" not in written
    and "RANGE(0.1, 10.0)" in written
    and "12" in written,
    f"a spec's numbers in the C++: {r.stdout} {r.stderr} {written}",
)
# Handlers as given: what a handler leaves out is none; fw's own for each start source none takes
code, out = checked(
    spec(
        "algorithm",
        "Hand",
        inputs=[
            {"name": "a", "type": T("fw/float64")},
            {"name": "b", "type": T("fw/float64")},
            {"name": "p", "type": T("fw/int32"), "role": "latest"},
        ],
        outputs=[{"name": "o", "type": T("fw/float64")}],
        handlers=[
            {
                "kind": "data",
                "triggers": ["a"],
                "method": "take",
                "uses": [{"port": "p", "optional": True}],
                "max_wait": "unbounded",
            },
            {"kind": "activate"},
        ],
    ),
    p,
)
hs = {h["method"]: h for h in out["spec"]["handlers"]} if out["spec"] else {}
check(
    code == 0
    and list(hs) == ["take", "on_b", "on_activate"]
    and out["derived"]["form"]["forced_by"] == "2 things start it",
    f"given handlers in fw's order, and fw's own for b: {out}",
)
check(
    hs.get("take")
    == {
        "kind": "data",
        "method": "take",
        "triggers": ["a"],
        "uses": [{"port": "p", "optional": True}],
        "max_wait": "unbounded",
    },
    f"a handler as given, emits none: {hs.get('take')}",
)
check(
    hs.get("on_b", {}).get("uses") == [{"port": "p"}] and hs.get("on_b", {}).get("emits") == ["o"],
    f"fw's handler for b uses and sends all: {hs.get('on_b')}",
)
# What fw derives for the editor: each signature as written, and the matrix's cells that may be ticked
check(
    out["derived"]["signatures"].get("take") == "void take(const double& a, fw::Optional<const std::int32_t&> p)",
    f"the signature fw writes: {out['derived']['signatures']}",
)
check(
    out["derived"]["matrix"].get("take") == {"a": ["trigger"], "b": [], "p": ["uses", "optional"], "o": ["emits"]}
    and out["derived"]["matrix"].get("on_activate") == {"a": [], "b": [], "p": ["uses", "optional"], "o": []},
    f"the handler matrix: a data handler sends, a lifecycle one does not: {out['derived']['matrix']}",
)
code, out = checked(
    spec(
        "algorithm",
        "Op",
        form="class",
        inputs=[
            {"name": "a", "type": T("fw/float64")},
            {"name": "p", "type": T("fw/int32"), "role": "latest", "optional": True},
        ],
        handlers=[{"kind": "activate"}],
    ),
    p,
)
check(
    code == 0
    and [h["kind"] for h in out["spec"]["handlers"]] == ["activate"]
    and out["spec"]["inputs"][1].get("optional") is True,
    f"a class with one start source and no handler for it is operator(): {out}",
)
code, out = checked(
    spec(
        "device",
        "DevH",
        inputs=[{"name": "params", "type": T("fw/int32"), "role": "latest"}, {"name": "cmd", "type": T("fw/float64")}],
        outputs=[{"name": "s", "type": T("fw/float64")}],
        handlers=[{"kind": "read", "uses": [{"port": "params"}]}],
    ),
    p,
)
check(
    code == 0
    and [(h["kind"], h["method"]) for h in out["spec"]["handlers"]] == [("read", "read"), ("data", "write_cmd")],
    f"a device given handlers: fw writes its write, not open and close: {out}",
)
check(
    out["derived"]["matrix"].get("read") == {"params": ["uses", "optional"], "cmd": [], "s": []}
    and out["derived"]["signatures"].get("write_cmd") == "void write_cmd(const double& cmd)",
    f"a device's read sends with ctx.emit: {out['derived']}",
)
# Calls and serves: a reply and a serve handler of fw's own; fw::Context& for what calls
code, out = checked(
    spec(
        "algorithm",
        "SvcCheck",
        inputs=[{"name": "x", "type": T("fw/float64")}],
        calls=[CALL],
        serves=[{"name": "s", "srv": T("std_srvs/srv/Trigger")}],
        handlers=[{"kind": "data", "triggers": ["x"], "uses": [{"port": "c"}]}],
    ),
    p,
)
check(
    code == 0
    and [(h["kind"], h["method"]) for h in out["spec"]["handlers"]]
    == [("data", "on_x"), ("reply", "on_c_reply"), ("serve", "on_s")]
    and out["derived"]["form"]["forced_by"] == "it calls or serves: CALLS and SERVES are a class's"
    and out["derived"]["build"] == ["std_srvs"],
    f"calls and serves: {out}",
)
check(
    out["derived"]["signatures"]
    == {
        "on_x": "void on_x(fw::Context& ctx, const double& x)",
        "on_c_reply": "void on_c_reply(const fw::Reply<std_srvs::srv::Trigger>& reply)",
        "on_s": "void on_s(const std_srvs::srv::Trigger::Request& request, fw::Responder<std_srvs::srv::Trigger> responder)",
    },
    f"what calls takes fw::Context& first; a reply and a request: {out['derived']['signatures']}",
)
check(
    out["derived"]["matrix"].get("on_x") == {"x": ["trigger"], "c": ["uses"], "s": []}
    and out["derived"]["matrix"].get("on_c_reply") == {"x": [], "c": ["trigger", "uses"], "s": []}
    and out["derived"]["matrix"].get("on_s") == {"x": [], "c": ["uses"], "s": ["trigger"]},
    f"call and serve ports in the matrix: {out['derived']['matrix']}",
)
code, out = checked(spec("algorithm", "OnlySrv", serves=[{"name": "s", "srv": T("std_srvs/srv/Trigger")}]), p)
check(
    code == 0 and out["derived"]["form"]["forced_by"].startswith("it calls or serves"),
    f"a block that only serves is a class: {out}",
)
# The ROS boundary and mcap drivers: no form; ROS_SERVICE_IN's function; where each goes
code, out = checked(spec("ros_service_in", "SrvIn", srv=T("std_srvs/srv/Trigger"), on_error="failed"), p)
check(
    code == 0
    and "form" not in out["derived"]
    and out["derived"]["writes"] == ["algorithms/SrvIn/SrvIn.cpp"]
    and out["derived"]["signatures"]
    == {
        "failed": "void failed(fw::CallStatus status, const std::string& error, std_srvs::srv::Trigger::Response& response)"
    }
    and out["spec"]["srv"] == T("std_srvs/srv/Trigger")
    and out["spec"]["on_error"] == "failed",
    f"a ROS service in: {out}",
)
code, out = checked(
    spec("mcap_driver", "Bag", outputs=[{"name": "imu", "type": T("sensor_msgs/msg/Imu"), "stream": 800}]), p
)
check(
    code == 0 and out["derived"]["writes"] == ["drivers/Bag/Bag.cpp"] and out["derived"]["build"] == ["sensor_msgs"],
    f"an mcap driver: {out}",
)
code, out = checked(
    spec(
        "ros_output",
        "Out",
        inputs=[{"name": "a", "type": T("std_msgs/msg/Bool")}, {"name": "b", "type": T("std_msgs/msg/Bool")}],
    ),
    p,
)
check(
    code == 0 and [i["role"] for i in out["spec"]["inputs"]] == ["trigger", "trigger"],
    f"a ROS output's inputs are trigger: {out['spec']}",
)
# Filesystem plugins: a class; its handlers take fw::PluginContext& and send with ctx.emit
code, out = checked(
    spec(
        "fs_plugin",
        "Traj",
        prefix="traj",
        inputs=[{"name": "n", "type": T("fw/int32"), "queue": WQ}],
        outputs=[{"name": "size", "type": T("fw/int32"), "guaranteed": True}],
    ),
    p,
)
check(
    code == 0
    and out["derived"]["form"] == {"value": "class", "forced_by": "a filesystem plugin is a class"}
    and out["derived"]["writes"] == ["filesystem/plugins/Traj/Traj.cpp"]
    and [(h["kind"], h["method"]) for h in out["spec"]["handlers"]]
    == [("data", "on_n"), ("configure", "on_configure")],
    f"a plugin: fw writes a handler per write port, and on_configure for what it reads: {out}",
)
check(
    out["derived"]["signatures"].get("on_n") == "void on_n(fw::PluginContext& ctx, const std::int32_t& n)"
    and out["derived"]["matrix"].get("on_n") == {"n": ["trigger"], "size": []},
    f"a plugin's handler: {out['derived']}",
)
# A file validator: its function, named after it when not given
code, out = checked(spec("file_validator", "site-db"), p)
check(
    code == 0
    and out["spec"]
    == {
        "fw_spec": "1.4",
        "kind": "file_validator",
        "name": "site-db",
        "file": "types/site_db_validator.cpp",
        "function": "site_db_ok",
    }
    and out["derived"]["signatures"] == {"site_db_ok": "std::string site_db_ok(const std::filesystem::path& file)"},
    f"a file validator: {out}",
)
for name, snake in (("RunDb", "run_db"), ("IMULog.v2", "imu_log_v2")):
    code, out = checked(spec("file_validator", name), p)
    check(
        (out["spec"]["file"], out["spec"]["function"]) == (f"types/{snake}_validator.cpp", f"{snake}_ok"),
        f"a file validator's file and function are in snake case, as the others': {out}",
    )
# Fields (fw_spec 1.2): any FieldType, a list's value as a JSON array; a spelling stays only where
# it is not fw's, and one that has a FieldType is given it, as fw spec show gives them
FIELDS = [
    {"name": "a", "type": "uint8", "init": 7},
    {"name": "v", "type": "float32[]"},
    {"name": "m", "type": "float64[3]", "init": [1, 2, 3]},
    {"name": "c", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1, 0, 0]},
    {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}},
    {"name": "d", "type": {"id": "float64", "cpp": "double"}},
    {"name": "q", "type": {"cpp": "std::vector<double>"}},
    {"name": "l", "type": {"cpp": "long"}, "init": {"cpp": "3L"}},
    {"name": "g", "type": "geometry_msgs/msg/Point"},
    {"name": "w", "type": "uint64", "init": 18446744073709551615},
    {"name": "s", "type": "string[2]", "init": ["a", "b"]},
]
code, out = checked(spec("type", "Many", fields=FIELDS), p)
check(
    code == 0
    and out["problems"] == []
    and out["spec"]["fields"]
    == [
        {"name": "a", "type": "uint8", "init": 7},
        {"name": "v", "type": "float32[]"},
        {"name": "m", "type": "float64[3]", "init": [1.0, 2.0, 3.0]},
        {"name": "c", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1.0, 0.0, 0.0]},
        {"name": "n", "type": {"id": "int32", "cpp": "std::int32_t"}, "init": 0},
        {"name": "d", "type": "float64", "init": 0},
        {"name": "q", "type": "float64[]"},
        {"name": "l", "type": {"cpp": "long"}, "init": {"cpp": "3L"}},
        {"name": "g", "type": "geometry_msgs/msg/Point"},
        {"name": "w", "type": "uint64", "init": {"cpp": "18446744073709551615u"}},
        {"name": "s", "type": "string[2]", "init": ["a", "b"]},
    ]
    and out["derived"]["build"] == ["geometry_msgs"],
    f"fields as fw reads them: {out}",
)
# A parameter's options: a group's fields together where its first is, each group listed with its options;
# another FW_PARAMS struct
code, out = checked(
    spec(
        "params",
        "Grouped",
        fields=[
            {
                "name": "a",
                "type": "float64",
                "group": "motion",
                "min": 0,
                "max": 5,
                "default": 1,
                "unit": "m/s",
                "desc": 'the "top" speed',
            },
            {"name": "b", "type": "bool", "key": "B"},
            {"name": "c", "type": "string", "group": "debug"},
            {"name": "d", "type": "int32[]", "group": "motion"},
            {"name": "inner", "type": "proj::Gains", "default": {"cpp": "proj::Gains{}"}},
        ],
        groups=[{"name": "debug", "persist": "never", "apply_immediate": True}],
    ),
    p,
)
check(
    code == 0
    and [f["name"] for f in out["spec"]["fields"]] == ["a", "d", "b", "c", "inner"]
    and out["spec"]["fields"][0]
    == {
        "name": "a",
        "type": "float64",
        "default": 1.0,
        "min": 0,
        "max": 5,
        "unit": "m/s",
        "desc": 'the "top" speed',
        "group": "motion",
    }
    and out["spec"]["fields"][2] == {"name": "b", "type": "bool", "key": "B"}
    and out["spec"]["groups"]
    == [
        {"name": "motion", "persist": "ask", "apply_immediate": False},
        {"name": "debug", "persist": "never", "apply_immediate": True},
    ],
    f"a group's fields together, each group listed: {out}",
)
code, out = checked(
    spec(
        "params",
        "Lists",
        fields=[{"name": "k", "type": "int16[]", "default": [-3, 4]}, {"name": "t", "type": "float64[2][]"}],
    ),
    p,
)
check(
    code == 0
    and out["spec"]["fields"]
    == [{"name": "k", "type": "int16[]", "default": [-3, 4]}, {"name": "t", "type": "float64[2][]"}],
    f"a parameter's list and its default: {out}",
)
# A type's view, cow and store: fw's ns::fn, two files, the functions it writes; an enum
code, out = checked(
    spec(
        "type",
        "Map",
        fields=[{"name": "res", "type": "float64", "init": 0.2}, {"name": "n", "type": "uint64"}],
        cow=True,
        store=True,
        view={"msg": T("geometry_msgs/msg/Point"), "fn": "map_view"},
    ),
    p,
)
check(
    code == 0
    and out["spec"]["view"] == {"msg": {"id": "geometry_msgs/msg/Point"}, "fn": "proj::map_view"}
    and out["spec"]["cow"]
    and out["spec"]["store"]
    and out["derived"]["writes"] == ["types/map.hpp", "types/map.cpp"]
    and out["derived"]["build"] == ["geometry_msgs"]
    and out["derived"]["signatures"]
    == {
        "map_view": "void map_view(const Map& t, geometry_msgs::msg::Point& out)",
        "fw_save": "void fw_save(const Map& t, const std::filesystem::path& file)",
        "fw_load": "void fw_load(Map& t, const std::filesystem::path& file)",
    },
    f"a type's view, cow and store: {out}",
)
code, out = checked(spec("enum", "Mode", values=["AUTO", "MANUAL"]), p)
check(
    code == 0
    and out["spec"]
    == {
        "fw_spec": "1.4",
        "kind": "enum",
        "name": "Mode",
        "file": "types/mode.hpp",
        "namespace": "proj",
        "id": "proj/Mode",
        "values": ["AUTO", "MANUAL"],
    }
    and out["derived"]["writes"] == ["types/mode.hpp"],
    f"an enum: {out}",
)
# A message: this package's <package>/<Name> written <Name>; the packages it needs; one fw types does not list
code, out = checked(
    spec(
        "msg",
        "Status",
        fields=[
            {"name": "pose", "type": "geometry_msgs/Pose"},
            {"name": "few", "type": "int32[<=4]"},
            {"name": "label", "type": "string<=16"},
            {"name": "other", "type": "nope_msgs/Thing[]"},
        ],
        constants=[
            {"name": "NAME", "type": "string", "value": "nav"},
            {"name": "BIG", "type": "uint64", "value": 18446744073709551615},
        ],
    ),
    p,
)
check(
    code == 0
    and out["spec"]
    == {
        "fw_spec": "1.4",
        "kind": "msg",
        "name": "Status",
        "file": "msg/Status.msg",
        "fields": [
            {"name": "pose", "type": "geometry_msgs/Pose"},
            {"name": "few", "type": "int32[<=4]"},
            {"name": "label", "type": "string<=16"},
            {"name": "other", "type": "nope_msgs/Thing[]"},
        ],
        "constants": [
            {"name": "NAME", "type": "string", "value": "nav"},
            {"name": "BIG", "type": "uint64", "value": 18446744073709551615},
        ],
    }
    and out["derived"]["writes"] == ["msg/Status.msg"]
    and out["derived"]["build"] == ["rosidl_default_generators", "geometry_msgs", "nope_msgs"]
    and [(w["severity"], w["path"]) for w in out["problems"]] == [("warning", "/fields/3/type")],
    f"a message: {out}",
)
(p / "msg").mkdir(exist_ok=True)
(p / "msg" / "Other.msg").write_text("float64 x\n")
code, out = checked(
    spec("msg", "Wrap", fields=[{"name": "a", "type": "proj/Other"}, {"name": "b", "type": "Other[3]"}]), p
)
check(
    code == 0
    and [f["type"] for f in out["spec"]["fields"]] == ["Other", "Other[3]"]
    and out["derived"]["build"] == ["rosidl_default_generators"],
    f"this package's message is <Name>: {out}",
)
(p / "msg" / "Other.msg").unlink()
(p / "msg").rmdir()
# A port's type as spelled: an ID wherever fw knows one; a service struct of the project's own by its C++; what fw
# cannot name or find a header for is a warning, not an error
q = project("spelt")
(q / "types" / "add_srv.hpp").write_text("""#pragma once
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
SPELT = spec(
    "algorithm",
    "Spelt",
    inputs=[
        {"name": "a", "type": {"cpp": "double"}},
        {"name": "b", "type": {"id": "fw/int32", "cpp": "int"}, "role": "latest"},
    ],
    outputs=[{"name": "o", "type": {"cpp": "proj::Nope"}}, {"name": "x", "type": T("proj/Missing")}],
    calls=[{"name": "add", "srv": {"cpp": "proj::AddSrv"}}],
    handlers=[{"kind": "data", "triggers": ["a"], "uses": [{"port": "add"}]}],
)
code, out = checked(SPELT, q)
check(
    code == 0
    and [i["type"] for i in out["spec"]["inputs"]] == [{"id": "fw/float64"}, {"id": "fw/int32", "cpp": "int"}]
    and out["spec"]["outputs"][0]["type"] == {"cpp": "proj::Nope"}
    and out["spec"]["calls"][0]["srv"] == {"cpp": "proj::AddSrv"}
    and [(w["severity"], w["path"]) for w in out["problems"]]
    == [("warning", "/outputs/0/type"), ("warning", "/outputs/1/type")],
    f"types as spelled: {out}",
)
r = run("spec", "check", cwd=q, stdin=SPELT)
check(
    r.returncode == 0 and "/outputs/0/type: warning:" in r.stderr,
    f"fw spec check without --json says its warnings: {r.stderr}",
)
r = run("scaffold", "--spec", "-", cwd=q, stdin=SPELT)
text = (q / "algorithms" / "Spelt" / "Spelt.cpp").read_text() if r.returncode == 0 else ""
check(
    r.returncode == 0
    and '#include "types/add_srv.hpp"' in text
    and '("add", proj::AddSrv)' in text
    and '("b", int, latest)' in text
    and '("o", proj::Nope)' in text
    and "/outputs/1/type: warning:" in r.stderr,
    f"written as spelled, the service struct's header included: {r.stderr}",
)
code, out = checked(spec("algorithm", "X", calls=[{"name": "c", "srv": T("proj/Thing")}]), q)
check(
    code == 1
    and out["problems"][0]["path"] == "/calls/0/srv/id"
    and "given by its C++" in out["problems"][0]["message"],
    f"a service's ID is a .srv's: {out}",
)
r = run("spec", "check", cwd=p, stdin=spec("algorithm", "Q", inputs=[{"name": "a"}]))
check(
    r.returncode == 0 and "it writes algorithms/Q/Q.cpp" in r.stdout,
    f"fw spec check without --json: {r.stdout}{r.stderr}",
)
r = run("spec", "check", cwd=p, stdin=spec("algorithm", "Q", bad=1))
check(r.returncode == 1 and "/bad: unknown key 'bad'" in r.stderr, f"a problem without --json: {r.stderr}")

# What the difference test found: a stateful leaf's OPTIONS; SAFE_STOP on an algorithm that
# writes no device, an actuator still; every TODO_ fw writes is a warning, at the part not given
code, out = checked(spec("bt_stateful", "S", inputs=[{"name": "a", "type": T("fw/int32")}], options={"threads": 2}), p)
check(
    code == 0 and out["spec"].get("options") == {"threads": 2}, f"a stateful leaf's OPTIONS(THREADS): {out['problems']}"
)
code, out = checked(
    spec("bt_stateful", "S", inputs=[{"name": "a", "type": T("fw/int32")}], options={"reentrant": True}), p
)
check(
    code == 1 and out["problems"][0]["path"] == "/options/reentrant",
    f"a stateful leaf's OPTIONS hold only THREADS: {out['problems']}",
)
code, out = checked(
    spec(
        "algorithm",
        "Lamp",
        form="class",
        inputs=[{"name": "v", "type": T("fw/int32")}, {"name": "limit", "type": T("fw/int32"), "role": "latest"}],
        handlers=[{"kind": "safe_stop", "uses": [{"port": "limit", "optional": True}]}],
    ),
    p,
)
stop = [h for h in (out["derived"] or {}).get("manifest", {}).get("handlers", []) if h["kind"] == "safe_stop"]
check(
    code == 0 and out["derived"]["actuator"] is True and len(stop) == 1 and stop[0]["emits"] == [],
    f"SAFE_STOP that writes no device: {out['problems']}",
)
code, out = checked(
    spec(
        "algorithm",
        "W",
        form="class",
        inputs=[{"name": "cmd", "type": T("fw/int32"), "watchdog": 1000000}],
        handlers=[{"kind": "safe_stop"}],
    ),
    p,
)
check(code == 0, f"a watchdog on an algorithm with a safe_stop handler and no device output: {out['problems']}")
for text, where in (
    (spec("algorithm", "Idle", inputs=[{"name": "p", "type": T("fw/int32"), "role": "latest"}]), ["/period"]),
    (
        spec(
            "algorithm",
            "Todo",
            inputs=[{"name": "a", "type": T("fw/int32")}, {"name": "b", "type": T("fw/int32")}],
            resources=[{"name": "m", "type": T("fw/float64")}],
        ),
        ["/inputs/0/role", "/inputs/1/role", "/resources/0/access"],
    ),
    (spec("algorithm", "Bare", inputs=[{"name": "a"}]), ["/inputs/0/type"]),
):
    code, out = checked(text, p)
    check(
        code == 0
        and [(w["severity"], w["path"]) for w in out["problems"]] == [("warning", x) for x in where]
        and all("TODO_" in w["message"] for w in out["problems"]),
        f"every TODO_ fw writes is a warning: {where} / {out['problems']}",
    )
# A .msg fw types does not list is a warning too: fw writes its C++ name and #include, and the
# build finds it or fails; one fw types lists, and this project's own message in msg/, are not
for text, where in (
    (spec("algorithm", "M", inputs=[{"name": "a", "type": T("no_pkg/msg/Such")}]), ["/inputs/0/type"]),
    (spec("algorithm", "M", inputs=[{"name": "a", "type": T("sensor_msgs/msg/Imu")}]), []),
    (spec("type", "M", fields=[{"name": "a", "type": "no_pkg/msg/Such"}]), ["/fields/0/type"]),
    (spec("algorithm", "M", inputs=[{"name": "a", "type": T("proj/msg/Note")}]), []),
):
    (p / "msg").mkdir(exist_ok=True)
    (p / "msg" / "Note.msg").write_text("string text\n")
    code, out = checked(text, p)
    (p / "msg" / "Note.msg").unlink()
    (p / "msg").rmdir()
    check(
        code == 0
        and [w["path"] for w in out["problems"]] == where
        and all("fw types does not list" in w["message"] for w in out["problems"]),
        f"a .msg fw types does not list: {where} / {out['problems']}",
    )

# ---- The flags and the spec: the same files ----
pairs = [
    (
        ["Filt", "--kind", "algorithm", "--input", "a=fw/float64", "--output", "o=sensor_msgs/msg/Imu"],
        spec(
            "algorithm",
            "Filt",
            inputs=[{"name": "a", "type": T("fw/float64")}],
            outputs=[{"name": "o", "type": T("sensor_msgs/msg/Imu")}],
        ),
    ),
    (
        ["Two", "--kind", "algorithm", "--input", "a=fw/float64", "--input", "b=fw/int32"],
        spec("algorithm", "Two", inputs=[{"name": "a", "type": T("fw/float64")}, {"name": "b", "type": T("fw/int32")}]),
    ),
    (
        [
            "Cls",
            "--kind",
            "algorithm",
            "--class",
            "--input",
            "a=fw/float64:trigger",
            "--input",
            "s1=fw/float64:sync",
            "--input",
            "s2=fw/float64:sync",
            "--input",
            "p=fw/int32:latest",
            "--resource",
            "m=fw/float64:read",
            "--output",
            "o=fw/float64",
            "--period",
            "20ms",
        ],
        spec(
            "algorithm",
            "Cls",
            form="class",
            inputs=[
                {"name": "a", "type": T("fw/float64"), "role": "trigger"},
                {"name": "s1", "type": T("fw/float64"), "role": "sync"},
                {"name": "s2", "type": T("fw/float64"), "role": "sync"},
                {"name": "p", "type": T("fw/int32"), "role": "latest"},
            ],
            resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}],
            outputs=[{"name": "o", "type": T("fw/float64")}],
            period={"period": 20000000},
        ),
    ),
    (
        [
            "Tick",
            "--kind",
            "algorithm",
            "--input",
            "p=fw/int32:latest",
            "--resource",
            "m=fw/float64:write",
            "--period",
            "2s",
        ],
        spec(
            "algorithm",
            "Tick",
            inputs=[{"name": "p", "type": T("fw/int32"), "role": "latest"}],
            resources=[{"name": "m", "type": T("fw/float64"), "access": "write"}],
            period={"period": 2000000000},
        ),
    ),
    (
        [
            "Motors",
            "--kind",
            "algorithm",
            "--input",
            "cmd=fw/float64",
            "--input",
            "hw=fw/int32:latest",
            "--output",
            "out=fw/float64:device",
            "--output",
            "log=fw/string",
            "--emergency",
            "estop=fw/bool",
            "--watchdog",
            "cmd=50ms",
        ],
        spec(
            "algorithm",
            "Motors",
            inputs=[
                {"name": "cmd", "type": T("fw/float64"), "watchdog": 50000000},
                {"name": "hw", "type": T("fw/int32"), "role": "latest"},
                {"name": "estop", "type": T("fw/bool")},
            ],
            outputs=[{"name": "out", "type": T("fw/float64"), "device": True}, {"name": "log", "type": T("fw/string")}],
            handlers=[{"kind": "emergency", "method": "on_estop", "triggers": ["estop"], "uses": [{"port": "hw"}]}],
        ),
    ),
    (
        [
            "Bus",
            "--kind",
            "device",
            "--input",
            "params=fw/int32:latest",
            "--input",
            "cmd=fw/float64",
            "--output",
            "s=sensor_msgs/msg/JointState",
            "--period",
            "10ms",
        ],
        spec(
            "device",
            "Bus",
            inputs=[
                {"name": "params", "type": T("fw/int32"), "role": "latest"},
                {"name": "cmd", "type": T("fw/float64")},
            ],
            outputs=[{"name": "s", "type": T("sensor_msgs/msg/JointState")}],
            period={"period": 10000000},
        ),
    ),
    (
        [
            "Gen",
            "--kind",
            "driver",
            "--input",
            "params=proj::GenParams",
            "--output",
            "o=nav_msgs/msg/Odometry",
            "--period",
            "50ms",
        ],
        spec(
            "driver",
            "Gen",
            params=T("proj::GenParams"),
            outputs=[{"name": "o", "type": T("nav_msgs/msg/Odometry")}],
            hints={"loop_period": 50000000},
        ),
    ),
    (
        [
            "Leaf",
            "--kind",
            "bt_action",
            "--input",
            "a=fw/float64",
            "--inout",
            "i=fw/int32",
            "--output",
            "o=fw/float64",
            "--resource",
            "m=fw/float64:read",
        ],
        spec(
            "bt_action",
            "Leaf",
            inputs=[{"name": "a", "type": T("fw/float64")}, {"name": "i", "type": T("fw/int32"), "role": "inout"}],
            outputs=[{"name": "o", "type": T("fw/float64")}],
            resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}],
        ),
    ),
    (
        ["LeafC", "--kind", "bt_action", "--class", "--input", "a=fw/float64"],
        spec("bt_action", "LeafC", form="class", inputs=[{"name": "a", "type": T("fw/float64"), "role": "latest"}]),
    ),
    (
        ["Go", "--kind", "bt_stateful", "--input", "a=fw/float64", "--output", "o=geometry_msgs/msg/Twist"],
        spec(
            "bt_stateful",
            "Go",
            inputs=[{"name": "a", "type": T("fw/float64")}],
            outputs=[{"name": "o", "type": T("geometry_msgs/msg/Twist")}],
        ),
    ),
    (
        ["Ok", "--kind", "bt_condition", "--input", "a=fw/float64", "--resource", "m=fw/float64:read"],
        spec(
            "bt_condition",
            "Ok",
            inputs=[{"name": "a", "type": T("fw/float64")}],
            resources=[{"name": "m", "type": T("fw/float64"), "access": "read"}],
        ),
    ),
    (
        [
            "Gains",
            "--kind",
            "params",
            "--field",
            "k:double=3",
            "--field",
            "n:int=-4",
            "--field",
            "on:bool=true",
            "--field",
            's:string=a "b"',
            "--field",
            "req:double",
        ],
        spec(
            "params",
            "Gains",
            fields=[
                {"name": "k", "type": "float64", "default": 3},
                {"name": "n", "type": "int32", "default": -4},
                {"name": "on", "type": "bool", "default": True},
                {"name": "s", "type": "string", "default": 'a "b"'},
                {"name": "req", "type": "float64"},
            ],
        ),
    ),
    (
        ["Pose2", "--kind", "type", "--field", "x:double=0.5", "--field", "id:int"],
        spec("type", "Pose2", fields=[{"name": "x", "type": "float64", "init": 0.5}, {"name": "id", "type": "int32"}]),
    ),
    (
        ["Wheels", "--kind", "type", "--to", "sensor_msgs/msg/JointState", "--field", "left:double"],
        spec(
            "type",
            "Wheels",
            wire=T("sensor_msgs/msg/JointState"),
            adapter=True,
            fields=[{"name": "left", "type": "float64"}],
        ),
    ),
    (
        ["Geom", "--kind", "hardware", "--field", "r:double:m", "--field", "n:int:1", "--field", "ok:bool"],
        spec(
            "hardware",
            "Geom",
            fields=[
                {"name": "r", "type": "float64", "unit": "m"},
                {"name": "n", "type": "int32", "unit": "1"},
                {"name": "ok", "type": "bool"},
            ],
        ),
    ),
]
for flags, text in pairs:
    a, b = project("by_flags"), project("by_spec")
    ra = run("scaffold", *flags, cwd=a)
    rb = run("scaffold", "--spec", "-", cwd=b, stdin=text)
    check(ra.returncode == 0 and rb.returncode == 0, f"{flags[0]}: both written: {ra.stderr}{rb.stderr}")
    check(
        ra.stdout.replace(str(a), "P") == rb.stdout.replace(str(b), "P"),
        f"{flags[0]}: the same output: {ra.stdout!r} {rb.stdout!r}",
    )
    fa, fb = files(a), files(b)
    check(fa == fb, f"{flags[0]}: the same files: {sorted(k for k in set(fa) | set(fb) if fa.get(k) != fb.get(k))}")
    # Once written, the same spec is refused at its name
    code, out = checked(text, b)
    check(
        code == 1 and out["problems"][0]["path"] == "/name",
        f"{flags[0]}: written, the name is taken: {out['problems']}",
    )

# A spec from a file, and a duration in C++ as written (only the build checks it)
q = project("from_file")
f = q / "x.json"
f.write_text(
    spec(
        "algorithm",
        "Lit",
        inputs=[{"name": "p", "type": T("fw/int32"), "role": "latest"}],
        period={"period": {"cpp": "kPeriod"}},
    )
)
r = run("scaffold", "--spec", str(f), cwd=q)
check(
    r.returncode == 0 and "PERIOD(kPeriod)" in (q / "algorithms/Lit/Lit.cpp").read_text(),
    f"{{cpp}} is written as given: {r.stderr}",
)
r = run("scaffold", "--spec", str(q / "missing.json"), cwd=q)
check(r.returncode == 1 and "cannot read" in r.stderr, f"a spec file that is not there: {r.stderr}")
r = run("scaffold", "--spec", "-", "--kind", "algorithm", cwd=q, stdin="{}")
check(r.returncode == 2, "--spec with other flags is a usage error")
r = run("scaffold", "--spec", "-", cwd=q, stdin=spec("algorithm", "Bad", inputz=1))
check(
    r.returncode == 1 and "fw scaffold: /inputz: unknown key 'inputz'" in r.stderr,
    f"fw scaffold --spec says the problem: {r.stderr}",
)

# ---- fw_spec 1.3: service, derived.files, check --stdin-files, scaffold --json, types services & unbuilt msg ----
s2 = project("v13")
# 1. kind: "service" strictness and positive cases
for bad_spec, at, why in (
    (spec("service", "9Bad"), "/name", "cannot be a struct's name"),
    (spec("service", "S", namespace="other"), "/namespace", "the package's namespace, proj"),
    (spec("service", "S", file="types/other.hpp"), "/file", "fw writes it at types/s.hpp"),
    (
        spec("service", "S", request=[{"name": "a", "type": "int32"}, {"name": "a", "type": "float64"}]),
        "/request/1/name",
        "field 'a' is given twice",
    ),
    (
        spec("service", "S", response=[{"name": "x", "type": "float64", "default": 1.0}]),
        "/response/0/default",
        "has no default",
    ),
    (spec("service", "S", request=[{"name": "x", "type": "float64", "unit": "m"}]), "/request/0/unit", "UNIT"),
    (spec("service", "S", fields=[]), "/fields", "'fields' does not apply to a service"),
):
    got_path, got = problem(bad_spec, s2)
    check(got_path == at and got is not None and why in got, f"service strict ({why}): at {at}, got {got_path}: {got}")

srv_spec = spec(
    "service",
    "CalcSrv",
    request=[{"name": "x", "type": "float64", "init": 1.5}, {"name": "n", "type": "int32"}],
    response=[{"name": "x", "type": "float64"}, {"name": "pt", "type": "geometry_msgs/msg/Point"}],
)
code, out = checked(srv_spec, s2)
check(
    code == 0
    and out["spec"]
    == {
        "fw_spec": "1.4",
        "kind": "service",
        "name": "CalcSrv",
        "file": "types/calc_srv.hpp",
        "namespace": "proj",
        "request": [{"name": "x", "type": "float64", "init": 1.5}, {"name": "n", "type": "int32", "init": 0}],
        "response": [{"name": "x", "type": "float64", "init": 0}, {"name": "pt", "type": "geometry_msgs/msg/Point"}],
    }
    and out["derived"]["writes"] == ["types/calc_srv.hpp"]
    and out["derived"]["build"] == ["geometry_msgs"]
    and "types/calc_srv.hpp" in out["derived"]["files"],
    f"service check: {out}",
)
preview_srv = out["derived"]["files"]["types/calc_srv.hpp"]

# 2. fw scaffold --spec --json writes files matching derived.files preview byte-for-byte
r = run("scaffold", "--spec", "-", "--json", cwd=s2, stdin=srv_spec)
check(r.returncode == 0, f"scaffold --spec --json service: {r.stderr}")
sc = json.loads(r.stdout) if r.returncode == 0 else {}
check(
    sc.get("wrote") == ["types/calc_srv.hpp"]
    and any("geometry_msgs" in x for x in sc.get("added", []))
    and sc.get("left") == [],
    f"scaffold --spec --json output: {sc}",
)
check(
    (s2 / "types/calc_srv.hpp").read_text() == preview_srv,
    "derived.files preview matches written service header byte-for-byte",
)

# Collision on existing service name
got_path, got = problem(spec("service", "CalcSrv"), s2)
check(got_path == "/name" and got is not None and "already" in got, f"duplicate service refused: {got_path}: {got}")

# Block with ROS package: derived.files matches written file (including ros_needs stripped) and scaffold --json works
blk_spec = spec(
    "algorithm",
    "UseSrv",
    inputs=[{"name": "imu", "type": T("sensor_msgs/msg/Imu")}],
    calls=[{"name": "calc", "srv": {"cpp": "proj::CalcSrv"}}],
    handlers=[{"kind": "data", "triggers": ["imu"], "uses": [{"port": "calc"}]}],
)
code, out = checked(blk_spec, s2)
check(
    code == 0 and "algorithms/UseSrv/UseSrv.cpp" in out["derived"]["files"] and not out["problems"],
    f"block using service: {out['problems']}",
)
preview_blk = out["derived"]["files"]["algorithms/UseSrv/UseSrv.cpp"]
r = run("scaffold", "--spec", "-", "--json", cwd=s2, stdin=blk_spec)
check(r.returncode == 0, f"scaffold --spec --json block: {r.stderr}")
sc = json.loads(r.stdout) if r.returncode == 0 else {}
check(
    sc.get("wrote") == ["algorithms/UseSrv/UseSrv.cpp"] and any("sensor_msgs" in x for x in sc.get("added", [])),
    f"block scaffold --json: {sc}",
)
check(
    (s2 / "algorithms/UseSrv/UseSrv.cpp").read_text() == preview_blk,
    "derived.files preview matches written ROS block byte-for-byte",
)

# 3. fw scaffold --spec --json for msg, and fw types --json lists unbuilt msg + services
msg_spec = spec("msg", "Telemetry", fields=[{"name": "v", "type": "float64"}])
code, out = checked(msg_spec, s2)
preview_msg = out["derived"]["files"]["msg/Telemetry.msg"]
r = run("scaffold", "--spec", "-", "--json", cwd=s2, stdin=msg_spec)
sc = json.loads(r.stdout) if r.returncode == 0 else {}
check(
    r.returncode == 0 and sc.get("wrote") == ["msg/Telemetry.msg"] and any("rosidl" in x for x in sc.get("added", [])),
    f"msg scaffold --json: {sc}",
)
check((s2 / "msg/Telemetry.msg").read_text() == preview_msg, "derived.files preview matches written .msg")

tr = run("types", "--json", cwd=s2)
check(tr.returncode == 0, f"fw types --json: {tr.stderr}")
td = json.loads(tr.stdout)
tmap = {x["id"]: x for x in td["types"]}
check(
    tmap.get("proj/msg/Telemetry")
    == {
        "id": "proj/msg/Telemetry",
        "source": "ros",
        "group": "proj (not built)",
        "wire": "proj/msg/Telemetry",
        "cpp": "proj::msg::Telemetry",
        "header": "proj/msg/telemetry.hpp",
        "enum": None,
    },
    f"fw types lists unbuilt project .msg: {tmap.get('proj/msg/Telemetry')}",
)
slist = td.get("services", [])
own_srv = next((x for x in slist if x.get("cpp") == "proj::CalcSrv"), None)
ros_srv = next((x for x in slist if x.get("id") == "std_srvs/srv/Trigger"), None)
check(
    own_srv
    == {
        "id": None,
        "source": "package",
        "group": "proj (not built)",
        "cpp": "proj::CalcSrv",
        "header": "types/calc_srv.hpp",
        "request": "proj/CalcSrv_Request",
        "response": "proj/CalcSrv_Response",
    },
    f"fw types lists project service struct: {own_srv}",
)
check(
    ros_srv
    == {
        "id": "std_srvs/srv/Trigger",
        "source": "ros",
        "group": "std_srvs",
        "cpp": "std_srvs::srv::Trigger",
        "header": "std_srvs/srv/trigger.hpp",
        "request": "std_srvs/srv/Trigger_Request",
        "response": "std_srvs/srv/Trigger_Response",
    },
    f"fw types lists ROS .srv: {ros_srv}",
)

# 4. --stdin-files on fw spec check and fw types (sees unsaved headers & .msg; blocks path traversal)
unsaved_payload = {
    "spec": {
        "fw_spec": "1.3",
        "kind": "algorithm",
        "name": "DraftUse",
        "inputs": [
            {"name": "a", "type": T("proj/DraftType"), "role": "trigger"},
            {"name": "m", "type": T("proj/msg/DraftMsg"), "role": "latest"},
        ],
    },
    "files": {
        "types/draft_type.hpp": '#pragma once\nnamespace proj { struct DraftType { int x = 0; }; }\nFW_REGISTER_TYPE(proj::DraftType, "proj/DraftType")\n',
        "msg/DraftMsg.msg": "float64 v\n",
    },
}
r = run("spec", "check", "--json", "--stdin-files", cwd=s2, stdin=json.dumps(unsaved_payload))
out = json.loads(r.stdout)
check(
    r.returncode == 0
    and not out["problems"]
    and '#include "types/draft_type.hpp"' in out["derived"]["files"]["algorithms/DraftUse/DraftUse.cpp"]
    and "#include <proj/msg/draft_msg.hpp>" in out["derived"]["files"]["algorithms/DraftUse/DraftUse.cpp"],
    f"spec check --stdin-files resolves unsaved type & msg: {out}",
)

# Without --stdin-files the same spec warns about missing DraftType & DraftMsg
code, out_plain = checked(json.dumps(unsaved_payload["spec"]), s2)
check(
    code == 0 and len(out_plain["problems"]) == 2, f"without --stdin-files, unsaved types warn: {out_plain['problems']}"
)

# Path traversal rejected in --stdin-files on both check and types
r_esc = run(
    "spec",
    "check",
    "--json",
    "--stdin-files",
    cwd=s2,
    stdin=json.dumps({"spec": unsaved_payload["spec"], "files": {"../outside.hpp": ""}}),
)
check(
    r_esc.returncode == 1 and "outside the project root" in json.loads(r_esc.stdout)["problems"][0]["message"],
    f"spec check --stdin-files blocks path traversal: {r_esc.stdout}",
)
r_tesc = run("types", "--json", "--stdin-files", cwd=s2, stdin=json.dumps({"files": {"../outside.hpp": ""}}))
check(
    r_tesc.returncode == 1 and "outside the project root" in r_tesc.stderr,
    f"fw types --stdin-files blocks path traversal: {r_tesc.stderr}",
)
r_tok = run("types", "--json", "--stdin-files", cwd=s2, stdin=json.dumps({"files": unsaved_payload["files"]}))
td_u = json.loads(r_tok.stdout) if r_tok.returncode == 0 else {}
check(
    r_tok.returncode == 0
    and any(x["id"] == "proj/DraftType" for x in td_u.get("types", []))
    and any(x["id"] == "proj/msg/DraftMsg" for x in td_u.get("types", [])),
    f"fw types --stdin-files sees unsaved types & msg: {r_tok.stderr}",
)

# 5. Sub-object x-fw-kinds in schema and partial derived.matrix on unused-call/unused-port errors
check(
    schema["$defs"]["output"]["properties"]["guaranteed"].get("x-fw-kinds") == ["fs_plugin"]
    and schema["$defs"]["input"]["properties"]["coalesce"].get("x-fw-kinds") == ["fs_plugin"]
    and schema["$defs"]["output"]["properties"]["device"].get("x-fw-kinds") == ["algorithm"],
    f"sub-object x-fw-kinds emitted by schema: {schema['$defs']['output']['properties']['guaranteed']}",
)

# 6. The rows of the handler matrix: derived.handlers, each a handler as a spec has it, and always: a port, the timer or
# a tree brings it, so fw writes it whether the spec gives it or not; derived.can_add: the kinds that can be added
F, I32 = T("fw/float64"), T("fw/int32")


def rows(kind, name, **rest):
    """fw spec check's rows: ({method: always}, the rows by method, what can be added, the problems)"""
    _, res = checked(spec(kind, name, **rest), p)
    d = res["derived"]
    if d is None:
        return None, {}, [], res["problems"]
    check(
        [h["method"] for h in d["handlers"]] == list(d["matrix"]),
        f"{name}: the rows and the matrix have the same handlers: {d['handlers']}, {list(d['matrix'])}",
    )
    return (
        {h["method"]: h["always"] for h in d["handlers"]},
        {h["method"]: h for h in d["handlers"]},
        d["can_add"],
        res["problems"],
    )


LIFE = ["configure", "activate", "deactivate", "cleanup"]
IN2 = [{"name": "a", "type": F, "role": "trigger"}, {"name": "b", "type": F, "role": "trigger"}]
CFG = {"name": "cfg", "type": I32, "role": "latest"}
FN = {"inputs": [{"name": "a", "type": F, "role": "trigger"}, {**CFG, "optional": True}]}
got, by, can, bad = rows(
    "algorithm",
    "RowsFn",
    **FN,
    outputs=[{"name": "o", "type": F}],
    resources=[{"name": "m", "type": F, "access": "read"}],
)
check(
    not bad
    and by
    == {
        "RowsFn": {
            "kind": "data",
            "method": "RowsFn",
            "triggers": ["a"],
            "uses": [{"port": "cfg", "optional": True}, {"port": "m"}],
            "emits": ["o"],
            "always": True,
        }
    }
    and can == ["eos", *LIFE, "safe_stop"],
    f"a function is one row, which takes every port; a handler can be added (a class then): {by}, {can}, {bad}",
)
code, out = checked(spec("algorithm", "RowsFn", **FN), p)
check(
    out["derived"]["matrix"] == {"RowsFn": {"a": ["trigger"], "cfg": ["optional"]}},
    f"only optional may be ticked of a function: {out['derived']}",
)
got, by, can, bad = rows(
    "algorithm", "Rows", inputs=[*IN2, CFG], outputs=[{"name": "o", "type": F}], handlers=[{"kind": "eos"}]
)
check(
    got == {"on_a": True, "on_b": True, "on_eos": False} and can == [*LIFE] and not bad,
    f"a handler for each trigger, always; the eos handler is the spec's: {got}, {can}, {bad}",
)
check(
    by.get("on_a")
    == {
        "kind": "data",
        "method": "on_a",
        "triggers": ["a"],
        "uses": [{"port": "cfg"}],
        "emits": ["o"],
        "always": True,
    },
    f"a row is a handler as a spec has it: {by.get('on_a')}",
)
got, by, can, bad = rows("algorithm", "RowsT", inputs=[*IN2, CFG], period={"period": 20000000})
check(
    got == {"on_a": True, "on_b": True, "on_period": True} and by["on_period"]["period"] == 20000000,
    f"the period's handler is a row: {by}",
)
got, by, can, bad = rows(
    "algorithm", "RowsT2", inputs=IN2, handlers=[{"kind": "data", "triggers": ["a"]}], period={"period": 20000000}
)
check(got == {"on_a": True, "on_b": True, "on_period": True}, f"and when the spec gives another handler: {got}")
# operator(): the one start source's handler, which takes every port
got, by, can, bad = rows(
    "algorithm",
    "RowsOp",
    form="class",
    inputs=[{"name": "a", "type": F, "role": "trigger"}, {**CFG, "optional": True}],
    outputs=[{"name": "o", "type": F}],
)
check(
    got == {"operator()": True}
    and by["operator()"]["uses"] == [{"port": "cfg", "optional": True}]
    and by["operator()"]["emits"] == ["o"]
    and by["operator()"]["triggers"] == ["a"]
    and can == ["eos", *LIFE, "safe_stop"],
    f"operator() is a row: {by}, {can}",
)
code, out = checked(spec("algorithm", "RowsOp2", form="class", inputs=[CFG], period={"period": 20000000}), p)
check(
    code == 0
    and out["derived"]["matrix"] == {"operator()": {"cfg": ["uses", "optional"]}}
    and out["derived"]["handlers"][0]["kind"] == "period",
    f"operator() on a timer, in the matrix too: {out['derived']}",
)
# sync_timeout goes with a sync group; an algorithm that writes a device ends with SAFE_STOP and may have an emergency
SYNC = [{"name": "a", "type": F, "role": "sync"}, {"name": "b", "type": F, "role": "sync"}]
got, by, can, bad = rows("algorithm", "RowsS", form="class", inputs=SYNC)
check(got == {"operator()": True} and can == ["sync_timeout", "eos", *LIFE], f"a sync group: {got}, {can}, {bad}")
# Each of several groups may have a sync_timeout; what a sync handler leaves, fw's own pairs, so its row stays
FOUR = [{"name": n, "type": F, "role": "sync"} for n in "abcd"]
AB = {"kind": "sync", "triggers": ["a", "b"]}
LATE = {"kind": "sync_timeout", "triggers": ["a", "b"], "timeout": 1000}
got, by, can, bad = rows("algorithm", "RowsG", inputs=FOUR, handlers=[AB, LATE])
check(
    got == {"on_a_b": True, "on_a_b_timeout": False, "on_c_d": True} and can == ["sync_timeout", "eos", *LIFE],
    f"two sync groups, one with a timeout: {got}, {can}, {bad}",
)
got, by, can, bad = rows("algorithm", "RowsG", inputs=FOUR, handlers=[AB, LATE, {**LATE, "triggers": ["c", "d"]}])
check(can == ["eos", *LIFE], f"both with a timeout: {got}, {can}, {bad}")
# A group that has one input yet has its row, beside what is wrong with it
got, by, can, bad = rows("algorithm", "RowsG", inputs=FOUR[:3], handlers=[AB, {"kind": "sync", "triggers": ["c"]}])
check(
    got == {"on_a_b": True, "on_c": True} and [x["path"] for x in bad] == ["/handlers/1/triggers"],
    f"a group of one: {got}, {can}, {bad}",
)
DEV = [{"name": "o", "type": F, "device": True}]
got, by, can, bad = rows("algorithm", "RowsA", inputs=IN2, outputs=DEV)
check(
    got == {"on_a": True, "on_b": True, "safe_stop": True} and can == ["emergency", *LIFE],
    f"an algorithm that writes a device: {got}, {can}, {bad}",
)
got, by, can, bad = rows(
    "algorithm", "RowsE", inputs=IN2, outputs=DEV, handlers=[{"kind": "emergency", "triggers": ["b"]}]
)
check(
    got == {"on_a": True, "on_b": False, "safe_stop": True} and can == [*LIFE],
    f"an emergency handler is the spec's: without it, b is a command: {got}, {can}, {bad}",
)
# A device's open and close, a plugin's configure: there only when the spec gives no handlers
dev = {"inputs": [{"name": "cmd", "type": F}], "outputs": [{"name": "s", "type": F}]}
got, by, can, bad = rows("device", "RowsD", **dev)
check(
    got == {"read": True, "write_cmd": True, "open": False, "close": False} and can == ["activate", "deactivate"],
    f"a device: {got}, {can}, {bad}",
)
got, by, can, bad = rows("device", "RowsD2", **dev, handlers=[])
check(got == {"read": True, "write_cmd": True} and can == LIFE, f"a device given no handlers: {got}, {can}, {bad}")
plug = {"prefix": "traj", "outputs": [{"name": "size", "type": I32}]}
got, by, can, bad = rows("fs_plugin", "RowsP", **plug)
check(
    got == {"on_configure": False} and can == ["activate", "deactivate", "cleanup", "file_changed"],
    f"a plugin that only reads has no eos: {got}, {can}, {bad}",
)
got, by, can, bad = rows("bt_stateful", "RowsB", inputs=[{"name": "a", "type": F}])
check(
    got == {"start": True, "running": True, "halted": True} and can == LIFE, f"a stateful action: {got}, {can}, {bad}"
)
got, by, can, bad = rows("bt_action", "RowsBF", inputs=[{"name": "a", "type": F}])
check(got == {"RowsBF": True} and can == LIFE, f"a BT leaf's function: {got}, {can}, {bad}")
got, by, can, bad = rows("driver", "RowsDr", outputs=[{"name": "o", "type": F}])
check(got == {} and can == [], f"a driver has no handlers: {got}, {can}, {bad}")
got, by, can, bad = rows("bt_action", "RowsBC", form="class", inputs=[{"name": "a", "type": F}])
check(got == {"tick": True} and can == LIFE, f"a BT leaf's class: {got}, {can}, {bad}")
# Every kind that can be added is one fw writes, and no other kind is
for kind, name, base in (
    ("algorithm", "AddA", {"inputs": [*IN2, CFG]}),
    ("algorithm", "AddO", {"form": "class", "inputs": [IN2[0], CFG]}),
    ("algorithm", "AddS", {"form": "class", "inputs": SYNC}),
    ("algorithm", "AddW", {"inputs": IN2, "outputs": DEV}),
    ("algorithm", "AddV", {"serves": [{"name": "s", "srv": T("std_srvs/srv/Trigger")}]}),
    ("device", "AddD", {**dev, "handlers": []}),
    ("fs_plugin", "AddP", {**plug, "handlers": []}),
    ("fs_plugin", "AddPW", {"prefix": "traj", "inputs": [{"name": "n", "type": I32, "queue": WQ}]}),
    ("bt_stateful", "AddB", {}),
    ("bt_condition", "AddC", {"form": "class", "inputs": [{"name": "a", "type": F}]}),
):
    _, _, can, bad = rows(kind, name, **base)
    check(not bad, f"{name} is fine before a handler is added: {bad}")
    for h in schema["$defs"]["handler"]["properties"]["kind"]["enum"]:
        if h in ("data", "sync", "reply", "serve", "period", "read", "tick", "start", "running", "halted"):
            continue  # what a port, the timer or the tree brings
        extra = {"emergency": {"triggers": ["b"]}, "sync_timeout": {"timeout": 1000000}}.get(h, {})
        code, out = checked(spec(kind, name, **{**base, "handlers": [{"kind": h, **extra}]}), p)
        there = kind == "algorithm" and "device" in json.dumps(base) and h == "safe_stop"  # fw's own: it may be given
        check(
            (code == 0) == (h in can or there),
            f"{name}: {h} {'can' if h in can else 'cannot'} be added: {out['problems']}",
        )
# A call port: fw's own handlers that data or the timer starts may call it, and what serves only where nothing else does
# (its caller waits meanwhile); a given handler as given
TRIG = T("std_srvs/srv/Trigger")
got, by, can, bad = rows("algorithm", "Calls", inputs=[*IN2, CFG], calls=[CALL], serves=[{"name": "s", "srv": TRIG}])
check(
    not bad
    and {m: [u["port"] for u in h.get("uses", [])] for m, h in by.items()}
    == {"on_a": ["cfg", "c"], "on_b": ["cfg", "c"], "on_c_reply": ["cfg"], "on_s": ["cfg"]},
    f"who may call: {bad}, {by}",
)
got, by, can, bad = rows("algorithm", "Proxy", calls=[CALL], serves=[{"name": "s", "srv": TRIG}])
check(
    not bad and by["on_s"].get("uses") == [{"port": "c"}] and "uses" not in by["on_c_reply"],
    f"a block that only serves calls from there: {bad}, {by}",
)
code_u, out_u = checked(
    spec(
        "algorithm",
        "UnwiredCall",
        inputs=[{"name": "x", "type": F}],
        calls=[CALL],
        handlers=[{"kind": "data", "triggers": ["x"]}],
    ),
    p,
)
check(
    code_u == 1
    and out_u["problems"]
    and "add it to the uses of the handler that calls it" in out_u["problems"][0]["message"]
    and out_u["derived"] is not None
    and out_u["derived"]["writes"] == []
    and [h["method"] for h in out_u["derived"]["handlers"]] == ["on_x", "on_c_reply"]
    and out_u["derived"]["matrix"].get("on_x") == {"x": ["trigger"], "c": ["uses"]}
    and out_u["derived"]["matrix"].get("on_c_reply") == {"x": [], "c": ["trigger", "uses"]},
    f"a call its handlers leave out: the rows are there to tick it in: {out_u}",
)
# Rows only once they are fw's: a problem found before that gives none
code_u, out_u = checked(spec("algorithm", "Early", inputs=IN2, handlers=[{"kind": "data", "triggers": ["zz"]}]), p)
check(code_u == 1 and out_u["derived"] is None, f"a handler of no port: no half of a matrix: {out_u}")

# Why it is a class: what makes it one whether the spec says so or not; null when it could be a function
for name, rest, why in (
    ("Why1", {"inputs": IN2}, "2 things start it"),
    ("Why2", {"inputs": [{"name": "a", "type": F}]}, None),
    ("Why3", {"inputs": [CFG], "period": {"period": 1000000}}, None),
    ("Why4", {"serves": [{"name": "s", "srv": TRIG}]}, "it calls or serves: CALLS and SERVES are a class's"),
    ("Why5", {"inputs": [{"name": "a", "type": F}], "handlers": [{"kind": "eos"}]}, None),
):
    code, out = checked(spec("algorithm", name, form="class", **rest), p)
    check(
        code == 0 and out["derived"]["form"] == {"value": "class", "forced_by": why},
        f"{name}: a class, because {why}: {out['derived'] and out['derived']['form']}, {out['problems']}",
    )


# 7. What the schema says for the editor's menus (x-fw-when, x-fw-values, x-fw-types) is what fw spec check holds: a key or
# a value is refused at its place where the schema says that it does not apply, and there only. A reason (x-fw-why) is of
# one of its conditions.
def holds(when, at):
    """Whether a condition holds; at: the values it asks for, by name"""
    return all((at.get(k) not in v["not"]) if isinstance(v, dict) else (at.get(k) in v) for k, v in when.items())


def notes(obj, key):
    return schema["$defs"][obj]["properties"][key]


def refused(kind, where, message, **rest):
    """The first error of a spec is at a place: (it is, what fw said)"""
    _, res = checked(spec(kind, "Notes", **rest), p)
    errors = [x for x in res["problems"] if x["severity"] == "error"]
    return bool(errors) and errors[0]["path"].startswith(where), f"{message}: {errors}"


tried = 0


def agrees(applies, kind, where, message, **rest):
    global tried
    tried += 1
    no, said = refused(kind, where, message, **rest)
    check(no != applies, said)


VALUES = {"queue": WQ, "max_wait": 1000000, "init": 1, "optional": True, "watchdog": 1000000}
OTHER = {
    "trigger": [],
    "latest": [{"name": "t", "type": F, "role": "trigger"}],
    "sync": [{"name": "t", "type": F, "role": "sync"}],
}
for key, value in VALUES.items():
    for role, others in OTHER.items():
        for actuator in (False, True):
            if actuator and role == "sync":
                continue  # it has none
            rest = {"inputs": [{"name": "x", "type": F, "role": role, key: value}, *others]}
            if actuator:
                if key == "optional":
                    continue  # a class with handlers says it in uses
                rest["outputs"] = DEV
            at = {"role": role, "/derived/actuator": actuator}
            agrees(
                holds(notes("input", key)["x-fw-when"], at),
                "algorithm",
                f"/inputs/0/{key}",
                f"input.{key} with {at}",
                **rest,
            )
for role, note in notes("input", "role")["x-fw-values"].items():
    for kind in ("algorithm", "device", "bt_action", "bt_stateful", "bt_condition"):
        rest = {"inputs": [{"name": "x", "type": F, "role": role}, *OTHER.get(role, [])]}
        if kind != "algorithm":
            rest["inputs"] = [{**i, "role": role} if i["name"] == "x" else i for i in rest["inputs"]][:1]
        if kind == "device":
            rest["outputs"] = [{"name": "s", "type": F}]
        agrees(kind in note.get("x-fw-kinds", [kind]), kind, "/inputs/0", f"input.role = {role} on a {kind}", **rest)
FILE = T("fw/File")
for kind in ("algorithm", "bt_action", "bt_stateful", "bt_condition"):
    start = {"inputs": [{"name": "t", "type": F}]}
    for t in (F, FILE):
        at = {"type/id": t["id"]}
        for access, note in notes("resource", "access")["x-fw-values"].items():
            can = kind in note.get("x-fw-kinds", [kind]) and holds(note.get("x-fw-when", {}), at)
            res = {"name": "m", "type": t, "access": access}
            agrees(
                can, kind, "/resources/0", f"resource.access = {access} of {t} on a {kind}", **start, resources=[res]
            )
            if can:
                agrees(
                    holds(notes("resource", "nonblocking")["x-fw-when"], {**at, "access": access}),
                    kind,
                    "/resources/0/nonblocking",
                    f"resource.nonblocking of {res} on a {kind}",
                    **start,
                    resources=[{**res, "nonblocking": True}],
                )
# A handler's own keys, by its kind
BASES = {
    "sync": {"inputs": SYNC},
    "sync_timeout": {"inputs": SYNC},
    "period": {"inputs": [CFG]},
    "reply": {"inputs": [IN2[0]], "calls": [CALL]},
    "serve": {"serves": [{"name": "s", "srv": TRIG}]},
    "emergency": {"inputs": IN2, "outputs": DEV},
    "safe_stop": {"inputs": [IN2[0]], "outputs": DEV},
}
MINE = {
    "data": {"triggers": ["a"]},
    "sync_timeout": {"timeout": 1000000},
    "period": {"period": 1000000, "uses": [{"port": "cfg"}]},
    "reply": {"call": "c"},
    "serve": {"serve": "s"},
    "emergency": {"triggers": ["b"]},
}
KEYS = {
    "period": 1000000,
    "catchup": True,
    "timeout": 1000000,
    "max_wait": 1000000,
    "sync_exact": True,
    "sync_slop": 1000000,
    "call": "c",
    "serve": "s",
}
for hk in ("data", "sync", "sync_timeout", "period", "eos", *LIFE, "reply", "serve", "emergency", "safe_stop"):
    rest = BASES.get(hk, {"inputs": [IN2[0]]})
    given = {"kind": hk, **MINE.get(hk, {})}
    trig = {"triggers": given.get("triggers") or [i["name"] for i in rest.get("inputs", [])] or ["a"]}
    for key, value in {**KEYS, **trig}.items():
        agrees(
            holds(notes("handler", key)["x-fw-when"], {"kind": hk}),
            "algorithm",
            f"/handlers/0/{key}",
            f"handler.{key} on a {hk} handler",
            form="class",
            **rest,
            handlers=[{**given, key: value}],
        )
agrees(
    holds(notes("handler", "sync_slop")["x-fw-when"], {"kind": "sync", "sync_exact": True}),
    "algorithm",
    "/handlers/0/sync_slop",
    "handler.sync_slop with sync_exact",
    inputs=SYNC,
    handlers=[{"kind": "sync", "sync_exact": True, "sync_slop": 1000000}],
)
# The options that pair sync inputs; a device's period, which has no catchup
for key, value, other, tries in (
    ("sync_exact", True, {}, ([IN2[0]], SYNC)),
    ("sync_slop", 1000000, {}, ([IN2[0]], SYNC)),
    ("sync_slop", 1000000, {"sync_exact": True}, (SYNC,)),
):
    for inputs in tries:
        agrees(
            holds(notes("options", key)["x-fw-when"], {"/inputs/*/role": inputs[0]["role"], **other}),
            "algorithm",
            f"/options/{key}",
            f"options.{key} with {inputs} and {other}",
            inputs=inputs,
            options={key: value, **other},
        )
for kind, rest in {"algorithm": {}, "device": {"outputs": [{"name": "s", "type": F}]}}.items():
    agrees(
        kind in notes("period", "catchup")["x-fw-kinds"],
        kind,
        "/period/catchup",
        f"period.catchup on a {kind}",
        period={"period": 1000000, "catchup": True},
        **rest,
    )
# The types a key takes: one of each sort, and whether each key takes it
SORTS = {
    "message": "sensor_msgs/msg/Imu",
    "srv": "std_srvs/srv/Trigger",
    "params": "proj::NotesParams",
    "in_process": "proj/NotesType",
    "tf": "tf2_msgs/msg/TFMessage",
    "adapted": "fw/Imu",
    "adapted_tf": "fw/TransformStamped",
}
WIRES = {t["id"]: t["wire"] for t in json.loads(run("types", "--json", cwd=p).stdout)["types"]}
TAKEN = {
    "message": ("message", "tf"),
    "wire": ("message", "tf", "adapted", "adapted_tf"),
    "srv": ("srv",),
    "service": ("srv",),
    "params": ("params",),
}
for kind, body in (("params", {"name": "NotesParams"}), ("type", {"name": "NotesType"})):
    text = json.dumps({"fw_spec": "1.0", "kind": kind, **body, "fields": [{"name": "k", "type": "float64"}]})
    r = run("scaffold", "--spec", "-", cwd=p, stdin=text)
    check(r.returncode == 0, f"{body['name']} for the types a key takes: {r.stderr}")
PORT = {"name": "x", "role": "trigger"}
for (obj, key), places in {
    ("spec", "params"): {
        "driver": ("/params", lambda t: {"params": t, "outputs": [{"name": "o", "type": F}]}),
        "fs_plugin": ("/params", lambda t: {"params": t, **plug}),
    },
    ("spec", "srv"): {
        "ros_service_in": ("/srv", lambda t: {"srv": t}),
        "ros_service_out": ("/srv", lambda t: {"srv": t}),
    },
    ("spec", "wire"): {"type": ("/wire", lambda t: {"wire": t, "fields": [{"name": "k", "type": "float64"}]})},
    ("view", "msg"): {
        "type": ("/view/msg", lambda t: {"view": {"msg": t, "fn": "v"}, "fields": [{"name": "k", "type": "float64"}]})
    },
    ("input", "type"): {
        "ros_output": ("/inputs/0", lambda t: {"inputs": [{"name": "x", "type": t}]}),
        "tf_output": ("/inputs/0", lambda t: {"inputs": [{"name": "x", "type": t}]}),
    },
    ("output", "type"): {
        "ros_input": ("/outputs/0", lambda t: {"outputs": [{"name": "x", "type": t}]}),
        "mcap_driver": ("/outputs/0", lambda t: {"outputs": [{"name": "x", "type": t}]}),
    },
    ("call", "srv"): {"algorithm": ("/calls/0", lambda t: {"inputs": [IN2[0]], "calls": [{"name": "c", "srv": t}]})},
    ("serve", "srv"): {"algorithm": ("/serves/0", lambda t: {"serves": [{"name": "s", "srv": t}]})},
}.items():
    by_kind = notes(obj, key)["x-fw-types"]
    for kind, (where, rest) in places.items():
        takes = by_kind.get(kind, by_kind.get("*"))
        check(takes is not None, f"the schema says which types {obj}.{key} takes on a {kind}: {by_kind}")
        for sort, tid in SORTS.items():
            if sort == "srv" and "wire" in takes:
                continue  # a service is not a port's type: fw types does not list it as one, and fw warns
            can = tid in takes or WIRES.get(tid) in takes or any(sort in TAKEN.get(t, ()) for t in takes)
            agrees(can, kind, where, f"{obj}.{key} = {tid} ({sort}) on a {kind}", **rest(T(tid)))
for obj, d in schema["$defs"].items():
    for key, prop in d.get("properties", {}).items():
        values = prop.get("x-fw-values")
        for what, note in {key: prop, **(values or {})}.items():
            reasons = note.get("x-fw-why", {})
            check(
                set(reasons) <= set(note.get("x-fw-when", {})) and all(reasons.values()),
                f"{obj}.{key}: the reasons of {what} are of its conditions: {reasons}",
            )
        if values is not None and (obj, key) != ("resource", "type"):
            check(
                list(values) == prop["enum"] or sorted(values) == sorted(prop["enum"]),
                f"{obj}.{key}: a note for each value: {sorted(set(prop['enum']) ^ set(values))}",
            )
        elif "enum" in prop:
            check((obj, key) == ("constant", "type"), f"{obj}.{key}'s values have no notes")
# A type that a key takes and fw types does not list: the editor has it from here
listed = {t["id"] for t in json.loads(run("types", "--json", cwd=p).stdout)["types"]}
for tid in notes("resource", "type")["x-fw-values"]:
    check(bool(listed) and tid not in listed, f"fw types does not list {tid}")
    res = {"name": "m", "type": T(tid), "access": "read"}
    agrees(True, "algorithm", "/resources/0", f"a resource of {tid}", inputs=[IN2[0]], resources=[res])
# What fw takes a choice for when none is given: the schema's default of it
FIELD = {"name": "x", "type": "float64", "group": "g"}
_, out = checked(spec("params", "Notes", fields=[FIELD], groups=[{"name": "g"}]), p)
given = out["spec"]["groups"][0]["persist"]
check(
    notes("group", "persist").get("default") == given,
    f"a group's persist by default: {given}, {notes('group', 'persist')}",
)
# A count is at least 1, and the schema says so of each: an editor takes no other number
COUNTS = {
    ("output", "stream"): ("/outputs/0/stream", lambda n: {"outputs": [{"name": "o", "type": F, "stream": n}]}),
    ("call", "max_inflight"): ("/calls/0/max_inflight", lambda n: {"calls": [{**CALL, "max_inflight": n}]}),
    ("options", "threads"): ("/options/threads", lambda n: {"options": {"threads": n}}),
    ("queue", "depth"): ("/inputs/0/queue/depth", lambda n: {"inputs": [{**IN2[0], "queue": {**WQ, "depth": n}}]}),
}
counts = {
    (o, k)
    for o, d in schema["$defs"].items()
    for k, prop in d.get("properties", {}).items()
    if prop.get("type") == "integer"
}
check(counts == set(COUNTS), f"every count of the schema is tried: {counts ^ set(COUNTS)}")
for (obj, key), (where, rest) in COUNTS.items():
    check(notes(obj, key).get("minimum") == 1, f"{obj}.{key} is at least 1: {notes(obj, key)}")
    for n in (0, 1):
        agrees(n >= 1, "algorithm", where, f"{obj}.{key} = {n}", **{"inputs": [IN2[0]], **rest(n)})
print(f"{tried} of the schema's notes tried")

finish()
