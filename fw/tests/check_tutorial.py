#!/usr/bin/env python3
"""The example tutorial's chapters and their answers, the commits examples/tutorial.yaml names.

  check_tutorial.py <fw's source folder>

For each project of examples/tutorial.yaml (a submodule under examples/):
- the chapters' commits follow each other, start first, on the project's branch `tutorial`;
- each file a chapter shows whole (a line **`<path>`** and the code block after it; the last one, when it shows the
  same file twice) is that file in the chapter's commit, in docs/example and docs/en/example;
- the project's checked-out main is the last chapter's commit but for the files under `beyond`.

A submodule that is not checked out is skipped. Commits the clone does not have are fetched from its origin once
(`git fetch origin tutorial`); still missing, they fail the check.
"""

import re
import subprocess
import sys
from pathlib import Path

import yaml

root = Path(sys.argv[1])
spec = yaml.safe_load((root / "examples" / "tutorial.yaml").read_text())
failures = []


def fail(what):
    failures.append(what)
    print("FAIL: " + what)


def git(repo, *args, check=True):
    r = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}: {r.stderr.strip()}")
    return r


def listings(md):
    """path -> the code block shown under **`path`** (the last one)."""
    lines = md.read_text().split("\n")
    out = {}
    i = 0
    while i < len(lines):
        m = re.fullmatch(r"\*\*`([^`]+)`\*\*", lines[i].strip())
        if m:
            j = i + 1
            while j < len(lines) and not lines[j].startswith("```"):
                j += 1
            k = j + 1
            while k < len(lines) and not lines[k].startswith("```"):
                k += 1
            out[m.group(1)] = "\n".join(lines[j + 1 : k]) + "\n"
            i = k
        i += 1
    return out


for project, p in spec.items():
    repo = root / "examples" / project
    if git(repo, "rev-parse", "--show-toplevel", check=False).stdout.strip() != str(repo.resolve()):
        print(f"skip: examples/{project} is not a checked-out submodule here")
        continue
    chapters = [k for k in p if k not in ("start", "beyond")]
    commits = {k: p[k] for k in ["start", *chapters]}
    if any(git(repo, "cat-file", "-e", c + "^{commit}", check=False).returncode for c in commits.values()):
        git(repo, "fetch", "-q", "origin", "tutorial", check=False)
    missing = [k for k, c in commits.items() if git(repo, "cat-file", "-e", c + "^{commit}", check=False).returncode]
    if missing:
        fail(
            f"{project}: the clone has no commit for {', '.join(missing)} (git -C examples/{project} fetch origin tutorial)"
        )
        continue

    order = list(commits)
    for a, b in zip(order, order[1:]):
        if git(repo, "rev-parse", commits[b] + "^", check=False).stdout.strip() != commits[a]:
            fail(f"{project}: {b}'s commit is not the one right after {a}'s")

    for ch in chapters:
        for docs in ("docs/example", "docs/en/example"):
            mds = sorted((root / docs).glob(f"{ch}-*.md"))
            if len(mds) != 1:
                fail(f"{project}: {docs} has {len(mds)} files for chapter {ch}")
                continue
            for path, text in listings(mds[0]).items():
                r = git(repo, "show", f"{commits[ch]}:{path}", check=False)
                if r.returncode:
                    fail(f"{mds[0].relative_to(root)}: shows {path}, which {ch}'s commit does not have")
                elif r.stdout != text:
                    fail(
                        f"{mds[0].relative_to(root)}: {path} is not {ch}'s commit's "
                        f"(git -C examples/{project} show {commits[ch][:7]}:{path})"
                    )
                else:
                    print(f"ok:   {mds[0].relative_to(root)}: {path}")

    last = commits[chapters[-1]]
    head = git(repo, "rev-parse", "HEAD").stdout.strip()
    changed = git(repo, "diff", "--name-only", last, head).stdout.split()
    beyond = set(p.get("beyond") or [])
    extra = [f for f in changed if f not in beyond]
    if extra:
        fail(
            f"{project}: main ({head[:7]}) differs from {chapters[-1]}'s commit in files not under beyond: "
            + ", ".join(extra)
        )
    else:
        print(f"ok:   {project}: main ({head[:7]}) is {chapters[-1]} but for beyond ({len(changed)} file(s))")

sys.exit(1 if failures else 0)
