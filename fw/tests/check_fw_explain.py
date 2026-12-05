"""fw explain (plan 2026-12-03 UX §5.2): every diagnostic code fw's checks report has an explanation, and every
explanation is of a code the checks report; one code's text and JSON; an unknown code fails.

usage: check_fw_explain.py <fw> <fw's source folder>
"""

import json
import re
import subprocess
import sys
from pathlib import Path

fw, src = sys.argv[1:3]
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


# The codes in the source: Where::code("...") in the checks, code("...") in the graph file's sub-graph errors
reported = set()
for f in list(Path(src, "src").glob("*.cpp")) + list(Path(src, "tools").rglob("*.cpp")):
    if f.name == "explain.cpp":
        continue
    reported |= set(re.findall(r'\bcode\("([A-Za-z0-9_]+)"\)', f.read_text()))
check(len(reported) >= 15, "codes found in the source: %s" % sorted(reported))

r = subprocess.run([fw, "explain", "--list", "--json"], capture_output=True, text=True, timeout=30)
check(r.returncode == 0, "explain --list --json: %s" % r.stderr)
doc = json.loads(r.stdout) if r.returncode == 0 else {"codes": []}
explained = {c["code"]: c for c in doc["codes"]}
check(doc.get("fw_explain") == 1, "versioned: %s" % r.stdout[:80])
check(reported - set(explained) == set(), "codes without an explanation: %s" % sorted(reported - set(explained)))
check(set(explained) - reported == set(), "explanations of codes no check reports: %s" % sorted(set(explained) - reported))
for c in explained.values():
    check(c["severity"] in ("error", "warning") and c["title"] and c["cause"] and c["fix"] and c["when"],
          "a complete explanation: %s" % c)

r = subprocess.run([fw, "explain", "R1"], capture_output=True, text=True, timeout=30)
check(r.returncode == 0 and r.stdout.startswith("R1 (error)") and "latest" in r.stdout and "Fix:" in r.stdout,
      "explain R1: %s" % r.stdout)
r = subprocess.run([fw, "explain", "subgraph_port", "--json"], capture_output=True, text=True, timeout=30)
check(r.returncode == 0 and json.loads(r.stdout)["explanation"]["code"] == "subgraph_port", "explain --json: %s" % r.stdout)
r = subprocess.run([fw, "explain", "nope"], capture_output=True, text=True, timeout=30)
check(r.returncode == 1 and "no code 'nope'" in r.stderr and "R1" in r.stderr, "an unknown code: %s" % r.stderr)
r = subprocess.run([fw, "explain", "--help"], capture_output=True, text=True, timeout=30)
check(r.returncode == 0 and "fw explain --list" in r.stdout, "explain --help: %s" % r.stdout)

print("FAILED" if failures else "ok")
sys.exit(1 if failures else 0)
