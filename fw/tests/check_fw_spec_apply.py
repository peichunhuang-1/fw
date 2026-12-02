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
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from spec_cases import FILES, SPECS  # noqa: E402

FW, SCRATCH, SOURCE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
failures = []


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

    if failures:
        print(f"\n{len(failures)} failure(s)")
        sys.exit(1)
    print("check_fw_spec_apply: ALL PASSED")


if __name__ == "__main__":
    main()
