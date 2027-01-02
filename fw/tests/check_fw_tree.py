"""fw tree: every operation of fw tree edit, in both ways of asking for it (edit_checks.py), and new.

The cases are in fixtures/tree_edits.yaml, and the operations as the editor knows them in
fixtures/tree_operations.json. Which ports take a resource comes from the packages and the trees of the project that
this writes.

usage: check_fw_tree.py <fw> <source dir> <scratch dir> [--update]
"""

import json
import os
import pathlib
import subprocess
import sys

import yaml
from checks import check, finish
from edit_checks import EditCheck, op, read, tall, write

fw, source, scratch = sys.argv[1:4]
prefix = pathlib.Path(scratch, "install").absolute()
env = {**os.environ, "AMENT_PREFIX_PATH": f"{prefix}:{os.environ.get('AMENT_PREFIX_PATH', '')}"}
trees = EditCheck("tree", fw, source, scratch, "--update" in sys.argv[4:], env)
here, run, edited = trees.here, trees.run, trees.edited


def rename(a, b):
    return op("rename_key", **{"from": a, "to": b})


# The package nav: Plan takes the resource map, MoveTo none; its tree park takes yard, the project's tree dock grid.
# A package whose manifest cannot be read says nothing of the others' blocks
share = prefix / "share"
for package, manifest in [
    (
        "nav",
        {
            "fw_manifest": 1,
            "package": "nav",
            "libraries": [],
            "blocks": [{"name": "Plan", "resources": [{"name": "map"}]}, {"name": "MoveTo", "resources": []}],
        },
    ),
    ("broken", None),
]:
    (share / package).mkdir(parents=True)
    write(share / package / "fw_manifest.json", json.dumps(manifest) if manifest else "{")
    index = share / "ament_index" / "resource_index" / "fw_blocks"
    index.mkdir(parents=True, exist_ok=True)
    write(index / package, "")
for folder, name, resource in [(share / "nav" / "trees", "park", "yard"), (here / "graphs" / "trees", "dock", "grid")]:
    folder.mkdir(parents=True)
    write(
        folder / f"{name}.tree.yaml", f"version: 1\nresources:\n  {resource}: {{ type: nav/Map }}\nroot:\n  A: {{}}\n"
    )
write(here / "package.xml", "<package><name>p</name></package>")

trees.cases()


# ---- Comments ----
# Each comment says what owns it (#@<names>): an edit may lose it only if it takes out one of those names

LINES = """#@file
version: 1   #@version
inputs:   #@inputs
  #@file a header, no key's

  #@goal
  goal: { type: fw/bool, mode: trigger, queue: { depth: 1 } }   #@goal
  #@cloud
  cloud:   #@cloud
    #@cloud
    type: nav/Cloud   #@cloud,cloud-type
    mode: trigger   #@cloud
    #@cloud,cloud-queue
    queue:   #@cloud,cloud-queue
      depth: 4   #@cloud,cloud-queue,cloud-depth
      policy: drop_newest   #@cloud,cloud-queue
  a: { type: fw/float64, mode: sync }   #@a
  b:
    type: fw/float64   #@b
    mode: sync   #@b
blackboard:   #@blackboard
  #@count
  count: { type: fw/int32, init: 0 }   #@count
  start:
    type: fw/int32   #@start
    #@start,start-init
    init: 1   #@start,start-init
  spare: { type: fw/bool }   #@spare
outputs:
  out: { type: fw/bool }   #@out
resources:   #@resources
  #@map
  map: { type: nav/Map }   #@map
  free: { type: nav/Map }   #@free
#@tick
tick: { period: 1s }   #@tick
sync:   #@sync
  #@sync,slop
  slop: 10ms   #@sync,slop
#@root
root:   #@root
  #@root,main
  Sequence:   #@root,main
    name: main   #@root,main,main-name
    #@root,main,children
    children:   #@root,main,children
      #@root,skip
      - SkipUnlessUpdated:   #@root,skip
          #@root,skip
          entry: goal   #@root,skip
          #@root,skip,plan
          child:   #@root,skip,plan
            #@root,skip,plan
            Plan:   #@root,skip,plan
              goal: "{goal}"   #@root,skip,plan
              #@root,skip,plan,plan-path
              path: "{route}"   #@root,skip,plan,plan-path
              map: "{map}"   #@root,skip,plan,plan-map
      #@root,set
      - SetBlackboard: { output_key: count, value: "{goal}" }   #@root,set
      #@root,tries
      - Fallback:   #@root,tries
          #@root,tries
          name: tries   #@root,tries
          children:   #@root,tries
            #@root,tries,go
            - MoveTo:   #@root,tries,go
                goal: true   #@root,tries,go
                #@root,tries,go,go-n
                n: "{start}"   #@root,tries,go,go-n
            - Sleep: { duration: 1s }   #@root,tries,nap
      - Inverter:   #@root,turn
          #@root,turn,no
          child: { AlwaysFailure: { name: no } }   #@root,turn,no
      - Repeat: { num_cycles: 2 }   #@root,twice
"""
# The same in { } over lines, comments inside them
FLOW = """version: 1   #@version
inputs: { goal: { type: fw/bool, mode: trigger, queue: { depth: 1 } },   #@goal
  cloud: { type: nav/Cloud,   #@cloud
    mode: trigger,   #@cloud
    queue: { depth: 4, policy: drop_newest } },   #@cloud
  a: { type: fw/float64, mode: sync },   #@a
  b: { type: fw/float64, mode: sync } }   #@b
blackboard: { count: { type: fw/int32, init: 0 },   #@count
  start: { type: fw/int32, init: 1 },   #@start
  spare: { type: fw/bool } }   #@spare
outputs: { out: { type: fw/bool } }   #@out
resources: { map: { type: nav/Map },   #@map
  free: { type: nav/Map } }   #@free
tick: { period: 1s }   #@tick
sync: { slop: 10ms }   #@sync
root: { Sequence: { name: main,   #@root,main,main-name
    children: [   #@root,main
      #@root,skip
      { SkipUnlessUpdated: { entry: goal,   #@root,skip
          child: { Plan: { goal: "{goal}",   #@root,skip,plan
              path: "{route}",   #@root,skip,plan,plan-path
              map: "{map}" } } } },   #@root,skip
      { SetBlackboard: { output_key: count, value: "{goal}" } },   #@root,set
      #@root,tries
      { Fallback: { name: tries, children: [   #@root,tries
          { MoveTo: { goal: true,   #@root,tries,go
              n: "{start}" } },   #@root,tries,go
          { Sleep: { duration: 1s } } ] } },   #@root,tries
      { Inverter: { child: { AlwaysFailure: { name: no } } } },   #@root,turn
      { Repeat: { num_cycles: 2 } } ] } }   #@root
"""

# [the operations, the names they take out]
COMMENT_CASES = [
    ([op("add_node", kind="Sleep", parent="main", index=0)], []),
    ([op("add_node", kind="Sleep", parent="main", index=1)], []),
    ([op("add_node", kind="Sleep", parent="main")], []),
    ([op("add_node", kind="Sleep", parent="tries", index=1)], []),
    ([op("add_node", kind="Sleep", parent="Repeat")], []),
    ([op("add_node", kind="Sequence", parent="Repeat"), op("add_node", kind="Sleep", parent="Sequence")], []),
    ([op("remove_nodes", nodes=["Plan"])], ["plan"]),
    ([op("remove_nodes", nodes=["SkipUnlessUpdated"])], ["skip"]),
    ([op("remove_nodes", nodes=["SetBlackboard"])], ["set"]),
    ([op("remove_nodes", nodes=["MoveTo"])], ["go"]),
    ([op("remove_nodes", nodes=["Sleep"])], ["nap"]),
    ([op("remove_nodes", nodes=["no"])], ["no"]),
    ([op("remove_nodes", nodes=["tries", "Inverter"])], ["tries", "turn"]),
    ([op("remove_nodes", nodes=["."])], ["root"]),
    ([op("remove_nodes", nodes=["."]), op("add_node", kind="Sequence")], ["root"]),
    ([op("move_node", node="tries", parent="main", index=0)], []),
    ([op("move_node", node="SkipUnlessUpdated", parent="main")], []),
    ([op("move_node", node="SetBlackboard", parent="main", index=4)], []),
    ([op("move_node", node="Plan", parent="tries", index=0)], []),
    ([op("move_node", node="tries", parent="Repeat")], []),
    ([op("move_node", node="SetBlackboard", parent="Repeat")], []),
    ([op("move_node", node="MoveTo", parent="main", index=1)], []),
    ([op("move_node", node="Sleep", parent="Repeat")], []),
    ([op("move_node", node="no", parent="tries")], []),
    ([op("move_node", node="SkipUnlessUpdated", parent="tries", index=1)], []),
    ([op("set_node", node="main", key="name", value="top")], []),
    ([op("set_node", node="main", key="name")], ["main-name"]),
    ([op("set_node", node="Plan", key="goal", value="true")], []),
    ([op("set_node", node="Plan", key="path")], ["plan-path"]),
    ([op("set_node", node="Plan", key="speed", value="3")], []),
    ([op("set_node", node="SetBlackboard", key="value", value="3")], []),
    ([op("set_node", node="Repeat", key="num_cycles", value="3")], []),
    ([op("connect", node="MoveTo", port="goal", key="goal")], []),
    ([op("connect", node="MoveTo", port="cmd", key="out")], []),
    ([op("connect", node="SkipUnlessUpdated", port="entry", key="a")], []),
    ([op("add_key", section="inputs", name="x", type="fw/bool")], []),
    ([op("add_key", section="blackboard", name="x", type="fw/bool", init="true")], []),
    ([op("add_key", section="outputs", name="x", type="fw/bool")], []),
    ([op("add_key", section="resources", name="x", type="nav/Map")], []),
    ([op("set_key", key="goal", field="type", value="fw/int32")], []),
    ([op("set_key", key="cloud", field="type", value="fw/int32")], []),
    ([op("set_key", key="count", field="init", value="2")], []),
    ([op("set_key", key="start", field="init", value="[1, 2]")], []),
    ([op("set_key", key="start", field="init")], ["start-init"]),
    ([op("set_key", key="spare", field="init", value="true")], []),
    ([op("set_mode", key="goal", mode="latest")], []),
    ([op("set_mode", key="cloud", mode="wake")], []),
    ([op("set_mode", key="cloud", mode="latest")], ["cloud-queue"]),
    ([op("set_mode", key="a", mode="trigger", depth=2)], []),
    ([op("set_mode", key="a", mode="latest"), op("set_mode", key="b", mode="latest")], ["sync"]),
    ([op("set_queue", key="goal", depth=2)], []),
    ([op("set_queue", key="goal", policy="drop_newest")], []),
    ([op("move_key", key="count", to="inputs")], []),
    ([op("move_key", key="start", to="inputs")], []),
    ([op("move_key", key="start", to="outputs")], ["start-init"]),
    ([op("move_key", key="goal", to="blackboard")], []),
    ([op("move_key", key="cloud", to="blackboard")], ["cloud-queue"]),
    ([op("move_key", key="goal", to="none")], ["goal"]),
    ([op("move_key", key="route", to="blackboard", type="fw/int32")], []),
    ([rename("goal", "target")], []),
    ([rename("start", "first")], []),
    ([rename("route", "way")], []),
    ([op("remove_key", key="route")], ["plan-path"]),
    ([op("remove_key", key="start")], ["start", "go-n"]),
    ([op("remove_key", key="cloud")], ["cloud"]),
    ([op("remove_key", key="spare")], ["spare"]),
    ([op("remove_key", key="out")], ["out"]),
    ([op("remove_key", key="a"), op("remove_key", key="b")], ["a", "b", "sync"]),
    ([op("remove_resource", resource="map")], ["map", "plan-map"]),
    ([op("remove_resource", resource="free")], ["free"]),
    ([op("set_tick", period="2s")], []),
    ([op("set_tick", period=None)], ["tick"]),
    ([op("set_sync", slop="5ms")], []),
    ([op("set_sync", slop=None)], ["sync"]),
    ([op("set_sync", exact=True)], ["slop"]),
]
TALL = tall(LINES)
check(yaml.safe_load(TALL) == yaml.safe_load(LINES) == yaml.safe_load(FLOW), "the files mean the same")
check(TALL.count(">-   #@") > 5, TALL)
trees.comments((LINES, FLOW, TALL), COMMENT_CASES)
trees.keys()


# ---- The command ----

PLAIN = "version: 1\nblackboard:\n  a: { type: fw/bool }\nroot:\n  Sequence:\n    children:\n      - MoveTo: {}\n"
trees.command(
    PLAIN,
    op("connect", node="MoveTo", port="goal", key="a"),
    PLAIN.replace("MoveTo: {}", 'MoveTo: { goal: "{a}" }'),
    rename("a", "b"),
    rename("b", "c"),
)
file = write(here / "g.tree.yaml", PLAIN)
for args, says in [
    (["connect", "node=MoveTo"], "'port'"),
    (["connect", "MoveTo"], "MoveTo"),
    (["add_node", "kind=Sleep", "parent=.", "index=last"], "whole number"),
    (["add_node", "kind=Sleep", "parent=.", "index=-1"], "index"),
    (["set_sync", "exact=maybe"], "exact"),
    (["move_node", "node=MoveTo", "parent=.", "index=-1"], "index"),
]:
    r = run("edit", file, *args)
    check(r.returncode == 1 and says in r.stderr.decode(), f"{args}: an error about {says}: {r}")
    check(read(file) == PLAIN, f"{args}: the file is as it was")
    write(file, PLAIN)
# Not only ASCII, before the place that changes
wide = PLAIN.replace("version: 1", "version: 1   # 註解 — é 🚗").replace("MoveTo: {}", "MoveTo: { say: 輪子 }")
check(edited(wide, [rename("a", "c")])["text"] == wide.replace("  a:", "  c:"), "behind characters of several bytes")

# A node that says no name has the one fw check gives it, also when a later node took the kind's name
NAMES = """version: 1
tick: { period: 1s }
root:
  Sequence:
    children:
      - AlwaysSuccess: {}
      - Sequence: { name: s, children: [ { Sequence: { name: Sequence, children: [ { AlwaysSuccess: {} } ] } } ] }
      - AlwaysSuccess: { name: AlwaysSuccess_2 }
      - AlwaysSuccess:
      - Inverter: { child: { AlwaysSuccess: { name: AlwaysSuccess } } }
"""
named = write(here / "graphs" / "trees" / "named.tree.yaml", NAMES)
r = subprocess.run([fw, "check", "--json", "--tree", named], capture_output=True, cwd=here, env=env)
nodes = next(t for t in json.loads(r.stdout)["trees"] if t["path"] == "trees/named.tree.yaml")["nodes"]
check(len(nodes) == 9, f"fw check names the nodes: {r}")
for n in nodes:
    got = edited(NAMES, [op("set_node", node=n["name"], key="here", value="1")])
    lines = [i for i, line in enumerate(got.get("text", "").split("\n"), 1) if "here: 1" in line]
    ours = edited(NAMES, [op("remove_nodes", nodes=[n["name"]])])
    check("error" not in got and "error" not in ours and len(lines) == 1, f"{n['name']}: {got}")
    # written on the node's own line, but for the root, whose settings are lines of their own
    check(n["parent"] < 0 or lines == [n["line"]], f"{n['name']} is at line {n['line']}, not {lines}")

# new: a tree without its root, which the first node is
check(trees.new() == "version: 1\n", "a new tree")
made = here / "graphs" / "deep" / "made.tree.yaml"
r = run("edit", made, "add_node", "kind=AlwaysSuccess")
check(read(made) == "version: 1\nroot:\n  AlwaysSuccess: { name: AlwaysSuccess }\n", f"{r} {read(made)}")

trees.listed()
finish()
