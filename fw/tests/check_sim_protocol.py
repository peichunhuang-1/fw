#!/usr/bin/env python3
"""The simulator protocol's constants in one form.

  check_sim_protocol.py <fw's source folder>

include/fw/sim_protocol.hpp is what fw uses. The mock world (tools/fw_sim_mock.py) must have the same versions,
topics with their QoS, and robots root, and the table of control messages in docs/reference/sim-protocol.md and
docs/en/reference/sim-protocol.md must say the same QoS for each topic. (The editor's robots root is compared with
the header by the editor's unit tests: the editor is not in this build's copy of the source.)
"""

import ast
import contextlib
import re
import sys
from pathlib import Path

problems = []


def header(text):
    """versions, topics (name -> (latched, depth)) and the robots root of sim_protocol.hpp"""
    out = {}
    for key in ("proto", "fw_robot"):
        m = re.search(rf"inline constexpr int {key} = (\d+);", text)
        out[key] = int(m.group(1)) if m else None
    out["topics"] = {
        name: (latched == "true", int(depth))
        for name, latched, depth in re.findall(r'inline constexpr Topic \w+\{"([^"]+)", (true|false), (\d+)\};', text)
    }
    m = re.search(r'robots_root = "([^"]+)";', text)
    out["robots_root"] = m.group(1) if m else None
    m = re.search(r'host_assets_rel = "([^"]+)";', text)
    out["host_assets_rel"] = m.group(1) if m else None
    return out


def mock(text):
    """the same, from the module-level assignments of fw_sim_mock.py"""
    values = {}
    for node in ast.parse(text).body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            with contextlib.suppress(ValueError):
                values[node.targets[0].id] = ast.literal_eval(node.value)
    topics = values.get("TOPICS")
    return {
        "proto": values.get("PROTO"),
        "fw_robot": values.get("FW_ROBOT"),
        "topics": {k: tuple(v) for k, v in topics.items()} if isinstance(topics, dict) else {},
        "robots_root": values.get("ROBOTS_ROOT"),
        "host_assets_rel": values.get("HOST_ASSETS_REL"),
    }


def doc_topics(text):
    """name -> (latched, depth) from the rows of the table of control messages; reliable, else None"""
    out = {}
    for name, qos in re.findall(r"^\| `(/[\w/]+)` \|[^|]*\| ([^|]*) \|", text, re.M):
        depth = re.search(r"(?:depth|深度) (\d+)", qos)
        reliable = "reliable" in qos and "best_effort" not in qos
        out[name] = (("transient_local" in qos), int(depth.group(1))) if reliable and depth else None
    return out


def compare(label, got, want):
    for key in ("proto", "fw_robot", "robots_root", "host_assets_rel"):
        if got[key] != want[key]:
            problems.append(f"{label}: {key} is {got[key]!r}, and sim_protocol.hpp has {want[key]!r}")
    for name in sorted(set(got["topics"]) | set(want["topics"])):
        if got["topics"].get(name) != want["topics"].get(name):
            problems.append(
                f"{label}: {name} is {got['topics'].get(name)} (latched, depth), and sim_protocol.hpp has "
                f"{want['topics'].get(name)}"
            )


def main():
    if len(sys.argv) != 2:
        print(__doc__.splitlines()[2].strip())
        return 2
    source = Path(sys.argv[1])
    want = header((source / "include/fw/sim_protocol.hpp").read_text())
    if not want["topics"] or None in (want["proto"], want["fw_robot"], want["robots_root"], want["host_assets_rel"]):
        problems.append(f"sim_protocol.hpp: not read as this test expects it: {want}")
    compare("tools/fw_sim_mock.py", mock((source / "tools/fw_sim_mock.py").read_text()), want)
    for doc in ("docs/reference/sim-protocol.md", "docs/en/reference/sim-protocol.md"):
        text = (source / doc).read_text()
        topics = doc_topics(text)
        for name in sorted(set(topics) | set(want["topics"])):
            if topics.get(name) != want["topics"].get(name):
                problems.append(
                    f"{doc}: {name} is {topics.get(name)} (latched, depth; None: not reliable or no depth), "
                    f"and sim_protocol.hpp has {want['topics'].get(name)}"
                )
        if f'"proto": {want["proto"]}' not in text:
            problems.append(f'{doc}: does not say "proto": {want["proto"]}')
        if f"`{want['robots_root']}`" not in text:
            problems.append(f"{doc}: does not name the robots root `{want['robots_root']}`")
        if f"`~/{want['host_assets_rel']}" not in text:
            problems.append(f"{doc}: does not name the fixed host assets root `~/{want['host_assets_rel']}`")
    # fw's own code takes them from the header, not written again (tests may write them: they are what is expected)
    code = [*source.glob("src/**/*.[ch]pp"), *source.glob("include/**/*.hpp"), *source.glob("tools/*.cpp")]
    for f in sorted(code):
        if f.name == "sim_protocol.hpp":
            continue
        for n, line in enumerate(f.read_text().splitlines(), 1):
            if re.search(r'"/fw_sim/|"' + re.escape(want["robots_root"] or "/robots") + r'[/"]', line):
                problems.append(
                    f"{f.relative_to(source)}:{n}: writes the protocol's topic or robots root; sim_protocol.hpp has it"
                )
    for p in problems:
        print("FAIL", p)
    print(
        f"sim_protocol: proto {want['proto']}, fw_robot {want['fw_robot']}, {len(want['topics'])} topics, robots root "
        f"{want['robots_root']}; the mock and sim-protocol.md zh and en: {'ok' if not problems else f'{len(problems)} problem(s)'}"
    )
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
