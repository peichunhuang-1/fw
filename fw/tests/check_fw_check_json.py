"""fw check --json: structured diagnostics with their place in the file, unsaved content from stdin, and
stdout carrying the JSON only.

usage: check_fw_check_json.py <fw> <scratch dir>
"""

import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import sys

from checks import check, finish

fw, scratch = sys.argv[1:3]


shutil.rmtree(scratch, ignore_errors=True)
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
pathlib.Path(project, "package.xml").write_text("<package/>")
graph = os.path.join(project, "graphs", "a.graph.yaml")


def run(*args, text=None):
    r = subprocess.run([fw, "check", "--json", *args, graph], input=text, capture_output=True, text=True, timeout=60)
    return r.returncode, json.loads(r.stdout)


HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n"
GOOD = HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\n"

# A cycle with no latest connection: R1, naming its blocks and edges, at the line of an edge
cycle = GOOD + "edges:\n  - a.out -> b.a\n  - b.out -> a.a\n"
pathlib.Path(graph).write_text(cycle)
code, doc = run()
check(code == 1 and doc["ok"] is False and doc["fw_check"] == 1, f"a cycle fails: {doc}")
check(len(doc["sha256"]) == 64, "the graph's hash: {}".format(doc["sha256"]))
r1 = [d for d in doc["diagnostics"] if d["code"] == "R1"]
check(len(r1) == 1, "one R1: {}".format(doc["diagnostics"]))
if r1:
    check(r1[0]["severity"] == "error" and r1[0]["message"].startswith("R1: cycle"), f"R1 keeps its text: {r1[0]}")
    check(set(r1[0]["blocks"]) == {"a", "b"}, f"R1 names the blocks on the cycle: {r1[0]}")
    check(r1[0]["line"] in (9, 10), f"R1 points to the line of an edge on the cycle: {r1[0]}")
    check(
        sorted((e["from"], e["to"]) for e in r1[0]["edges"]) == [("a.out", "b.a"), ("b.out", "a.a")],
        f"R1 names the edges of the cycle: {r1[0]}",
    )

# Unsaved content wins over the file; the same file stays as it was
code, doc = run("--stdin", text=GOOD)
errors = [d for d in doc["diagnostics"] if d["severity"] == "error"]
check(code == 0 and doc["ok"] is True and not errors, f"the unsaved graph is fine: {doc}")
check(all(d["code"] != "R1" for d in doc["diagnostics"]), f"no R1 from the file on disk: {doc}")

# An edge's problem names the edge, at its line
edge = GOOD + "edges:\n  - a.nope -> b.a\n"
code, doc = run("--stdin", text=edge)
found = [d for d in doc["diagnostics"] if d["edges"] == [{"from": "a.nope", "to": "b.a"}]]
check(code == 1 and found and found[0]["line"] == 9, "an edge's diagnostic: {}".format(doc["diagnostics"]))

# An unconnected input names the port as well as the block
code, doc = run("--stdin", text=GOOD)
unconnected = [d for d in doc["diagnostics"] if d["code"] == "unconnected"]
check(any("a.a" in d["ports"] and d["blocks"] == ["a"] for d in unconnected), f"an unconnected port: {unconnected}")

# The thread budget, per box, with the cores declared or not
code, doc = run("--stdin", text=GOOD)
b = doc["budget"]
check(
    b and b["cores_declared"] is False and b["cores"] > 0 and b["total"] == b["boxes"][0]["threads"],
    f"budget, this machine: {b}",
)
check(b and [x["name"] for x in b["boxes"]] == ["main"] and b["boxes"][0]["workers"] >= 1, f"budget of a box: {b}")
two = (
    "version: 1\nros_distro: humble\ncores: 3\nboxes:\n  p:\n    workers: 2\n    blocks:\n      a: { algorithm: fw/Not }\n"
    "  q:\n    workers: 2\n    blocks:\n      b: { algorithm: fw/Not }\n"
)
code, doc = run("--stdin", text=two)
b = doc["budget"]
check(
    b
    == {
        "cores": 3,
        "cores_declared": True,
        "total": 4,
        "boxes": [{"name": "p", "workers": 2, "threads": 2}, {"name": "q", "workers": 2, "threads": 2}],
    },
    f"budget, declared: {b}",
)
over = [d for d in doc["diagnostics"] if d["code"] == "thread_budget"]
check(len(over) == 1 and over[0]["boxes"] == ["p", "q"], f"over the budget names the boxes: {over}")
code, doc = run("--stdin", text=GOOD + "edges:\n  - a.nope -> b.a\n")
check(doc["budget"] is None, "no budget from a graph that does not resolve: {}".format(doc["budget"]))

# Each cross-box connection's QoS as resolved, with the graph's override and the limits of one; none in one box
crossing = (
    "version: 1\nros_distro: humble\nboxes:\n  p:\n    blocks:\n      a: { algorithm: fw/Not }\n"
    "      c: { algorithm: fw/Not }\n  q:\n    blocks:\n      b: { algorithm: fw/Not }\n"
    "      d: { algorithm: fw/And }\nedges:\n  - a.out -> b.a\n"
    "  - { from: c.out, to: d.a, qos: { reliability: reliable, depth: 5 } }\n  - a.out -> d.b\n"
)
code, doc = run("--stdin", text=crossing)
conns = {(c["from"], c["to"]): c for c in doc.get("connections", [])}
check(set(conns) == {("a.out", "b.a"), ("c.out", "d.a"), ("a.out", "d.b")}, f"the cross-box connections: {conns}")
plain, over, latest = conns.get(("a.out", "b.a"), {}), conns.get(("c.out", "d.a"), {}), conns.get(("a.out", "d.b"), {})
check(
    plain.get("reliability") == "best_effort"
    and plain.get("depth") == 1
    and plain.get("override") is None
    and plain.get("from_box") == "p"
    and plain.get("to_box") == "q"
    and plain.get("link") is None
    and plain.get("stream") is None
    and plain.get("latest") is False
    and plain.get("job") is False,
    f"a plain output into a queue: best_effort, the queue's depth: {plain}",
)
check(
    over.get("reliability") == "reliable"
    and over.get("depth") == 5
    and over.get("override") == {"reliability": "reliable", "depth": 5},
    f"the graph's override: {over}",
)
check(
    latest.get("latest") is True and latest.get("reliability") == "reliable" and latest.get("depth") == 1,
    f"into a latest input: {latest}",
)
code, doc = run("--stdin", text=GOOD + "edges:\n  - a.out -> b.a\n")
check(doc.get("connections") == [], "no connection crosses boxes in one box: {}".format(doc.get("connections")))

# A parse error has the line; nothing later runs
code, doc = run("--stdin", text="version: 1\nros_distro: humble\nbogus: 1\n")
check(
    code == 1 and any(d["line"] == 3 for d in doc["diagnostics"]),
    "an unknown key's line: {}".format(doc["diagnostics"]),
)
code, doc = run("--stdin", text="a: [\n")
check(code == 1 and doc["diagnostics"] and doc["diagnostics"][0]["line"] > 0, f"a YAML error's line: {doc}")

# A warning alone is ok: a trigger input left unconnected
code, doc = run("--stdin", text=GOOD)
check(
    code == 0 and any(d["severity"] == "warning" and d["blocks"] for d in doc["diagnostics"]),
    "warnings do not fail, and name their block: {}".format(doc["diagnostics"]),
)

# A block type nobody provides is at the line of the block using it
code, doc = run("--stdin", text=HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: no_such_block }\n")
missing = [d for d in doc["diagnostics"] if "no_such_block" in d["message"]]
check(
    code == 1 and len(missing) == 1 and missing[0]["blocks"] == ["b"] and missing[0]["line"] == 7,
    "a missing block type: {}".format(doc["diagnostics"]),
)

# Behavior blocks: a tree file's diagnostics name that file, with its line; the graph's block says so
os.makedirs(os.path.join(project, "graphs", "trees"), exist_ok=True)
TREE = (
    "version: 1\ninputs:\n  x: { type: fw/bool, mode: trigger, queue: { depth: 1 } }\nroot:\n  Sequence:\n"
    "    children:\n      - AlwaysSuccess: {}\n"
)
pathlib.Path(project, "graphs", "trees", "t.tree.yaml").write_text(TREE)
WITH_TREE = (
    HEAD + "      a: { algorithm: fw/Not }\n      nav: { tree: trees/t.tree.yaml }\nedges:\n  - a.out -> nav.x\n"
)
code, doc = run("--stdin", text=WITH_TREE)
errors = [d for d in doc["diagnostics"] if d["severity"] == "error"]
check(code == 0 and not errors, "a graph with a tree checks: {}".format(doc["diagnostics"]))
check(
    all(d["file"] == "" for d in doc["diagnostics"]),
    "the graph's own diagnostics have no file: {}".format(doc["diagnostics"]),
)
pathlib.Path(project, "graphs", "trees", "t.tree.yaml").write_text(
    TREE + "      - SetBlackboard: { value: 3, output_key: nokey }\n"
)
code, doc = run("--stdin", text=WITH_TREE)
typeless = [d for d in doc["diagnostics"] if "key 'nokey' has no type" in d["message"]]
check(code == 1 and len(typeless) == 1, "a load-time error in the tree: {}".format(doc["diagnostics"]))
if typeless:
    d = typeless[0]
    check(
        d["file"] == "trees/t.tree.yaml" and d["tree"] == "trees/t.tree.yaml" and d["line"] == 8 and d["column"] > 1,
        f"it is placed in the tree file: {d}",
    )
    check(d["blocks"] == ["nav"] and d["nodes"] == ["SetBlackboard"] and d["keys"] == ["nokey"], f"and names it: {d}")
pathlib.Path(project, "graphs", "trees", "t.tree.yaml").write_text(TREE + "      - Bogus: { children: [] }\n")
code, doc = run("--stdin", text=WITH_TREE)
parse_err = [d for d in doc["diagnostics"] if "a leaf has no children" in d["message"]]
note = [d for d in doc["diagnostics"] if d["severity"] == "info" and "has errors" in d["message"]]
check(
    code == 1 and parse_err and parse_err[0]["file"] == "trees/t.tree.yaml" and parse_err[0]["line"] == 8,
    "a parse error in the tree: {}".format(doc["diagnostics"]),
)
check(
    note and note[0]["file"] == "" and note[0]["line"] == 7,
    "the graph's block notes it (info): {}".format(doc["diagnostics"]),
)

# The trees the graph reads: interface, nodes in preorder with the parser's names, keys' types
trees_dir = os.path.join(project, "graphs", "trees")
SUB = (
    "version: 1\ninputs:\n  goal: { type: fw/bool }\nblackboard:\n  seen: { type: fw/int32, init: 0 }\n"
    "root:\n  SkipUnlessUpdated: { entry: goal, child: { AlwaysSuccess: {} } }\n"
)
pathlib.Path(trees_dir, "sub.tree.yaml").write_text(SUB)
TREE2 = (
    TREE + '      - AlwaysSuccess: {}\n      - SubTree: { tree: trees/sub.tree.yaml, name: approach, goal: "{x}" }\n'
)
pathlib.Path(trees_dir, "t.tree.yaml").write_text(TREE2)
code, doc = run("--stdin", text=WITH_TREE)
trees = {t["path"]: t for t in doc.get("trees", [])}
check(code == 0 and sorted(trees) == ["trees/sub.tree.yaml", "trees/t.tree.yaml"], f"trees, SubTrees included: {doc}")
if len(trees) == 2:
    t = trees["trees/t.tree.yaml"]
    names = [(n["name"], n["class"], n["parent"]) for n in t["nodes"]]
    check(
        names
        == [
            ("Sequence", "control", -1),
            ("AlwaysSuccess", "leaf", 0),
            ("AlwaysSuccess_2", "leaf", 0),
            ("approach", "subtree", 0),
        ],
        f"nodes in preorder, named as the parser does: {names}",
    )
    check(
        t["nodes"][3]["tree"] == "trees/sub.tree.yaml" and t["nodes"][1]["line"] == 7,
        "with places: {}".format(t["nodes"]),
    )
    check(
        [{k: v for k, v in i.items() if k != "column"} for i in t["inputs"]]
        == [{"name": "x", "type": "fw/bool", "mode": "trigger", "line": 3}],
        "the interface: {}".format(t["inputs"]),
    )
    check(t["keys"] == {"x": "fw/bool"}, "the keys' types: {}".format(t["keys"]))
    check(
        trees["trees/sub.tree.yaml"]["keys"] == {"goal": "fw/bool", "seen": "fw/int32"},
        "a SubTree's keys: {}".format(trees["trees/sub.tree.yaml"]["keys"]),
    )
    check(len(t["sha256"]) == 64, "and its sha256")

# --stdin-files: unsaved tree text stands in for the file, SubTrees too
pathlib.Path(trees_dir, "sub.tree.yaml").write_text(SUB + "bogus: 1\n")
files = {"graph": WITH_TREE, "files": {"trees/sub.tree.yaml": SUB.replace("fw/int32", "fw/int64")}}
code, doc = run("--stdin-files", text=json.dumps(files))
trees = {t["path"]: t for t in doc.get("trees", [])}
check(
    code == 0 and trees.get("trees/sub.tree.yaml", {}).get("keys", {}).get("seen") == "fw/int64",
    f"--stdin-files reads the unsaved SubTree: {doc}",
)
code, doc = run("--stdin-files", text=json.dumps({"graph": WITH_TREE}))
bad = [d for d in doc["diagnostics"] if d["file"] == "trees/sub.tree.yaml" and "bogus" in d["message"]]
check(code == 1 and bad, "without it the file on disk is read: {}".format(doc["diagnostics"]))
check(
    subprocess.run(
        [fw, "check", "--json", "--stdin-files", graph], input="[1]", capture_output=True, text=True, timeout=60
    ).returncode
    == 2,
    "--stdin-files needs an object",
)
pathlib.Path(trees_dir, "sub.tree.yaml").write_text(SUB)

# A graph with an error still gives its trees, without key types (the load-time checks did not run)
code, doc = run("--stdin", text=WITH_TREE + "unknown_key: 1\n")
check(
    code == 1
    and [t["path"] for t in doc["trees"]] == ["trees/sub.tree.yaml", "trees/t.tree.yaml"]
    and all(t["keys"] is None for t in doc["trees"]),
    "trees of a graph with errors: {}".format(doc.get("trees")),
)


# --tree: a tree file alone, parsed only
def run_tree(path, *args, text=None):
    r = subprocess.run(
        [fw, "check", "--json", *args, "--tree", path], input=text, capture_output=True, text=True, timeout=60
    )
    return r.returncode, json.loads(r.stdout)


code, doc = run_tree(os.path.join(trees_dir, "t.tree.yaml"))
check(
    code == 0
    and [t["path"] for t in doc["trees"]] == ["trees/sub.tree.yaml", "trees/t.tree.yaml"]
    and doc["budget"] is None
    and all(t["keys"] is None for t in doc["trees"]),
    f"--tree: {doc}",
)
code, doc = run_tree(
    os.path.join(trees_dir, "t.tree.yaml"),
    "--stdin-files",
    text=json.dumps({"files": {"trees/t.tree.yaml": TREE + "      - Bogus: { children: [] }\n"}}),
)
check(
    code == 1
    and doc["trees"] == []
    and doc["diagnostics"][0]["file"] == "trees/t.tree.yaml"
    and doc["diagnostics"][0]["line"] == 8,
    f"--tree with unsaved text: {doc}",
)
pathlib.Path(project, "x.tree.yaml").write_text(TREE)
code, doc = run_tree(os.path.join(project, "x.tree.yaml"))
check(code == 1 and "graphs/" in doc["diagnostics"][0]["message"], f"--tree outside graphs/: {doc}")
check(
    subprocess.run([fw, "check", "--tree", graph], capture_output=True, timeout=60).returncode != 0,
    "--tree needs --json",
)

# fw manifest: the built-in tree nodes
env = dict(os.environ, AMENT_PREFIX_PATH="")
m = subprocess.run([fw, "manifest"], capture_output=True, text=True, timeout=60, env=env)
builtins = {b["kind"]: b for b in json.loads(m.stdout).get("bt_builtins", [])} if m.returncode == 0 else {}
check(
    builtins.get("Switch3", {}).get("children") == {"min": 4, "max": 4}
    and builtins.get("Sequence", {}).get("children") == {"min": 1, "max": -1}
    and builtins.get("Inverter", {}).get("class") == "decorator",
    f"bt_builtins: {m.stdout[-400:]}",
)
par = {p["name"]: p for p in builtins.get("Parallel", {}).get("params", [])}
check(
    par.get("success_count") == {"name": "success_count", "form": "count", "required": False, "default": "-1"},
    f"a parameter's form and default: {par}",
)
check(
    [p["form"] for p in builtins.get("Switch2", {}).get("params", [])] == ["key_ref", "literal", "literal"]
    and builtins.get("SkipUnlessUpdated", {}).get("params", [{}])[0].get("form") == "key",
    "key parameters",
)

# Without --json the command is as before
pathlib.Path(graph).write_text(GOOD)
plain = subprocess.run([fw, "check", graph], capture_output=True, text=True, timeout=60)
check(plain.returncode == 0 and "ok (1 box(es), 2 block(s))" in plain.stdout, f"plain check: {plain.stdout}")
check(
    subprocess.run([fw, "check", "--stdin", graph], capture_output=True, timeout=60).returncode != 0,
    "--stdin needs --json",
)

# Sub-graphs: a diagnostic about an inner block names its instance path and file,
# at the instance's line in the graph; the result lists the instances with their ports
os.makedirs(os.path.join(project, "graphs", "subgraphs"), exist_ok=True)
pathlib.Path(project, "graphs", "subgraphs", "pair.subgraph.yaml").write_text(
    "version: 1\ndescription: two nots\nblocks:\n  p: { algorithm: fw/Not }\n  q: { algorithm: fw/Not }\n"
    "edges:\n  - p.out -> q.a\nports:\n  inputs:\n    in: { to: p.a }\n  outputs:\n    out: { from: q.out }\n"
)
placed = (
    HEAD + "      a: { algorithm: fw/Not }\n      left: { subgraph: subgraphs/pair.subgraph.yaml }\n"
    "      right: { subgraph: subgraphs/pair.subgraph.yaml }\nedges:\n  - a.out -> left.in\n  - left.out -> a.a\n"
)
code, doc = run("--stdin", text=placed)
inst = {s["name"]: s for s in doc.get("subgraphs", [])}
check(
    set(inst) == {"left", "right"}
    and inst["left"]["inputs"] == {"in": ["left__p.a"]}
    and inst["left"]["outputs"] == {"out": "left__q.out"}
    and inst["left"]["description"] == "two nots"
    and inst["right"]["box"] == "main",
    "the instances: {}".format(doc.get("subgraphs")),
)
check(inst["left"].get("probes") == {}, "an instance's probes, none here: {}".format(inst["left"].get("probes")))
check(inst["left"].get("trees") == {}, "an instance's behavior blocks, none here: {}".format(inst["left"].get("trees")))
# The graph's sha256 (a running box's) is made from the text and sub_files, as the editor makes it from its own text
subs = doc.get("sub_files", [])
whole = placed + "".join("\n{}\n{}".format(f["file"], f["sha256"]) for f in subs)
check(
    len(subs) == 2
    and all(f["file"].endswith("pair.subgraph.yaml") for f in subs)
    and doc["sha256"] == hashlib.sha256(whole.encode()).hexdigest(),
    f"sub_files: {subs}",
)
unconnected = [d for d in doc["diagnostics"] if d["code"] == "unconnected" and d["blocks"] == ["right__p"]]
check(
    unconnected
    and unconnected[0].get("instance_path") == ["right"]
    and unconnected[0].get("inner_name") == "p"
    and unconnected[0].get("subgraph") == "subgraphs/pair.subgraph.yaml"
    and unconnected[0]["line"] == 8,
    "an inner block's diagnostic: {}".format(doc["diagnostics"]),
)
plain_diag = [d for d in doc["diagnostics"] if d["blocks"] == ["a"]]
check(all("instance_path" not in d for d in plain_diag), f"a graph block's diagnostic has no instance: {plain_diag}")
check(doc.get("targets_checked") == ["real"], "the targets checked: {}".format(doc.get("targets_checked")))
check(
    all(d.get("targets") == ["real"] for d in doc["diagnostics"]),
    "each diagnostic's targets: {}".format(doc["diagnostics"]),
)
check(
    unconnected and "never runs its handler" in unconnected[0].get("cause", "") and unconnected[0].get("suggestion"),
    f"a coded diagnostic carries its cause and a fix: {unconnected}",
)
# fw check --explain: the cause and fix after the messages, with the sub-graph instance
pathlib.Path(graph).write_text(placed)
ex = subprocess.run([fw, "check", "--explain", graph], capture_output=True, text=True, timeout=60)
check(
    "[unconnected]" in ex.stderr
    and "in sub-graph instance right, block 'p' of subgraphs/pair.subgraph.yaml" in ex.stderr
    and "fix: Connect it" in ex.stderr
    and "checked target(s): real" in ex.stderr,
    f"fw check --explain: {ex.stderr[-1500:]}",
)
check(
    subprocess.run([fw, "check", "--json", "--explain", graph], capture_output=True, timeout=60).returncode != 0,
    "--explain is not with --json",
)
code, doc = run("--stdin", text=placed.replace("left.out -> a.a", "left.nope -> a.a"))
port = [d for d in doc["diagnostics"] if d["code"] == "subgraph_port"]
check(
    code == 1 and port and port[0]["line"] == 11 and "has no output 'nope'" in port[0]["message"],
    "a connection to a port the instance does not have: {}".format(doc["diagnostics"]),
)
# A tap of an instance's output: its message names it as written (left.out, left/p.out), not by the name it runs under
# (left__q.out), which is nowhere in the file; the editor still finds it by ports, in run names
tapped = placed + "taps:\n  - { output: left.out, record: true }\n  - { output: left/p.out, record: true }\n"
code, doc = run("--stdin", text=tapped)
taps = [d for d in doc["diagnostics"] if d["message"].startswith("tap")]
check(
    code == 1
    and any("'left.out'" in d["message"] for d in taps)
    and any("'left/p.out'" in d["message"] for d in taps)
    and not any("__" in d["message"] for d in taps)
    and any("left__q.out" in d["ports"] for d in taps),
    f"a tap of an instance names it as written: {taps}",
)
pathlib.Path(graph).write_text(tapped)
plain = subprocess.run([fw, "check", graph], capture_output=True, text=True, timeout=60)
tap_lines = [line for line in plain.stderr.splitlines() if line.startswith("error: tap")]
check(
    any("'left.out'" in line for line in tap_lines) and not any("__" in line for line in tap_lines),
    f"fw check names it as written too: {plain.stderr}",
)
with open(os.path.join(project, "graphs", "subgraphs", "pair.subgraph.yaml"), "a") as f:
    f.write("boxes: {}\n")
code, doc = run("--stdin", text=placed)
bad = [d for d in doc["diagnostics"] if "a sub-graph runs in the box of its instance" in d["message"]]
check(
    code == 1
    and bad
    and bad[0]["file"] == "subgraphs/pair.subgraph.yaml"
    and bad[0]["line"] == 13
    and bad[0]["code"] == "subgraph_parent_key",
    "an error in the sub-graph file is placed in that file: {}".format(doc["diagnostics"]),
)

finish()
