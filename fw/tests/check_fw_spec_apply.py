#!/usr/bin/env python3
"""fw spec check --edit and fw spec apply (block editor plan 2b.1):
  check_fw_spec_apply.py <fw> <scratch dir> <fw's source folder>

Verifies:
- Oracle 4: applying an unchanged spec from `fw spec show` yields 0 edits, level == "auto",
  and byte-identical files across EVERY readable registration in ekf_nav, rules_pkg,
  sample_ros_pkg, and all generated specs in spec_cases.py (including UTF-8 Chinese comments).
- BE7 Level 3 refusals: kind change, block/type name change, type id change, function<->class
  form switch -> level == "refused", 0 edits, non-zero exit.
- BE7 Level 2 classification: removing a port and swapping trigger<->latest on a class block
  -> level == "listed" with non-empty todo.
- Multi-registration #<name> disambiguation, --stdin-files, and path-traversal rejection.
"""
import copy
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from spec_cases import FILES, SPECS  # noqa: E402

FW, SCRATCH, SOURCE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
CXX = sys.argv[4] if len(sys.argv) > 4 else None
INCLUDE = sys.argv[5] if len(sys.argv) > 5 else None
failures = []


def ros_includes():
    out = []
    for prefix in os.environ.get("AMENT_PREFIX_PATH", "").split(":"):
        d = os.path.join(prefix, "include")
        if prefix and os.path.isdir(d):
            out += [os.path.join(d, x) for x in sorted(os.listdir(d)) if os.path.isdir(os.path.join(d, x))]
    return out


def compiles(path, root):
    if not CXX or not INCLUDE:
        return True, ""
    r = subprocess.run(
        [CXX, "-std=c++17", "-fsyntax-only", "-I", INCLUDE, "-I", str(root), *["-I" + i for i in ros_includes()], str(path)],
        capture_output=True,
        text=True,
        timeout=180,
    )
    return r.returncode == 0, r.stderr[-1500:]


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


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


def check_oracle4_project(proj_root, label):
    """Run Oracle 4 on every readable registration returned by `fw spec list --json`."""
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
            check(cdata.get("level") == "auto", f"{label} {target}: check --edit level={cdata.get('level')} (expected auto)")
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
    q = make_project(f"oracle4_{pkg_name}")
    for sub in ("algorithms", "drivers", "devices", "types", "params", "filesystem"):
        if (q / sub).exists():
            shutil.rmtree(q / sub)
        if (SOURCE / "tests" / pkg_name / sub).exists():
            shutil.copytree(SOURCE / "tests" / pkg_name / sub, q / sub)
    return q


def main():
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    SCRATCH.mkdir(parents=True)

    # ---- 1. Oracle 4 across ekf_nav, rules_pkg, sample_ros_pkg ----
    ekf_count = check_oracle4_project(SOURCE / "examples" / "ekf_nav", "ekf_nav")
    rules_count = check_oracle4_project(copy_test_pkg("rules_pkg"), "rules_pkg")
    ros_count = check_oracle4_project(copy_test_pkg("sample_ros_pkg"), "sample_ros_pkg")
    print(f"Oracle 4 real projects: ekf_nav={ekf_count}, rules_pkg={rules_count}, sample_ros_pkg={ros_count}")

    # ---- 2. Oracle 4 across all spec_cases.py generated specs ----
    proj = make_project("spec_cases_oracle4")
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
    cases_count = check_oracle4_project(proj, "spec_cases")
    print(f"Oracle 4 spec_cases: scaffolded={scaffolded}, checked={cases_count}")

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

    shown_spec = json.loads(run("spec", "show", f"{alg_rel}#FilterUtf8", "--json", cwd=p_utf8).stdout)["items"][0]["spec"]
    ar = run("spec", "apply", f"{alg_rel}#FilterUtf8", cwd=p_utf8, stdin=json.dumps(shown_spec))
    check(ar.returncode == 0, f"utf8 direct no-op apply failed: {ar.stderr}")
    check(alg_path.read_bytes() == orig_bytes, "utf8 direct no-op apply modified file bytes!")

    # ---- 4. BE7 Level 3 Refusals ----
    # 4a) Change block kind (algorithm -> driver)
    bad_kind = copy.deepcopy(shown_spec)
    bad_kind["kind"] = "driver"
    bad_kind.pop("inputs", None)
    bad_kind.pop("form", None)
    bad_kind.pop("handlers", None)
    for cmd in (["spec", "check", "--json", "--edit", f"{alg_rel}#FilterUtf8"],
                ["spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json"]):
        res = run(*cmd, "--root", str(p_utf8), stdin=json.dumps(bad_kind))
        data = json.loads(res.stdout)
        check(res.returncode != 0 and data.get("level") == "refused", f"{cmd[1]} kind change should be refused: {data}")
        check(any(p.get("path") == "/kind" for p in data.get("problems", [])), f"{cmd[1]} kind refusal missing /kind: {data}")
        if cmd[1] == "apply":
            check(data.get("edits") == [], f"refused apply must emit 0 edits: {data}")

    # 4b) Change block name
    bad_name = copy.deepcopy(shown_spec)
    bad_name["name"] = "RenamedFilter"
    res = run("spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_name))
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused" and data.get("edits") == [], f"block rename should be refused: {data}")
    check(any(p.get("path") == "/name" for p in data.get("problems", [])), f"block rename missing /name: {data}")

    # 4c) Switch form (class -> function)
    bad_form = copy.deepcopy(shown_spec)
    bad_form["form"] = "function"
    bad_form.pop("handlers", None)
    bad_form["inputs"] = [{"name": "in", "type": {"id": "fw/float64"}, "role": "trigger"}]
    res = run("spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_form))
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused" and data.get("edits") == [], f"class->function should be refused: {data}")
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
    res = run("spec", "apply", f"{type_rel}#Pose2D", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_type_name))
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused", f"type rename should be refused: {data}")

    bad_type_id = copy.deepcopy(shown_type)
    bad_type_id["id"] = "proj/OtherPose"
    res = run("spec", "apply", f"{type_rel}#Pose2D", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(bad_type_id))
    data = json.loads(res.stdout)
    check(res.returncode != 0 and data.get("level") == "refused", f"type id change should be refused: {data}")

    # ---- 5. BE7 Level 2 Classification (via fw spec check --json --edit) ----
    # 5a) Removing an existing port -> listed + todo
    removed_port = copy.deepcopy(shown_spec)
    removed_port["inputs"] = [i for i in removed_port["inputs"] if i["name"] != "gain"]
    removed_port.pop("handlers", None)
    cr = run("spec", "check", "--json", "--edit", f"{alg_rel}#FilterUtf8", "--root", str(p_utf8), stdin=json.dumps(removed_port))
    data = json.loads(cr.stdout)
    check(cr.returncode == 0 and data.get("level") == "listed", f"removed port should be listed: {data}")
    check(len(data.get("todo", [])) >= 1, f"removed port should report todo: {data}")

    # 5b) Swapping trigger <-> latest on a class block -> listed + todo
    swapped_role = copy.deepcopy(shown_spec)
    for i in swapped_role["inputs"]:
        if i["name"] == "gain":
            i["role"] = "trigger"
    swapped_role.pop("handlers", None)
    cr = run("spec", "check", "--json", "--edit", f"{alg_rel}#FilterUtf8", "--root", str(p_utf8), stdin=json.dumps(swapped_role))
    data = json.loads(cr.stdout)
    check(cr.returncode == 0 and data.get("level") == "listed", f"latest->trigger swap should be listed: {data}")
    check(len(data.get("todo", [])) >= 1, f"latest->trigger swap should report todo: {data}")

    # ---- 6. Multi-registration disambiguation, --stdin-files, and path-traversal security ----
    ekf_root = SOURCE / "examples" / "ekf_nav"
    nav_ros = "algorithms/io/nav_ros.cpp"
    nav_items = json.loads(run("spec", "show", nav_ros, "--json", cwd=ekf_root).stdout)["items"]
    check(len(nav_items) > 1, "expected nav_ros.cpp to have multiple registrations")
    first_nav = nav_items[0]
    # Omitting #name on multi-reg file must fail
    mr = run("spec", "apply", nav_ros, "--edits", "--json", "--root", str(ekf_root), stdin=json.dumps(first_nav["spec"]))
    check(mr.returncode != 0 and "multiple registrations" in mr.stdout, f"multi-reg without #name should fail: {mr.stdout}")
    # With #name succeeds with 0 edits
    mr2 = run("spec", "apply", f"{nav_ros}#{first_nav['name']}", "--edits", "--json", "--root", str(ekf_root), stdin=json.dumps(first_nav["spec"]))
    check(mr2.returncode == 0 and json.loads(mr2.stdout)["edits"] == [], f"multi-reg with #name failed: {mr2.stdout}")

    # --stdin-files with unsaved buffer
    env_payload = {"spec": shown_spec, "files": {alg_rel: alg_path.read_text(encoding="utf-8")}, "renames": []}
    sr_in = run("spec", "apply", f"{alg_rel}#FilterUtf8", "--edits", "--json", "--stdin-files", "--root", str(p_utf8),
                stdin=json.dumps(env_payload))
    check(sr_in.returncode == 0 and json.loads(sr_in.stdout)["edits"] == [], f"--stdin-files no-op failed: {sr_in.stdout}")

    # Path traversal rejection
    tr_esc = run("spec", "apply", "../escape.cpp", "--edits", "--json", "--root", str(p_utf8), stdin=json.dumps(shown_spec))
    check(tr_esc.returncode != 0 and json.loads(tr_esc.stdout)["level"] == "refused", f"path traversal should be refused: {tr_esc.stdout}")

    # ---- 7. 2b.2: Ekf custom clause order, alias preservation, param-name preservation, public stub insertion ----
    ekf_copy = SCRATCH / "ekf_edit"
    if ekf_copy.exists():
        shutil.rmtree(ekf_copy)
    shutil.copytree(ekf_root, ekf_copy)
    ekf_rel = "algorithms/Ekf/Ekf.cpp"
    ekf_path = ekf_copy / ekf_rel
    ekf_before = ekf_path.read_text(encoding="utf-8")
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
        check(ekf_after.index("ON_ACTIVATE(&Ekf::on_activate)") < ekf_after.index('ON(("imu"'), "Ekf custom clause order broken")
        # Untouched aliases, chrono literal, and clauses preserved byte-for-byte
        check('("pose", PoseWithCovarianceStamped)' in ekf_after, "Ekf PoseWithCovarianceStamped alias lost")
        check('("status", EkfStatus)' in ekf_after, "Ekf EkfStatus alias lost")
        check("ON_PERIOD(20ms, &Ekf::on_period, EMITS(\"state\", \"pose\", \"status\"))" in ekf_after, "Ekf ON_PERIOD(20ms) changed")
        check('ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params"))' in ekf_after,
              "Ekf untouched ON(gps) changed")
        # Preserved user param names (o, p) in on_odom + appended bias
        check("void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p, const double& bias)" in ekf_after,
              f"Ekf on_odom signature should preserve user param names: {ekf_after}")
        # New on_cleanup stub inserted BEFORE private: so it is public
        check("void on_cleanup()" in ekf_after and ekf_after.index("void on_cleanup()") < ekf_after.index("  private:"),
              "Ekf on_cleanup stub not inserted in public section before private:")
        check("ON_CLEANUP(&Ekf::on_cleanup)" in ekf_after and "OPTIONS(THREADS(2))" in ekf_after,
              "Ekf new clauses missing")
        # Re-show + Oracle 4 no-op on edited Ekf
        ekf_re = json.loads(run("spec", "show", f"{ekf_rel}#Ekf", "--json", cwd=ekf_copy).stdout)["items"][0]["spec"]
        ekf_noop = json.loads(run("spec", "apply", f"{ekf_rel}#Ekf", "--edits", "--json", cwd=ekf_copy, stdin=json.dumps(ekf_re)).stdout)
        check(ekf_noop["edits"] == [], f"Oracle 4 failed after editing Ekf: {ekf_noop}")

    # ---- 8. 2b.2: Function block Level 1 edit + new ROS type (#include + CMakeLists.txt + package.xml) + compile ----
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
    fn_src = "// 繁體中文註解：測試 UTF-8 欄號換算\n" + fn_path.read_text(encoding="utf-8").replace("const double& x", "const double& val")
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
        check("void ScaleFn(const double& val, const sensor_msgs::msg::Imu& imu, double& y, double& dbg)" in fn_after,
              f"ScaleFn signature did not preserve 'val' or add new params: {fn_after}")
        check("#include <sensor_msgs/msg/imu.hpp>" in fn_after, "ScaleFn missing auto-added #include <sensor_msgs/msg/imu.hpp>")
        check("find_package(sensor_msgs REQUIRED)" in (p_fn / "CMakeLists.txt").read_text(encoding="utf-8"),
              "ScaleFn did not update CMakeLists.txt with sensor_msgs")
        check("<depend>sensor_msgs</depend>" in (p_fn / "package.xml").read_text(encoding="utf-8"),
              "ScaleFn did not update package.xml with sensor_msgs")
        ok, err = compiles(fn_path, p_fn)
        check(ok, f"edited ScaleFn failed to compile: {err}")

    # ---- 9. 2b.2: Class block add trigger input + ON_PERIOD handler (<chrono> + stubs) + compile ----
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
    cls_new.setdefault("handlers", []).append({"kind": "data", "method": "on_aux", "triggers": ["aux"], "emits": ["out"]})
    cls_new["handlers"].append({"kind": "period", "method": "on_period", "period": 50_000_000, "emits": ["out"]})
    cr2 = run("spec", "apply", f"{cls_rel}#GainCls", "--json", cwd=p_cls, stdin=json.dumps(cls_new))
    check(cr2.returncode == 0, f"GainCls apply failed: out={cr2.stdout} err={cr2.stderr}")
    if cr2.returncode == 0:
        cls_after = cls_path.read_text(encoding="utf-8")
        check("#include <chrono>" in cls_after, "GainCls missing auto-added #include <chrono>")
        check("void on_aux(const double& aux, fw::Optional<double>& out)" in cls_after, f"GainCls missing on_aux stub: {cls_after}")
        check("void on_period(fw::Optional<double>& out)" in cls_after, f"GainCls missing on_period stub: {cls_after}")
        ok, err = compiles(cls_path, p_cls)
        check(ok, f"edited GainCls failed to compile: {err}")
        cls_re = json.loads(run("spec", "show", f"{cls_rel}#GainCls", "--json", cwd=p_cls).stdout)["items"][0]["spec"]
        cls_noop = json.loads(run("spec", "apply", f"{cls_rel}#GainCls", "--edits", "--json", cwd=p_cls, stdin=json.dumps(cls_re)).stdout)
        check(cls_noop["edits"] == [], f"Oracle 4 failed after editing GainCls: {cls_noop}")

    # ---- 10. 2b.2: BE7 Level 2 overload protection (never touch overloaded method) ----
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
        check(any("overloaded" in t["message"] for t in ovdata["todo"]), f"Overloaded todo missing reason: {ovdata['todo']}")
        ov_after = ov_path.read_text(encoding="utf-8")
        # Both overloaded declarations must be completely untouched!
        check("void on_in(const double& in, fw::Optional<double>& out) { out = in; }" in ov_after,
              "Overloaded on_in(double) was unexpectedly modified!")
        check("void on_in(int helper) { (void)helper; }" in ov_after,
              "Overloaded on_in(int) was unexpectedly modified!")

    # ---- 11. 2b.2: BE7 Level 2 port deletion keeps method body + trigger<->latest swap compiles ----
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
        "handlers": [{"kind": "data", "method": "on_in", "triggers": ["in"], "uses": [{"port": "gain"}], "emits": ["out"]}],
    }
    r = run("scaffold", "--spec", "-", "--json", cwd=p_l2, stdin=json.dumps(l2_spec))
    assert r.returncode == 0, r.stderr
    l2_rel = json.loads(r.stdout)["wrote"][0]
    l2_path = p_l2 / l2_rel
    # Put a distinctive marker inside on_in body to verify BE7 never deletes method bodies
    l2_path.write_text(l2_path.read_text(encoding="utf-8").replace("// TODO: the handler's work", "// KEEP_THIS_BODY_MARKER"), encoding="utf-8")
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
        check(sdata["level"] == "listed" and len(sdata["todo"]) >= 1, f"SwapAlg swap should be listed with todo: {sdata}")
        l2_after = l2_path.read_text(encoding="utf-8")
        check("// KEEP_THIS_BODY_MARKER" in l2_after, "SwapAlg method body marker was lost!")
        check("void on_gain(const double& gain, fw::Optional<double>& out)" in l2_after, "SwapAlg missing on_gain stub")
        ok, err = compiles(l2_path, p_l2)
        check(ok, f"SwapAlg after latest->trigger swap failed to compile: {err}")

    # 11b) Delete trigger port 'gain' -> handler clause removed, method body KEPT, level == listed
    l2_del = copy.deepcopy(json.loads(run("spec", "show", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2).stdout)["items"][0]["spec"])
    l2_del["inputs"] = [i for i in l2_del["inputs"] if i["name"] != "gain"]
    l2_del["handlers"] = [h for h in l2_del["handlers"] if h["method"] != "on_gain"]
    sr_del = run("spec", "apply", f"{l2_rel}#SwapAlg", "--json", cwd=p_l2, stdin=json.dumps(l2_del))
    check(sr_del.returncode == 0, f"SwapAlg delete port apply failed: out={sr_del.stdout} err={sr_del.stderr}")
    if sr_del.returncode == 0:
        ddata = json.loads(sr_del.stdout)
        check(ddata["level"] == "listed" and len(ddata["todo"]) >= 1, f"SwapAlg delete should be listed: {ddata}")
        l2_del_after = l2_path.read_text(encoding="utf-8")
        check("void on_gain(" in l2_del_after, "BE7 violated: deleting handler/port must NEVER delete method body!")
        check("ON((\"gain\"" not in l2_del_after, "Removed ON(gain) clause still present")
        ok, err = compiles(l2_path, p_l2)
        check(ok, f"SwapAlg after deleting gain port failed to compile: {err}")

    if failures:
        print(f"\n{len(failures)} failure(s)")
        sys.exit(1)
    print("check_fw_spec_apply: ALL PASSED")


if __name__ == "__main__":
    main()
