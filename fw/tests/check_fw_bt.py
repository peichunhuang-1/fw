"""fw bt import / export and fw scaffold's BT leaves, through the command line.

usage: check_fw_bt.py <fw> <scratch dir> <c++ compiler> <fw include dir>
"""

import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys

fw, scratch, cxx, include = sys.argv[1:5]
failures = []
env = dict(os.environ, AMENT_PREFIX_PATH="")  # no installed manifests: every leaf is a placeholder


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


def run(*args, cwd=None):
    return subprocess.run([fw, *args], cwd=cwd, capture_output=True, text=True, timeout=30, env=env)


def compiles(path):
    r = subprocess.run(
        [cxx, "-std=c++17", "-fsyntax-only", "-Wno-c++20-extensions", "-I", include, path],
        capture_output=True,
        text=True,
        timeout=120,
    )
    return r.returncode == 0, r.stderr


shutil.rmtree(scratch, ignore_errors=True)
project = os.path.join(scratch, "project")
graphs = os.path.join(project, "graphs")
os.makedirs(graphs)
open(os.path.join(project, "package.xml"), "w").close()

XML = """<?xml version="1.0"?>
<root BTCPP_format="4" main_tree_to_execute="nav">
  <BehaviorTree ID="nav">
    <Sequence>
      <Dock station="3" ok="{ok}" tries="{tries}"/>
      <Timeout msec="250"><SubTree ID="approach" goal="{goal}"/></Timeout>
    </Sequence>
  </BehaviorTree>
  <BehaviorTree ID="approach"><AlwaysSuccess/></BehaviorTree>
  <TreeNodesModel>
    <Action ID="Dock"><input_port name="station" type="int"/><output_port name="ok" type="bool"/>
      <inout_port name="tries" type="double"/></Action>
    <SubTree ID="approach"><input_port name="goal" type="geometry_msgs::msg::PoseStamped"/></SubTree>
  </TreeNodesModel>
</root>
"""
xml = os.path.join(scratch, "nav.xml")
pathlib.Path(xml).write_text(XML)
trees = os.path.join(graphs, "trees")

# Import: the files, the placeholder's scaffold command, the root's candidate inputs
r = run("bt", "import", xml, trees)
nav = os.path.join(trees, "nav.tree.yaml")
check(
    r.returncode == 0 and os.path.exists(nav) and os.path.exists(os.path.join(trees, "approach.tree.yaml")),
    f"import writes one file per BehaviorTree: {r.stdout} {r.stderr}",
)
check(
    "fw scaffold Dock --kind bt_action --input station=fw/int32 --output ok=fw/bool --inout tries=fw/float64"
    in r.stderr,
    f"the scaffold command: {r.stderr}",
)
check("keys read and never written" in r.stderr and "goal" in r.stderr, f"the root's candidates: {r.stderr}")
text = pathlib.Path(nav).read_text()
check("duration: 250ms" in text and "tree: trees/approach.tree.yaml" in text, text)
check(
    "goal: { type: geometry_msgs/msg/PoseStamped }" in pathlib.Path(trees, "approach.tree.yaml").read_text(),
    "the SubTree's interface from the model",
)

# The files exist: nothing is written, then --force
pathlib.Path(nav).write_text("mine\n")
r = run("bt", "import", xml, trees)
check(
    r.returncode == 1 and "--force" in r.stderr and pathlib.Path(nav).read_text() == "mine\n",
    f"existing files stay: {r.stderr}",
)
r = run("bt", "import", xml, trees, "--json")
doc = json.loads(r.stdout)
check(
    r.returncode == 1
    and sorted(doc["exist"]) == ["trees/approach.tree.yaml", "trees/nav.tree.yaml"]
    and not doc["written"],
    f"--json names the files that exist: {r.stdout}",
)
r = run("bt", "import", xml, trees, "--force", "--json")
doc = json.loads(r.stdout)
check(
    r.returncode == 0 and doc["ok"] and sorted(doc["written"]) == ["trees/approach.tree.yaml", "trees/nav.tree.yaml"],
    f"--force --json: {r.stdout}",
)
check(doc["exist"] == [], f"--force: none left in the way: {doc}")
check(
    doc["scaffold"] and doc["candidates"] == [{"tree": "trees/nav.tree.yaml", "keys": ["goal"]}], f"json report: {doc}"
)

# Relative to the current folder, into graphs/ itself
r = run("bt", "import", "../../nav.xml", ".", cwd=graphs)
check(r.returncode == 0 and os.path.exists(os.path.join(graphs, "nav.tree.yaml")), f"into graphs/: {r.stderr}")

# Outside graphs/, or outside a project
r = run("bt", "import", xml, os.path.join(project, "elsewhere"))
check(
    r.returncode == 1 and "graphs/ folder" in r.stderr and not os.path.exists(os.path.join(project, "elsewhere")),
    f"a folder outside graphs/: {r.stderr}",
)
r = run("bt", "import", xml, os.path.join(scratch, "noproject"))
check(r.returncode == 1 and "package.xml" in r.stderr, f"outside a project: {r.stderr}")

# Errors: all listed with their lines, nothing written
bad = os.path.join(scratch, "bad.xml")
pathlib.Path(bad).write_text(
    '<root BTCPP_format="4"><BehaviorTree ID="b">\n<Sequence>\n<Precondition if="x"><AlwaysSuccess/></Precondition>\n'
    '<AlwaysSuccess _while="y"/>\n</Sequence></BehaviorTree></root>\n'
)
r = run("bt", "import", bad, trees)
check(
    r.returncode == 1
    and "bad.xml:3: fw has no <Precondition>" in r.stderr
    and "bad.xml:4:" in r.stderr
    and not os.path.exists(os.path.join(trees, "b.tree.yaml")),
    f"errors: {r.stderr}",
)

# The scaffold command from the report writes a leaf that compiles
r = run(*shlex.split(doc["scaffold"][0])[1:], cwd=project)
dock = os.path.join(project, "algorithms", "Dock", "Dock.cpp")
check(r.returncode == 0 and os.path.exists(dock), f"the scaffold command runs: {r.stderr}")
ok, err = compiles(dock)
check(ok, "the imported leaf's skeleton compiles: " + err)

# Export: stdout, -o, --json
pathlib.Path(nav).write_text("""version: 1
inputs:
  goal: { type: geometry_msgs/msg/PoseStamped, mode: trigger, queue: { depth: 2, policy: drop_oldest } }
root:
  Sequence:
    children:
      - Delay: { delay: 1s, child: { SubTree: { tree: trees/approach.tree.yaml, goal: "{goal}" } } }
""")
r = run("bt", "export", nav)
check(
    r.returncode == 0
    and '<root BTCPP_format="4" main_tree_to_execute="nav">' in r.stdout
    and 'delay_msec="1000"' in r.stdout
    and "mode: trigger" in r.stdout,
    f"export to stdout: {r.stdout} {r.stderr}",
)
out = os.path.join(scratch, "out.xml")
r = run("bt", "export", "trees/nav.tree.yaml", "-o", out, cwd=graphs)
check(
    r.returncode == 0 and r.stdout == "" and pathlib.Path(out).read_text().count("<BehaviorTree ") == 2,
    f"export -o: {r.stderr}",
)
r = run("bt", "export", nav, "--json")
doc = json.loads(r.stdout)
check(doc["ok"] and doc["xml"].startswith("<?xml") and doc["written"] == [], f"export --json: {r.stdout[:200]}")
# ... and back: the fw: comment restores inputs
r = run("bt", "import", out, os.path.join(graphs, "back"))
back = pathlib.Path(graphs, "back", "nav.tree.yaml").read_text()
check(
    r.returncode == 0
    and "mode: trigger, queue: { depth: 2, policy: drop_oldest }" in back
    and "tree: back/approach.tree.yaml" in back,
    f"export -> import: {back} {r.stderr}",
)
pathlib.Path(trees, "broken.tree.yaml").write_text("version: 1\nroot: { Nope: { child: {} } }\n")
r = run("bt", "export", os.path.join(trees, "broken.tree.yaml"))
check(r.returncode == 1 and "broken.tree.yaml:2" in r.stderr and r.stdout == "", f"a tree with errors: {r.stderr}")


# fw scaffold's BT kinds
def scaffold(*args):
    return run("scaffold", *args, "--root", project)


r = scaffold(
    "Grab", "--kind", "bt_action", "--input", "x=fw/int32", "--inout", "n=fw/float64", "--output", "y=fw/string"
)
path = os.path.join(project, "algorithms", "Grab", "Grab.cpp")
text = pathlib.Path(path).read_text() if os.path.exists(path) else ""
check(r.returncode == 0 and "FW_REGISTER_BT_ACTION(Grab" in text and '("n", double, inout)' in text, text)
check("fw::bt::Status Grab(const std::int32_t& x, fw::InOut<double>& n, std::string& y)" in text, text)
ok, err = compiles(path)
check(ok, "bt_action compiles: " + err)

r = scaffold("GrabC", "--kind", "bt_action", "--class", "--input", "x=fw/int32", "--output", "y=fw/bool")
path = os.path.join(project, "algorithms", "GrabC", "GrabC.cpp")
ok, err = compiles(path)
check(
    r.returncode == 0 and "ON_TICK(&GrabC::tick" in pathlib.Path(path).read_text() and ok, "bt_action --class: " + err
)

r = scaffold(
    "Walk",
    "--kind",
    "bt_stateful",
    "--input",
    "goal=geometry_msgs/msg/PoseStamped",
    "--inout",
    "k=fw/int64",
    "--output",
    "cmd=fw/float32",
)
path = os.path.join(project, "algorithms", "Walk", "Walk.cpp")
text = pathlib.Path(path).read_text()
check(
    r.returncode == 0
    and "ON_START(&Walk::start" in text
    and "ON_HALTED(&Walk::halted" in text
    and "fw::Optional<const geometry_msgs::msg::PoseStamped&> goal" in text,
    text,
)
check("#include <geometry_msgs/msg/pose_stamped.hpp>" in text, "a ROS type's header")
# A ROS header needs ROS; the same without it compiles here
r = scaffold(
    "Walk2", "--kind", "bt_stateful", "--input", "goal=fw/int32", "--inout", "k=fw/int64", "--output", "cmd=fw/float32"
)
ok, err = compiles(os.path.join(project, "algorithms", "Walk2", "Walk2.cpp"))
check(r.returncode == 0 and ok, "bt_stateful compiles: " + err)

for args, cls in ((["--input", "a=fw/bool"], False), (["--class", "--input", "a=fw/bool"], True)):
    name = "IsOn" + ("C" if cls else "")
    r = scaffold(name, "--kind", "bt_condition", *args)
    path = os.path.join(project, "algorithms", name, name + ".cpp")
    ok, err = compiles(path)
    reg = "FW_REGISTER_BT_CONDITION_CLASS(" if cls else "FW_REGISTER_BT_CONDITION("
    check(r.returncode == 0 and reg + name in pathlib.Path(path).read_text() and ok, f"bt_condition {args}: {err}")

r = scaffold("Bad", "--kind", "bt_condition", "--output", "y=fw/bool")
check(r.returncode == 1 and "writes nothing" in r.stderr, f"a condition with an output: {r.stderr}")
r = scaffold("Bad", "--kind", "algorithm", "--inout", "y=fw/bool")
check(r.returncode == 1 and "--inout is a BT leaf's port" in r.stderr, f"--inout on an algorithm: {r.stderr}")
r = scaffold("Bad", "--kind", "bt_action", "--input", "children=fw/bool")
check(r.returncode == 1 and "reserved" in r.stderr, f"a reserved port name: {r.stderr}")
check(not os.path.exists(os.path.join(project, "algorithms", "Bad")), "nothing written for the errors")

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
