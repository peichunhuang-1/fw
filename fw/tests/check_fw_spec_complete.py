#!/usr/bin/env python3
"""Every registration macro and keyword of fw's headers has its place in fw_spec.
  check_fw_spec_complete.py <fw> <scratch dir> <fw's source folder>
- the keywords are read from include/fw, family by family: the clauses; the port, block, call, handler and period
  options; the trigger policies; a resource's access and NONBLOCKING; QUEUE's policies; MAX_WAIT's fw::unbounded;
  FW_PARAMS' items, its fields' and groups' options and their values; a type's VIEW; and every FW_ macro a project
  writes (FW_REGISTER_*, FW_PARAMS, FW_HARDWARE, FW_ENUM, FW_COW_TYPE, FW_TILE_*). Not keywords: the detail/ headers,
  and the macros' own helpers (FW_DETAIL_*, FW_PP*, FW_IS_*, FW_CLAUSE_*, the options' expansions, FW_CSTR), the ABI
  stamp (FW_ABI_*) and feature tests (FW_HAS_*);
- each is written by fw scaffold --spec, in a registration, for some spec of the corpus (spec_cases.py): fw_spec says
  it, and check_fw_spec_show.py reads it back. A default fw does not spell is listed with its key, and fw
  spec show reads it as a file spells it;
- so a clause or an option the framework gains fails here until fw_spec, fw scaffold and fw spec show have it, as
  commands_doc does for a command.
Function bodies are all fw_spec leaves out: a handler's, fw_save / fw_load, a validator's, a TypeAdapter's
conversions. fw writes them as // TODO: stubs, and none of them is a macro or a keyword.
"""

import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # spec_cases.py is imported from the source tree: no __pycache__ there
from spec_cases import FILES, SPECS  # noqa: E402

FW, SCRATCH, SOURCE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


def run(*args, cwd=None, stdin=None):
    return subprocess.run([FW, *args], cwd=cwd, input=stdin, capture_output=True, text=True)


# ---- The keywords, family by family ----
headers = [
    h for h in sorted((SOURCE / "include" / "fw").rglob("*.hpp")) if "detail" not in h.parts and h.name != "detail.hpp"
]
text = "\n".join(h.read_text() for h in headers)


def enum_values(name):
    m = re.search(r"enum class " + name + r"\s*(?::\s*\w+\s*)?\{([^}]*)\}", text)
    return [v.split("=")[0].strip() for v in m.group(1).split(",")] if m else []


HELPERS = re.compile(
    r"FW_(DETAIL|PP\d?|IS|CLAUSE|PORT_OPT|BLOCK_OPT|CALL_OPT|HOPT|PERIOD_OPT|POLICY|PARAM_ITEM|PARAM_FIELD|PARAM_GROUP|PARAM_APPLY|ABI|HAS)_|FW_CSTR$"
)
FAMILIES = {
    "clause": re.findall(r"#\s*define\s+FW_IS_CLAUSE_(\w+)", text),
    "port option": re.findall(r"#\s*define\s+FW_IS_PORT_OPT_(\w+)", text),
    "block option": re.findall(r"#\s*define\s+FW_IS_BLOCK_OPT_(\w+)", text),
    "call option": re.findall(r"#\s*define\s+FW_IS_CALL_OPT_(\w+)", text),
    "handler option": re.findall(r"#\s*define\s+FW_IS_HOPT_(\w+)", text),
    "period option": re.findall(r"#\s*define\s+FW_IS_PERIOD_OPT_(\w+)", text),
    "trigger policy": re.findall(r"#\s*define\s+FW_IS_POLICY_(\w+)", text),
    "resource access": re.findall(r"struct\s+res_(\w+)_t\b", text),
    "resource option": re.findall(r"struct\s+res_opt_(\w+)\b", text),
    "queue policy": enum_values("QueuePolicy"),
    "MAX_WAIT's value": re.findall(r"inline constexpr Unbounded (\w+)", text),
    "params item": re.findall(r"#\s*define\s+FW_PARAM_ITEM_(\w+)", text),
    "params field option": re.findall(r"#\s*define\s+FW_PARAM_FIELD_(\w+)", text),
    "params group option": re.findall(r"#\s*define\s+FW_PARAM_GROUP_(\w+)", text),
    "PERSIST's value": enum_values("Persist"),
    "APPLY's value": re.findall(r"#\s*define\s+FW_PARAM_APPLY_(\w+)", text),
    "type option": re.findall(r"#\s*define\s+FW_IS_TYPE_VIEW_(\w+)", text),
    "macro": [m for m in re.findall(r"#\s*define\s+(FW_\w+)", text) if not HELPERS.match(m)],
}
for family, words in FAMILIES.items():
    FAMILIES[family] = sorted(set(words))
    check(words, f"include/fw has its {family}s (a family read as none: its pattern no longer matches the headers)")
check(
    "FW_REGISTER_ALGORITHM" in FAMILIES["macro"] and "FW_PARAMS" in FAMILIES["macro"],
    f"the macros a project writes: {FAMILIES['macro']}",
)

# A default fw writes as nothing: the spec's key and value, and a file that spells it, which fw spec show reads
DEFAULTS = {
    ("PERSIST's value", "ask"): "a group's persist: ask, fw's default; fw writes no PERSIST for it",
}


# ---- What fw writes: every spec of the corpus in one project; the words of its registrations ----
def registrations(source):
    """The text of every FW_ macro call in a C++ file, its comments and strings left out"""
    source = re.sub(r"//[^\n]*|/\*.*?\*/", " ", source, flags=re.S)
    source = re.sub(r'"(\\.|[^"\\\n])*"', '""', source)
    out = []
    for m in re.finditer(r"\bFW_\w+", source):
        at, depth = m.end(), 0
        while at < len(source) and source[at] in " \t\n":
            at += 1
        if at < len(source) and source[at] == "(":
            end = at
            for end in range(at, len(source)):
                depth += {"(": 1, ")": -1}.get(source[end], 0)
                if depth == 0:
                    break
            out.append(source[m.start() : end + 1])
        else:
            out.append(m.group(0))
    return out


parent = SCRATCH / "corpus"
if parent.exists():
    shutil.rmtree(parent)
parent.mkdir(parents=True)
r = run("new", "proj", "--path", str(parent))
assert r.returncode == 0, r.stderr
p = parent / "proj"
for path, body in FILES.items():
    (p / path).write_text(body)
written = {}  # word -> the specs that write it
for s in SPECS:
    spec = json.dumps({"fw_spec": "1.0", **s})
    c = json.loads(run("spec", "check", "--json", cwd=p, stdin=spec).stdout)
    w = run("scaffold", "--spec", "-", cwd=p, stdin=spec)
    check(w.returncode == 0, f"{s['name']}: written: {w.stderr}")
    for f in c["derived"]["writes"]:
        if f.endswith((".hpp", ".cpp")) and (p / f).exists():
            for call in registrations((p / f).read_text()):
                for word in re.findall(r"\w+", call):
                    written.setdefault(word, set()).add(s["name"])

total = 0
for family, words in FAMILIES.items():
    for word in words:
        total += 1
        if (family, word) in DEFAULTS:
            check(
                word not in written,
                f"{family} {word} is written now ({sorted(written.get(word, []))}): take it out of DEFAULTS",
            )
            continue
        check(
            word in written,
            f"{family} {word}: no spec of spec_cases.py makes fw scaffold --spec write it: give fw_spec a key for it, "
            "fw scaffold and fw spec show the clause, and spec_cases.py a spec",
        )
check(
    set(DEFAULTS) <= {(f, w) for f, ws in FAMILIES.items() for w in ws},
    f"each default is a keyword of the headers: {sorted(DEFAULTS)}",
)

# PERSIST(ask) as a file spells it: fw spec show reads it as the group's persist
tuned = p / "params" / "tuned.hpp"
check(tuned.exists() and "PERSIST(never)" in tuned.read_text(), "the corpus' Tuned has a group with PERSIST(never)")
if tuned.exists():
    tuned.write_text(tuned.read_text().replace("PERSIST(never)", "PERSIST(ask)"))
    r = run("spec", "show", "params/tuned.hpp", "--json", cwd=p)
    items = json.loads(r.stdout)["items"] if r.returncode == 0 else []
    groups = items[0]["spec"].get("groups") if items and items[0]["readable"] else None
    check(
        groups and groups[0]["persist"] == "ask", f"fw spec show reads PERSIST(ask) as persist ask: {groups} {r.stderr}"
    )

print(f"{total} keywords in {len(FAMILIES)} families; {len(SPECS)} specs")
print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
