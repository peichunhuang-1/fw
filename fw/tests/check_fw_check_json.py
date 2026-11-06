"""fw check --json (§4.9): structured diagnostics with their place in the file, unsaved content from stdin, and
stdout carrying the JSON only.

usage: check_fw_check_json.py <fw> <scratch dir>
"""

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

# Without --json the command is as before
open(graph, "w").write(GOOD)
plain = subprocess.run([fw, "check", graph], capture_output=True, text=True, timeout=60)
check(plain.returncode == 0 and "ok (1 box(es), 2 block(s))" in plain.stdout, "plain check: %s" % plain.stdout)
check(subprocess.run([fw, "check", "--stdin", graph], capture_output=True, timeout=60).returncode != 0,
      "--stdin needs --json")

print("FAILED" if failures else "ok")
sys.exit(1 if failures else 0)
