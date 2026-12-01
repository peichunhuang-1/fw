#!/usr/bin/env python3
"""The spec reference page has every kind and key of fw spec schema, zh and en (block editor plan 1.9).
  check_spec_doc.py <fw> <fw's source folder>
For each object of fw spec schema --json (the envelope spec, input, handler, ...), docs/reference/spec.md and
docs/en/reference/spec.md each have one heading that names it in backticks; under it, before the next heading, the
tables whose header starts with 鍵 (zh) or Key (en) list in their rows' first cells exactly the object's keys. The
table headed kind, under the heading that names `kind`, lists exactly the kinds. So a key or a kind the schema gains
fails here until both pages have it, and a row the schema does not have fails too, as commands_doc does for commands.
Both docs indexes link the page.
"""
import json
import re
import subprocess
import sys
from pathlib import Path

FW, SOURCE = sys.argv[1], Path(sys.argv[2])
failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


r = subprocess.run([FW, "spec", "schema", "--json"], capture_output=True, text=True)
check(r.returncode == 0, f"fw spec schema --json: {r.stderr}")
schema = json.loads(r.stdout)
objects = {o: list(d["properties"]) for o, d in schema["$defs"].items() if "properties" in d}


def sections(text):
    """Each heading, and its lines up to the next heading"""
    out = []
    for line in text.splitlines():
        if re.match(r"#{1,6} ", line):
            out.append((line, []))
        elif out:
            out[-1][1].append(line)
    return out


def tables(lines):
    """Each table: its header's first cell, and its rows' first cells"""
    out, table = [], None
    for line in lines:
        if not line.startswith("|"):
            table = None
            continue
        first = line.replace("\\|", "").strip().strip("|").split("|")[0].strip()
        if table is None:
            table = (first, [])
            out.append(table)
        elif not re.fullmatch(r":?-+:?", first):
            table[1].append(first)
    return out


def named(heads, rows_of):
    """The names in backticks in the first cells of the rows of the tables headed rows_of, under the one heading"""
    return [n for t in tables(heads[0][1]) if t[0] == rows_of for cell in t[1] for n in re.findall(r"`(\w+)`", cell)]


for page, key in ((SOURCE / "docs" / "reference" / "spec.md", "鍵"), (SOURCE / "docs" / "en" / "reference" / "spec.md", "Key")):
    where = page.relative_to(SOURCE)
    check(page.exists(), f"{where} exists")
    if not page.exists():
        continue
    secs = sections(page.read_text())
    for o, keys in objects.items():
        heads = [s for s in secs if f"`{o}`" in s[0]]
        check(len(heads) == 1, f"{where}: one heading names `{o}`: {[h[0] for h in heads]}")
        if len(heads) == 1:
            found = named(heads, key)
            check(sorted(found) == sorted(keys), f"{where}: `{o}`'s keys: missing {sorted(set(keys) - set(found))}, "
                                                 f"not in the schema {sorted(set(found) - set(keys))}, twice {sorted({k for k in found if found.count(k) > 1})}")
    heads = [s for s in secs if "`kind`" in s[0]]
    check(len(heads) == 1, f"{where}: one heading names `kind`")
    if len(heads) == 1:
        found = named(heads, "kind")
        check(sorted(found) == sorted(schema["x-fw-kinds"]), f"{where}: the kinds: missing {sorted(set(schema['x-fw-kinds']) - set(found))}, "
                                                             f"not in the schema {sorted(set(found) - set(schema['x-fw-kinds']))}")
for index in (SOURCE / "docs" / "README.md", SOURCE / "docs" / "en" / "README.md"):
    check("(reference/spec.md)" in index.read_text(), f"{index.relative_to(SOURCE)} links reference/spec.md")
print(f"{len(objects)} objects, {sum(len(k) for k in objects.values())} keys, {len(schema['x-fw-kinds'])} kinds")
print(f"{len(failures)} failure(s)" if failures else "ok")
sys.exit(1 if failures else 0)
