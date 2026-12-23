#!/usr/bin/env python3
"""The tutorial's answers for the lab (fw/examples/tutorial.yaml): a chapter's commit of an example project.

  answer.py commit  <project>@<step>                  the commit (fetched from the project's origin when missing)
  answer.py export  <project>@<step> <folder>         its files into <folder> (emptied first)
  answer.py compare <project>@<step> <project folder> how a project differs from it

<step> is start (where B1 starts) or a chapter (b1 ... b6: where that chapter leaves the project).

compare leaves out what a build or a run writes (build/ install/ log/ out/ .fw/, *.layout.json, launch files) and
compares YAML files (graphs, robot.yaml, config/) as data: comments, quotes, the order of keys, a key whose value is
empty (the editor's edges: []) and the spaces around an edge's arrow do not count; the order of a list does, but
for a graph's edges (a fan-out x -> [a, b] counted as its two edges), taps and a group's blocks. XML
files (package.xml) are compared as elements, in any order. Exit 0 when they are the same, 1 when not.
"""

import fnmatch
import io
import json
import re
import subprocess
import sys
import tarfile
import xml.etree.ElementTree as ET
from pathlib import Path

import yaml

FW = Path(__file__).resolve().parent.parent / "fw"
SKIP = ["build/*", "install/*", "log/*", "out/*", ".fw/*", ".git/*", "*.layout.json", "*.launch.py", "*/__pycache__/*"]
AS_DATA = ["*.yaml", "*.yml", "*.xml"]


def commit(target):
    project, _, step = target.partition("@")
    spec = yaml.safe_load((FW / "examples" / "tutorial.yaml").read_text())
    if project not in spec or step not in spec[project] or step == "beyond":
        steps = [k for k in spec.get(project, {}) if k != "beyond"]
        sys.exit(
            f"answer.py: no {target} in fw/examples/tutorial.yaml"
            + (f" ({project}: {', '.join(steps)})" if steps else f" (projects: {', '.join(spec)})")
        )
    repo = FW / "examples" / project
    sha = spec[project][step]

    def have():
        return (
            subprocess.run(["git", "-C", repo, "cat-file", "-e", sha + "^{commit}"], capture_output=True).returncode
            == 0
        )

    if not have():
        subprocess.run(["git", "-C", repo, "fetch", "-q", "origin", "tutorial"], check=False)
        if not have():
            sys.exit(
                f"answer.py: examples/{project} has no commit {sha[:7]} ({target}), and its origin's tutorial did not bring it"
            )
    return repo, sha


def files(target):
    """path -> bytes, of the commit's tree"""
    repo, sha = commit(target)
    tar = subprocess.run(["git", "-C", repo, "archive", sha], capture_output=True, check=True).stdout
    out = {}
    with tarfile.open(fileobj=io.BytesIO(tar)) as t:
        for m in t.getmembers():
            if m.isfile():
                out[m.name] = t.extractfile(m).read()
    return out


def data(text, path):
    """The file as data. YAML: a key whose value is an empty list or map left out, and an edge's string
    (`a.out -> b.in`) with the spaces around its arrow as fw reads it (they are trimmed). XML (package.xml): the
    elements, their attributes and text, in any order."""
    if path.endswith(".xml"):

        def element(e):
            return (e.tag, tuple(sorted(e.attrib.items())), (e.text or "").strip(), sorted(element(c) for c in e))

        return element(ET.fromstring(text))

    def strip(v, key=None):
        if isinstance(v, dict):
            return {k: strip(x, k) for k, x in v.items() if x not in ([], {})}
        if isinstance(v, list):
            return [strip(x, key) for x in v]
        if key == "edges" and isinstance(v, str):
            return re.sub(r"\s*->\s*", " -> ", v.strip())
        return v

    # Lists whose order means nothing to fw, compared as sets: the edges, one per target (a fan-out
    # `x -> [a, b]` is the two edges x -> a and x -> b), the taps, and a group's blocks (a cycle's order comes from its
    # connections). Any other list keeps its order.
    def key_of(x):
        return json.dumps(x, sort_keys=True, default=str)

    def edge_set(edges):
        out = []
        for e in edges:
            if isinstance(e, str) and " -> " in e:
                src, dst = e.split(" -> ", 1)
                dst = dst.strip()
                targets = (
                    [t.strip() for t in dst[1:-1].split(",")] if dst.startswith("[") and dst.endswith("]") else [dst]
                )
                out += [f"{src.strip()} -> {t}" for t in targets if t]
            elif isinstance(e, dict) and isinstance(e.get("to"), list):
                out += [{**e, "to": t} for t in e["to"]]
            else:
                out.append(e)
        return sorted(out, key=key_of)

    def unordered(doc):
        if not isinstance(doc, dict):
            return doc
        if isinstance(doc.get("edges"), list):
            doc["edges"] = edge_set(doc["edges"])
        if isinstance(doc.get("taps"), list):
            doc["taps"] = sorted(doc["taps"], key=key_of)
        for g in (doc.get("groups") or {}).values() if isinstance(doc.get("groups"), dict) else []:
            if isinstance(g, dict) and isinstance(g.get("blocks"), list):
                g["blocks"] = sorted(g["blocks"], key=key_of)
        return doc

    loaded = strip(yaml.safe_load(text))
    return unordered(loaded) if path.endswith((".graph.yaml", ".subgraph.yaml")) else loaded


def skipped(path):
    return any(fnmatch.fnmatch(path, p) for p in SKIP)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, target = sys.argv[1], sys.argv[2]
    if cmd == "commit":
        print(commit(target)[1])
    elif cmd == "export" and len(sys.argv) == 4:
        repo, sha = commit(target)
        dest = Path(sys.argv[3])
        if dest.exists():
            subprocess.run(["rm", "-rf", str(dest)], check=True)
        dest.mkdir(parents=True)
        tar = subprocess.run(["git", "-C", repo, "archive", sha], capture_output=True, check=True).stdout
        with tarfile.open(fileobj=io.BytesIO(tar)) as t:
            t.extractall(dest)
        print(f"{target} ({sha[:7]}) in {dest}")
    elif cmd == "compare" and len(sys.argv) == 4:
        answer = files(target)
        root = Path(sys.argv[3])
        mine = {str(p.relative_to(root)): p.read_bytes() for p in root.rglob("*") if p.is_file()}
        mine = {k: v for k, v in mine.items() if not skipped(k)}
        diffs = []
        for path in sorted(set(answer) | set(mine)):
            if path not in mine:
                diffs.append(f"missing:  {path}")
            elif path not in answer:
                diffs.append(f"extra:    {path}")
            elif answer[path] != mine[path]:
                if any(fnmatch.fnmatch(path, p) for p in AS_DATA):
                    try:
                        same = data(answer[path], path) == data(mine[path], path)
                    except (yaml.YAMLError, ET.ParseError) as e:
                        diffs.append(f"differs:  {path} (cannot be read: {e})")
                        continue
                    if same:
                        continue
                    diffs.append(f"differs:  {path} (as data)")
                else:
                    diffs.append(f"differs:  {path}")
        print(f"{root} against {target} ({commit(target)[1][:7]}):")
        print("\n".join("  " + d for d in diffs) if diffs else "  the same")
        sys.exit(1 if diffs else 0)
    else:
        sys.exit(__doc__)


main()
