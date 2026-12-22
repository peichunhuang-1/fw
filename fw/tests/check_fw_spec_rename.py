#!/usr/bin/env python3
"""fw spec apply --rename: a port or a field renamed in every file that names it."""

import json
import shutil
import subprocess
import sys
from pathlib import Path

from checks import check, compiles, finish

FW = sys.argv[1]
SCRATCH = Path(sys.argv[2])
SRC = Path(sys.argv[3])
CXX = sys.argv[4]
INCLUDE = Path(sys.argv[5])


def run(args, stdin_text=None, cwd=None):
    return subprocess.run(
        args,
        input=stdin_text,
        text=True,
        capture_output=True,
        cwd=cwd,
    )


def compile_check(path: Path, extra_inc: Path):
    ok, err = compiles(CXX, path, INCLUDE, extra_inc)
    check(ok, f"compile failed for {path.name}:\n{err}")


def make_project(name: str) -> Path:
    root = SCRATCH / name
    if root.exists():
        shutil.rmtree(root)
    (root / "algorithms").mkdir(parents=True)
    (root / "params").mkdir(parents=True)
    (root / "types").mkdir(parents=True)
    (root / "graphs" / "trees").mkdir(parents=True)
    (root / "config").mkdir(parents=True)
    (root / "filesystem" / "plugins").mkdir(parents=True)
    (root / "package.xml").write_text(
        f'<?xml version="1.0"?>\n<package format="3">\n  <name>{name}</name>\n'
        f"  <version>0.1.0</version>\n  <description>test</description>\n"
        f'  <maintainer email="a@b.c">a</maintainer>\n  <license>MIT</license>\n</package>\n',
        encoding="utf-8",
    )
    (root / "CMakeLists.txt").write_text(
        f"cmake_minimum_required(VERSION 3.16)\nproject({name})\nfind_package(fw REQUIRED)\n",
        encoding="utf-8",
    )
    return root


def spec_show(root: Path, target: str):
    r = run([FW, "spec", "show", target, "--json", "--root", str(root)], cwd=root)
    check(r.returncode == 0, f"spec show {target} failed: {r.stderr}")
    doc = json.loads(r.stdout)
    check(len(doc["items"]) == 1 and doc["items"][0]["readable"], f"not readable: {target} -> {doc}")
    return doc["items"][0]["spec"]


def spec_apply(root: Path, target: str, spec: dict, renames=None, edits_only=False, stdin_files=None):
    cmd = [FW, "spec", "apply", target, "--json", "--root", str(root)]
    if edits_only:
        cmd.append("--edits")
    if stdin_files is not None:
        cmd.append("--stdin-files")
        env = {"spec": spec, "files": stdin_files}
        if renames:
            env["renames"] = [{"from": a, "to": b} for a, b in renames]
        payload = json.dumps(env)
    else:
        for a, b in renames or []:
            cmd += ["--rename", f"{a}={b}"]
        payload = json.dumps(spec)
    r = run(cmd, stdin_text=payload)
    data = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    return r.returncode, data, r.stderr


def test_1_port_rename_all_syntaxes_and_isolation():
    """3 edge syntaxes, taps, 6 port-keyed maps, C++ body untouched, same-named port on different block untouched."""
    root = make_project("rename_ports")
    (root / "types" / "vec.hpp").write_text(
        "#pragma once\n#include <fw/fw.hpp>\nnamespace rename_ports {\nstruct Vec { double x = 0; };\n}\n"
        'FW_REGISTER_TYPE(rename_ports::Vec, "rename_ports/Vec");\n',
        encoding="utf-8",
    )
    # Processor block with UTF-8 Traditional Chinese comments, custom C++ param names, WATCHDOG, USES, EMITS
    (root / "algorithms" / "processor.cpp").write_text(
        "// 繁體中文註解：測試 UTF-8 位移\n"
        "#include <chrono>\n"
        "#include <fw/fw.hpp>\n"
        '#include "types/vec.hpp"\n'
        "using namespace std::chrono_literals;\n"
        "class Processor {\n"
        "public:\n"
        "    void on_imu(const rename_ports::Vec& my_imu_var, const rename_ports::Vec& my_cfg_var, fw::Optional<rename_ports::Vec>& my_pose_out) {\n"
        "        // 本體參數名稱 my_imu_var / my_pose_out 不可被改動\n"
        "        my_pose_out = my_imu_var;\n"
        "        (void)my_cfg_var;\n"
        "    }\n"
        "    void stop(fw::StopReason why, fw::Optional<rename_ports::Vec>& out) { (void)why; (void)out; }\n"
        "};\n"
        "FW_REGISTER_ALGORITHM_CLASS(Processor,\n"
        '    INPUTS(("cfg", rename_ports::Vec, latest)),\n'
        '    OUTPUTS(("pose", rename_ports::Vec)),\n'
        '    ON(("imu", rename_ports::Vec, trigger), &Processor::on_imu, USES("cfg"), EMITS("pose")),\n'
        '    SAFE_STOP(&Processor::stop, EMITS("pose")),\n'
        '    WATCHDOG("imu", 200ms));\n',
        encoding="utf-8",
    )
    # OtherAlgo has the EXACT SAME port names ("imu", "pose", "cfg") -> MUST NOT BE TOUCHED!
    (root / "algorithms" / "other_algo.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        '#include "types/vec.hpp"\n'
        "void OtherAlgo(const rename_ports::Vec& imu, const rename_ports::Vec& cfg, rename_ports::Vec& pose) { pose = imu; (void)cfg; }\n"
        'FW_REGISTER_ALGORITHM(OtherAlgo, INPUTS(("imu", rename_ports::Vec, trigger), ("cfg", rename_ports::Vec, latest)), OUTPUTS(("pose", rename_ports::Vec)));\n',
        encoding="utf-8",
    )
    (root / "graphs" / "nav.graph.yaml").write_text(
        "# 繁體中文圖檔註解：所有三種連線寫法\n"
        "version: 1\n"
        "ros_distro: humble\n"
        "robots:\n"
        "  r: { kind: rover }\n"
        "boxes:\n"
        "  main:\n"
        "    blocks:\n"
        "      proc:\n"
        "        algorithm: Processor\n"
        "        queue: { imu: 4 }  # 佇列註解\n"
        "        max_wait:\n"
        "          imu: 50ms\n"
        "        input_timeout: { imu: 2s }\n"
        "        watchdog: { imu: 1s }\n"
        "        sim: { imu: imu_sensor }\n"
        "      other:\n"
        "        algorithm: OtherAlgo\n"
        "        queue: { imu: 8 }\n"
        "        max_wait: { imu: 100ms }\n"
        "        input_timeout: { imu: 3s }\n"
        "        watchdog: { imu: 500ms }\n"
        "        sim: { imu: imu_other }\n"
        "      src: { algorithm: OtherAlgo }\n"
        "      sink1: { algorithm: OtherAlgo }\n"
        "      sink2: { algorithm: OtherAlgo }\n"
        "edges:\n"
        "  - src.pose -> proc.imu  # 寫法一：箭頭\n"
        "  - proc.pose -> [sink1.imu, sink2.imu]\n"
        "  - { from: proc.pose, to: sink1.cfg, qos: { reliability: reliable } }  # 寫法二\n"
        "  - from: src.pose\n"
        "    to:\n"
        "      - proc.cfg\n"
        "      - other.imu\n"
        "  - other.pose -> sink2.cfg\n"
        "taps:\n"
        "  - { output: proc.pose, record: true }\n"
        "  - { output: other.pose, record: true }\n",
        encoding="utf-8",
    )

    spec = spec_show(root, "algorithms/processor.cpp")
    for inp in spec["inputs"]:
        if inp["name"] == "imu":
            inp["name"] = "imu_raw"
        elif inp["name"] == "cfg":
            inp["name"] = "cfg_in"
    for out in spec["outputs"]:
        if out["name"] == "pose":
            out["name"] = "pose_est"
    for h in spec["handlers"]:
        if "triggers" in h:
            h["triggers"] = ["imu_raw" if x == "imu" else x for x in h["triggers"]]
        if "uses" in h:
            for u in h["uses"]:
                if isinstance(u, str):
                    pass
            h["uses"] = [
                ("cfg_in" if u == "cfg" else u)
                if isinstance(u, str)
                else ({**u, "port": "cfg_in"} if u["port"] == "cfg" else u)
                for u in h["uses"]
            ]
        if "emits" in h:
            h["emits"] = ["pose_est" if x == "pose" else x for x in h["emits"]]

    renames = [("imu", "imu_raw"), ("cfg", "cfg_in"), ("pose", "pose_est")]

    # First check --edits mode returns instances & no CLI layout warning
    rc_e, plan_e, err_e = spec_apply(root, "algorithms/processor.cpp", spec, renames=renames, edits_only=True)
    check(rc_e == 0, f"edits_only apply failed: {err_e} {plan_e}")
    check(
        plan_e["renames"].get("instances") == {"graphs/nav.graph.yaml": ["proc"]},
        f"unexpected instances: {plan_e['renames']}",
    )
    check(
        not any("layout.json" in n for n in plan_e["unmodified_notes"]),
        f"edits_only should not warn layout.json: {plan_e['unmodified_notes']}",
    )
    check(
        any("/fw/tap/" in n for n in plan_e["unmodified_notes"]),
        f"missing recordings note: {plan_e['unmodified_notes']}",
    )

    # Now run direct CLI apply
    rc, plan, err = spec_apply(root, "algorithms/processor.cpp", spec, renames=renames, edits_only=False)
    check(rc == 0, f"direct apply failed: {err} {plan}")
    check(
        any("layout.json" in n for n in plan["unmodified_notes"]),
        f"CLI direct mode must note layout.json: {plan['unmodified_notes']}",
    )

    cpp_after = (root / "algorithms" / "processor.cpp").read_text(encoding="utf-8")
    check("// 繁體中文註解：測試 UTF-8 位移" in cpp_after, "UTF-8 comment lost in cpp")
    check(
        "my_imu_var" in cpp_after and "my_cfg_var" in cpp_after and "my_pose_out" in cpp_after,
        "C++ param names altered",
    )
    check('INPUTS(("cfg_in", rename_ports::Vec, latest))' in cpp_after, f"INPUTS not renamed:\n{cpp_after}")
    check('OUTPUTS(("pose_est", rename_ports::Vec))' in cpp_after, f"OUTPUTS not renamed:\n{cpp_after}")
    check(
        'ON(("imu_raw", rename_ports::Vec, trigger), &Processor::on_imu, USES("cfg_in"), EMITS("pose_est"))'
        in cpp_after,
        f"ON not renamed:\n{cpp_after}",
    )
    check('SAFE_STOP(&Processor::stop, EMITS("pose_est"))' in cpp_after, f"SAFE_STOP not renamed:\n{cpp_after}")
    check('WATCHDOG("imu_raw", 200ms)' in cpp_after, f"WATCHDOG not renamed:\n{cpp_after}")
    compile_check(root / "algorithms" / "processor.cpp", root)

    graph_after = (root / "graphs" / "nav.graph.yaml").read_text(encoding="utf-8")
    check("# 繁體中文圖檔註解：所有三種連線寫法" in graph_after, "UTF-8 comment lost in graph")
    check("queue: { imu_raw: 4 }  # 佇列註解" in graph_after, f"queue not renamed:\n{graph_after}")
    check("imu_raw: 50ms" in graph_after, f"max_wait not renamed:\n{graph_after}")
    check("input_timeout: { imu_raw: 2s }" in graph_after, f"input_timeout not renamed:\n{graph_after}")
    check("watchdog: { imu_raw: 1s }" in graph_after, f"watchdog not renamed:\n{graph_after}")
    check("sim: { imu_raw: imu_sensor }" in graph_after, f"sim not renamed:\n{graph_after}")
    check("- src.pose -> proc.imu_raw  # 寫法一：箭頭" in graph_after, f"edge form 1 not renamed:\n{graph_after}")
    check("- proc.pose_est -> [sink1.imu, sink2.imu]" in graph_after, f"edge form 1 list not renamed:\n{graph_after}")
    check(
        "{ from: proc.pose_est, to: sink1.cfg, qos: { reliability: reliable } }" in graph_after,
        f"edge form 2 not renamed:\n{graph_after}",
    )
    check("- proc.cfg_in" in graph_after, f"edge form 3 not renamed:\n{graph_after}")
    check("{ output: proc.pose_est, record: true }" in graph_after, f"tap not renamed:\n{graph_after}")
    # Verify OtherAlgo's identical port names were NEVER touched!
    check("queue: { imu: 8 }" in graph_after, f"other.queue wrongly touched:\n{graph_after}")
    check("max_wait: { imu: 100ms }" in graph_after, f"other.max_wait wrongly touched:\n{graph_after}")
    check("- other.imu" in graph_after, f"other edge wrongly touched:\n{graph_after}")
    check("- other.pose -> sink2.cfg" in graph_after, f"other output edge wrongly touched:\n{graph_after}")
    check("{ output: other.pose, record: true }" in graph_after, f"other tap wrongly touched:\n{graph_after}")


def test_2_fs_plugin_uri_and_ros_topics():
    """fs_plugin scheme://...:port rename + ros_output topics map rename."""
    root = make_project("rename_uri")
    (root / "types" / "vec.hpp").write_text(
        "#pragma once\n#include <fw/fw.hpp>\nnamespace rename_uri {\nstruct Vec { double x = 0; };\n}\n"
        'FW_REGISTER_TYPE(rename_uri::Vec, "rename_uri/Vec");\n',
        encoding="utf-8",
    )
    (root / "filesystem" / "plugins" / "map_store.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        '#include "types/vec.hpp"\n'
        "class MapStore {\n"
        "public:\n"
        "    void write_tile(const rename_uri::Vec& v) { (void)v; }\n"
        "};\n"
        'FW_REGISTER_FS_PLUGIN(MapStore, PREFIX("map"), INPUTS(("tile", rename_uri::Vec, QUEUE(4, drop_oldest))), '
        'OUTPUTS(("snapshot", rename_uri::Vec)));\n',
        encoding="utf-8",
    )
    (root / "algorithms" / "ros_pub.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        "#include <std_msgs/msg/float64.hpp>\n"
        'FW_REGISTER_ROS_OUTPUT(MyRosOut, INPUTS(("pose", std_msgs::msg::Float64), ("keep", std_msgs::msg::Float64)));\n',
        encoding="utf-8",
    )
    (root / "graphs" / "g.graph.yaml").write_text(
        "version: 1\n"
        "ros_distro: humble\n"
        "boxes:\n"
        "  main:\n"
        "    blocks:\n"
        "      a: { algorithm: Dummy }\n"
        "      out: { ros: MyRosOut, topics: { pose: /nav/pose, keep: /nav/keep } }\n"
        "edges:\n"
        "  - map://site.db:snapshot -> a.in\n"
        "  - a.out -> map://site.db#/layer:tile\n"
        "  - { from: other://site.db:snapshot, to: a.other }\n"
        "  - a.out -> out.pose\n",
        encoding="utf-8",
    )

    # 2a: Rename fs_plugin ports snapshot -> full_map, tile -> patch
    spec_fs = spec_show(root, "filesystem/plugins/map_store.cpp")
    spec_fs["inputs"][0]["name"] = "patch"
    spec_fs["outputs"][0]["name"] = "full_map"
    rc, plan, err = spec_apply(
        root, "filesystem/plugins/map_store.cpp", spec_fs, renames=[("tile", "patch"), ("snapshot", "full_map")]
    )
    check(rc == 0, f"fs_plugin rename failed: {err} {plan}")
    check(plan["renames"].get("prefix") == "map", f"expected prefix=map: {plan['renames']}")
    g_after = (root / "graphs" / "g.graph.yaml").read_text(encoding="utf-8")
    check("map://site.db:full_map -> a.in" in g_after, f"uri source not renamed:\n{g_after}")
    check("a.out -> map://site.db#/layer:patch" in g_after, f"uri dest not renamed:\n{g_after}")
    check("other://site.db:snapshot" in g_after, f"unrelated uri scheme wrongly renamed:\n{g_after}")

    # 2b: Rename ros_output port pose -> pose_topic (updates topics map + edge!)
    spec_ros = spec_show(root, "algorithms/ros_pub.cpp")
    spec_ros["inputs"][0]["name"] = "pose_topic"
    rc2, plan2, err2 = spec_apply(root, "algorithms/ros_pub.cpp", spec_ros, renames=[("pose", "pose_topic")])
    check(rc2 == 0, f"ros_output rename failed: {err2} {plan2}")
    g_after2 = (root / "graphs" / "g.graph.yaml").read_text(encoding="utf-8")
    check("topics: { pose_topic: /nav/pose, keep: /nav/keep }" in g_after2, f"topics map not renamed:\n{g_after2}")
    check("a.out -> out.pose_topic" in g_after2, f"ros edge not renamed:\n{g_after2}")


def test_3_bt_leaf_tree_rename_and_broken_refusal():
    """BT leaf port rename in *.tree.yaml + refusal on broken *.graph.yaml / *.tree.yaml."""
    root = make_project("rename_bt")
    (root / "types" / "vec.hpp").write_text(
        "#pragma once\n#include <fw/fw.hpp>\nnamespace rename_bt {\nstruct Vec { double x = 0; };\n}\n"
        'FW_REGISTER_TYPE(rename_bt::Vec, "rename_bt/Vec");\n',
        encoding="utf-8",
    )
    (root / "algorithms" / "move_to.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        '#include "types/vec.hpp"\n'
        "fw::bt::Status MoveTo(const rename_bt::Vec& goal, rename_bt::Vec& err) { err = goal; return fw::bt::Status::SUCCESS; }\n"
        'FW_REGISTER_BT_ACTION(MoveTo, INPUTS(("goal", rename_bt::Vec)), OUTPUTS(("err", rename_bt::Vec)));\n',
        encoding="utf-8",
    )
    (root / "graphs" / "trees" / "nav.tree.yaml").write_text(
        "# 繁體中文行為樹註解\n"
        "version: 1\n"
        "blackboard:\n"
        "  g: { type: rename_bt/Vec }\n"
        "  e: { type: rename_bt/Vec }\n"
        "root:\n"
        "  Sequence:\n"
        "    children:\n"
        '      - MoveTo: { name: go, goal: "{g}", err: "{e}" }\n'
        '      - TurnTo: { name: turn, goal: "{g}" }\n',
        encoding="utf-8",
    )
    # 3a: Introduce a broken graph -> rename MUST be refused naming broken.graph.yaml!
    (root / "graphs" / "broken.graph.yaml").write_text("version: 99\nbogus_key: true\n", encoding="utf-8")
    spec = spec_show(root, "algorithms/move_to.cpp")
    spec["inputs"][0]["name"] = "target_pose"
    orig_cpp = (root / "algorithms" / "move_to.cpp").read_text(encoding="utf-8")
    orig_tree = (root / "graphs" / "trees" / "nav.tree.yaml").read_text(encoding="utf-8")

    rc_bad, plan_bad, _ = spec_apply(root, "algorithms/move_to.cpp", spec, renames=[("goal", "target_pose")])
    check(rc_bad != 0 and plan_bad.get("level") == "refused", f"broken graph should refuse rename: {plan_bad}")
    check(
        any("broken.graph.yaml" in p["message"] for p in plan_bad.get("problems", [])),
        f"refusal must name broken.graph.yaml: {plan_bad}",
    )
    check(
        (root / "algorithms" / "move_to.cpp").read_text(encoding="utf-8") == orig_cpp,
        "broken graph refusal modified cpp!",
    )
    check(
        (root / "graphs" / "trees" / "nav.tree.yaml").read_text(encoding="utf-8") == orig_tree,
        "broken graph refusal modified tree!",
    )

    # Remove broken graph, add broken tree -> MUST be refused naming broken.tree.yaml!
    (root / "graphs" / "broken.graph.yaml").unlink()
    (root / "graphs" / "trees" / "broken.tree.yaml").write_text("version: 1\nunknown_tree_key: 1\n", encoding="utf-8")
    rc_bt_bad, plan_bt_bad, _ = spec_apply(root, "algorithms/move_to.cpp", spec, renames=[("goal", "target_pose")])
    check(rc_bt_bad != 0 and plan_bt_bad.get("level") == "refused", f"broken tree should refuse rename: {plan_bt_bad}")
    check(
        any("broken.tree.yaml" in p["message"] for p in plan_bt_bad.get("problems", [])),
        f"refusal must name broken.tree.yaml: {plan_bt_bad}",
    )

    # Remove broken tree -> rename succeeds!
    (root / "graphs" / "trees" / "broken.tree.yaml").unlink()
    rc_ok, plan_ok, err_ok = spec_apply(root, "algorithms/move_to.cpp", spec, renames=[("goal", "target_pose")])
    check(rc_ok == 0, f"BT leaf rename failed: {err_ok} {plan_ok}")
    tree_after = (root / "graphs" / "trees" / "nav.tree.yaml").read_text(encoding="utf-8")
    check("# 繁體中文行為樹註解" in tree_after, "UTF-8 comment lost in tree")
    check(
        'MoveTo: { name: go, target_pose: "{g}", err: "{e}" }' in tree_after, f"MoveTo port not renamed:\n{tree_after}"
    )
    check('TurnTo: { name: turn, goal: "{g}" }' in tree_after, f"TurnTo same-named port wrongly touched:\n{tree_after}")
    compile_check(root / "algorithms" / "move_to.cpp", root)


def test_3b_every_leaf_kind_reaches_its_trees():
    """A stateful action, a class action and a condition: their ports are renamed in the tree files too."""
    root = make_project("rename_leaves")
    leaves = {
        "Drive": (
            "class Drive {\n"
            "public:\n"
            "    fw::bt::Status start(const double& goal) { left_ = goal; return fw::bt::Status::RUNNING; }\n"
            "    fw::bt::Status running(const double&) { return left_ > 0 ? fw::bt::Status::RUNNING : fw::bt::Status::SUCCESS; }\n"
            "    void halted() {}\n"
            "private:\n"
            "    double left_ = 0;\n"
            "};\n"
            'FW_REGISTER_BT_ACTION_CLASS(Drive, INPUTS(("goal", double, latest)),\n'
            '    ON_START(&Drive::start, USES("goal")), ON_RUNNING(&Drive::running, USES("goal")), ON_HALTED(&Drive::halted));\n',
            "bt_stateful",
        ),
        "Step": (
            "class Step {\n"
            "public:\n"
            "    fw::bt::Status tick(const double& goal) { return goal > 0 ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE; }\n"
            "};\n"
            'FW_REGISTER_BT_ACTION_CLASS(Step, INPUTS(("goal", double, latest)), ON_TICK(&Step::tick, USES("goal")));\n',
            "bt_action",
        ),
        "Near": (
            "fw::bt::Status Near(const double& goal) { return goal < 1 ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE; }\n"
            'FW_REGISTER_BT_CONDITION(Near, INPUTS(("goal", double, latest)));\n',
            "bt_condition",
        ),
    }
    for name, (code, _) in leaves.items():
        (root / "algorithms" / f"{name.lower()}.cpp").write_text("#include <fw/fw.hpp>\n" + code, encoding="utf-8")
    tree = root / "graphs" / "trees" / "go.tree.yaml"
    tree.write_text(
        "version: 1\n"
        "blackboard:\n"
        "  g: { type: fw/float64 }\n"
        "root:\n"
        "  Sequence:\n"
        "    children:\n"
        '      - Near: { name: near, goal: "{g}" }\n'
        '      - Step: { name: step, goal: "{g}" }\n'
        '      - Drive: { name: drive, goal: "{g}" }\n',
        encoding="utf-8",
    )
    for name, (_, kind) in leaves.items():
        file = f"algorithms/{name.lower()}.cpp"
        spec = spec_show(root, file)
        check(spec["kind"] == kind, f"{name} is a {spec['kind']}, not a {kind}")
        spec["inputs"][0]["name"] = "target"
        for h in spec.get("handlers", []):
            for use in h.get("uses", []):
                use["port"] = "target"
        rc, plan, err = spec_apply(root, file, spec, renames=[("goal", "target")])
        check(rc == 0, f"{kind}: rename failed: {err} {plan}")
        after = tree.read_text(encoding="utf-8")
        check(f'- {name}: {{ name: {name.lower()}, target: "{{g}}" }}' in after, f"{kind}: not renamed:\n{after}")
        compile_check(root / file, root)


def test_4_params_field_rename_scope_key_and_collision():
    """params field rename -> config:// + #/scope, KEY('...') preserved, unrelated config untouched, collision refused."""
    root = make_project("rename_params")
    (root / "params" / "ekf_params.hpp").write_text(
        "#pragma once\n"
        "// 繁體中文參數註解\n"
        "#include <fw/fw.hpp>\n"
        "namespace rename_params {\n"
        "struct EkfParams {\n"
        "    double gain = 1.0;   // 增益\n"
        "    double alpha = 0.5;  // 使用 KEY 覆寫\n"
        "    double bias = 0.1;\n"
        "};\n"
        "}  // namespace rename_params\n"
        "FW_PARAMS(rename_params::EkfParams,\n"
        "          FIELD(gain, DEFAULT(1.0)),\n"
        '          FIELD(alpha, DEFAULT(0.5), KEY("yaml_alpha")),\n'
        "          FIELD(bias, DEFAULT(0.1)));\n",
        encoding="utf-8",
    )
    (root / "algorithms" / "ekf.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        '#include "params/ekf_params.hpp"\n'
        "void Ekf(const rename_params::EkfParams& p) { (void)p; }\n"
        'FW_REGISTER_ALGORITHM(Ekf, INPUTS(("params", rename_params::EkfParams, latest)));\n',
        encoding="utf-8",
    )
    (root / "graphs" / "nav.graph.yaml").write_text(
        "version: 1\n"
        "ros_distro: humble\n"
        "boxes:\n"
        "  main:\n"
        "    blocks:\n"
        "      ekf1: { algorithm: Ekf }\n"
        "      ekf2: { algorithm: Ekf }\n"
        "edges:\n"
        "  - config://ekf.yaml -> ekf1.params\n"
        "  - config://shared.yaml#/ekf_sub -> ekf2.params\n",
        encoding="utf-8",
    )
    (root / "config" / "ekf.yaml").write_text(
        "# 繁體中文設定檔註解\ngain: 2.5  # 實測值\nyaml_alpha: 0.7\nbias: 0.2\n",
        encoding="utf-8",
    )
    (root / "config" / "shared.yaml").write_text(
        "other_sub:\n  gain: 99.0\n  bias: 88.0\nekf_sub:\n  gain: 3.0\n  bias: 0.3\n",
        encoding="utf-8",
    )
    (root / "config" / "unrelated.yaml").write_text("gain: 42.0\n", encoding="utf-8")

    spec = spec_show(root, "params/ekf_params.hpp")
    spec["fields"][0]["name"] = "k_gain"
    spec["fields"][1]["name"] = "beta"
    spec["fields"][2]["name"] = "offset"
    renames = [("gain", "k_gain"), ("alpha", "beta"), ("bias", "offset")]

    # First verify collision detection using unsaved --stdin-files where k_gain already exists in ekf.yaml
    rc_col, plan_col, _ = spec_apply(
        root,
        "params/ekf_params.hpp",
        spec,
        renames=renames,
        edits_only=True,
        stdin_files={"config/ekf.yaml": "gain: 2.5\nk_gain: 9.0\n"},
    )
    check(rc_col != 0 and plan_col.get("level") == "refused", f"config key collision must be refused: {plan_col}")

    # Now apply cleanly
    rc, plan, err = spec_apply(root, "params/ekf_params.hpp", spec, renames=renames)
    check(rc == 0, f"params field rename failed: {err} {plan}")

    hpp_after = (root / "params" / "ekf_params.hpp").read_text(encoding="utf-8")
    check("double k_gain = 1.0;   // 增益" in hpp_after, f"struct member comment not preserved:\n{hpp_after}")
    check('FIELD(beta, DEFAULT(0.5), KEY("yaml_alpha"))' in hpp_after, f"KEY not preserved:\n{hpp_after}")
    compile_check(root / "params" / "ekf_params.hpp", root)

    ekf_yaml = (root / "config" / "ekf.yaml").read_text(encoding="utf-8")
    check("# 繁體中文設定檔註解" in ekf_yaml, "config UTF-8 comment lost")
    check("k_gain: 2.5  # 實測值" in ekf_yaml, f"ekf.yaml gain not renamed:\n{ekf_yaml}")
    check("yaml_alpha: 0.7" in ekf_yaml, f"KEY field yaml_alpha must NOT be touched:\n{ekf_yaml}")
    check("offset: 0.2" in ekf_yaml, f"ekf.yaml bias not renamed:\n{ekf_yaml}")

    shared_yaml = (root / "config" / "shared.yaml").read_text(encoding="utf-8")
    check("other_sub:\n  gain: 99.0\n  bias: 88.0" in shared_yaml, f"unrelated scope wrongly touched:\n{shared_yaml}")
    check("ekf_sub:\n  k_gain: 3.0\n  offset: 0.3" in shared_yaml, f"#/ekf_sub scope not renamed:\n{shared_yaml}")

    unrelated_yaml = (root / "config" / "unrelated.yaml").read_text(encoding="utf-8")
    check(unrelated_yaml == "gain: 42.0\n", f"unrelated config file wrongly touched:\n{unrelated_yaml}")


def test_5_hardware_field_rename_explicit_and_implicit():
    """hardware field rename -> update explicit hardware: keys + insert implicit { new: old } in flow & block maps."""
    root = make_project("rename_hw")
    (root / "params" / "drive_geom.hpp").write_text(
        "#pragma once\n"
        "#include <fw/fw.hpp>\n"
        "namespace rename_hw {\n"
        "struct DriveGeom {\n"
        "    double max_speed = 0;     // rad/s\n"
        "    double wheel_radius = 0;  // m\n"
        "};\n"
        "}  // namespace rename_hw\n"
        "FW_HARDWARE(rename_hw::DriveGeom,\n"
        '            FIELD(max_speed, UNIT("rad/s")),\n'
        '            FIELD(wheel_radius, UNIT("m")));\n',
        encoding="utf-8",
    )
    (root / "algorithms" / "speed_pid.cpp").write_text(
        "#include <fw/fw.hpp>\n"
        '#include "params/drive_geom.hpp"\n'
        "void SpeedPid(const rename_hw::DriveGeom& hw) { (void)hw; }\n"
        'FW_REGISTER_ALGORITHM(SpeedPid, INPUTS(("hw", rename_hw::DriveGeom, latest)));\n',
        encoding="utf-8",
    )
    (root / "algorithms" / "other.cpp").write_text(
        "#include <fw/fw.hpp>\nvoid Other() {}\nFW_REGISTER_ALGORITHM(Other);\n",
        encoding="utf-8",
    )
    (root / "graphs" / "drive.graph.yaml").write_text(
        "version: 1\n"
        "ros_distro: humble\n"
        "robots:\n"
        "  rover: { kind: rover }\n"
        "boxes:\n"
        "  main:\n"
        "    blocks:\n"
        "      speed: { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }\n"
        "      motors:\n"
        "        algorithm: SpeedPid\n"
        "      other: { algorithm: Other }\n"
        "edges:\n"
        "  - robot://rover/hardware -> [speed.hw, motors.hw]\n",
        encoding="utf-8",
    )

    spec = spec_show(root, "params/drive_geom.hpp")
    spec["fields"][0]["name"] = "top_speed"
    spec["fields"][1]["name"] = "r_wheel"
    rc, plan, err = spec_apply(
        root, "params/drive_geom.hpp", spec, renames=[("max_speed", "top_speed"), ("wheel_radius", "r_wheel")]
    )
    check(rc == 0, f"hardware field rename failed: {err} {plan}")
    compile_check(root / "params" / "drive_geom.hpp", root)

    g_after = (root / "graphs" / "drive.graph.yaml").read_text(encoding="utf-8")
    # speed: explicit max_speed -> top_speed: max_wheel, AND implicit wheel_radius -> r_wheel: wheel_radius!
    check("top_speed: max_wheel, r_wheel: wheel_radius" in g_after, f"flow hardware map not updated:\n{g_after}")
    # motors: block map had NO hardware: section -> inserted block hardware: with both implicit mappings!
    check(
        "      motors:\n        algorithm: SpeedPid\n        hardware:\n          top_speed: max_speed\n          r_wheel: wheel_radius"
        in g_after,
        f"block hardware section not inserted:\n{g_after}",
    )
    # other: unrelated block untouched!
    check("      other: { algorithm: Other }\n" in g_after, f"unrelated block wrongly touched:\n{g_after}")


def test_6_type_cow_rename_and_swap_and_invalid_renames():
    """type field rename updates FW_COW_TYPE + data:// note; simultaneous swap a<->b; invalid renames refused."""
    root = make_project("rename_misc")
    (root / "types" / "state.hpp").write_text(
        "#pragma once\n#include <fw/fw.hpp>\n"
        "namespace rename_misc {\n"
        "struct State {\n"
        "    double x = 0;\n"
        "    double y = 0;\n"
        "};\n"
        "}  // namespace rename_misc\n"
        "FW_COW_TYPE(rename_misc::State, x, y);\n"
        'FW_REGISTER_TYPE(rename_misc::State, "rename_misc/State");\n',
        encoding="utf-8",
    )
    spec = spec_show(root, "types/state.hpp")
    # Swap x <-> y simultaneously!
    spec["fields"][0]["name"] = "y"
    spec["fields"][1]["name"] = "x"
    rc, plan, err = spec_apply(root, "types/state.hpp", spec, renames=[("x", "y"), ("y", "x")])
    check(rc == 0, f"simultaneous swap failed: {err} {plan}")
    check(
        any("data://" in n for n in plan["unmodified_notes"]),
        f"type rename must list data:// note: {plan['unmodified_notes']}",
    )
    st_after = (root / "types" / "state.hpp").read_text(encoding="utf-8")
    check("FW_COW_TYPE(rename_misc::State, y, x);" in st_after, f"FW_COW_TYPE not updated:\n{st_after}")
    compile_check(root / "types" / "state.hpp", root)

    # Invalid renames: nonexistent source, duplicate target
    rc_bad1, p1, _ = spec_apply(root, "types/state.hpp", spec, renames=[("nonexistent", "x")])
    check(rc_bad1 != 0 and p1.get("level") == "refused", f"nonexistent source should be refused: {p1}")
    rc_bad2, p2, _ = spec_apply(root, "types/state.hpp", spec, renames=[("x", "z"), ("y", "z")])
    check(rc_bad2 != 0 and p2.get("level") == "refused", f"duplicate target should be refused: {p2}")


def main():
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    SCRATCH.mkdir(parents=True)
    test_1_port_rename_all_syntaxes_and_isolation()
    test_2_fs_plugin_uri_and_ros_topics()
    test_3_bt_leaf_tree_rename_and_broken_refusal()
    test_3b_every_leaf_kind_reaches_its_trees()
    test_4_params_field_rename_scope_key_and_collision()
    test_5_hardware_field_rename_explicit_and_implicit()
    test_6_type_cow_rename_and_swap_and_invalid_renames()
    finish()


if __name__ == "__main__":
    main()
