#!/usr/bin/env python3
"""The difference test: fw spec check decides as building and loading do.
  check_fw_spec_diff.py <fw> <scratch dir> <fw's source folder> <compiler> <fw's include folder>
fw spec check has its rules, and register.hpp, with the checks made when a library is loaded, has its own: a spec is
the same block either way. Three corpora:
1. what check takes builds and loads: fw_spec_build builds the corpus of spec_cases.py. Here, each spec of
   it check warns of (fw writes a TODO_) fails to compile, and only at its TODO_s;
2. what compiles and loads, check takes: every registration of fw's tests, the test packages and ekf_nav, read by fw
   spec show (its file and namespace left out), has no error from check. Refused may be only what fw does not write
   yet (check says "not written by this fw yet") and what the load refuses (LOAD_FAILS);
3. what does not compile, check refuses: each case of compile_fail.cpp and ros_compile_fail.cpp, read by fw spec
   show, has an error from check, or a warning of a TODO_. What fails there may be C++ fw writes itself from a spec (a
   signature, a member function, the clause a port is in): those cases (FW_WRITES) check takes, and what fw writes
   from the same spec compiles. A case show does not read (a misspelled word, a macro of its own) says why.
"""

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # spec_cases.py is imported from the source tree: no __pycache__ there
from spec_cases import FILES, SPECS  # noqa: E402

FW, SCRATCH, SOURCE, CXX, INCLUDE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4], sys.argv[5]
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


def compiled(path, root):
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
        timeout=300,
    )
    return r.returncode == 0, r.stderr


# fw spec show reads each file as unsaved text, and fw spec check runs where no file has a block's name yet, both in
# a project named as the sources' package (its types' IDs are <package>/<Name>)
projects = {}


def pair(package):
    if package not in projects:
        projects[package] = (project(f"reader_{package}"), project(f"checker_{package}"))
        for path, name in ((projects[package][0], package), (projects[package][1], package)):
            shutil.rmtree(path.parent)
            path.parent.mkdir(parents=True)
            r = run("new", name, "--path", str(path.parent))
            assert r.returncode == 0, r.stderr
        projects[package] = tuple(x.parent / package for x in projects[package])
    return projects[package]


def shown(name, text, package="proj"):
    reader = pair(package)[0]
    r = run(
        "spec",
        "show",
        "algorithms/t/" + name,
        "--json",
        "--stdin-files",
        cwd=reader,
        stdin=json.dumps({"files": {"algorithms/t/" + name: text}}),
    )
    return json.loads(r.stdout)["items"] if r.returncode == 0 else []


def checked(spec, package="proj"):
    """fw spec check's errors and warnings of what show read, its file and namespace left out (where show found it)"""
    c = json.loads(
        run(
            "spec",
            "check",
            "--json",
            cwd=pair(package)[1],
            stdin=json.dumps({k: v for k, v in spec.items() if k not in ("file", "namespace")}),
        ).stdout
    )
    return [x for x in c["problems"] if x["severity"] == "error"], [
        x for x in c["problems"] if x["severity"] == "warning"
    ]


# ---- 1. What check warns of fails to compile, at its TODO_s only ----
# The whole corpus in one project, as fw_spec_build has it: a spec names the corpus' types
p = project("incomplete")
for path, text in FILES.items():
    (p / path).write_text(text)
incomplete = []
for s in SPECS:
    text = json.dumps({"fw_spec": "1.0", **s})
    c = json.loads(run("spec", "check", "--json", cwd=p, stdin=text).stdout)
    errors = [x for x in c["problems"] if x["severity"] == "error"]
    check(not errors, f"{s['name']}: checked: {errors}")
    if errors:
        continue
    check(run("scaffold", "--spec", "-", cwd=p, stdin=text).returncode == 0, f"{s['name']}: written")
    if not c["problems"]:
        continue
    for each in (p / f for f in c["derived"]["writes"] if f.endswith((".cpp", ".hpp"))):
        lines = each.read_text().splitlines()
        ok, err = compiled(each, p)
        check(not ok, f"{s['name']}: what check warns of does not compile")
        for m in re.finditer(r"^(\S+?):(\d+):\d+: (?:fatal )?error: (.*)$", err, re.M):
            mine = Path(m.group(1)).name == each.name
            check(
                "TODO_" in m.group(3) or (mine and "TODO_" in lines[int(m.group(2)) - 1]),
                f"{s['name']}: it fails at a TODO_ only: {m.group(0)}",
            )
        incomplete.append(s["name"])
check(len(incomplete) >= 2, f"specs check warns of, compiled: {incomplete}")

# ---- 2. What compiles and loads, check takes ----
# What compiles but the load refuses (src/validate.cpp), so check refuses it too
LOAD_FAILS = {
    ("test_bt_register.cpp", "bt_queue"): "a BT leaf's QUEUE: a tree leaf reads keys, which keep the latest value",
    ("test_sync.cpp", "SyncOnly"): "SYNC_EXACT on a block with no sync input",
}
# fw's tests (in a project of their own: their types' IDs are of no one package), the test packages and ekf_nav, each
# in a project of its package's name
PACKAGES = {"rules_pkg": "rules", "sample_pkg": "sample", "sample_ros_pkg": "sample", "ekf_nav": "ekf_nav"}
sources = [
    (f, "proj")
    for f in sorted((SOURCE / "tests").glob("*.cpp"))
    if f.name not in ("compile_fail.cpp", "ros_compile_fail.cpp")
]
for root in [SOURCE / "tests" / x for x in ("rules_pkg", "sample_pkg", "sample_ros_pkg")] + [
    SOURCE / "tests" / "fixtures" / "ekf_nav"
]:
    for sub in ("algorithms", "drivers", "devices", "types", "params", "filesystem"):
        if (root / sub).exists():
            sources += [
                (f, PACKAGES[root.name]) for f in sorted((root / sub).rglob("*")) if f.suffix in (".cpp", ".hpp")
            ]
taken, limits, unread, refused_at_load = 0, [], 0, set()
for f, package in sources:
    for it in shown(f.name, f.read_text(), package):
        if not it["readable"]:
            unread += 1
            continue
        errors, _ = checked(it["spec"], package)
        where = (f.name, it["name"])
        if where in LOAD_FAILS:
            check(errors, f"{f.name}: {it['name']}: the load refuses it ({LOAD_FAILS[where]}), and check takes it")
            refused_at_load.add(where)
        elif not errors:
            taken += 1
        elif "not written by this fw yet" in errors[0]["message"]:
            limits.append(f"{it['name']} ({errors[0]['path']})")
        else:
            check(
                False,
                f"{f.relative_to(SOURCE)}: {it['name']} compiles, and check refuses it: {errors[0]['path']}: {errors[0]['message']}",
            )
check(
    refused_at_load == set(LOAD_FAILS),
    f"each of LOAD_FAILS is read and refused: {sorted(set(LOAD_FAILS) - refused_at_load)}",
)
check(taken >= 400, f"{taken} registrations that compile, taken by check")


# ---- 3. What does not compile, check refuses ----
def case_text(text, case):
    """The file as -DCASE_<case> compiles it, other cases' lines blank; and the lines of that case's own branches"""
    out, stack, mine = [], [], set()
    for n, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if re.match(r"#\s*if\b.*\bCASE_", s):
            on = f"CASE_{case})" in s
            stack.append({"case": True, "on": on, "taken": on, "else": False})
            out.append("")
            continue
        if stack and stack[-1]["case"] and re.match(r"#\s*elif\b", s):
            g = stack[-1]
            g["on"] = not g["taken"] and f"CASE_{case})" in s
            g["taken"] |= g["on"]
            out.append("")
            continue
        if stack and stack[-1]["case"] and re.match(r"#\s*else\b", s):
            g = stack[-1]
            g["on"], g["else"] = not g["taken"], True
            out.append("")
            continue
        if stack and re.match(r"#\s*endif\b", s):
            out.append("" if stack.pop()["case"] else line)
            continue
        if re.match(r"#\s*if", s):
            stack.append({"case": False})
        on = all(g["on"] for g in stack if g["case"])
        out.append(line if on else "")
        if on and any(g["case"] and g["on"] and not g["else"] for g in stack):
            mine.add(n)
    return "\n".join(out) + "\n", mine


# The cases where what fails is C++ fw writes itself from a spec: check takes the spec, and fw's file compiles
SIGNATURE = "a function's signature or what it returns: fw writes it from the ports"
FW_WRITES = {
    "wrong_type": SIGNATURE,
    "optional_on_trigger": SIGNATURE,
    "handler_param_type": SIGNATURE,
    "sync_timeout_not_optional": SIGNATURE,
    "bt_return_void": SIGNATURE,
    "bt_tick_return_void": SIGNATURE,
    "bt_halted_returns_status": SIGNATURE,
    "bt_inout_on_latest": SIGNATURE,
    "bt_inout_wrong_param": SIGNATURE,
    "device_read_no_context": SIGNATURE,
    "file_param_type": SIGNATURE,
    "plugin_hook_signature": SIGNATURE,
    "emergency_returns_void": SIGNATURE,
    "safe_stop_signature": SIGNATURE,
    "serve_signature": SIGNATURE,
    "handler_other_class": "a handler is a member function of the class fw writes",
    "class_without_call_op": "a class with one handler has operator(), which fw writes",
    "bt_class_no_handler": "a BT leaf's tick, which fw writes when none is given",
    "bt_stateful_incomplete": "a stateful leaf's halted, which fw writes when it is not given",
    "bt_halted_uses": "halted's uses are Optional: fw writes them so",
    "device_outputs_without_read": "a device's read, which fw writes when it has outputs",
    "multi_with_trigger_inputs": "the clause a port is in (INPUTS or ON): fw's choice",
    "device_trigger_input": "the clause a port is in (INPUTS or ON): fw's choice",
    "bt_inout_not_copyable": "the type's own C++ (it cannot be copied): a spec names a type only",
}
q = project("written")
cases, refused, written, not_read = set(), 0, [], []
for f in (SOURCE / "tests" / "compile_fail.cpp", SOURCE / "tests" / "ros_compile_fail.cpp"):
    text = f.read_text()
    for case in sorted(set(re.findall(r"defined\(CASE_(\w+)\)", text))):
        cases.add(case)
        body, mine = case_text(text, case)
        items = [
            it
            for it in shown(f.name, body)
            if (it.get("where") or {}).get("", {}).get("line") in mine
            or (not it["readable"] and any(it["name"] and it["name"] in body.splitlines()[n - 1] for n in mine))
        ]
        read = [it for it in items if it["readable"]]
        if not read:
            not_read.append(case)
            check(all(it["why"] for it in items), f"{case}: show says why it does not read it: {items}")
            continue
        for it in read:
            errors, warnings = checked(it["spec"])
            if case not in FW_WRITES:
                check(
                    errors or any("TODO_" in w["message"] for w in warnings),
                    f"{f.name}: {case}: {it['name']} does not compile, and check takes it",
                )
                refused += bool(errors or warnings)
                continue
            check(not errors, f"{case}: check takes {it['name']} ({FW_WRITES[case]}): {errors}")
            if errors or warnings:
                continue
            # What fw writes from the same spec compiles
            spec = {k: v for k, v in it["spec"].items() if k not in ("file", "namespace")}
            c = json.loads(
                run("spec", "check", "--json", cwd=q, stdin=json.dumps({**spec, "name": f"{it['name']}_{case}"})).stdout
            )
            w = run("scaffold", "--spec", "-", cwd=q, stdin=json.dumps({**spec, "name": f"{it['name']}_{case}"}))
            ok, err = compiled(q / c["derived"]["writes"][0], q) if w.returncode == 0 else (False, w.stderr)
            check(ok, f"{case}: what fw writes from {it['name']}'s spec compiles: {err[-1500:]}")
            written.append(case)
check(set(FW_WRITES) <= cases, f"each of FW_WRITES is a case: {sorted(set(FW_WRITES) - cases)}")
check(refused >= 40, f"{refused} cases check refuses")
print(f"1. {len(incomplete)} specs check warns of fail at their TODO_s: {incomplete}")
print(
    f"2. {taken} registrations that compile taken; {len(limits)} not written by this fw yet: {limits}; {unread} not read; "
    f"{len(refused_at_load)} refused as the load refuses them"
)
print(
    f"3. {len(cases)} cases: {refused} refused; {len(written)} of C++ fw writes, written and compiled; {len(not_read)} not read: {not_read}"
)
print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
