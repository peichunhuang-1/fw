#!/usr/bin/env python3
"""fw spec show and fw spec list.
  check_fw_spec_show.py <fw> <scratch dir> <fw's source folder> <tests/rules_pkg's built fw_manifest.json> <compiler>
                        <fw's include folder> <tests/sample_ros_pkg's built fw_manifest.json>
- what fw scaffold --spec writes reads back (fw spec show) as fw spec check gave the spec, for every kind
  fw writes; and fw spec check takes back the spec it gave. The specs are spec_cases.py's;
- tests/rules_pkg's and tests/sample_ros_pkg's sources, read by fw spec show, are what their built manifests
  have: a block as fw spec check's derived.manifest of what show read (manifest_view), a params or hardware
  structure field by field, a type's view, cow and store;
- what it does not read says why (a macro of the project's own, #if), and what is not a registration
  (a comment, a string, a #define) is not one; an include guard is not an #if;
- where each part is; #<name>; --stdin-files; fw spec list; a file's alias (using) keeps its spelling.
"""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import yaml

sys.dont_write_bytecode = True  # spec_cases.py is imported from the source tree: no __pycache__ there
from spec_cases import FILES, SPECS, manifest_differences  # noqa: E402

FW, SCRATCH, SOURCE, RULES_MANIFEST, CXX, INCLUDE = (
    sys.argv[1],
    Path(sys.argv[2]),
    Path(sys.argv[3]),
    Path(sys.argv[4]),
    sys.argv[5],
    sys.argv[6],
)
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
            # only ament's include/<pkg>/<pkg> layout: a plain CMake package's folder (Cyclone DDS's include/dds,
            # with its own features.h) would shadow the system's headers
            out += [os.path.join(d, x) for x in sorted(os.listdir(d)) if os.path.isdir(os.path.join(d, x, x))]
    return out


def compiles(path, root):
    r = subprocess.run(
        [
            CXX,
            "-std=c++17",
            "-fsyntax-only",
            "-I",
            INCLUDE,
            "-I",
            str(root),
            *["-I" + i for i in ros_includes()],
            str(path),
        ],
        capture_output=True,
        text=True,
        timeout=180,
    )
    return r.returncode == 0, r.stderr[-1500:]


def shown(path, cwd, *more):
    r = run("spec", "show", str(path), "--json", *more, cwd=cwd)
    return (json.loads(r.stdout)["items"] if r.returncode == 0 else None), r


def norm(spec):
    """Ports by name, handlers by kind and method, fields by name; hints are not read back"""
    s = dict(spec)
    s.pop("hints", None)
    for k in ("inputs", "outputs", "resources", "fields", "request", "response"):
        if k in s:
            s[k] = {p["name"]: p for p in s[k]}
    if "handlers" in s:
        s["handlers"] = {(h["kind"], h["method"]): h for h in s["handlers"]}
    return s


# ---- Written, then read back as fw spec check gave it ----
p = project("read_back")
for path, text in FILES.items():
    (p / path).write_text(text)
for s in SPECS:
    text = json.dumps({"fw_spec": "1.0", **s})
    c = json.loads(run("spec", "check", "--json", cwd=p, stdin=text).stdout)
    errors = [x for x in c["problems"] if x["severity"] == "error"]
    check(not errors, f"{s['name']}: checked: {errors}")
    if errors:
        continue
    again = json.loads(run("spec", "check", "--json", cwd=p, stdin=json.dumps(c["spec"])).stdout)
    check(
        again["problems"] == c["problems"] and again["spec"] == c["spec"],
        f"{s['name']}: fw spec check takes back its spec: {again['problems']}",
    )
    w = run("scaffold", "--spec", "-", cwd=p, stdin=text)
    check(w.returncode == 0, f"{s['name']}: written: {w.stderr}")
    for each in c["derived"]["writes"]:
        check(
            c["derived"].get("files", {}).get(each) == (p / each).read_text(),
            f"{s['name']}: derived.files[{each}] matches written file byte-for-byte",
        )
    items, r = shown(c["derived"]["writes"][0], p)
    item = next((i for i in items or [] if i["name"] == s["name"]), None)
    check(item is not None and item["readable"], f"{s['name']}: read back: {r.stderr} {item and item['why']}")
    written = p / c["derived"]["writes"][0]
    for fn, sig in c["derived"].get("signatures", {}).items():
        check(sig in written.read_text(), f"{s['name']}: fw spec check's signature of {fn} is the one written: {sig}")
    # Check warns when, and only when, what fw writes has a TODO_ (the corpus names only
    # types fw types lists, so no other warning comes)
    todo = any("TODO_" in (p / each).read_text() for each in c["derived"]["writes"] if each.endswith((".hpp", ".cpp")))
    check(todo == bool(c["problems"]), f"{s['name']}: a TODO_ written {todo}, warned of: {c['problems']}")
    for each in c["derived"][
        "writes"
    ]:  # a type's header, and its .cpp for a view and a store; a .msg is built in msg_build.sh
        if each.endswith((".hpp", ".cpp")) and "TODO_" not in (p / each).read_text():
            ok, err = compiles(p / each, p)
            check(ok, f"{s['name']}: what fw writes compiles ({each}): {err}")
    if item and item["readable"]:
        a, b = norm(c["spec"]), norm(item["spec"])
        check(
            a == b,
            f"{s['name']}: read back as fw spec check gave it: "
            + "; ".join(f"{k}: {a.get(k)} / {b.get(k)}" for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)),
        )

# The project's messages in its build, as ekf_nav has them: msg_build.sh builds this for real
cmake, xml = (p / "CMakeLists.txt").read_text(), (p / "package.xml").read_text()
check(
    "rosidl_generate_interfaces(${PROJECT_NAME}\n  msg/Status.msg\n  msg/Wrapper.msg\n  DEPENDENCIES geometry_msgs builtin_interfaces)\n"
    "rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)"
    in cmake
    and "${own_msgs_target}" in cmake
    and all(
        f"find_package({x} REQUIRED)" in cmake
        for x in ("rosidl_default_generators", "geometry_msgs", "builtin_interfaces")
    )
    and cmake.index("find_package(builtin_interfaces REQUIRED)") < cmake.index("rosidl_generate_interfaces("),
    f"the messages in CMakeLists.txt: {cmake}",
)
check(
    all(
        x in xml
        for x in (
            "<buildtool_depend>rosidl_default_generators</buildtool_depend>",
            "<exec_depend>rosidl_default_runtime</exec_depend>",
            "<member_of_group>rosidl_interface_packages</member_of_group>",
            "<depend>geometry_msgs</depend>",
            "<depend>builtin_interfaces</depend>",
        )
    ),
    f"the messages in package.xml: {xml}",
)

# An enum fw writes is a type before the project is built (fw types reads FW_ENUM as it reads FW_REGISTER_TYPE)
rows = {t["id"]: t for t in json.loads(run("types", "--json", cwd=p).stdout).get("types", [])}
check(
    rows.get("proj/Mode", {}).get("enum") == ["AUTO", "MANUAL", "OFF"]
    and rows["proj/Mode"].get("header") == "types/mode.hpp",
    f"fw types lists the enum, not built: {rows.get('proj/Mode')}",
)


# ---- tests/rules_pkg's and tests/sample_ros_pkg's sources as their manifests have them ----
def params_compared(spec, mp):
    """A params or hardware spec and its manifest entry, side by side: each field's YAML
    key, FieldType, group, default, RANGE, unit and DESC, then the named groups' options. A default in C++ is compared as
    being there only."""
    mine, theirs = [], []
    for f, m in zip(spec.get("fields", []), mp["fields"] + [None] * len(spec.get("fields", []))):
        d = f.get("default")
        md = None if m is None or m["default"] is None else yaml.safe_load(m["default"])
        if isinstance(d, dict):
            d, md = "C++", "C++" if md is not None else None
        mine.append(
            (
                f.get("key", f["name"]),
                f["type"] if isinstance(f["type"], str) else f["type"].get("id"),
                f.get("group", ""),
                d,
                f.get("min"),
                f.get("max"),
                f.get("unit", ""),
                f.get("desc", ""),
            )
        )
        if m is not None:
            theirs.append((m["key"], m["type"], m["group"], md, m["min"], m["max"], m["unit"], m["desc"]))
    theirs += [(m["key"],) for m in mp["fields"][len(mine) :]]
    return (
        (mine, [(g["name"], g["persist"], g["apply_immediate"]) for g in spec.get("groups", [])]),
        (theirs, [(g["name"], g["persist"], g["apply_immediate"]) for g in mp["groups"] if g["name"]]),
    )


checker = project("shown_check")  # fw spec check of what show reads
read_blocks = read_params = read_types = read_plugins = read_services = 0
for pkg, manifest_path in (("rules_pkg", RULES_MANIFEST), ("sample_ros_pkg", SAMPLE_ROS_MANIFEST)):
    manifest = json.loads(manifest_path.read_text())
    blocks = {b["name"]: b for b in manifest["blocks"]}
    types = {t["name"]: t for t in manifest.get("types", [])}
    q = project("shown_" + pkg)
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
            check(it["readable"], f"{it['name']}: read: {it['why']}")
            if not it["readable"]:
                continue
            spec = it["spec"]
            if spec["kind"] in ("params", "hardware"):
                # Its fields as the manifest's params have them: each YAML key and its FieldType
                cpp = (spec["namespace"] + "::" if spec.get("namespace") else "") + spec["name"]
                mp = next((x for x in manifest.get("params", []) if x["type"] == cpp), None)
                check(
                    mp is not None and mp["hardware"] == (spec["kind"] == "hardware"),
                    f"{cpp} is in the manifest's params",
                )
                if mp is not None:
                    mine, theirs = params_compared(spec, mp)
                    check(mine == theirs, f"{cpp}: {mine} / {theirs}")
                    read_params += 1
                continue
            if spec["kind"] == "type":
                # The manifest's types are its ports' and resources'; a service's request and response are its calls'
                served = {
                    t
                    for x in manifest["blocks"]
                    for c in x["calls"] + x["serves"]
                    for t in (c["request"], c["response"])
                }
                check(spec["id"] in types or spec["id"] in served, f"type {spec['id']} is in the manifest")
                # Its view, and as a resource its cow and store
                if spec["id"] in types:
                    check(
                        spec.get("view", {}).get("msg", {}).get("id") == types[spec["id"]]["view"],
                        f"type {spec['id']}: view",
                    )
                    read_types += 1
                for m in (x for b_ in manifest["blocks"] for x in b_["resources"] if x["type"] == spec["id"]):
                    check(
                        (m["cow"], m["store"]) == (spec.get("cow", False), spec.get("store", False)),
                        f"type {spec['id']}: cow and store as a resource",
                    )
                continue
            if spec["kind"] == "service":
                served = {
                    t
                    for x in manifest["blocks"]
                    for c in x["calls"] + x["serves"]
                    for t in (c["request"], c["response"])
                }
                ns = spec.get("namespace", "")
                check(
                    f"{ns}/{spec['name']}_Request" in served and f"{ns}/{spec['name']}_Response" in served,
                    f"service {ns}::{spec['name']} is in the manifest",
                )
                read_services += 1
                continue
            b = blocks.get(spec["name"])
            check(b is not None, f"{spec['name']} is in the manifest")
            if b is None:
                continue
            read_blocks += 1
            read_plugins += spec["kind"] == "fs_plugin"
            # Through manifest_view: fw spec check's derived.manifest of what show read is the
            # block's entry in the built manifest, for all it gives. The file and namespace are where show
            # found it; check runs in a project of its own, where no file has the block's name yet
            mine = {k: v for k, v in spec.items() if k not in ("file", "namespace")}
            c = json.loads(run("spec", "check", "--json", cwd=checker, stdin=json.dumps(mine)).stdout)
            errors = [x for x in c["problems"] if x["severity"] == "error"]
            check(not errors, f"{spec['name']}: fw spec check takes what show read: {errors}")
            if not errors:
                d = manifest_differences(c["derived"]["manifest"], b)
                check(not d, f"{spec['name']}: derived.manifest / the built manifest: " + "; ".join(d))
check(read_blocks >= 10, f"rules_pkg: {read_blocks} blocks read and compared")
check(read_params >= 2, f"sample_ros_pkg: {read_params} params and hardware structs read and compared")
check(read_types >= 2, f"{read_types} types read and compared")
check(read_plugins >= 1, f"sample_ros_pkg: {read_plugins} filesystem plugins read and compared")
check(read_services >= 1, f"rules_pkg: {read_services} service structs read and compared")

# ---- What is read, what is not and why; what is not a registration ----
r_ = project("reasons")
(r_ / "algorithms" / "x").mkdir(parents=True)
(r_ / "algorithms" / "x" / "x.cpp").write_text("""#include "fw/fw.hpp"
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
""")
items, r = shown("algorithms/x/x.cpp", r_)
got = {i["name"]: i for i in items or []}
check(
    set(got) == {"plain", "macroed", "hidden", "queued", "Plug"},
    f"the registrations, not a comment, a string or a #define: {sorted(got)}",
)
check(got.get("plain", {}).get("readable") is True, "plain is read")
check(
    "macro" in (got.get("macroed", {}).get("why") or ""),
    f"a macro of the project's own: {got.get('macroed', {}).get('why')}",
)
check("#if" in (got.get("hidden", {}).get("why") or ""), f"inside #if: {got.get('hidden', {}).get('why')}")
check(got.get("queued", {}).get("readable") is True, f"queued is read: {got.get('queued', {}).get('why')}")
check(
    got.get("Plug", {}).get("readable") is True and got["Plug"]["spec"]["prefix"] == "p",
    f"a fs plugin is read: {got.get('Plug', {}).get('why')}",
)
where = got.get("plain", {}).get("where", {})
check(
    where.get("") == {"line": 13, "col": 1}
    and where.get("/inputs/0") == {"line": 14, "col": 12}
    and where.get("/outputs/0") == {"line": 15, "col": 13},
    f"where its parts are: {where}",
)
(r_ / "types" / "guarded.hpp").write_text("""#ifndef PROJ_GUARDED_HPP
#define PROJ_GUARDED_HPP
#include "fw/fw.hpp"
namespace proj {
struct Guarded {
    double x = 0;
};
}  // namespace proj
FW_REGISTER_TYPE(proj::Guarded, "proj/Guarded")
#endif
""")
(r_ / "types" / "notguard.hpp").write_text("""#ifndef SOMETHING_ELSE
#include "fw/fw.hpp"
namespace proj { struct Hidden { double x = 0; }; }
FW_REGISTER_TYPE(proj::Hidden, "proj/Hidden")
#endif
""")
(r_ / "types" / "mode.hpp").write_text("""#pragma once
#include "fw/fw.hpp"
namespace proj { enum class Mode { A, B }; }
FW_ENUM(proj::Mode, "proj/Mode", A, B)
""")
items, _ = shown("types/guarded.hpp", r_)
check(
    items and items[0]["readable"] and items[0]["spec"]["id"] == "proj/Guarded",
    f"an include guard is not an #if: {items}",
)
items, _ = shown("types/notguard.hpp", r_)
check(items and "#if" in (items[0]["why"] or ""), f"#ifndef with no #define is an #if: {items}")
items, _ = shown("types/mode.hpp", r_)
check(
    items
    and items[0]["readable"]
    and items[0]["spec"]["values"] == ["A", "B"]
    and items[0]["spec"]["id"] == "proj/Mode",
    f"FW_ENUM: {items}",
)
(r_ / "types" / "level.hpp").write_text("""#pragma once
#include <cstdint>
#include "fw/fw.hpp"
namespace proj { enum class Level : std::uint8_t { LOW, HIGH }; enum class Code { OK = 0, BAD = 3 }; enum class Part { X, Y }; }
FW_ENUM(proj::Level, "proj/Level", LOW, HIGH)
FW_ENUM(proj::Code, "proj/Code", OK, BAD)
FW_ENUM(proj::Part, "proj/Part", X)
""")
items, _ = shown("types/level.hpp", r_)
why = {i["name"]: i["why"] or "" for i in items or []}
check(
    "underlying type" in why.get("Level", "")
    and "a value of its own" in why.get("Code", "")
    and "FW_ENUM lists X" in why.get("Part", ""),
    f"an enum a spec cannot say says why: {why}",
)
(r_ / "types" / "cows.hpp").write_text("""#pragma once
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
""")
items, _ = shown("types/cows.hpp", r_)
why = {i["name"]: i["why"] or "" for i in items or []}
check(
    all("lists every member, in order" in why.get(n, "") for n in ("Swapped", "Short")),
    f"a FW_COW_TYPE that does not list every member in order says why: {why}",
)
(r_ / "msg").mkdir(exist_ok=True)
(r_ / "types" / "bad_srv.hpp").write_text("""#pragma once
#include "fw/fw.hpp"
namespace proj {
struct BadId { struct Request { int a = 0; }; struct Response { int b = 0; }; };
struct Extra { struct Request { int a = 0; }; struct Response { int b = 0; }; int stray = 0; };
struct GoodSrv { struct Request { int a = 0; }; struct Response { int b = 0; }; };
}  // namespace proj
FW_REGISTER_TYPE(proj::BadId::Request, "proj/Other_Request")
FW_REGISTER_TYPE(proj::BadId::Response, "proj/Other_Response")
FW_REGISTER_TYPE(proj::Extra::Request, "proj/Extra_Request")
FW_REGISTER_TYPE(proj::Extra::Response, "proj/Extra_Response")
FW_REGISTER_TYPE(proj::GoodSrv::Request, "proj/GoodSrv_Request")
FW_REGISTER_TYPE(proj::GoodSrv::Response, "proj/GoodSrv_Response")
""")
items, _ = shown("types/bad_srv.hpp", r_)
srv_by = {i["name"]: i for i in items or []}
check(
    set(srv_by) == {"BadId", "Extra", "GoodSrv"} and all(i["kind"] == "service" for i in srv_by.values()),
    f"service pairs shown as one item each: {srv_by}",
)
check(
    not srv_by["BadId"]["readable"] and "Request and Response IDs" in (srv_by["BadId"]["why"] or ""),
    f"mismatched service IDs rejected: {srv_by['BadId']}",
)
check(
    not srv_by["Extra"]["readable"] and "Request and Response only" in (srv_by["Extra"]["why"] or ""),
    f"extra member in service struct rejected: {srv_by['Extra']}",
)
check(
    srv_by["GoodSrv"]["readable"]
    and srv_by["GoodSrv"]["spec"]["request"] == [{"name": "a", "type": "int32", "init": 0}]
    and srv_by["GoodSrv"]["spec"]["response"] == [{"name": "b", "type": "int32", "init": 0}]
    and "/request/0" in srv_by["GoodSrv"]["where"]
    and "/response/0" in srv_by["GoodSrv"]["where"],
    f"GoodSrv read back: {srv_by['GoodSrv']}",
)
(r_ / "msg" / "Note.msg").write_text("# a note\nstring text  # what it says\nint32 LIMIT=3  # at most\n")
(r_ / "msg" / "Defaulted.msg").write_text("float64 x 1.0\n")
(r_ / "msg" / "Unquoted.msg").write_text("string NAME=nav\n")
items, _ = shown("msg/Note.msg", r_)
check(
    items
    and items[0]["readable"]
    and items[0]["spec"]["fields"] == [{"name": "text", "type": "string"}]
    and items[0]["spec"]["constants"] == [{"name": "LIMIT", "type": "int32", "value": 3}]
    and items[0]["where"].get("/constants/0") == {"line": 3, "col": 1},
    f"a .msg with comments: {items}",
)
for name, why in (("Defaulted", "has a default value"), ("Unquoted", "a string constant's value is a string")):
    items, _ = shown(f"msg/{name}.msg", r_)
    check(items and not items[0]["readable"] and why in (items[0]["why"] or ""), f"msg/{name}.msg says why: {items}")

# fw's own tests' filesystem plugins (no package with a manifest has one): each is read, or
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
check(
    len(plugins) == 10
    and all(i["readable"] or "a macro of the project's own" in (i["why"] or "") for i in plugins.values()),
    f"fw's tests' plugins: {[(n, i['why']) for n, i in plugins.items() if not i['readable']]}",
)
mp = (plugins.get("MapPlugin") or {}).get("spec") or {}
check(
    mp.get("prefix") == "maps"
    and mp.get("one_instance") is True
    and mp.get("params", {}).get("id") == "WsParams"
    and [(i["name"], i.get("coalesce", False)) for i in mp.get("inputs", [])] == [("focus", True), ("edits", False)]
    and [h["kind"] for h in mp.get("handlers", [])] == ["data", "data", "eos", "configure", "cleanup"],
    f"MapPlugin as written: {mp}",
)
check(
    [(h["kind"], h["method"]) for h in ((plugins.get("Watched") or {}).get("spec") or {}).get("handlers", [])]
    == [("configure", "on_configure"), ("file_changed", "on_changed")],
    "Watched's ON_FILE_CHANGED",
)
# fw's own tests' file validators (the manifest has none)
shutil.copy(SOURCE / "tests" / "test_files.cpp", pl / "algorithms" / "t" / "test_files.cpp")
items, r = shown("algorithms/t/test_files.cpp", pl)
check(
    [(i["name"], i["readable"] and i["spec"]["function"]) for i in items or [] if i["kind"] == "file_validator"]
    == [("not_x", "not_x"), ("never", "never")],
    f"test_files.cpp's validators: {[(i['name'], i['why']) for i in items or [] if i['kind'] == 'file_validator']}",
)

# fw's own tests' enums (no package with a manifest has one)
for name in ("test_bt_register", "test_bt_tree"):
    shutil.copy(SOURCE / "tests" / (name + ".cpp"), pl / "algorithms" / "t" / (name + ".cpp"))
enums = {}
for name in ("test_bt_register", "test_bt_tree"):
    items, r = shown(f"algorithms/t/{name}.cpp", pl)
    enums.update(
        {
            (name, i["name"]): (i["readable"] and i["spec"]["values"], i["why"])
            for i in items or []
            if i["kind"] == "enum"
        }
    )
check(
    enums
    == {
        ("test_bt_register", "Mode"): (["IDLE_", "TRACK", "LOST"], None),
        ("test_bt_tree", "Mode"): (["IDLE", "TRACK", "LOST"], None),
    },
    f"fw's tests' FW_ENUMs: {enums}",
)

# #<name>, a name it does not have, and the unsaved text
items, _ = shown("algorithms/x/x.cpp#queued", r_)
check(items and [i["name"] for i in items] == ["queued"], "#<name> shows that one")
_, r = shown("algorithms/x/x.cpp#nothing", r_)
check(r.returncode == 1 and "no nothing" in r.stderr, f"a name it does not register: {r.stderr}")
unsaved = 'FW_REGISTER_ALGORITHM(fresh, INPUTS(("b", double, trigger)));\n'
items, r = shown("algorithms/x/x.cpp", r_, "--stdin-files")
check(items is None and r.returncode == 1, "--stdin-files reads its JSON")
r = run(
    "spec",
    "show",
    "algorithms/x/x.cpp",
    "--json",
    "--stdin-files",
    cwd=r_,
    stdin=json.dumps({"files": {"algorithms/x/x.cpp": unsaved}}),
)
check(
    r.returncode == 0 and [i["name"] for i in json.loads(r.stdout)["items"]] == ["fresh"],
    f"the unsaved text: {r.stdout}{r.stderr}",
)
r = run("spec", "show", "../outside.cpp", cwd=r_)
check(r.returncode == 1 and "not in the project" in r.stderr, f"a file outside the project: {r.stderr}")

# fw spec list: the project's registrations and structs
r = run("spec", "list", "--json", cwd=r_)
listed = {(i["kind"], i["name"]): i for i in json.loads(r.stdout)["items"]}
check(
    ("algorithm", "plain") in listed
    and listed[("algorithm", "plain")]["readable"]
    and listed[("algorithm", "plain")]["built"] is False,
    f"fw spec list has plain, read, not built: {listed.get(('algorithm', 'plain'))}",
)
check(("type", "Guarded") in listed and "built" not in listed[("type", "Guarded")], "a struct has no built")
check(("enum", "Mode") in listed and listed[("enum", "Mode")]["readable"], "an enum is listed and read")
check(
    ("msg", "Note") in listed and listed[("msg", "Note")]["readable"] and not listed[("msg", "Defaulted")]["readable"],
    "a msg is listed and read",
)
check(
    ("service", "GoodSrv") in listed
    and listed[("service", "GoodSrv")]["readable"]
    and "built" not in listed[("service", "GoodSrv")],
    "a service is listed as one item without built",
)
text = run("spec", "list", cwd=r_).stdout
check("algorithms/x/x.cpp:16: algorithm macroed  not read:" in text, f"fw spec list's text: {text}")

# ---- ekf_nav: a file's alias (using) keeps its spelling, with the ID it names ----
nav = SCRATCH / "nav"
if nav.exists():
    shutil.rmtree(nav)
shutil.copytree(
    SOURCE / "tests" / "fixtures" / "ekf_nav", nav, ignore=shutil.ignore_patterns("build", "install", "log")
)
items, r = shown("algorithms/GoTo/GoTo.cpp", nav)
spec = items[0]["spec"] if items and items[0]["readable"] else {}
pose = next((i for i in spec.get("inputs", []) if i["name"] == "pose"), {})
check(
    pose.get("type") == {"id": "geometry_msgs/msg/PoseWithCovarianceStamped", "cpp": "PoseWithCovarianceStamped"},
    f"GoTo's pose: the alias and its ID: {pose} {r.stderr} {items and items[0]['why']}",
)
goal = next((i for i in spec.get("inputs", []) if i["name"] == "goal"), {})
check(
    goal.get("type") == {"id": "ekf_nav/Goal"}, f"GoTo's goal: ekf_nav::Goal is fw's spelling of ekf_nav/Goal: {goal}"
)
r = run("spec", "list", "--json", cwd=nav)
listed = json.loads(r.stdout)["items"]
# ekf_nav's types: a C array as spelled, members declared together, lists, types of the project
fields = {}
for path in ("types/ekf_state.hpp", "types/pose_graph.hpp", "types/scan.hpp", "types/motors.hpp"):
    items, r = shown(path, nav)
    for it in items or []:
        fields[it["name"]] = {f["name"]: f for f in it["spec"]["fields"]} if it["readable"] else it["why"]
check(
    fields.get("EkfState", {}).get("cov")
    == {"name": "cov", "type": {"id": "float64[9]", "cpp": "double[9]"}, "init": [1, 0, 0, 0, 1, 0, 0, 0, 1]}
    and fields["EkfState"].get("updates") == {"name": "updates", "type": "uint64", "init": 0},
    f"EkfState: {fields.get('EkfState')}",
)
check(
    isinstance(fields.get("KeyPose"), dict)
    and [(n, f["type"], f["init"]) for n, f in fields["KeyPose"].items()]
    == [("id", "uint64", 0), ("x", "float64", 0), ("y", "float64", 0), ("yaw", "float64", 0)],
    f"KeyPose: {fields.get('KeyPose')}",
)
check(
    isinstance(fields.get("LoopProblem"), dict)
    and fields["LoopProblem"]["poses"]["type"] == {"id": "ekf_nav/KeyPose[]", "cpp": "std::vector<KeyPose>"},
    f"LoopProblem: {fields.get('LoopProblem')}",
)
check(
    isinstance(fields.get("Scan"), dict)
    and fields["Scan"]["xy"]["type"] == "float32[]"
    and fields["Scan"]["at"]["type"] == {"id": "ekf_nav/EkfState", "cpp": "EkfState"},
    f"Scan: {fields.get('Scan')}",
)
check(
    isinstance(fields.get("MotorCommand"), dict)
    and fields["MotorCommand"]["speed"]["type"] == {"id": "ekf_nav/WheelSpeeds", "cpp": "WheelSpeeds"},
    f"MotorCommand: {fields.get('MotorCommand')}",
)
items, r = shown("types/pose_graph.hpp#PoseGraph", nav)
check(items and items[0]["readable"] and items[0]["spec"].get("store") is True, f"PoseGraph's store: {items}")
items, r = shown("types/grid.hpp", nav)
grid = items[0]["spec"] if items and items[0]["readable"] else {}
check(
    grid.get("cow") is True
    and grid.get("view") == {"msg": {"id": "ekf_nav/msg/GridSummary"}, "fn": "ekf_nav::grid_summary"}
    and [(f["name"], f["type"]) for f in grid.get("fields", [])]
    == [("resolution", "float64"), ("version", "uint64"), ("tiles", {"cpp": "fw::TiledMap<std::int64_t, Tile>"})],
    f"Grid: FW_COW_TYPE, VIEW: {grid or (items and items[0]['why'])}",
)
# ekf_nav's parameters: RANGE, a DEFAULT; DESC and UNIT of FW_HARDWARE
items, r = shown("params/ekf_params.hpp", nav)
ek = items[0]["spec"] if items and items[0]["readable"] else {}
check(
    [(f["name"], f.get("min"), f.get("max"), f.get("default")) for f in ek.get("fields", [])]
    == [
        ("q_pos", 0, 10, None),
        ("q_yaw", 0, 10, None),
        ("r_odom", 0.0001, 100, None),
        ("r_gps", 0.0001, 1000, None),
        ("corr_gain", 0, 1, 0.2),
    ],
    f"EkfParams' RANGEs: {ek or (items and items[0]['why'])}",
)
items, r = shown("params/drive_geometry.hpp", nav)
dg = items[0]["spec"] if items and items[0]["readable"] else {}
check(
    [(f["name"], f.get("unit"), f.get("desc")) for f in dg.get("fields", [])]
    == [
        ("wheel_radius", "m", "wheel radius"),
        ("track", "m", "between the wheels' contact points"),
        ("max_speed", "rad/s", "the motors' top speed at a wheel"),
    ],
    f"DriveGeometry's UNIT and DESC: {dg or (items and items[0]['why'])}",
)
# ekf_nav's messages: read, and what fw writes from what show gives is the same .msg
q = project("nav_msgs_again")
for name in ("EkfStatus", "GridSummary"):
    items, r = shown(f"msg/{name}.msg", nav)
    m = items[0]["spec"] if items and items[0]["readable"] else None
    w = run("scaffold", "--spec", "-", cwd=q, stdin=json.dumps(m)) if m else None
    again = (
        [x for x in (q / "msg" / f"{name}.msg").read_text().splitlines() if not x.startswith("#")]
        if w and w.returncode == 0
        else None
    )
    check(
        again == (nav / "msg" / f"{name}.msg").read_text().splitlines(),
        f"ekf_nav's {name}.msg, read and written again: {again} {items and items[0]['why']}",
    )
check(
    len(listed) > 40 and all(i["readable"] for i in listed),
    "every ekf_nav registration and message is read: "
    + str([(i["name"], i["why"]) for i in listed if not i["readable"]]),
)

print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
