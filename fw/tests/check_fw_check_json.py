"""fw check --json (§4.9): structured diagnostics with their place in the file, unsaved content from stdin, and
stdout carrying the JSON only.

usage: check_fw_check_json.py <fw> <scratch dir>
"""

import hashlib
import json
import os
import shutil
import subprocess
import sys

fw, scratch = sys.argv[1:3]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


shutil.rmtree(scratch, ignore_errors=True)
project = os.path.join(scratch, "project")
os.makedirs(os.path.join(project, "graphs"))
open(os.path.join(project, "package.xml"), "w").write("<package/>")
graph = os.path.join(project, "graphs", "a.graph.yaml")


def run(*args, text=None):
    r = subprocess.run([fw, "check", "--json", *args, graph], input=text, capture_output=True, text=True, timeout=60)
    return r.returncode, json.loads(r.stdout)


HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n"
GOOD = HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\n"

# A cycle with no latest connection: R1, naming its blocks and edges, at the line of an edge
cycle = GOOD + "edges:\n  - a.out -> b.a\n  - b.out -> a.a\n"
open(graph, "w").write(cycle)
code, doc = run()
check(code == 1 and doc["ok"] is False and doc["fw_check"] == 1, "a cycle fails: %s" % doc)
check(len(doc["sha256"]) == 64, "the graph's hash: %s" % doc["sha256"])
r1 = [d for d in doc["diagnostics"] if d["code"] == "R1"]
check(len(r1) == 1, "one R1: %s" % doc["diagnostics"])
if r1:
    check(r1[0]["severity"] == "error" and r1[0]["message"].startswith("R1: cycle"), "R1 keeps its text: %s" % r1[0])
    check(set(r1[0]["blocks"]) == {"a", "b"}, "R1 names the blocks on the cycle: %s" % r1[0])
    check(r1[0]["line"] in (9, 10), "R1 points to the line of an edge on the cycle: %s" % r1[0])
    check(sorted((e["from"], e["to"]) for e in r1[0]["edges"]) == [("a.out", "b.a"), ("b.out", "a.a")],
          "R1 names the edges of the cycle: %s" % r1[0])

# Unsaved content wins over the file; the same file stays as it was
code, doc = run("--stdin", text=GOOD)
errors = [d for d in doc["diagnostics"] if d["severity"] == "error"]
check(code == 0 and doc["ok"] is True and not errors, "the unsaved graph is fine: %s" % doc)
check(all(d["code"] != "R1" for d in doc["diagnostics"]), "no R1 from the file on disk: %s" % doc)

# An edge's problem names the edge, at its line
edge = GOOD + "edges:\n  - a.nope -> b.a\n"
code, doc = run("--stdin", text=edge)
found = [d for d in doc["diagnostics"] if d["edges"] == [{"from": "a.nope", "to": "b.a"}]]
check(code == 1 and found and found[0]["line"] == 9, "an edge's diagnostic: %s" % doc["diagnostics"])

# An unconnected input names the port as well as the block
code, doc = run("--stdin", text=GOOD)
unconnected = [d for d in doc["diagnostics"] if d["code"] == "unconnected"]
check(any("a.a" in d["ports"] and d["blocks"] == ["a"] for d in unconnected), "an unconnected port: %s" % unconnected)

# The thread budget, per box, with the cores declared or not
code, doc = run("--stdin", text=GOOD)
b = doc["budget"]
check(b and b["cores_declared"] is False and b["cores"] > 0 and b["total"] == b["boxes"][0]["threads"], "budget, this machine: %s" % b)
check(b and [x["name"] for x in b["boxes"]] == ["main"] and b["boxes"][0]["workers"] >= 1, "budget of a box: %s" % b)
two = "version: 1\nros_distro: humble\ncores: 3\nboxes:\n  p:\n    workers: 2\n    blocks:\n      a: { algorithm: fw/Not }\n" \
      "  q:\n    workers: 2\n    blocks:\n      b: { algorithm: fw/Not }\n"
code, doc = run("--stdin", text=two)
b = doc["budget"]
check(b == {"cores": 3, "cores_declared": True, "total": 4,
            "boxes": [{"name": "p", "workers": 2, "threads": 2}, {"name": "q", "workers": 2, "threads": 2}]}, "budget, declared: %s" % b)
over = [d for d in doc["diagnostics"] if d["code"] == "thread_budget"]
check(len(over) == 1 and over[0]["boxes"] == ["p", "q"], "over the budget names the boxes: %s" % over)
code, doc = run("--stdin", text=GOOD + "edges:\n  - a.nope -> b.a\n")
check(doc["budget"] is None, "no budget from a graph that does not resolve: %s" % doc["budget"])

# A parse error has the line; nothing later runs
code, doc = run("--stdin", text="version: 1\nros_distro: humble\nbogus: 1\n")
check(code == 1 and any(d["line"] == 3 for d in doc["diagnostics"]), "an unknown key's line: %s" % doc["diagnostics"])
code, doc = run("--stdin", text="a: [\n")
check(code == 1 and doc["diagnostics"] and doc["diagnostics"][0]["line"] > 0, "a YAML error's line: %s" % doc)

# A warning alone is ok: a trigger input left unconnected
code, doc = run("--stdin", text=GOOD)
check(code == 0 and any(d["severity"] == "warning" and d["blocks"] for d in doc["diagnostics"]),
      "warnings do not fail, and name their block: %s" % doc["diagnostics"])

# A block type nobody provides is at the line of the block using it
code, doc = run("--stdin", text=HEAD + "      a: { algorithm: fw/Not }\n      b: { algorithm: no_such_block }\n")
missing = [d for d in doc["diagnostics"] if "no_such_block" in d["message"]]
check(code == 1 and len(missing) == 1 and missing[0]["blocks"] == ["b"] and missing[0]["line"] == 7,
      "a missing block type: %s" % doc["diagnostics"])

# Behavior blocks (§4.13): a tree file's diagnostics name that file, with its line; the graph's block says so
os.makedirs(os.path.join(project, "graphs", "trees"), exist_ok=True)
TREE = "version: 1\ninputs:\n  x: { type: fw/bool, mode: trigger, queue: { depth: 1 } }\nroot:\n  Sequence:\n" \
       "    children:\n      - AlwaysSuccess: {}\n"
open(os.path.join(project, "graphs", "trees", "t.tree.yaml"), "w").write(TREE)
WITH_TREE = HEAD + "      a: { algorithm: fw/Not }\n      nav: { tree: trees/t.tree.yaml }\nedges:\n  - a.out -> nav.x\n"
code, doc = run("--stdin", text=WITH_TREE)
errors = [d for d in doc["diagnostics"] if d["severity"] == "error"]
check(code == 0 and not errors, "a graph with a tree checks: %s" % doc["diagnostics"])
check(all(d["file"] == "" for d in doc["diagnostics"]), "the graph's own diagnostics have no file: %s" % doc["diagnostics"])
open(os.path.join(project, "graphs", "trees", "t.tree.yaml"), "w").write(
    TREE + "      - SetBlackboard: { value: 3, output_key: nokey }\n")
code, doc = run("--stdin", text=WITH_TREE)
typeless = [d for d in doc["diagnostics"] if "key 'nokey' has no type" in d["message"]]
check(code == 1 and len(typeless) == 1, "a load-time error in the tree: %s" % doc["diagnostics"])
if typeless:
    d = typeless[0]
    check(d["file"] == "trees/t.tree.yaml" and d["tree"] == "trees/t.tree.yaml" and d["line"] == 8 and d["column"] > 1,
          "it is placed in the tree file: %s" % d)
    check(d["blocks"] == ["nav"] and d["nodes"] == ["SetBlackboard"] and d["keys"] == ["nokey"], "and names it: %s" % d)
open(os.path.join(project, "graphs", "trees", "t.tree.yaml"), "w").write(TREE + "      - Bogus: { children: [] }\n")
code, doc = run("--stdin", text=WITH_TREE)
parse_err = [d for d in doc["diagnostics"] if "a leaf has no children" in d["message"]]
note = [d for d in doc["diagnostics"] if d["severity"] == "info" and "has errors" in d["message"]]
check(code == 1 and parse_err and parse_err[0]["file"] == "trees/t.tree.yaml" and parse_err[0]["line"] == 8,
      "a parse error in the tree: %s" % doc["diagnostics"])
check(note and note[0]["file"] == "" and note[0]["line"] == 7, "the graph's block notes it (info): %s" % doc["diagnostics"])

# The trees the graph reads (§4.13, K5): interface, nodes in preorder with the parser's names, keys' types
trees_dir = os.path.join(project, "graphs", "trees")
SUB = "version: 1\ninputs:\n  goal: { type: fw/bool }\nblackboard:\n  seen: { type: fw/int32, init: 0 }\n" \
      "root:\n  SkipUnlessUpdated: { entry: goal, child: { AlwaysSuccess: {} } }\n"
open(os.path.join(trees_dir, "sub.tree.yaml"), "w").write(SUB)
TREE2 = TREE + "      - AlwaysSuccess: {}\n      - SubTree: { tree: trees/sub.tree.yaml, name: approach, goal: \"{x}\" }\n"
open(os.path.join(trees_dir, "t.tree.yaml"), "w").write(TREE2)
code, doc = run("--stdin", text=WITH_TREE)
trees = {t["path"]: t for t in doc.get("trees", [])}
check(code == 0 and sorted(trees) == ["trees/sub.tree.yaml", "trees/t.tree.yaml"], "trees, SubTrees included: %s" % doc)
if len(trees) == 2:
    t = trees["trees/t.tree.yaml"]
    names = [(n["name"], n["class"], n["parent"]) for n in t["nodes"]]
    check(names == [("Sequence", "control", -1), ("AlwaysSuccess", "leaf", 0), ("AlwaysSuccess_2", "leaf", 0),
                    ("approach", "subtree", 0)], "nodes in preorder, named as the parser does: %s" % names)
    check(t["nodes"][3]["tree"] == "trees/sub.tree.yaml" and t["nodes"][1]["line"] == 7, "with places: %s" % t["nodes"])
    check([{k: v for k, v in i.items() if k != "column"} for i in t["inputs"]] ==
          [{"name": "x", "type": "fw/bool", "mode": "trigger", "line": 3}],
          "the interface: %s" % t["inputs"])
    check(t["keys"] == {"x": "fw/bool"}, "the keys' types: %s" % t["keys"])
    check(trees["trees/sub.tree.yaml"]["keys"] == {"goal": "fw/bool", "seen": "fw/int32"},
          "a SubTree's keys: %s" % trees["trees/sub.tree.yaml"]["keys"])
    check(len(t["sha256"]) == 64, "and its sha256")

# --stdin-files (K4): unsaved tree text stands in for the file, SubTrees too
open(os.path.join(trees_dir, "sub.tree.yaml"), "w").write(SUB + "bogus: 1\n")
files = {"graph": WITH_TREE, "files": {"trees/sub.tree.yaml": SUB.replace("fw/int32", "fw/int64")}}
code, doc = run("--stdin-files", text=json.dumps(files))
trees = {t["path"]: t for t in doc.get("trees", [])}
check(code == 0 and trees.get("trees/sub.tree.yaml", {}).get("keys", {}).get("seen") == "fw/int64",
      "--stdin-files reads the unsaved SubTree: %s" % doc)
code, doc = run("--stdin-files", text=json.dumps({"graph": WITH_TREE}))
bad = [d for d in doc["diagnostics"] if d["file"] == "trees/sub.tree.yaml" and "bogus" in d["message"]]
check(code == 1 and bad, "without it the file on disk is read: %s" % doc["diagnostics"])
check(subprocess.run([fw, "check", "--json", "--stdin-files", graph], input="[1]", capture_output=True, text=True,
                     timeout=60).returncode == 2, "--stdin-files needs an object")
open(os.path.join(trees_dir, "sub.tree.yaml"), "w").write(SUB)

# A graph with an error still gives its trees, without key types (the load-time checks did not run)
code, doc = run("--stdin", text=WITH_TREE + "unknown_key: 1\n")
check(code == 1 and [t["path"] for t in doc["trees"]] == ["trees/sub.tree.yaml", "trees/t.tree.yaml"] and
      all(t["keys"] is None for t in doc["trees"]), "trees of a graph with errors: %s" % doc.get("trees"))

# --tree (K4): a tree file alone, parsed only
def run_tree(path, *args, text=None):
    r = subprocess.run([fw, "check", "--json", *args, "--tree", path], input=text, capture_output=True, text=True,
                       timeout=60)
    return r.returncode, json.loads(r.stdout)
code, doc = run_tree(os.path.join(trees_dir, "t.tree.yaml"))
check(code == 0 and [t["path"] for t in doc["trees"]] == ["trees/sub.tree.yaml", "trees/t.tree.yaml"] and
      doc["budget"] is None and all(t["keys"] is None for t in doc["trees"]), "--tree: %s" % doc)
code, doc = run_tree(os.path.join(trees_dir, "t.tree.yaml"), "--stdin-files",
                     text=json.dumps({"files": {"trees/t.tree.yaml": TREE + "      - Bogus: { children: [] }\n"}}))
check(code == 1 and doc["trees"] == [] and doc["diagnostics"][0]["file"] == "trees/t.tree.yaml" and
      doc["diagnostics"][0]["line"] == 8, "--tree with unsaved text: %s" % doc)
open(os.path.join(project, "x.tree.yaml"), "w").write(TREE)
code, doc = run_tree(os.path.join(project, "x.tree.yaml"))
check(code == 1 and "graphs/" in doc["diagnostics"][0]["message"], "--tree outside graphs/: %s" % doc)
check(subprocess.run([fw, "check", "--tree", graph], capture_output=True, timeout=60).returncode != 0,
      "--tree needs --json")

# fw manifest: the built-in tree nodes (K9)
env = dict(os.environ, AMENT_PREFIX_PATH="")
m = subprocess.run([fw, "manifest"], capture_output=True, text=True, timeout=60, env=env)
builtins = {b["kind"]: b for b in json.loads(m.stdout).get("bt_builtins", [])} if m.returncode == 0 else {}
check(builtins.get("Switch3", {}).get("children") == {"min": 4, "max": 4} and
      builtins.get("Sequence", {}).get("children") == {"min": 1, "max": -1} and
      builtins.get("Inverter", {}).get("class") == "decorator", "bt_builtins: %s" % m.stdout[-400:])
par = {p["name"]: p for p in builtins.get("Parallel", {}).get("params", [])}
check(par.get("success_count") == {"name": "success_count", "form": "count", "required": False, "default": "-1"},
      "a parameter's form and default: %s" % par)
check([p["form"] for p in builtins.get("Switch2", {}).get("params", [])] == ["key_ref", "literal", "literal"] and
      builtins.get("SkipUnlessUpdated", {}).get("params", [{}])[0].get("form") == "key", "key parameters")

# Without --json the command is as before
open(graph, "w").write(GOOD)
plain = subprocess.run([fw, "check", graph], capture_output=True, text=True, timeout=60)
check(plain.returncode == 0 and "ok (1 box(es), 2 block(s))" in plain.stdout, "plain check: %s" % plain.stdout)
check(subprocess.run([fw, "check", "--stdin", graph], capture_output=True, timeout=60).returncode != 0,
      "--stdin needs --json")

# Sub-graphs (plan 2026-12-03 UX §2, Phase 2A): a diagnostic about an inner block names its instance path and file,
# at the instance's line in the graph; the result lists the instances with their ports
os.makedirs(os.path.join(project, "graphs", "subgraphs"), exist_ok=True)
open(os.path.join(project, "graphs", "subgraphs", "pair.subgraph.yaml"), "w").write(
    "version: 1\ndescription: two nots\nblocks:\n  p: { algorithm: fw/Not }\n  q: { algorithm: fw/Not }\n"
    "edges:\n  - p.out -> q.a\nports:\n  inputs:\n    in: { to: p.a }\n  outputs:\n    out: { from: q.out }\n")
placed = HEAD + "      a: { algorithm: fw/Not }\n      left: { subgraph: subgraphs/pair.subgraph.yaml }\n" \
                "      right: { subgraph: subgraphs/pair.subgraph.yaml }\nedges:\n  - a.out -> left.in\n  - left.out -> a.a\n"
code, doc = run("--stdin", text=placed)
inst = {s["name"]: s for s in doc.get("subgraphs", [])}
check(set(inst) == {"left", "right"} and inst["left"]["inputs"] == {"in": ["left__p.a"]} and
      inst["left"]["outputs"] == {"out": "left__q.out"} and inst["left"]["description"] == "two nots" and
      inst["right"]["box"] == "main", "the instances: %s" % doc.get("subgraphs"))
check(inst["left"].get("probes") == {}, "an instance's probes, none here: %s" % inst["left"].get("probes"))
check(inst["left"].get("trees") == {}, "an instance's behavior blocks, none here: %s" % inst["left"].get("trees"))
# The graph's sha256 (a running box's) is made from the text and sub_files, as the editor makes it from its own text
subs = doc.get("sub_files", [])
whole = placed + "".join("\n%s\n%s" % (f["file"], f["sha256"]) for f in subs)
check(len(subs) == 2 and all(f["file"].endswith("pair.subgraph.yaml") for f in subs) and
      doc["sha256"] == hashlib.sha256(whole.encode()).hexdigest(), "sub_files: %s" % subs)
unconnected = [d for d in doc["diagnostics"] if d["code"] == "unconnected" and d["blocks"] == ["right__p"]]
check(unconnected and unconnected[0].get("instance_path") == ["right"] and unconnected[0].get("inner_name") == "p" and
      unconnected[0].get("subgraph") == "subgraphs/pair.subgraph.yaml" and unconnected[0]["line"] == 8,
      "an inner block's diagnostic: %s" % doc["diagnostics"])
plain_diag = [d for d in doc["diagnostics"] if d["blocks"] == ["a"]]
check(all("instance_path" not in d for d in plain_diag), "a graph block's diagnostic has no instance: %s" % plain_diag)
check(doc.get("targets_checked") == ["real"], "the targets checked: %s" % doc.get("targets_checked"))
check(all(d.get("targets") == ["real"] for d in doc["diagnostics"]), "each diagnostic's targets: %s" % doc["diagnostics"])
check(unconnected and "never runs its handler" in unconnected[0].get("cause", "") and unconnected[0].get("suggestion"),
      "a coded diagnostic carries its cause and a fix: %s" % unconnected)
# fw check --explain: the cause and fix after the messages, with the sub-graph instance
open(graph, "w").write(placed)
ex = subprocess.run([fw, "check", "--explain", graph], capture_output=True, text=True, timeout=60)
check("[unconnected]" in ex.stderr and "in sub-graph instance right, block 'p' of subgraphs/pair.subgraph.yaml" in ex.stderr and
      "fix: Connect it" in ex.stderr and "checked target(s): real" in ex.stderr, "fw check --explain: %s" % ex.stderr[-1500:])
check(subprocess.run([fw, "check", "--json", "--explain", graph], capture_output=True, timeout=60).returncode != 0,
      "--explain is not with --json")
code, doc = run("--stdin", text=placed.replace("left.out -> a.a", "left.nope -> a.a"))
port = [d for d in doc["diagnostics"] if d["code"] == "subgraph_port"]
check(code == 1 and port and port[0]["line"] == 11 and "has no output 'nope'" in port[0]["message"],
      "a connection to a port the instance does not have: %s" % doc["diagnostics"])
# A tap of an instance's output: its message names it as written (left.out, left/p.out), not by the name it runs under
# (left__q.out), which is nowhere in the file (ui-lab 08 F2); the editor still finds it by ports, in run names
tapped = placed + "taps:\n  - { output: left.out, record: true }\n  - { output: left/p.out, record: true }\n"
code, doc = run("--stdin", text=tapped)
taps = [d for d in doc["diagnostics"] if d["message"].startswith("tap")]
check(code == 1 and any("'left.out'" in d["message"] for d in taps) and any("'left/p.out'" in d["message"] for d in taps) and
      not any("__" in d["message"] for d in taps) and any("left__q.out" in d["ports"] for d in taps),
      "a tap of an instance names it as written: %s" % taps)
open(graph, "w").write(tapped)
plain = subprocess.run([fw, "check", graph], capture_output=True, text=True, timeout=60)
tap_lines = [l for l in plain.stderr.splitlines() if l.startswith("error: tap")]
check(any("'left.out'" in l for l in tap_lines) and not any("__" in l for l in tap_lines),
      "fw check names it as written too: %s" % plain.stderr)
open(os.path.join(project, "graphs", "subgraphs", "pair.subgraph.yaml"), "a").write("boxes: {}\n")
code, doc = run("--stdin", text=placed)
bad = [d for d in doc["diagnostics"] if "a sub-graph runs in the box of its instance" in d["message"]]
check(code == 1 and bad and bad[0]["file"] == "subgraphs/pair.subgraph.yaml" and bad[0]["line"] == 13 and
      bad[0]["code"] == "subgraph_parent_key",
      "an error in the sub-graph file is placed in that file: %s" % doc["diagnostics"])

print("FAILED" if failures else "ok")
sys.exit(1 if failures else 0)
