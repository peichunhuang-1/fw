#!/usr/bin/env python3
"""fw spec check --edit and fw spec apply:
  check_fw_spec_apply.py <fw> <scratch dir> <fw's source folder>

Verifies:
- applying an unchanged spec from `fw spec show` yields 0 edits, level == "auto",
  and byte-identical files across EVERY readable registration in ekf_nav, rules_pkg,
  sample_ros_pkg, and all generated specs in spec_cases.py (including UTF-8 Chinese comments).
- refused edits: kind change, block/type name change, type id change, function<->class
  form switch -> level == "refused", 0 edits, non-zero exit.
- listed edits: removing a port and swapping trigger<->latest on a class block
  -> level == "listed" with non-empty todo.
- Multi-registration #<name> disambiguation, --stdin-files, and path-traversal rejection.
"""

import copy
import json
import shutil
import subprocess
import sys
from pathlib import Path

from checks import check, finish, ros_includes
from checks import compiles as compiled
from spec_cases import FILES, SPECS

FW, SCRATCH, SOURCE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
CXX = sys.argv[4] if len(sys.argv) > 4 else None
INCLUDE = sys.argv[5] if len(sys.argv) > 5 else None


def compiles(path, root):
    return compiled(CXX, path, INCLUDE, root, *ros_includes())


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


def make_project(name):
    parent = SCRATCH / name
    if parent.exists():
        shutil.rmtree(parent)
    parent.mkdir(parents=True)
    r = run("new", "proj", "--path", str(parent))
    assert r.returncode == 0, r.stderr
    return parent / "proj"


def check_unchanged(proj_root, label):
    """Applies every readable registration of `fw spec list --json` as it is: nothing may change."""
    r = run("spec", "list", "--json", cwd=proj_root)
    check(r.returncode == 0, f"{label}: fw spec list failed: {r.stderr}")
    if r.returncode != 0:
        return 0
    items = json.loads(r.stdout)["items"]
    tested = 0
    for it in items:
        if not it.get("readable"):
            continue
        target = f"{it['file']}#{it['name']}"
        sr = run("spec", "show", target, "--json", cwd=proj_root)
        check(sr.returncode == 0, f"{label} {target}: spec show failed: {sr.stderr}")
        if sr.returncode != 0:
            continue
        show_items = json.loads(sr.stdout)["items"]
        check(len(show_items) == 1 and show_items[0]["readable"], f"{label} {target}: expected 1 readable show item")
        spec = show_items[0]["spec"]
        spec_text = json.dumps(spec)

        # 1) fw spec check --json --edit <target>
        cr = run("spec", "check", "--json", "--edit", target, cwd=proj_root, stdin=spec_text)
        check(cr.returncode == 0, f"{label} {target}: check --edit rc={cr.returncode} out={cr.stdout} err={cr.stderr}")
        if cr.returncode == 0:
            cdata = json.loads(cr.stdout)
            check(
                cdata.get("level") == "auto",
                f"{label} {target}: check --edit level={cdata.get('level')} (expected auto)",
            )
            errs = [p for p in cdata.get("problems", []) if p.get("severity") == "error"]
            check(len(errs) == 0, f"{label} {target}: check --edit errors={errs}")

        # 2) fw spec apply <target> --edits --json
        ar = run("spec", "apply", target, "--edits", "--json", cwd=proj_root, stdin=spec_text)
        check(ar.returncode == 0, f"{label} {target}: apply --edits rc={ar.returncode} out={ar.stdout} err={ar.stderr}")
        if ar.returncode == 0:
            adata = json.loads(ar.stdout)
            check(adata.get("fw_spec_apply") == 1, f"{label} {target}: missing fw_spec_apply=1")
            check(adata.get("level") == "auto", f"{label} {target}: apply level={adata.get('level')}")
            check(adata.get("edits") == [], f"{label} {target}: expected 0 edits, got {adata.get('edits')}")
            check(adata.get("creates") == [], f"{label} {target}: expected 0 creates, got {adata.get('creates')}")
            check(adata.get("problems") == [], f"{label} {target}: expected 0 problems, got {adata.get('problems')}")
        tested += 1
    check(tested > 0, f"{label}: expected at least 1 readable registration")
    return tested


def copy_test_pkg(pkg_name):
    q = make_project(f"unchanged_{pkg_name}")
    for sub in ("algorithms", "drivers", "devices", "types", "params", "filesystem"):
        if (q / sub).exists():
            shutil.rmtree(q / sub)
        if (SOURCE / "tests" / pkg_name / sub).exists():
            shutil.copytree(SOURCE / "tests" / pkg_name / sub, q / sub)
    return q


# Blocks whose inputs are declared in their handlers' clauses: see check_lost_inputs
TWO = """#include "fw/fw.hpp"

class Two {
public:
    void on_a(const double& a, fw::Optional<double>& y) { y = a; }
    void on_b(const double& b, const double& gain, fw::Optional<double>& y, fw::Optional<double>& z) { y = b; }
};
FW_REGISTER_ALGORITHM_CLASS(Two,
    INPUTS(("gain", double, latest)),
    OUTPUTS(("y", double), ("z", double)),
    ON(("a", double, trigger), &Two::on_a, EMITS("y")),
    ON(("b", double, trigger), &Two::on_b, USES("gain"), EMITS("y", "z")));
"""
PAIR = """#include "fw/fw.hpp"

class Pair {
public:
    void on_pair(const double& a, const double& b, fw::Optional<double>& y) { y = a + b; }
    void on_c(const double& c, fw::Optional<double>& y) { y = c; }
    void open() {}
};
FW_REGISTER_ALGORITHM_CLASS(Pair,
    OUTPUTS(("y", double)),
    ON_SYNC((("a", double), ("b", double)), &Pair::on_pair, EMITS("y")),
    ON(("c", double, trigger), &Pair::on_c, EMITS("y")),
    ON_CONFIGURE(&Pair::open));
"""
CLOCKED = """#include <chrono>

#include "fw/fw.hpp"

class Clocked {
public:
    void on_a(const double& a) { last_ = a; }
    void on_period(fw::Optional<double>& y) { y = last_; }

private:
    double last_ = 0;
};
FW_REGISTER_ALGORITHM_CLASS(Clocked,
    OUTPUTS(("y", double)),
    ON(("a", double, trigger), &Clocked::on_a),
    ON_PERIOD(std::chrono::milliseconds(10), &Clocked::on_period, EMITS("y")));
"""
MOTOR = """#include "fw/fw.hpp"

class Motor {
public:
    void on_v(const double& v, fw::Optional<double>& out) { out = v; }
    bool on_stop(const bool& estop) { return estop; }
    void halt(fw::StopReason, fw::Optional<double>& out) { out = 0; }
};
FW_REGISTER_ALGORITHM_CLASS(Motor,
    OUTPUTS(("out", double)),
    ON(("v", double, trigger), &Motor::on_v, EMITS("out")),
    ON_EMERGENCY(("estop", bool, trigger), &Motor::on_stop),
    SAFE_STOP(&Motor::halt, EMITS("out")));
"""


def spec_of(target, root):
    return json.loads(run("spec", "show", target, "--json", cwd=root).stdout)["items"][0]["spec"]


def applied(path, target, root, spec, what, *args):
    """Applies a spec; the file then compiles and says what the spec says."""
    r = run("spec", "apply", target, "--json", *args, cwd=root, stdin=json.dumps(spec))
    check(r.returncode == 0, f"{what}: {r.stdout}{r.stderr}")
    ok, err = compiles(path, root)
    check(ok, f"{what}: it does not compile: {err}")
    now = spec_of(target, root)
    check(now == spec, f"{what}: the file says {json.dumps(now)}, the spec {json.dumps(spec)}")
    return path.read_text(encoding="utf-8")


def check_lost_inputs():
    """A file whose handlers' clauses declare its inputs, and a spec that leaves one start and no handler for it: check
    and apply refuse it, and it applies with the handlers that the problem gives."""
    p = make_project("lost_inputs")

    def left(*names):
        return lambda spec: spec.update(inputs=[i for i in spec["inputs"] if i["name"] in names])

    def renamed(spec):
        left("a", "b")(spec)
        spec["inputs"][0]["name"] = "left"

    def no_gain_no_z(spec):
        left("b")(spec)
        spec["outputs"] = [o for o in spec["outputs"] if o["name"] != "z"]

    def replaced(spec):
        left("gain")(spec)
        spec["inputs"].append({"name": "c", "type": {"id": "fw/float64"}, "role": "trigger"})

    def synced(spec):
        left("a", "b")(spec)
        for i in spec["inputs"]:
            i["role"] = "sync"

    on_b = {"kind": "data", "method": "on_b", "triggers": ["b"], "uses": [{"port": "gain"}], "emits": ["y", "z"]}
    on_pair = {"kind": "sync", "method": "on_pair", "triggers": ["a", "b"], "emits": ["y"]}
    on_v = {"kind": "data", "method": "on_v", "triggers": ["v"], "emits": ["out"]}
    opened, halt = {"kind": "configure", "method": "open"}, {"kind": "safe_stop", "method": "halt"}
    # A file, what its changed spec leaves, where the problem is, and the handlers it gives
    cases = [
        ("Two", TWO, "a trigger input", left("b", "gain"), 1, [on_b]),
        ("Two", TWO, "a trigger input, what its handler used and sent partly gone", no_gain_no_z, 0,
         [{"kind": "data", "method": "on_b", "triggers": ["b"], "emits": ["y"]}]),
        ("Two", TWO, "a trigger input the file does not have", replaced, 1,
         [{"kind": "data", "method": "on_c", "triggers": ["c"], "uses": [{"port": "gain"}], "emits": ["y", "z"]}]),
        ("Two", TWO, "its trigger inputs, as a sync group", synced, 0,
         [{"kind": "sync", "method": "on_synced", "triggers": ["a", "b"], "emits": ["y", "z"]}]),
        ("Pair", PAIR, "the sync group", left("a", "b"), 0, [on_pair, opened]),
        ("Pair", PAIR, "the sync group with a renamed input", renamed, 0,
         [{**on_pair, "triggers": ["left", "b"]}, opened]),
        ("Clocked", CLOCKED, "its trigger input, the timer being a handler's", left("a"), 0,
         [{"kind": "data", "method": "on_a", "triggers": ["a"]},
          {"kind": "period", "method": "on_period", "emits": ["y"], "period": 10000000}]),
        ("Motor", MOTOR, "the command", left("v"), 0, [on_v, halt]),
        ("Motor", MOTOR, "the emergency input", left("estop"), 0,
         [{"kind": "emergency", "method": "on_stop", "triggers": ["estop"]}, halt]),
    ]  # fmt: skip
    for name, source, what, change, index, handlers in cases:
        what = f"{name}, left with {what}"
        path, target = p / f"algorithms/{name.lower()}.cpp", f"algorithms/{name.lower()}.cpp#{name}"
        path.write_text(source, encoding="utf-8")
        spec = spec_of(target, p)
        change(spec)
        names = ["--rename", "a=left"] if change is renamed else []
        for none in ([], None):
            spec["handlers"] = none
            if none is None:
                del spec["handlers"]
            for command in (["check", "--json", "--edit", target], ["apply", target, "--json"]):
                r = run("spec", *command, *names, cwd=p, stdin=json.dumps(spec))
                said = json.loads(r.stdout)
                problem = said["problems"][0] if len(said["problems"]) == 1 else {"path": None, "message": ""}
                given = json.loads(problem["message"].partition("in handlers: ")[2] or "null")
                check(
                    (r.returncode, said["level"], said["todo"], problem["path"], given)
                    == (1, "refused", [], f"/inputs/{index}", handlers),
                    f"{what}: fw spec {command[0]} gives the handlers to add: {said}",
                )
            check(path.read_text(encoding="utf-8") == source, f"{what}: a refused spec changed the file")
        spec["handlers"] = handlers
        if spec["inputs"][0]["name"] != "estop":
            applied(path, target, p, spec, what, *names)
            continue
        # An emergency input stops an actuator, which needs a command as well: never the input itself
        r = run("spec", "apply", target, "--json", cwd=p, stdin=json.dumps(spec))
        said = json.loads(r.stdout)["problems"]
        check(r.returncode == 1 and [x["path"] for x in said] == ["/inputs"], f"{what}: {said}")
        check("needs a command" in said[0]["message"], f"{what}: {said}")

    # A sync handler's triggers are the sync group, said or not
    path = p / "algorithms/pair.cpp"
    path.write_text(PAIR, encoding="utf-8")
    spec = spec_of("algorithms/pair.cpp#Pair", p)
    left("a", "b")(spec)
    spec["handlers"] = [{"kind": "sync", "method": "on_pair", "emits": ["y"]}]
    r = run("spec", "apply", "algorithms/pair.cpp#Pair", "--json", cwd=p, stdin=json.dumps(spec))
    check(r.returncode == 0, f"a sync handler without triggers names its group: {r.stdout}")


# One sync group, whose timeout stands apart from it: see check_sync_groups
WAITS = """#include <chrono>

#include "fw/fw.hpp"

using namespace std::chrono_literals;
class Waits {
public:
    void on_pair(const double& a, const double& b, fw::Optional<double>& y) { y = a + b; }
    void alone(fw::Optional<const double&> a, fw::Optional<const double&> b) {}
    void tick() {}
};
FW_REGISTER_ALGORITHM_CLASS(Waits,
    OUTPUTS(("y", double)),
    ON_SYNC((("a", double), ("b", double)), &Waits::on_pair, EMITS("y")),  // the two eyes
    ON_PERIOD(1s, &Waits::tick),
    SYNC_TIMEOUT(50ms, &Waits::alone));
"""


def check_sync_groups():
    """Several sync groups in a file: a SYNC_TIMEOUT stands right after the ON_SYNC whose group it waits for."""
    p = make_project("sync_groups")
    path, target = p / "algorithms/waits.cpp", "algorithms/waits.cpp#Waits"
    path.write_text(WAITS, encoding="utf-8")

    def port(name):
        return {"name": name, "type": {"id": "fw/float64"}, "role": "sync"}

    def clauses(text):
        words = ("ON_SYNC", "SYNC_TIMEOUT", "ON_PERIOD")
        lines = [line.strip().split("(")[0] for line in text.partition("FW_REGISTER")[2].splitlines()]
        return [w for w in lines if w in words]

    # A second group, after the first and its timeout, which comes to stand after its group as it is written
    spec = spec_of(target, p)
    pair, tick, alone = spec["handlers"]
    check(alone["triggers"] == ["a", "b"], f"the only group's timeout, wherever it stands: {alone}")
    other = {"kind": "sync", "method": "on_c_d", "triggers": ["c", "d"], "emits": ["y"], "sync_slop": 20000000}
    late = {"kind": "sync_timeout", "method": "on_c_d_timeout", "triggers": ["c", "d"], "timeout": 1000000}
    spec["inputs"] = [port(n) for n in "abcd"]
    spec["handlers"] = [pair, alone, other, late, tick]
    text = applied(path, target, p, spec, "a second sync group")
    check(clauses(text) == ["ON_SYNC", "SYNC_TIMEOUT"] * 2 + ["ON_PERIOD"], f"each timeout after its group: {text}")
    check(
        "// the two eyes" in text and "SYNC_TIMEOUT(50ms, &Waits::alone)" in text and "SYNC_SLOP(std::chrono" in text,
        f"what nobody changed is as it was written: {text}",
    )

    # A third one, and the first group's own match
    spec["inputs"] += [port("e"), port("f")]
    spec["handlers"] = [
        {**pair, "sync_exact": True},
        alone,
        other,
        late,
        {"kind": "sync", "method": "on_e_f", "triggers": ["e", "f"]},
        tick,
    ]
    text = applied(path, target, p, spec, "a third sync group")
    check(clauses(text) == [*["ON_SYNC", "SYNC_TIMEOUT"] * 2, "ON_SYNC", "ON_PERIOD"], f"the third one is last: {text}")
    check('EMITS("y"), SYNC_EXACT)' in text, f"the first group's own match: {text}")

    # Its timeout, later; an input goes from one group to another, whose times stay as they are written
    path.write_text(text.replace("SYNC_SLOP(std::chrono::milliseconds(20))", "SYNC_SLOP(20ms)"), encoding="utf-8")
    spec["inputs"] = [port(n) for n in "abcefd"]
    spec["handlers"] = [
        pair,
        alone,
        {**other, "triggers": ["c", "e"]},
        {**late, "triggers": ["c", "e"]},
        {"kind": "sync", "method": "on_e_f", "triggers": ["f", "d"]},
        {"kind": "sync_timeout", "method": "on_f_d_timeout", "triggers": ["f", "d"], "timeout": 3000000},
        tick,
    ]
    text = applied(path, target, p, spec, "an input of another group, and a timeout")
    check(clauses(text) == ["ON_SYNC", "SYNC_TIMEOUT"] * 3 + ["ON_PERIOD"], f"each timeout after its group: {text}")
    check("SYNC_SLOP(20ms))" in text, f"a time nobody changed stays as it is written: {text}")

    # A group with no handler given would be fw's own: refused with the file's handlers
    less = {k: v for k, v in spec.items() if k != "handlers"}
    r = run("spec", "apply", target, "--json", cwd=p, stdin=json.dumps(less))
    said = json.loads(r.stdout)
    given = json.loads(said["problems"][0]["message"].partition("in handlers: ")[2] or "null")
    check(r.returncode == 1 and given == spec["handlers"], f"a spec without the groups' handlers: {said}")

    # A renamed input, in its group's ON_SYNC
    spec["inputs"][0]["name"] = "left"
    spec["handlers"][0] = {**pair, "triggers": ["left", "b"]}
    spec["handlers"][1] = {**alone, "triggers": ["left", "b"]}
    applied(path, target, p, spec, "a renamed input of a group", "--rename", "a=left")

    # The groups but one go, with their timeouts
    spec["inputs"] = spec["inputs"][:2]
    spec["handlers"] = [*spec["handlers"][:2], tick]
    text = applied(path, target, p, spec, "one sync group left")
    check(clauses(text) == ["ON_SYNC", "SYNC_TIMEOUT", "ON_PERIOD"], f"one sync group left: {text}")


# What fw would write itself in place of these handlers, or not at all: see check_lost_handlers
GAIN = """#include "fw/fw.hpp"

class Gain {
public:
    void open() {}
    void operator()(const double& a, fw::Optional<double>& y) { y = a; }
};
FW_REGISTER_ALGORITHM_CLASS(Gain,
    INPUTS(("a", double, trigger)),
    OUTPUTS(("y", double)),
    ON_CONFIGURE(&Gain::open));
"""
BUS = """#include "fw/fw.hpp"

class Bus {
public:
    void connect() {}
    void hang_up() {}
    void sample(fw::ReadContext& ctx) { ctx.emit("speed", 1.0, ctx.now()); }
    void send(const double&) {}
};
FW_REGISTER_DEVICE(Bus,
    OUTPUTS(("speed", double)),
    ON_READ(&Bus::sample),
    ON(("cmd", double, trigger), &Bus::send),
    ON_CONFIGURE(&Bus::connect),
    ON_CLEANUP(&Bus::hang_up));
"""
# As fw writes it: nothing of its own
PLAIN = """#include "fw/fw.hpp"

class Plain {
public:
    void on_a(const double& a, fw::Optional<double>& y) { y = a; }
    void on_b(const double& b, fw::Optional<double>& y) { y = -b; }
};
FW_REGISTER_ALGORITHM_CLASS(Plain,
    OUTPUTS(("y", double)),
    ON(("a", double, trigger), &Plain::on_a, EMITS("y")),
    ON(("b", double, trigger), &Plain::on_b, EMITS("y")));
"""


def check_lost_handlers():
    """A spec that leaves out the file's handlers, where fw would write its own or none: refused, with those to give."""
    p = make_project("lost_handlers")

    def without(*methods):
        return lambda spec: spec.update(handlers=[h for h in spec["handlers"] if h["method"] not in methods])

    def none(spec):
        spec["handlers"] = []

    def unsaid(spec):
        del spec["handlers"]

    def another_output(spec):
        unsaid(spec)
        spec["outputs"].append({"name": "z", "type": {"id": "fw/float64"}})

    def another_name(spec):
        unsaid(spec)
        spec["inputs"][0]["name"] = "left"

    on_v = {"kind": "data", "method": "on_v", "triggers": ["v"], "emits": ["out"]}
    on_stop = {"kind": "emergency", "method": "on_stop", "triggers": ["estop"]}
    halt = {"kind": "safe_stop", "method": "halt"}
    sample, send = {"kind": "read", "method": "sample"}, {"kind": "data", "method": "send", "triggers": ["cmd"]}
    connect, hang_up = {"kind": "configure", "method": "connect"}, {"kind": "cleanup", "method": "hang_up"}
    opened = {"kind": "configure", "method": "open"}
    on_a = {"kind": "data", "method": "on_a", "triggers": ["a"], "emits": ["y"]}
    on_b = {"kind": "data", "method": "on_b", "triggers": ["b"], "uses": [{"port": "gain"}], "emits": ["y", "z"]}
    plain_b = {"kind": "data", "method": "on_b", "triggers": ["b"], "emits": ["y"]}
    # A file, what its spec says of its handlers, and those that the problem gives; None: it applies
    cases = [
        ("Motor", MOTOR, "no handlers", unsaid, [on_v, on_stop, halt]),
        ("Motor", MOTOR, "an empty list", none, [on_v, on_stop, halt]),
        ("Motor", MOTOR, "no handlers, and another output", another_output, [on_v, on_stop, halt]),
        ("Motor", MOTOR, "none for SAFE_STOP", without("halt"), [on_v, on_stop, halt]),
        ("Motor", MOTOR, "none for the emergency input, which then commands it", without("on_stop"), None),
        ("Gain", GAIN, "no handlers", unsaid, [opened]),
        ("Gain", GAIN, "an empty list, which takes out the one that nothing brings", none, None),
        ("Bus", BUS, "no handlers", unsaid, [sample, send, connect, hang_up]),
        ("Bus", BUS, "an empty list", none, [sample, send, connect, hang_up]),
        ("Bus", BUS, "none for what it reads", without("sample"), [sample, send, connect, hang_up]),
        ("Bus", BUS, "none at configure and cleanup", without("connect", "hang_up"), None),
        ("Two", TWO, "no handlers, where fw's own would take other ports", unsaid, [on_a, on_b]),
        ("Plain", PLAIN, "no handlers, and fw writes the same", unsaid, None),
        ("Plain", PLAIN, "no handlers, and another output, which fw's own send", another_output, None),
        ("Plain", PLAIN, "no handlers, and a renamed input", another_name, [{**on_a, "triggers": ["left"]}, plain_b]),
    ]  # fmt: skip
    for name, source, what, change, handlers in cases:
        what = f"{name}'s spec with {what}"
        path, target = p / f"algorithms/{name.lower()}.cpp", f"algorithms/{name.lower()}.cpp#{name}"
        path.write_text(source, encoding="utf-8")
        spec = spec_of(target, p)
        change(spec)
        names = ["--rename", "a=left"] if change is another_name else []
        if handlers is not None:
            for command in (["check", "--json", "--edit", target], ["apply", target, "--json"]):
                r = run("spec", *command, *names, cwd=p, stdin=json.dumps(spec))
                said = json.loads(r.stdout)
                problem = said["problems"][0] if len(said["problems"]) == 1 else {"path": None, "message": ""}
                given = json.loads(problem["message"].partition("in handlers: ")[2] or "null")
                check(
                    (r.returncode, said["level"], said["todo"], problem["path"], given)
                    == (1, "refused", [], "/handlers", handlers),
                    f"{what}: fw spec {command[0]} gives the handlers to keep: {said}",
                )
            check(path.read_text(encoding="utf-8") == source, f"{what}: a refused spec changed the file")
            spec["handlers"] = handlers
            if change is another_output:  # which one of them has to send
                spec["handlers"] = [{**on_v, "emits": ["out", "z"]}, on_stop, halt]
        r = run("spec", "apply", target, "--json", *names, cwd=p, stdin=json.dumps(spec))
        check(r.returncode == 0, f"{what}: {r.stdout}{r.stderr}")
        ok, err = compiles(path, p)
        check(ok, f"{what}: it does not compile: {err}")


DRIVE = """#include "fw/fw.hpp"

class Drive {
public:
    void on_v(const double& v, fw::Optional<double>& left, fw::Optional<double>& right) { left = right = v; }
};
FW_REGISTER_ALGORITHM_CLASS(Drive,
    OUTPUTS(("left", double /* rad/s */), ("right", double)),
    ON(("v", double, trigger /* m/s */), &Drive::on_v, EMITS("left", "right")));
"""


def check_stop_outputs():
    """SAFE_STOP EMITS the outputs that a spec marks device, whether the file has a SAFE_STOP or not."""
    p = make_project("stop_outputs")
    path, target = p / "algorithms/drive.cpp", "algorithms/drive.cpp#Drive"
    path.write_text(DRIVE, encoding="utf-8")
    spec = spec_of(target, p)

    spec["outputs"][1]["device"] = True
    spec["handlers"].append({"kind": "safe_stop", "method": "stop"})
    text = applied(path, target, p, spec, "an output marked device")
    check('SAFE_STOP(&Drive::stop, EMITS("right"))' in text, f"SAFE_STOP sends the output marked device: {text}")
    check("void stop(fw::StopReason why, fw::Optional<double>& right)" in text, f"its function takes it: {text}")

    # What nobody changed stays as it is written: a tuple when only its output is marked or its input is watched, and
    # SAFE_STOP with its comment
    path.write_text(
        text.replace(
            "fw::StopReason why, fw::Optional<double>& right", "fw::StopReason, fw::Optional<double>& r"
        ).replace('EMITS("right"))', '/* the brake */ EMITS("right"))'),
        encoding="utf-8",
    )
    spec["inputs"][0]["watchdog"] = 500000000
    text = applied(path, target, p, spec, "a watchdog")
    check('SAFE_STOP(&Drive::stop, /* the brake */ EMITS("right"))' in text, f"a watchdog rewrote SAFE_STOP: {text}")
    spec["outputs"][0]["device"] = True
    text = applied(path, target, p, spec, "another output marked")
    check('SAFE_STOP(&Drive::stop, EMITS("right", "left"))' in text, f"the file's order stays: {text}")
    check(
        "void stop(fw::StopReason, fw::Optional<double>& r, fw::Optional<double>& left)" in text,
        f"its own parameters stay: {text}",
    )
    for line in DRIVE.splitlines()[7:9]:
        check(line.rstrip(");,") in text, f"marking an output or a watchdog rewrote '{line}': {text}")

    del spec["outputs"][1]["device"]
    text = applied(path, target, p, spec, "the mark taken off")
    check('SAFE_STOP(&Drive::stop, EMITS("left"))' in text, f"SAFE_STOP no longer sends it: {text}")
    check("void stop(fw::StopReason, fw::Optional<double>& left)" in text, f"nor does its function take it: {text}")


def main():
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    SCRATCH.mkdir(parents=True)

    # ---- 1. An unchanged spec changes nothing: ekf_nav, rules_pkg, sample_ros_pkg ----
    ekf_count = check_unchanged(SOURCE / "tests" / "fixtures" / "ekf_nav", "ekf_nav")
    rules_count = check_unchanged(copy_test_pkg("rules_pkg"), "rules_pkg")
    ros_count = check_unchanged(copy_test_pkg("sample_ros_pkg"), "sample_ros_pkg")
    print(f"unchanged specs of real projects: ekf_nav={ekf_count}, rules_pkg={rules_count}, sample_ros_pkg={ros_count}")

    # ---- 2. ... and in every spec of spec_cases.py ----
    proj = make_project("spec_cases_unchanged")
    for rel, content in FILES.items():
        p = proj / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")
    scaffolded = 0
    for spec in SPECS:
        name = spec.get("name", "?")
        full_spec = {"fw_spec": "1.3", **spec}
        sr = run("scaffold", "--spec", "-", "--json", cwd=proj, stdin=json.dumps(full_spec))
        check(sr.returncode == 0, f"spec_cases {name}: scaffold failed: {sr.stderr}")
        if sr.returncode == 0:
            scaffolded += 1
    cases_count = check_unchanged(proj, "spec_cases")
    print(f"unchanged specs of spec_cases: scaffolded={scaffolded}, checked={cases_count}")
    # ... nor does the spec that made a block, when it left the handlers to fw
    with_handlers = ("algorithm", "bt_action", "bt_stateful", "bt_condition", "device", "fs_plugin")
    for item in json.loads(run("spec", "list", "--json", cwd=proj).stdout)["items"]:
        made = next((s for s in SPECS if s.get("name") == item["name"] and s["kind"] == item["kind"]), None)
        if made is None or "handlers" in made or item["kind"] not in with_handlers:
            continue
        target = f"{item['file']}#{item['name']}"
        r = run("spec", "apply", target, "--edits", cwd=proj, stdin=json.dumps({"fw_spec": "1.3", **made}))
        plan = json.loads(r.stdout)
        check(
            (r.returncode, plan["level"], plan["edits"]) == (0, "auto", []),
            f"{target}: the spec it was made from, without handlers, changes it: {r.stdout}",
        )

    # ---- 3. Direct CLI mode (without --edits) + UTF-8 Chinese comments stays byte-identical ----
    p_utf8 = make_project("utf8_noop")
    alg_spec = {
        "fw_spec": "1.3",
        "kind": "algorithm",
        "name": "FilterUtf8",
        "form": "class",
        "inputs": [
            {"name": "in", "type": {"id": "fw/float64"}, "role": "trigger"},
            {"name": "gain", "type": {"id": "fw/float64"}, "role": "latest"},
        ],
        "outputs": [{"name": "out", "type": {"id": "fw/float64"}}],
    }
    r = run("scaffold", "--spec", "-", "--json", "--root", str(p_utf8), stdin=json.dumps(alg_spec))
    assert r.returncode == 0, r.stderr
    alg_rel = json.loads(r.stdout)["wrote"][0]
    alg_path = p_utf8 / alg_rel
    # Inject Traditional Chinese comments into the file
    orig_bytes = ("// 中文註解：不可被無變動套用破壞\n" + alg_path.read_text(encoding="utf-8")).encode("utf-8")
    alg_path.write_bytes(orig_bytes)

    shown_spec = json.loads(run("spec", "show", f"{alg_rel}#FilterUtf8", "--json", cwd=p_utf8).stdout)["items"][0][
        "spec"
    ]
    ar = run("spec", "apply", f"{alg_rel}#FilterUtf8", cwd=p_utf8, stdin=json.dumps(shown_spec))
    check(ar.returncode == 0, f"utf8 direct no-op apply failed: {ar.stderr}")
    check(alg_path.read_bytes() == orig_bytes, "utf8 direct no-op apply modified file bytes!")

    # ---- 4. Refused edits ----
    # 4a) Change block kind (algorithm -> driver)
    bad_kind = copy.deepcopy(shown_spec)
    bad_kind["kind"] = "driver"
    bad_kind.pop("inputs", None)
    bad_kind.pop("form", None)
    bad_kind.pop("handlers", None)
    for cmd in (
        ["spec", "check", "--json", "--edit", f"{alg_rel}#FilterUtf8"],
        ["spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json"],
    ):
        res = run(*cmd, "--root", str(p_utf8), stdin=json.dumps(bad_kind))
        data = json.loads(res.stdout)
        check(res.returncode != 0 and data.get("level") == "refused", f"{cmd[1]} kind change should be refused: {data}")
        check(
            any(p.get("path") == "/kind" for p in data.get("problems", [])),
            f"{cmd[1]} kind refusal missing /kind: {data}",
        )
        if cmd[1] == "apply":
            check(data.get("edits") == [], f"refused apply must emit 0 edits: {data}")

    # 4b) Change block name
    bad_name = copy.deepcopy(shown_spec)
    bad_name["name"] = "RenamedFilter"
    res = run(
        "spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_name)
    )
    data = json.loads(res.stdout)
    check(
        res.returncode != 0 and data.get("level") == "refused" and data.get("edits") == [],
        f"block rename should be refused: {data}",
    )
    check(any(p.get("path") == "/name" for p in data.get("problems", [])), f"block rename missing /name: {data}")

    # 4c) Switch form (class -> function)
    bad_form = copy.deepcopy(shown_spec)
    bad_form["form"] = "function"
    bad_form.pop("handlers", None)
    bad_form["inputs"] = [{"name": "in", "type": {"id": "fw/float64"}, "role": "trigger"}]
    res = run(
        "spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_form)
    )
    data = json.loads(res.stdout)
    check(
        res.returncode != 0 and data.get("level") == "refused" and data.get("edits") == [],
        f"class->function should be refused: {data}",
    )
    check(any(p.get("path") == "/form" for p in data.get("problems", [])), f"class->function missing /form: {data}")

    # 4d) Type name & id refusal
    type_spec = {
        "fw_spec": "1.3",
        "kind": "type",
        "name": "Pose2D",
        "fields": [{"name": "x", "type": "float64", "init": 0}],
    }
    tr = run("scaffold", "--spec", "-", "--json", "--root", str(p_utf8), stdin=json.dumps(type_spec))
    assert tr.returncode == 0, tr.stderr
    type_rel = json.loads(tr.stdout)["wrote"][0]
    shown_type = json.loads(run("spec", "show", f"{type_rel}#Pose2D", "--json", cwd=p_utf8).stdout)["items"][0]["spec"]

    bad_type_name = copy.deepcopy(shown_type)
    bad_type_name["name"] = "Pose3D"
    res = run(
        "spec",
        "apply",
        f"{type_rel}#Pose2D",
        "--edits",
        "--json",
        "--root",
        str(p_utf8),
        stdin=json.dumps(bad_type_name),
    )
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused", f"type rename should be refused: {data}")

    bad_type_id = copy.deepcopy(shown_type)
    bad_type_id["id"] = "proj/OtherPose"
    res = run(
        "spec", "apply", f"{type_rel}#Pose2D", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_type_id)
    )
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused", f"type id change should be refused: {data}")

    # ---- 5. Listed edits (via fw spec check --json --edit) ----
    # 5a) Removing an existing port -> listed + todo
    removed_port = copy.deepcopy(shown_spec)
    removed_port["inputs"] = [i for i in removed_port["inputs"] if i["name"] != "gain"]
    removed_port.pop("handlers", None)
    cr = run(
        "spec",
        "check",
        "--json",
        "--edit",
        f"{alg_rel}#FilterUtf8",
        "--root",
        str(p_utf8),
        stdin=json.dumps(removed_port),
    )
    data = json.loads(cr.stdout)
    check(cr.returncode == 0 and data.get("level") == "listed", f"removed port should be listed: {data}")
    check(len(data.get("todo", [])) >= 1, f"removed port should report todo: {data}")

    # 5b) Swapping trigger <-> latest on a class block -> listed + todo
    swapped_role = copy.deepcopy(shown_spec)
    for i in swapped_role["inputs"]:
        if i["name"] == "gain":
            i["role"] = "trigger"
    swapped_role.pop("handlers", None)
    cr = run(
        "spec",
        "check",
        "--json",
        "--edit",
        f"{alg_rel}#FilterUtf8",
        "--root",
        str(p_utf8),
        stdin=json.dumps(swapped_role),
    )
    data = json.loads(cr.stdout)
    check(cr.returncode == 0 and data.get("level") == "listed", f"latest->trigger swap should be listed: {data}")
    check(len(data.get("todo", [])) >= 1, f"latest->trigger swap should report todo: {data}")

    # ---- 6. Multi-registration disambiguation, --stdin-files, and path-traversal security ----
    ekf_root = SOURCE / "tests" / "fixtures" / "ekf_nav"
    nav_ros = "algorithms/io/nav_ros.cpp"
    nav_items = json.loads(run("spec", "show", nav_ros, "--json", cwd=ekf_root).stdout)["items"]
    check(len(nav_items) > 1, "expected nav_ros.cpp to have multiple registrations")
    first_nav = nav_items[0]
    # Omitting #name on multi-reg file must fail
    mr = run(
        "spec", "apply", nav_ros, "--edits", "--json", "--root", str(ekf_root), stdin=json.dumps(first_nav["spec"])
    )
    check(
        mr.returncode != 0 and "multiple registrations" in mr.stdout,
        f"multi-reg without #name should fail: {mr.stdout}",
    )
    # With #name succeeds with 0 edits
    mr2 = run(
        "spec",
        "apply",
        f"{nav_ros}#{first_nav['name']}",
        "--edits",
        "--json",
        "--root",
        str(ekf_root),
        stdin=json.dumps(first_nav["spec"]),
    )
    check(mr2.returncode == 0 and json.loads(mr2.stdout)["edits"] == [], f"multi-reg with #name failed: {mr2.stdout}")

    # --stdin-files with unsaved buffer
    env_payload = {"spec": shown_spec, "files": {alg_rel: alg_path.read_text(encoding="utf-8")}, "renames": []}
    sr_in = run(
        "spec",
        "apply",
        f"{alg_rel}#FilterUtf8",
        "--edits",
        "--json",
        "--stdin-files",
        "--root",
        str(p_utf8),
        stdin=json.dumps(env_payload),
    )
    check(
        sr_in.returncode == 0 and json.loads(sr_in.stdout)["edits"] == [], f"--stdin-files no-op failed: {sr_in.stdout}"
    )

    # Path traversal rejection
    tr_esc = run(
        "spec", "apply", "../escape.cpp", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(shown_spec)
    )
    check(
        tr_esc.returncode != 0 and json.loads(tr_esc.stdout)["level"] == "refused",
        f"path traversal should be refused: {tr_esc.stdout}",
    )

    # ---- 7. Ekf custom clause order, alias preservation, param-name preservation, public stub insertion ----
    ekf_copy = SCRATCH / "ekf_edit"
    if ekf_copy.exists():
        shutil.rmtree(ekf_copy)
    shutil.copytree(ekf_root, ekf_copy)
    ekf_rel = "algorithms/Ekf/Ekf.cpp"
    ekf_path = ekf_copy / ekf_rel
    ekf_spec = json.loads(run("spec", "show", f"{ekf_rel}#Ekf", "--json", cwd=ekf_copy).stdout)["items"][0]["spec"]
    ekf_new = copy.deepcopy(ekf_spec)
    ekf_new["inputs"].append({"name": "bias", "type": {"id": "fw/float64"}, "role": "latest"})
    for h in ekf_new["handlers"]:
        if h["method"] == "on_odom":
            h.setdefault("uses", []).append({"port": "bias"})
    ekf_new["handlers"].append({"kind": "cleanup", "method": "on_cleanup"})
    ekf_new["options"] = {"threads": 2}

    er = run("spec", "apply", f"{ekf_rel}#Ekf", "--json", cwd=ekf_copy, stdin=json.dumps(ekf_new))
    check(er.returncode == 0, f"Ekf apply failed: out={er.stdout} err={er.stderr}")
    if er.returncode == 0:
        edata = json.loads(er.stdout)
        check(edata["level"] == "auto", f"Ekf edit should be auto, got {edata}")
        ekf_after = ekf_path.read_text(encoding="utf-8")
        # Custom clause order: ON_ACTIVATE still precedes ON("imu")
        check(
            ekf_after.index("ON_ACTIVATE(&Ekf::on_activate)") < ekf_after.index('ON(("imu"'),
            "Ekf custom clause order broken",
        )
        # Untouched aliases, chrono literal, and clauses preserved byte-for-byte
        check('("pose", PoseWithCovarianceStamped)' in ekf_after, "Ekf PoseWithCovarianceStamped alias lost")
        check('("status", EkfStatus)' in ekf_after, "Ekf EkfStatus alias lost")
        check(
            'ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status"))' in ekf_after,
            "Ekf ON_PERIOD(20ms) changed",
        )
        check(
            'ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params"))'
            in ekf_after,
            "Ekf untouched ON(gps) changed",
        )
        # Preserved user param names (o, p) in on_odom + appended bias
        check(
            "void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p, const double& bias)"
            in ekf_after,
            f"Ekf on_odom signature should preserve user param names: {ekf_after}",
        )
        # New on_cleanup stub inserted BEFORE private: so it is public
        check(
            "void on_cleanup()" in ekf_after and ekf_after.index("void on_cleanup()") < ekf_after.index("  private:"),
            "Ekf on_cleanup stub not inserted in public section before private:",
        )
        check(
            "ON_CLEANUP(&Ekf::on_cleanup)" in ekf_after and "OPTIONS(THREADS(2))" in ekf_after,
            "Ekf new clauses missing",
        )
        # Shown again and applied unchanged: edited Ekf
        ekf_re = json.loads(run("spec", "show", f"{ekf_rel}#Ekf", "--json", cwd=ekf_copy).stdout)["items"][0]["spec"]
        ekf_noop = json.loads(
            run("spec", "apply", f"{ekf_rel}#Ekf", "--edits", "--json", cwd=ekf_copy, stdin=json.dumps(ekf_re)).stdout
        )
        check(ekf_noop["edits"] == [], f"an unchanged spec changed something after editing Ekf: {ekf_noop}")

    # ---- 8. Function block edit + new ROS type (#include + CMakeLists.txt + package.xml) + compile ----
    p_fn = make_project("fn_edit")
    fn_spec = {
        "fw_spec": "1.3",
        "kind": "algorithm",
        "name": "ScaleFn",
        "form": "function",
        "inputs": [{"name": "x", "type": {"id": "fw/float64"}, "role": "trigger"}],
        "outputs": [{"name": "y", "type": {"id": "fw/float64"}}],
    }
    r = run("scaffold", "--spec", "-", "--json", cwd=p_fn, stdin=json.dumps(fn_spec))
    assert r.returncode == 0, r.stderr
    fn_rel = json.loads(r.stdout)["wrote"][0]
    fn_path = p_fn / fn_rel
    # Customize param name and add UTF-8 Traditional Chinese comment
    fn_src = "// 繁體中文註解：測試 UTF-8 欄號換算\n" + fn_path.read_text(encoding="utf-8").replace(
        "const double& x", "const double& val"
    )
    fn_src = fn_src.replace("// TODO: the block's work", "y = val * 2.0;")
    fn_path.write_text(fn_src, encoding="utf-8")

    fn_shown = json.loads(run("spec", "show", f"{fn_rel}#ScaleFn", "--json", cwd=p_fn).stdout)["items"][0]["spec"]
    fn_new = copy.deepcopy(fn_shown)
    fn_new["inputs"].append({"name": "imu", "type": {"id": "sensor_msgs/msg/Imu"}, "role": "latest"})
    fn_new["outputs"].append({"name": "dbg", "type": {"id": "fw/float64"}})
    fr = run("spec", "apply", f"{fn_rel}#ScaleFn", "--json", cwd=p_fn, stdin=json.dumps(fn_new))
    check(fr.returncode == 0, f"ScaleFn apply failed: out={fr.stdout} err={fr.stderr}")
    if fr.returncode == 0:
        fdata = json.loads(fr.stdout)
        check(fdata["level"] == "auto", f"ScaleFn edit should be auto: {fdata}")
        fn_after = fn_path.read_text(encoding="utf-8")
        check("// 繁體中文註解：測試 UTF-8 欄號換算" in fn_after, "ScaleFn Chinese comment lost")
        check(
            "void ScaleFn(const double& val, const sensor_msgs::msg::Imu& imu, double& y, double& dbg)" in fn_after,
            f"ScaleFn signature did not preserve 'val' or add new params: {fn_after}",
        )
        check(
            "#include <sensor_msgs/msg/imu.hpp>" in fn_after,
            "ScaleFn missing auto-added #include <sensor_msgs/msg/imu.hpp>",
        )
        check(
            "find_package(sensor_msgs REQUIRED)" in (p_fn / "CMakeLists.txt").read_text(encoding="utf-8"),
            "ScaleFn did not update CMakeLists.txt with sensor_msgs",
        )
        check(
            "<depend>sensor_msgs</depend>" in (p_fn / "package.xml").read_text(encoding="utf-8"),
            "ScaleFn did not update package.xml with sensor_msgs",
        )
        ok, err = compiles(fn_path, p_fn)
        check(ok, f"edited ScaleFn failed to compile: {err}")

        # A type of fw's own that is not in fw/fw.hpp: its header and its library
        spec = spec_of(f"{fn_rel}#ScaleFn", p_fn)
        spec["inputs"].append({"name": "tf", "type": {"id": "fw/TfBuffer"}, "role": "latest"})
        fn_after = applied(fn_path, f"{fn_rel}#ScaleFn", p_fn, spec, "ScaleFn takes fw::TfBuffer")
        check('#include "fw/ros/tf.hpp"' in fn_after, f"ScaleFn does not include fw::TfBuffer's header: {fn_after}")
        cmake = (p_fn / "CMakeLists.txt").read_text(encoding="utf-8")
        check("fw_add_blocks(LIBRARIES fw::ros ${sensor_msgs_TARGETS} fw::tf)" in cmake, f"ScaleFn: fw::tf: {cmake}")

    # ---- 9. Class block add trigger input + ON_PERIOD handler (<chrono> + stubs) + compile ----
    p_cls = make_project("cls_edit")
    cls_spec = {
        "fw_spec": "1.3",
        "kind": "algorithm",
        "name": "GainCls",
        "form": "class",
        "inputs": [{"name": "in", "type": {"id": "fw/float64"}, "role": "trigger"}],
        "outputs": [{"name": "out", "type": {"id": "fw/float64"}}],
        "handlers": [{"kind": "data", "method": "on_in", "triggers": ["in"], "emits": ["out"]}],
    }
    r = run("scaffold", "--spec", "-", "--json", cwd=p_cls, stdin=json.dumps(cls_spec))
    assert r.returncode == 0, r.stderr
    cls_rel = json.loads(r.stdout)["wrote"][0]
    cls_path = p_cls / cls_rel
    cls_shown = json.loads(run("spec", "show", f"{cls_rel}#GainCls", "--json", cwd=p_cls).stdout)["items"][0]["spec"]
    cls_new = copy.deepcopy(cls_shown)
    cls_new["inputs"].append({"name": "aux", "type": {"id": "fw/float64"}, "role": "trigger"})
    cls_new.setdefault("handlers", []).append(
        {"kind": "data", "method": "on_aux", "triggers": ["aux"], "emits": ["out"]}
    )
    cls_new["handlers"].append({"kind": "period", "method": "on_period", "period": 50_000_000, "emits": ["out"]})
    cr2 = run("spec", "apply", f"{cls_rel}#GainCls", "--json", cwd=p_cls, stdin=json.dumps(cls_new))
    check(cr2.returncode == 0, f"GainCls apply failed: out={cr2.stdout} err={cr2.stderr}")
    if cr2.returncode == 0:
        cls_after = cls_path.read_text(encoding="utf-8")
        check("#include <chrono>" in cls_after, "GainCls missing auto-added #include <chrono>")
        check(
            "void on_aux(const double& aux, fw::Optional<double>& out)" in cls_after,
            f"GainCls missing on_aux stub: {cls_after}",
        )
        check("void on_period(fw::Optional<double>& out)" in cls_after, f"GainCls missing on_period stub: {cls_after}")
        ok, err = compiles(cls_path, p_cls)
        check(ok, f"edited GainCls failed to compile: {err}")
        cls_re = json.loads(run("spec", "show", f"{cls_rel}#GainCls", "--json", cwd=p_cls).stdout)["items"][0]["spec"]
        cls_noop = json.loads(
            run("spec", "apply", f"{cls_rel}#GainCls", "--edits", "--json", cwd=p_cls, stdin=json.dumps(cls_re)).stdout
        )
        check(cls_noop["edits"] == [], f"an unchanged spec changed something after editing GainCls: {cls_noop}")

    # ---- 10. overload protection (never touch overloaded method) ----
    p_ov = make_project("overload_edit")
    ov_dir = p_ov / "algorithms" / "Overloaded"
    ov_dir.mkdir(parents=True)
    ov_rel = "algorithms/Overloaded/Overloaded.cpp"
    ov_path = p_ov / ov_rel
    ov_src = """#include "fw/fw.hpp"

namespace {
class Overloaded {
  public:
    void on_in(const double& in, fw::Optional<double>& out) { out = in; }
    void on_in(int helper) { (void)helper; }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Overloaded,
    OUTPUTS(("out", double)),
    ON(("in", double, trigger), &Overloaded::on_in, EMITS("out")));
"""
    ov_path.write_text(ov_src, encoding="utf-8")
    ov_shown = json.loads(run("spec", "show", f"{ov_rel}#Overloaded", "--json", cwd=p_ov).stdout)["items"][0]["spec"]
    ov_new = copy.deepcopy(ov_shown)
    ov_new["inputs"].append({"name": "k", "type": {"id": "fw/float64"}, "role": "latest"})
    ov_new["handlers"][0]["uses"] = [{"port": "k"}]
    ovr = run("spec", "apply", f"{ov_rel}#Overloaded", "--json", cwd=p_ov, stdin=json.dumps(ov_new))
    check(ovr.returncode == 0, f"Overloaded apply failed: out={ovr.stdout} err={ovr.stderr}")
    if ovr.returncode == 0:
        ovdata = json.loads(ovr.stdout)
        check(ovdata["level"] == "listed", f"Overloaded method must downgrade to listed: {ovdata}")
        check(
            any("overloaded" in t["message"] for t in ovdata["todo"]),
            f"Overloaded todo missing reason: {ovdata['todo']}",
        )
        ov_after = ov_path.read_text(encoding="utf-8")
        # Both overloaded declarations must be completely untouched!
        check(
            "void on_in(const double& in, fw::Optional<double>& out) { out = in; }" in ov_after,
            "Overloaded on_in(double) was unexpectedly modified!",
        )
        check(
            "void on_in(int helper) { (void)helper; }" in ov_after, "Overloaded on_in(int) was unexpectedly modified!"
        )

    # ---- 11. port deletion keeps method body + trigger<->latest swap compiles ----
    p_l2 = make_project("level2_edit")
    l2_spec = {
        "fw_spec": "1.3",
        "kind": "algorithm",
        "name": "SwapAlg",
        "form": "class",
        "inputs": [
            {"name": "in", "type": {"id": "fw/float64"}, "role": "trigger"},
            {"name": "gain", "type": {"id": "fw/float64"}, "role": "latest"},
        ],
        "outputs": [{"name": "out", "type": {"id": "fw/float64"}}],
        "handlers": [
            {"kind": "data", "method": "on_in", "triggers": ["in"], "uses": [{"port": "gain"}], "emits": ["out"]}
        ],
    }
    r = run("scaffold", "--spec", "-", "--json", cwd=p_l2, stdin=json.dumps(l2_spec))
    assert r.returncode == 0, r.stderr
    l2_rel = json.loads(r.stdout)["wrote"][0]
    l2_path = p_l2 / l2_rel
    # Put a distinctive marker inside on_in body to see that method bodies are never deleted
    l2_path.write_text(
        l2_path.read_text(encoding="utf-8").replace("// TODO: the handler's work", "// KEEP_THIS_BODY_MARKER"),
        encoding="utf-8",
    )
    l2_shown = json.loads(run("spec", "show", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2).stdout)["items"][0]["spec"]

    # 11a) Swap gain latest -> trigger (and drop gain from on_in's uses)
    l2_swap = copy.deepcopy(l2_shown)
    for inp in l2_swap["inputs"]:
        if inp["name"] == "gain":
            inp["role"] = "trigger"
    l2_swap["handlers"][0]["uses"] = []
    l2_swap["handlers"].append({"kind": "data", "method": "on_gain", "triggers": ["gain"], "emits": ["out"]})
    sr_swap = run("spec", "apply", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2, stdin=json.dumps(l2_swap))
    check(sr_swap.returncode == 0, f"SwapAlg trigger<->latest apply failed: out={sr_swap.stdout} err={sr_swap.stderr}")
    if sr_swap.returncode == 0:
        sdata = json.loads(sr_swap.stdout)
        check(
            sdata["level"] == "listed" and len(sdata["todo"]) >= 1, f"SwapAlg swap should be listed with todo: {sdata}"
        )
        l2_after = l2_path.read_text(encoding="utf-8")
        check("// KEEP_THIS_BODY_MARKER" in l2_after, "SwapAlg method body marker was lost!")
        check("void on_gain(const double& gain, fw::Optional<double>& out)" in l2_after, "SwapAlg missing on_gain stub")
        ok, err = compiles(l2_path, p_l2)
        check(ok, f"SwapAlg after latest->trigger swap failed to compile: {err}")

    # 11b) Delete trigger port 'gain' -> handler clause removed, method body KEPT, level == listed
    l2_del = copy.deepcopy(
        json.loads(run("spec", "show", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2).stdout)["items"][0]["spec"]
    )
    l2_del["inputs"] = [i for i in l2_del["inputs"] if i["name"] != "gain"]
    l2_del["handlers"] = [h for h in l2_del["handlers"] if h["method"] != "on_gain"]
    sr_del = run("spec", "apply", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2, stdin=json.dumps(l2_del))
    check(sr_del.returncode == 0, f"SwapAlg delete port apply failed: out={sr_del.stdout} err={sr_del.stderr}")
    if sr_del.returncode == 0:
        ddata = json.loads(sr_del.stdout)
        check(ddata["level"] == "listed" and len(ddata["todo"]) >= 1, f"SwapAlg delete should be listed: {ddata}")
        l2_del_after = l2_path.read_text(encoding="utf-8")
        check("void on_gain(" in l2_del_after, "deleting a handler or a port must never delete a method body")
        check('ON(("gain"' not in l2_del_after, "Removed ON(gain) clause still present")
        ok, err = compiles(l2_path, p_l2)
        check(ok, f"SwapAlg after deleting gain port failed to compile: {err}")

    # =========================================================================
    # Struct partial rewrites (params, hardware, type, enum, msg, service, file_validator)
    #       + fw scaffold --spec - --edits --json --stdin-files
    # =========================================================================
    p_st = make_project("struct_edits_2b3")

    # 12) params: sync dual defaults (member initializer + DEFAULT), add grouped field, preserve Chinese comment + compile + applied unchanged
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "params",
                "name": "FilterParams",
                "fields": [
                    {"name": "alpha", "type": "float64", "default": 0.5, "min": 0.0, "max": 1.0, "desc": "smoothing"},
                    {"name": "enabled", "type": "bool", "default": True},
                ],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold FilterParams failed: {r.stderr}")
    fp_rel = "params/filter_params.hpp"
    fp_path = p_st / fp_rel
    fp_orig = fp_path.read_text(encoding="utf-8")
    # Inject a UTF-8 Chinese inline comment on the untouched 'enabled' member
    fp_path.write_text(fp_orig.replace("bool enabled = true;", "bool enabled = true;  // 啟用濾波器"), encoding="utf-8")
    fp_spec = json.loads(run("spec", "show", f"{fp_rel}#FilterParams", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    fp_spec["fields"][0]["default"] = 0.25
    fp_spec["fields"].append(
        {
            "name": "cutoff_hz",
            "type": "float64",
            "default": 10.0,
            "min": 1.0,
            "max": 100.0,
            "unit": "Hz",
            "desc": "cutoff frequency",
            "key": "cutoff",
            "group": "tuning",
        }
    )
    fp_spec["groups"] = [{"name": "tuning", "persist": "never", "apply_immediate": True}]
    sr_fp = run("spec", "apply", f"{fp_rel}#FilterParams", "--json", cwd=p_st, stdin=json.dumps(fp_spec))
    check(sr_fp.returncode == 0, f"FilterParams apply failed: out={sr_fp.stdout} err={sr_fp.stderr}")
    if sr_fp.returncode == 0:
        fp_after = fp_path.read_text(encoding="utf-8")
        check("double alpha = 0.25;" in fp_after, f"FilterParams member default not updated: {fp_after}")
        check("DEFAULT(0.25)" in fp_after, f"FilterParams DEFAULT not updated: {fp_after}")
        check(
            "bool enabled = true;  // 啟用濾波器" in fp_after,
            "FilterParams Chinese comment on untouched member was lost",
        )
        check('GROUP("tuning", PERSIST(never), APPLY(immediate)' in fp_after, "FilterParams GROUP missing")
        check('KEY("cutoff")' in fp_after and 'UNIT("Hz")' in fp_after, "FilterParams KEY/UNIT missing")
        ok, err = compiles(fp_path, p_st)
        check(ok, f"FilterParams failed to compile: {err}")
        # Shown again and applied unchanged
        fp_round = json.loads(run("spec", "show", f"{fp_rel}#FilterParams", "--json", cwd=p_st).stdout)["items"][0][
            "spec"
        ]
        rr = run("spec", "apply", f"{fp_rel}#FilterParams", "--edits", "--json", cwd=p_st, stdin=json.dumps(fp_round))
        check(
            rr.returncode == 0 and json.loads(rr.stdout)["edits"] == [],
            f"FilterParams changed when applied unchanged after the edit: {rr.stdout}",
        )

    # 13) params dual-default mismatch: refuse editing mismatched default; allow editing unrelated desc
    mis_rel = "params/mismatch_params.hpp"
    mis_path = p_st / mis_rel
    mis_text = (
        "#pragma once\n"
        '#include "fw/fw.hpp"\n'
        "namespace proj {\n"
        "struct MismatchParams {\n"
        "    double gain = 1.0;\n"
        "    int mode = 0;\n"
        "};\n"
        "}  // namespace proj\n\n"
        "FW_PARAMS(proj::MismatchParams,\n"
        "          FIELD(gain, DEFAULT(2.0)),\n"
        "          FIELD(mode, DEFAULT(0)))\n"
    )
    mis_path.write_text(mis_text, encoding="utf-8")
    mis_spec = json.loads(run("spec", "show", f"{mis_rel}#MismatchParams", "--json", cwd=p_st).stdout)["items"][0][
        "spec"
    ]
    mis_bad = copy.deepcopy(mis_spec)
    mis_bad["fields"][0]["default"] = 3.0
    chk_bad = run("spec", "check", "--json", "--edit", f"{mis_rel}#MismatchParams", cwd=p_st, stdin=json.dumps(mis_bad))
    check(
        chk_bad.returncode != 0 and json.loads(chk_bad.stdout)["level"] == "refused",
        f"dual-default mismatch check should refuse: {chk_bad.stdout}",
    )
    ap_bad = run("spec", "apply", f"{mis_rel}#MismatchParams", "--json", cwd=p_st, stdin=json.dumps(mis_bad))
    check(
        ap_bad.returncode != 0 and json.loads(ap_bad.stdout)["level"] == "refused",
        f"dual-default mismatch apply should refuse: {ap_bad.stdout}",
    )
    check(mis_path.read_text(encoding="utf-8") == mis_text, "Refused dual-default mismatch modified file!")
    # Editing only desc of mismatched field (default unchanged) MUST succeed and preserve both values
    mis_ok = copy.deepcopy(mis_spec)
    mis_ok["fields"][0]["desc"] = "kept mismatch"
    ap_ok = run("spec", "apply", f"{mis_rel}#MismatchParams", "--json", cwd=p_st, stdin=json.dumps(mis_ok))
    check(
        ap_ok.returncode == 0 and json.loads(ap_ok.stdout)["level"] == "auto",
        f"Editing desc of mismatched field should succeed: out={ap_ok.stdout} err={ap_ok.stderr}",
    )
    check(
        "double gain = 1.0;" in mis_path.read_text(encoding="utf-8")
        and "DEFAULT(2.0)" in mis_path.read_text(encoding="utf-8"),
        "Unchanged mismatched default was altered when only desc changed!",
    )

    # 14) hardware: add field with UNIT/DESC, remove field, preserve Chinese comment + compile + applied unchanged
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "hardware",
                "name": "DriveHw",
                "fields": [
                    {"name": "wheel_radius", "type": "float64", "unit": "m"},
                    {"name": "old_limit", "type": "float64", "unit": "m/s"},
                ],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold DriveHw failed: {r.stderr}")
    hw_rel = "params/drive_hw.hpp"
    hw_path = p_st / hw_rel
    hw_path.write_text(hw_path.read_text(encoding="utf-8").replace("// m", "// 輪半徑 (m)"), encoding="utf-8")
    hw_spec = json.loads(run("spec", "show", f"{hw_rel}#DriveHw", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    hw_spec["fields"] = [
        hw_spec["fields"][0],
        {"name": "max_omega", "type": "float64", "unit": "rad/s", "desc": "max wheel rate"},
    ]
    sr_hw = run("spec", "apply", f"{hw_rel}#DriveHw", "--json", cwd=p_st, stdin=json.dumps(hw_spec))
    check(sr_hw.returncode == 0, f"DriveHw apply failed: out={sr_hw.stdout} err={sr_hw.stderr}")
    if sr_hw.returncode == 0:
        hw_after = hw_path.read_text(encoding="utf-8")
        check("// 輪半徑 (m)" in hw_after, "DriveHw Chinese comment on surviving member was lost")
        check(
            "old_limit" not in hw_after and "max_omega" in hw_after and 'UNIT("rad/s")' in hw_after,
            f"DriveHw edit mismatch: {hw_after}",
        )
        ok, err = compiles(hw_path, p_st)
        check(ok, f"DriveHw failed to compile: {err}")

    # 15) type: FW_COW_TYPE + FW_TILE_TYPE sync on reorder/add + adding view & store creates types/<snake>.cpp + compile
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "type",
                "name": "GridTile",
                "cow": True,
                "tile": "checked",
                "fields": [
                    {"name": "x", "type": "float64", "init": 0.0},
                    {"name": "y", "type": "float64", "init": 0.0},
                ],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold GridTile failed: {r.stderr}")
    gt_rel = "types/grid_tile.hpp"
    gt_path = p_st / gt_rel
    gt_spec = json.loads(run("spec", "show", f"{gt_rel}#GridTile", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    gt_spec["fields"] = [
        gt_spec["fields"][1],
        gt_spec["fields"][0],
        {"name": "z", "type": "float64", "init": 1.0},
    ]
    gt_spec["store"] = True
    gt_spec["view"] = {"msg": {"id": "std_msgs/msg/Float64"}, "fn": "proj::tile_view"}
    sr_gt = run("spec", "apply", f"{gt_rel}#GridTile", "--json", cwd=p_st, stdin=json.dumps(gt_spec))
    check(sr_gt.returncode == 0, f"GridTile apply failed: out={sr_gt.stdout} err={sr_gt.stderr}")
    if sr_gt.returncode == 0:
        gt_after = gt_path.read_text(encoding="utf-8")
        check("FW_COW_TYPE(proj::GridTile, y, x, z)" in gt_after, f"GridTile FW_COW_TYPE not synced: {gt_after}")
        check("FW_TILE_TYPE(GridTile, y, x, z)" in gt_after, f"GridTile FW_TILE_TYPE not synced: {gt_after}")
        check("VIEW(std_msgs::msg::Float64, &proj::tile_view)" in gt_after, f"GridTile VIEW missing: {gt_after}")
        check(
            "#include <filesystem>" in gt_after and "void fw_save(" in gt_after,
            f"GridTile store decl missing: {gt_after}",
        )
        gt_cpp = p_st / "types/grid_tile.cpp"
        check(gt_cpp.exists(), "GridTile types/grid_tile.cpp was not created!")
        if gt_cpp.exists():
            cpp_txt = gt_cpp.read_text(encoding="utf-8")
            check(
                "void tile_view(" in cpp_txt and "void fw_save(" in cpp_txt and "void fw_load(" in cpp_txt,
                f"GridTile .cpp missing stubs: {cpp_txt}",
            )
            ok, err = compiles(gt_cpp, p_st)
            check(ok, f"GridTile types/grid_tile.cpp failed to compile: {err}")
        # Removing store -> listed with todo (keeps .cpp bodies)
        gt_nostore = copy.deepcopy(
            json.loads(run("spec", "show", f"{gt_rel}#GridTile", "--json", cwd=p_st).stdout)["items"][0]["spec"]
        )
        gt_nostore.pop("store", None)
        sr_ns = run("spec", "apply", f"{gt_rel}#GridTile", "--edits", "--json", cwd=p_st, stdin=json.dumps(gt_nostore))
        check(
            sr_ns.returncode == 0
            and json.loads(sr_ns.stdout)["level"] == "listed"
            and len(json.loads(sr_ns.stdout)["todo"]) >= 1,
            f"Removing store should be listed with todo: {sr_ns.stdout}",
        )

    # 16) type: adding wire + adapter: true to existing type creates types/<snake>_ros.hpp, updates header + build files, compiles!
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "type",
                "name": "MyPose",
                "fields": [{"name": "x", "type": "float64", "init": 0.0}],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold MyPose failed: {r.stderr}")
    mp_rel = "types/my_pose.hpp"
    mp_path = p_st / mp_rel
    mp_spec = json.loads(run("spec", "show", f"{mp_rel}#MyPose", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    mp_spec["wire"] = {"id": "geometry_msgs/msg/Point"}
    mp_spec["adapter"] = True
    # First inspect --edits --json (dry run)
    sr_mp_dry = run("spec", "apply", f"{mp_rel}#MyPose", "--edits", "--json", cwd=p_st, stdin=json.dumps(mp_spec))
    check(
        sr_mp_dry.returncode == 0, f"MyPose wire+adapter --edits failed: out={sr_mp_dry.stdout} err={sr_mp_dry.stderr}"
    )
    if sr_mp_dry.returncode == 0:
        d = json.loads(sr_mp_dry.stdout)
        check(any(c["file"] == "types/my_pose_ros.hpp" for c in d["creates"]), f"MyPose missing _ros.hpp create: {d}")
        check(any(e["file"] == mp_rel for e in d["edits"]), f"MyPose missing header edit: {d}")
        check(any(e["file"] == "CMakeLists.txt" for e in d["edits"]), f"MyPose missing CMakeLists.txt edit: {d}")
        check(any(e["file"] == "package.xml" for e in d["edits"]), f"MyPose missing package.xml edit: {d}")
        check(not (p_st / "types/my_pose_ros.hpp").exists(), "--edits must not write to disk!")
    # Now apply directly & compile
    sr_mp = run("spec", "apply", f"{mp_rel}#MyPose", "--json", cwd=p_st, stdin=json.dumps(mp_spec))
    check(sr_mp.returncode == 0, f"MyPose wire+adapter apply failed: out={sr_mp.stdout} err={sr_mp.stderr}")
    if sr_mp.returncode == 0:
        check((p_st / "types/my_pose_ros.hpp").exists(), "types/my_pose_ros.hpp not created")
        mp_after = mp_path.read_text(encoding="utf-8")
        check('#include "types/my_pose_ros.hpp"' in mp_after, f"MyPose missing _ros.hpp include: {mp_after}")
        check(
            'FW_REGISTER_TYPE(proj::MyPose, "proj/MyPose", geometry_msgs::msg::Point)' in mp_after,
            f"MyPose FW_REGISTER_TYPE not updated: {mp_after}",
        )
        ok, err = compiles(mp_path, p_st)
        check(ok, f"MyPose with generated TypeAdapter failed to compile: {err}")

    # 17) enum: add/reorder enumerators, preserve Chinese comment + compile + applied unchanged
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "enum",
                "name": "DriveMode",
                "values": ["Idle", "Auto"],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold DriveMode failed: {r.stderr}")
    en_rel = "types/drive_mode.hpp"
    en_path = p_st / en_rel
    en_path.write_text(
        en_path.read_text(encoding="utf-8").replace("enum class DriveMode", "// 駕駛模式\nenum class DriveMode"),
        encoding="utf-8",
    )
    en_spec = json.loads(run("spec", "show", f"{en_rel}#DriveMode", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    en_spec["values"] = ["Idle", "Manual", "Auto", "EStop"]
    sr_en = run("spec", "apply", f"{en_rel}#DriveMode", "--json", cwd=p_st, stdin=json.dumps(en_spec))
    check(sr_en.returncode == 0, f"DriveMode apply failed: out={sr_en.stdout} err={sr_en.stderr}")
    if sr_en.returncode == 0:
        en_after = en_path.read_text(encoding="utf-8")
        check(
            "// 駕駛模式" in en_after and "Idle, Manual, Auto, EStop" in en_after,
            f"DriveMode edit mismatch: {en_after}",
        )
        ok, err = compiles(en_path, p_st)
        check(ok, f"DriveMode failed to compile: {err}")

    # 18) msg: edit fields & constants, preserve Chinese comments, update CMakeLists.txt & package.xml + applied unchanged
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "msg",
                "name": "Telemetry",
                "constants": [{"name": "OK", "type": "uint8", "value": 0}],
                "fields": [{"name": "voltage", "type": "float64"}],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold Telemetry.msg failed: {r.stderr}")
    mg_rel = "msg/Telemetry.msg"
    mg_path = p_st / mg_rel
    mg_path.write_text("# 遙測訊息\nuint8 OK=0\n\nfloat64 voltage  # 電池電壓\n", encoding="utf-8")
    mg_spec = json.loads(run("spec", "show", f"{mg_rel}#Telemetry", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    mg_spec["constants"].append({"name": "WARN", "type": "uint8", "value": 1})
    mg_spec["fields"].append({"name": "imu", "type": "sensor_msgs/Imu"})
    sr_mg = run("spec", "apply", f"{mg_rel}#Telemetry", "--json", cwd=p_st, stdin=json.dumps(mg_spec))
    check(sr_mg.returncode == 0, f"Telemetry.msg apply failed: out={sr_mg.stdout} err={sr_mg.stderr}")
    if sr_mg.returncode == 0:
        mg_after = mg_path.read_text(encoding="utf-8")
        check(
            "# 遙測訊息" in mg_after and "float64 voltage  # 電池電壓" in mg_after,
            f"Telemetry.msg comments lost: {mg_after}",
        )
        check(
            "uint8 WARN=1" in mg_after and "sensor_msgs/Imu imu" in mg_after, f"Telemetry.msg edits missing: {mg_after}"
        )
        check(
            "sensor_msgs" in (p_st / "CMakeLists.txt").read_text(encoding="utf-8"),
            "Telemetry.msg didn't update CMakeLists.txt",
        )
        check(
            "<depend>sensor_msgs</depend>" in (p_st / "package.xml").read_text(encoding="utf-8"),
            "Telemetry.msg didn't update package.xml",
        )

    # 19) service: edit nested Request & Response fields + compile + applied unchanged
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "service",
                "name": "Calibrate",
                "request": [{"name": "samples", "type": "int32", "init": 10}],
                "response": [{"name": "ok", "type": "bool", "init": False}],
            }
        ),
    )
    check(r.returncode == 0, f"scaffold Calibrate service failed: {r.stderr}")
    sv_rel = "types/calibrate.hpp"
    sv_path = p_st / sv_rel
    sv_spec = json.loads(run("spec", "show", f"{sv_rel}#Calibrate", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    sv_spec["request"].append({"name": "label", "type": "string"})
    sv_spec["response"].append({"name": "score", "type": "float64", "init": 1.0})
    sr_sv = run("spec", "apply", f"{sv_rel}#Calibrate", "--json", cwd=p_st, stdin=json.dumps(sv_spec))
    check(sr_sv.returncode == 0, f"Calibrate service apply failed: out={sr_sv.stdout} err={sr_sv.stderr}")
    if sr_sv.returncode == 0:
        sv_after = sv_path.read_text(encoding="utf-8")
        check(
            "#include <string>" in sv_after and "std::string label;" in sv_after and "double score = 1.0;" in sv_after,
            f"Calibrate edit mismatch: {sv_after}",
        )
        ok, err = compiles(sv_path, p_st)
        check(ok, f"Calibrate service failed to compile: {err}")

    # 20) file_validator: changing function updates macro, inserts stub, keeps old body, level == listed, compiles
    r = run(
        "scaffold",
        "--spec",
        "-",
        "--json",
        cwd=p_st,
        stdin=json.dumps(
            {
                "fw_spec": "1.3",
                "kind": "file_validator",
                "name": "map_v1",
                "function": "check_v1",
            }
        ),
    )
    check(r.returncode == 0, f"scaffold file_validator failed: {r.stderr}")
    fv_rel = "types/map_v1_validator.cpp"
    fv_path = p_st / fv_rel
    fv_spec = json.loads(run("spec", "show", f"{fv_rel}#map_v1", "--json", cwd=p_st).stdout)["items"][0]["spec"]
    fv_spec["function"] = "check_v2"
    sr_fv = run("spec", "apply", f"{fv_rel}#map_v1", "--json", cwd=p_st, stdin=json.dumps(fv_spec))
    check(sr_fv.returncode == 0, f"file_validator apply failed: out={sr_fv.stdout} err={sr_fv.stderr}")
    if sr_fv.returncode == 0:
        fv_data = json.loads(sr_fv.stdout)
        check(
            fv_data["level"] == "listed" and len(fv_data["todo"]) >= 1,
            f"file_validator change should be listed: {fv_data}",
        )
        fv_after = fv_path.read_text(encoding="utf-8")
        check(
            "check_v1(" in fv_after
            and "check_v2(" in fv_after
            and 'FW_REGISTER_FILE_VALIDATOR("map_v1", &check_v2)' in fv_after,
            f"file_validator edit mismatch: {fv_after}",
        )
        ok, err = compiles(fv_path, p_st)
        check(ok, f"file_validator failed to compile: {err}")

    # ... and a spec that does not name the function keeps the file's, whatever fw would name it
    fv_before = fv_path.read_text(encoding="utf-8")
    del fv_spec["function"]
    sr_fv = run("spec", "apply", f"{fv_rel}#map_v1", "--json", cwd=p_st, stdin=json.dumps(fv_spec))
    check(
        json.loads(sr_fv.stdout)["level"] == "auto" and fv_path.read_text(encoding="utf-8") == fv_before,
        f"a file_validator's function that the spec leaves out stays: {sr_fv.stdout}",
    )

    # 21) fw scaffold --spec - --edits --json --stdin-files: writes nothing, gives the files to create and the build edits
    p_sc = make_project("scaffold_edits_2b3")
    unsaved_cmake = (p_sc / "CMakeLists.txt").read_text(encoding="utf-8") + "\n# unsaved comment\n"
    sc_env = {
        "spec": {
            "fw_spec": "1.3",
            "kind": "algorithm",
            "name": "ImuNorm",
            "inputs": [{"name": "imu", "type": {"id": "sensor_msgs/msg/Imu"}, "role": "trigger"}],
            "outputs": [{"name": "norm", "type": {"id": "fw/float64"}}],
        },
        "files": {"CMakeLists.txt": unsaved_cmake},
    }
    sr_sc = run(
        "scaffold", "--spec", "-", "--edits", "--json", "--stdin-files", "--root", str(p_sc), stdin=json.dumps(sc_env)
    )
    check(sr_sc.returncode == 0, f"scaffold --edits failed: out={sr_sc.stdout} err={sr_sc.stderr}")
    if sr_sc.returncode == 0:
        scd = json.loads(sr_sc.stdout)
        check(scd["fw_spec_apply"] == 1 and scd["level"] == "auto", f"scaffold --edits format wrong: {scd}")
        check(
            any(c["file"] == "algorithms/ImuNorm/ImuNorm.cpp" for c in scd["creates"]),
            f"scaffold --edits missing create: {scd}",
        )
        check(
            any(e["file"] == "CMakeLists.txt" for e in scd["edits"]),
            f"scaffold --edits missing CMakeLists.txt edit: {scd}",
        )
        check(
            any(e["file"] == "package.xml" for e in scd["edits"]), f"scaffold --edits missing package.xml edit: {scd}"
        )
        check(len(scd.get("added", [])) >= 2, f"scaffold --edits missing added summary: {scd}")
        check(not (p_sc / "algorithms/ImuNorm/ImuNorm.cpp").exists(), "scaffold --edits must NOT write to disk!")

    check_lost_inputs()
    check_lost_handlers()
    check_sync_groups()
    check_stop_outputs()
    finish()


if __name__ == "__main__":
    main()
