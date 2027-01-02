"""The editor's group, binding, queue, stamp and resource rules decide as fw check does: the cases of
tests/fixtures/rules (README.md there). For each case fw check --json runs, as the editor runs it (both targets), on
the graph with the case's group, binding, queue, stamp or resource options written in. The case is refused when that has an error the graph
alone does not have, and fw: names a part of it; a queue's has the depth it names, and a port takes the stamps it names
and no other. editor/test/unit_rules.ts runs the editor's side of the same cases, from fw.json: what fw says of the blocks
and of each graph, which this test checks is current.

usage: check_rules.py [--write] <fw> <build dir> <scratch dir> <source dir>
  --write  writes fw.json again: after a change to tests/rules_pkg, to a fixture's graph or to its robot
"""

import copy
import json
import os
import pathlib
import shutil
import subprocess
import sys

import yaml
from checks import check, finish

args = sys.argv[1:]
write = args[:1] == ["--write"]
fw, build_dir, scratch, source = args[1:5] if write else args[:4]
fixtures = os.path.join(source, "tests", "fixtures", "rules")


shutil.rmtree(scratch, ignore_errors=True)
prefix = os.path.join(scratch, "install")
r = subprocess.run(
    ["cmake", "--install", build_dir, "--component", "fw_rules", "--prefix", prefix], capture_output=True, text=True
)
if r.returncode != 0:
    print("FAIL: install fw_rules:", r.stderr)
    sys.exit(1)
env = dict(os.environ)
env["AMENT_PREFIX_PATH"] = prefix + ":" + env.get("AMENT_PREFIX_PATH", "")
project = os.path.join(scratch, "project")
graphs = os.path.join(project, "graphs")
os.makedirs(graphs)
pathlib.Path(project, "package.xml").write_text("<package/>")
shutil.copytree(os.path.join(fixtures, "rover"), os.path.join(graphs, "rover"))
# This machine's shared robots are not the fixtures': none
env["FW_ASSETS_DIR"] = os.path.join(graphs, "assets")
os.makedirs(os.path.join(graphs, "assets", "robots"))


def relative(v):
    """fw's absolute paths under graphs/, made relative to it (fw.json is the same on every machine)"""
    if isinstance(v, dict):
        return {k: relative(x) for k, x in v.items()}
    if isinstance(v, list):
        return [relative(x) for x in v]
    if isinstance(v, str) and v.startswith(graphs + "/"):
        return v[len(graphs) + 1 :]
    return v


def fw_check(name, doc):
    path = os.path.join(graphs, name + ".graph.yaml")
    with open(path, "w") as f:
        yaml.safe_dump(doc, f, sort_keys=False)
    r = subprocess.run([fw, "check", "--json", path], capture_output=True, text=True, env=env, timeout=60)
    try:
        return json.loads(r.stdout)
    except ValueError:
        print(f"FAIL: fw check --json {path} gave no JSON: {r.stdout} {r.stderr}")
        sys.exit(1)


def errors(out):
    return {d["message"] for d in out["diagnostics"] if d["severity"] == "error"}


def block(doc, name):
    for box in (doc.get("boxes") or {}).values():
        if name in (box.get("blocks") or {}):
            return box["blocks"][name]
    raise KeyError(f"no block '{name}' in the graph")


# What the editor reads of the blocks: fw manifest, without what changes from one build to the next
r = subprocess.run([fw, "manifest"], capture_output=True, text=True, env=env, timeout=60)
packages = [p for p in json.loads(r.stdout)["packages"] if p["package"] == "fw_rules"]
check(len(packages) == 1, f"fw manifest has fw_rules: {r.stderr}")
package = {k: v for k, v in packages[0].items() if k in ("package", "blocks", "params")} if packages else {}
package["types"] = [{"name": t["name"], "stamped": t["stamped"]} for t in packages[0]["types"]] if packages else []
for b in package.get("blocks", []):
    b.pop("source", None)
said = {
    "fw_rules": 1,
    "manifest": {"fw_manifest": 1, "packages": [package], "builtin": [], "bt_builtins": []},
    "fixtures": {},
}

STAMPS = ["header", "header_or_receive", "receive", "envelope", "message"]  # all that a graph may write
cases = 0
for file in sorted(f for f in os.listdir(fixtures) if f.endswith(".yaml")):
    fixture = yaml.safe_load(pathlib.Path(fixtures, file).read_text())
    base = yaml.safe_load(fixture["graph"])
    stem = file[: -len(".yaml")]
    before = fw_check(stem, base)
    said["fixtures"][file] = {"sim": relative(before["sim"]), "robots": relative(before["robots"])}
    for c in fixture["cases"]:
        what = "{}: {}".format(file, c.get("case"))
        check(
            sum(k in c for k in ("group", "bind", "queue", "stamps", "resource")) == 1,
            f"{what}: a case is a group, a bind, a queue, stamps or a resource",
        )
        doc = copy.deepcopy(base)
        if "stamps" in c:
            name, port = c["stamps"]["port"].split(".")
            topics = block(doc, name)["topics"]
            topic = topics[port]
            takes = []
            for stamp in STAMPS:
                topics[port] = {"topic": topic, "stamp": stamp}
                if not errors(fw_check(stem + ".case", doc)):
                    takes.append(stamp)
            cases += 1
            check(takes == c["stamps"]["takes"], f"{what}: fw check takes {takes}, not {c['stamps']['takes']}")
            continue
        if "queue" in c:
            name, port = c["queue"]["port"].split(".")
            if "graph" in c["queue"]:
                block(doc, name)["queue"] = {port: c["queue"]["graph"]}
            out = fw_check(stem + ".case", doc)
            cases += 1
            check(not errors(out), f"{what}: fw check refuses it: {sorted(errors(out))}")
            depths = [q["depth"] for q in out["connections"] if q["to"] == c["queue"]["port"]]
            check(depths == [c.get("depth")], f"{what}: fw check gives its connection {depths}, not {c.get('depth')}")
            continue
        check(c.get("expect") in ("ok", "refused"), f"{what}: expect: ok or refused")
        check(c.get("expect") == "ok" or ("fw" in c and "editor" in c), f"{what}: a refused case names fw: and editor:")
        if "group" in c:
            groups = doc.get("groups") or {}
            doc["groups"] = groups
            if "own" in c:
                groups[c["own"]]["blocks"] = c["group"]
            else:
                groups[c.get("name", "cycle")] = {"period": "10ms", "blocks": c["group"]}
        elif "resource" in c:
            box = next(b for b in doc["boxes"].values() if c["resource"]["name"] in (b.get("resources") or {}))
            box["resources"][c["resource"]["name"]].update(c["resource"]["options"])
        else:
            block(doc, c["bind"]["block"])["sim"] = c["bind"]["sim"]
        new = sorted(errors(fw_check(stem + ".case", doc)) - errors(before))
        cases += 1
        if c.get("expect") == "ok":
            check(not new, f"{what}: fw check refuses it: {new}")
        else:
            check(
                any(c.get("fw", "") in e for e in new),
                "{}: no new error of fw check says '{}': {}".format(what, c.get("fw"), new),
            )
check(cases > 0, "the fixtures have cases")

out = os.path.join(fixtures, "fw.json")
text = json.dumps(said, indent=1) + "\n"
if write:
    with open(out, "w") as f:
        f.write(text)
    st = os.stat(source)  # written in the build container as root: the file is the source's owner's
    if os.geteuid() == 0:
        os.chown(out, st.st_uid, st.st_gid)
    print("wrote", out)
else:
    try:
        committed = json.loads(pathlib.Path(out).read_text())
    except (OSError, ValueError) as e:
        committed = {"error": str(e)}
    for part in ("manifest", "fixtures"):
        check(
            committed.get(part) == said[part],
            f"fw.json's {part} is not what fw says now; write it again: check_rules.py --write (README.md)",
        )

print(f"{cases} cases")
finish()
