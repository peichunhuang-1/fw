"""BehaviorTree.CPP 4 itself reads what fw bt export writes, and fw bt import reads BT.CPP's own example XML.
Linux, when behaviortree_cpp is installed (ros-humble-behaviortree-cpp).

usage: check_bt_cpp_interop.py <fw> <bt_cpp_load> <build dir> <scratch dir> <examples dir>

The examples are the XML of BehaviorTree.CPP 4.10.0's examples/*.cpp (MIT license), one file each.
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

fw, load, build_dir, scratch, examples = sys.argv[1:6]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_sample", "--prefix", prefix], capture_output=True, text=True
)
check(r.returncode == 0, f"install the sample package: {r.stderr}")
env = dict(os.environ, AMENT_PREFIX_PATH=prefix)  # its manifest has the BT condition `positive`

BUILTIN = set(subprocess.run([load, "--builtins"], capture_output=True, text=True, check=True).stdout.split())
GENERIC = {"Action", "Condition", "Control", "Decorator"}


def parse(xml_path):
    """As tinyxml2 (BT.CPP's parser) reads it: BT.CPP's own examples write && in script attributes, unescaped"""
    text = re.sub(r"&(?!(amp|lt|gt|quot|apos|#[0-9]+|#x[0-9a-fA-F]+);)", "&amp;", pathlib.Path(xml_path).read_text())
    return ET.fromstring(text)


def spec_for(xml_path):
    """Stand-ins for the leaves BT.CPP does not have: the TreeNodesModel's ports, else the element's attributes"""
    root = parse(xml_path)
    model, kinds = {}, {}
    for m in root.iter("TreeNodesModel"):
        for n in m:
            if n.tag == "SubTree":
                continue
            dirs = {"input_port": "in", "output_port": "out", "inout_port": "inout"}
            model[n.get("ID")] = [(dirs[p.tag], p.get("name")) for p in n if p.tag in dirs]
            kinds[n.get("ID")] = "Condition" if n.tag == "Condition" else "Action"
    seen = {}
    for tree in root.iter("BehaviorTree"):
        for e in tree.iter():
            tag = e.get("ID") if e.tag in GENERIC else e.tag
            if e is tree or tag in BUILTIN or tag == "SubTree" or tag in seen:
                continue
            ports = model.get(tag)
            if ports is None:
                ports = [
                    ("inout" if v.startswith("{") else "in", k)
                    for k, v in e.attrib.items()
                    if k not in ("name", "ID") and not k.startswith("_")
                ]
            seen[tag] = (kinds.get(tag, "Condition" if e.tag == "Condition" else "Action"), ports)
    path = xml_path + ".spec"
    with open(path, "w") as f:
        for tag, (kind, ports) in sorted(seen.items()):
            f.write(" ".join([kind, tag] + ["{} {}".format(*p) for p in ports]) + "\n")
    return path


def bt_cpp(xml_path, main=None):
    r = subprocess.run(
        [load, xml_path, spec_for(xml_path)] + ([main] if main else []), capture_output=True, text=True, timeout=60
    )
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def new_project(name):
    """A project of its own"""
    root = os.path.join(scratch, name)
    os.makedirs(os.path.join(root, "graphs", "trees"))
    open(os.path.join(root, "package.xml"), "w").close()
    return root


def fw_bt(project, *args):
    return subprocess.run([fw, "bt", *args], cwd=project, capture_output=True, text=True, timeout=60, env=env)


project = new_project("project")
graphs = os.path.join(project, "graphs")

# 1. A tree with every kind of built-in node fw exports, a SubTree with remaps and a leaf from a manifest
pathlib.Path(graphs, "trees", "part.tree.yaml").write_text("""version: 1
inputs:
  v: { type: fw/int32 }
outputs:
  w: { type: fw/int32 }
root:
  Sequence:
    children:
      - positive: { x: "{v}" }
      - SetBlackboard: { value: 5, output_key: w }
""")
pathlib.Path(graphs, "trees", "all.tree.yaml").write_text("""version: 1
inputs:
  x: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
blackboard:
  n: { type: fw/int32, init: 2 }
  m: { type: fw/int32, init: 0 }
root:
  Sequence:
    name: main
    children:
      - ForceSuccess: { child: { positive: { x: "{x}" } } }
      - SequenceWithMemory: { children: [ { AlwaysSuccess: {} }, { Sleep: { duration: 5ms } } ] }
      - ReactiveSequence: { children: [ { AlwaysSuccess: {} }, { Delay: { delay: 5ms, child: { AlwaysSuccess: {} } } } ] }
      - ReactiveFallback: { children: [ { AlwaysFailure: {} }, { AlwaysSuccess: {} } ] }
      - AsyncSequence: { children: [ { AlwaysSuccess: {} }, { AlwaysSuccess: {} } ] }
      - AsyncFallback: { children: [ { AlwaysFailure: {} }, { AlwaysSuccess: {} } ] }
      - Parallel: { success_count: 2, failure_count: 1, children: [ { AlwaysSuccess: {} }, { AlwaysSuccess: {} } ] }
      - ParallelAll: { max_failures: 1, children: [ { AlwaysSuccess: {} }, { AlwaysSuccess: {} } ] }
      - IfThenElse: { children: [ { AlwaysSuccess: {} }, { AlwaysSuccess: {} }, { AlwaysFailure: {} } ] }
      - WhileDoElse: { children: [ { AlwaysFailure: {} }, { AlwaysFailure: {} }, { AlwaysSuccess: {} } ] }
      - Switch2:
          variable: "{n}"
          case_1: 1
          case_2: 2
          children: [ { AlwaysFailure: {} }, { AlwaysSuccess: {} }, { AlwaysSuccess: {} } ]
      - Inverter: { child: { AlwaysFailure: {} } }
      - Fallback: { children: [ { ForceFailure: { child: { AlwaysSuccess: {} } } }, { AlwaysSuccess: {} } ] }
      - Repeat: { num_cycles: 2, child: { AlwaysSuccess: {} } }
      - RetryUntilSuccessful: { num_attempts: 2, child: { AlwaysSuccess: {} } }
      - Timeout: { duration: 500ms, child: { AlwaysSuccess: {} } }
      - RunOnce: { then_skip: true, child: { AlwaysSuccess: {} } }
      - SkipUnlessUpdated: { entry: n, child: { AlwaysSuccess: {} } }
      - ForceSuccess: { child: { KeepRunningUntilFailure: { child: { AlwaysFailure: {} } } } }
      - SetBlackboard: { value: 3, output_key: m }
      - SubTree: { tree: trees/part.tree.yaml, name: part, v: "{n}", w: "{m}" }
""")
out = os.path.join(scratch, "all.xml")
r = fw_bt(project, "export", "graphs/trees/all.tree.yaml", "-o", out)
check(r.returncode == 0 and os.path.exists(out), f"fw bt export: {r.stdout} {r.stderr}")
if os.path.exists(out):
    text = pathlib.Path(out).read_text()
    check('<Condition ID="positive">' in text, f"the leaf from the manifest is in TreeNodesModel: {text}")
    ok, said = bt_cpp(out)
    check(ok and said.startswith("ok SUCCESS"), f"BT.CPP builds and ticks fw's export: {said}")

# 2. BT.CPP's examples: fw imports them, exports them again, and BT.CPP reads that
IMPORTS = [
    "ex01_wrap_legacy_0",
    "t08_additional_node_args_0",
    "t12_default_ports_0",  # no ID: W5
    "ex02_runtime_ports_0",
    "t01_build_your_first_tree_0",
    "t02_basic_ports_0",
    "t03_generic_ports_0",
    "t04_reactive_sequence_0",
    "t04_reactive_sequence_1",
    "t05_crossdoor_0",
    "t06_subtree_port_remapping_0",
    "t10_observer_0",
    "t13_access_by_ref_0",
    "t14_subtree_model_0",
    "t15_nodes_mocking_0",
    "t17_blackboard_backup_0",
    "t19_polymorphic_ports_0",
]
for name in IMPORTS:
    xml = os.path.join(examples, name + ".xml")
    original = parse(xml)
    named = original.get("main_tree_to_execute") or original.find("BehaviorTree").get("ID")
    main = named or name  # W5: a lone tree without ID takes the file's name
    ok, said = bt_cpp(xml, named)  # the example itself, with the same stand-ins: what BT.CPP makes of the original
    check(ok, f"{name}: BT.CPP reads the original: {said}")
    proj = new_project(name)
    r = fw_bt(proj, "import", xml, "graphs/trees/examples", "--json")  # a subfolder: its IDs carry the folder as __
    try:
        report = json.loads(r.stdout)
    except ValueError:
        check(False, f"{name}: fw bt import --json: {r.stdout} {r.stderr}")
        continue
    check(r.returncode == 0 and report["ok"] and report["written"], f"{name}: fw bt import: {r.stdout}")
    for written in report["written"]:
        back = os.path.join(scratch, name + "_" + os.path.basename(written).replace(".tree.yaml", ".xml"))
        r = fw_bt(proj, "export", os.path.join("graphs", written), "-o", back)
        check(r.returncode == 0, f"{name}: fw bt export {written}: {r.stderr}")
        if r.returncode != 0:
            continue
        ok, again = bt_cpp(back)
        check(ok, f"{name}: BT.CPP reads {written} as exported: {again}")
        if os.path.basename(written) == main + ".tree.yaml":  # the main tree ends as the original does
            check(again.split()[:2] == said.split()[:2], f"{name}: {written} ends as the original ({said}): {again}")

# 3. What fw refuses of them, each with its reason
REFUSED = {
    "t09_scripting_0": "fw has no <Precondition>",
    "ex03_ncurses_manual_selector_0": "fw has no <ManualSelector>",
    "ex03_sqlite_log_0": "pre / post conditions are scripts",
    "t11_groot_howto_0": "pre / post conditions are scripts",
    "t16_global_blackboard_0": "root blackboard key (@)",
    "t18_waypoints_0": "fw has no <LoopDouble>",
}
for name, why in REFUSED.items():
    proj = new_project(name)
    r = fw_bt(proj, "import", os.path.join(examples, name + ".xml"), "graphs/trees")
    check(
        r.returncode == 1 and why in r.stderr and not os.listdir(os.path.join(proj, "graphs", "trees")),
        f"{name}: refused with '{why}', nothing written: {r.stderr}",
    )

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
