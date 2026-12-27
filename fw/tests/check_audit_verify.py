#!/usr/bin/env python3
"""Regression tests for CLI, hardcoding, scanner, and CI guardrail fixes."""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

FW_BIN = sys.argv[1]
SCRATCH = pathlib.Path(sys.argv[2])
FW_SRC = pathlib.Path(sys.argv[3])
BUILT_DISTRO = (sys.argv[4] if len(sys.argv) > 4 else "") or "humble"  # FW_ROS_DISTRO, "humble" without ROS
REPO_ROOT = FW_SRC.parent

failures = []


def check(name: str, ok: bool, detail: str = "") -> None:
    tag = "[ ok ]" if ok else "[FAIL]"
    print(f"{tag} {name}" + (f" -- {detail}" if detail else ""))
    if not ok:
        failures.append((name, detail))


def run(cmd, cwd=None, env=None, timeout=30):
    return subprocess.run(
        cmd,
        cwd=cwd,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


if SCRATCH.exists():
    shutil.rmtree(SCRATCH)
SCRATCH.mkdir(parents=True)

# 1. fw robots migrate supports multiline JSONC `"mounts":\n[\n]`
proj_migrate = SCRATCH / "proj_migrate"
(proj_migrate / ".devcontainer").mkdir(parents=True)
(proj_migrate / "package.xml").write_text("<package format='3'><name>demo</name></package>\n")
dc_file = proj_migrate / ".devcontainer" / "devcontainer.json"
dc_file.write_text('{\n  "name": "demo",\n  "mounts":\n  [\n    "source=/tmp/a,target=/a,type=bind"\n  ]\n}\n')
r = run([FW_BIN, "robots", "migrate", "--root", str(proj_migrate)])
check(
    "robots_migrate_multiline_jsonc",
    r.returncode == 0 and ".local/share/fw/assets/robots" in dc_file.read_text(),
    f"exit={r.returncode} out={(r.stdout + r.stderr).strip()!r}",
)

# 2. fw launch respects TMPDIR for its status file
proj_launch = SCRATCH / "proj_launch"
(proj_launch / "graphs").mkdir(parents=True)
(proj_launch / "bin").mkdir(parents=True)
(proj_launch / "custom_tmp").mkdir(parents=True)
(proj_launch / "package.xml").write_text("<package format='3'><name>demo</name></package>\n")
(proj_launch / "graphs" / "g.graph.yaml").write_text(
    f"version: 1\nros_distro: {BUILT_DISTRO}\nboxes:\n  box:\n    blocks: {{}}\n"
)
fake_ros2 = proj_launch / "bin" / "ros2"
fake_ros2.write_text("#!/bin/sh\necho STATUS_PATH=$FW_LAUNCH_STATUS\nexit 0\n")
fake_ros2.chmod(0o755)
env_launch = os.environ.copy()
env_launch["TMPDIR"] = str(proj_launch / "custom_tmp")
env_launch["PATH"] = f"{proj_launch / 'bin'}:{env_launch.get('PATH', '')}"
r = run([FW_BIN, "launch", str(proj_launch / "graphs" / "g.graph.yaml")], cwd=proj_launch, env=env_launch)
m = re.search(r"STATUS_PATH=(\S+)", r.stdout + r.stderr)
status_path = m.group(1) if m else ""
check(
    "fw_launch_respects_tmpdir",
    bool(status_path) and status_path.startswith(str(proj_launch / "custom_tmp")),
    f"TMPDIR={proj_launch / 'custom_tmp'} FW_LAUNCH_STATUS={status_path!r} rc={r.returncode}",
)

# 3. registrations.cpp (`fw types --json`) ignores block comments and raw strings while reading top-level macros
proj_types = SCRATCH / "proj_types"
(proj_types / "types").mkdir(parents=True)
(proj_types / "package.xml").write_text("<package format='3'><name>demo</name></package>\n")
(proj_types / "types" / "tricky.hpp").write_text(
    "/*\n"
    'FW_REGISTER_TYPE(CommentedGhost, "demo/CommentedGhost")\n'
    "*/\n"
    'const char* kRaw = R"(\n'
    'FW_REGISTER_TYPE(RawGhost, "demo/RawGhost")\n'
    ')";\n'
    "namespace demo { struct TopReal {}; }\n"
    'FW_REGISTER_TYPE(demo::TopReal, "demo/TopReal")\n'
)
r = run([FW_BIN, "types", "--json", "--root", str(proj_types)])
ids = set()
if r.returncode == 0:
    ids = {t["id"] for t in json.loads(r.stdout).get("types", [])}
check("registrations_ignores_block_comment", "demo/CommentedGhost" not in ids)
check("registrations_ignores_raw_string", "demo/RawGhost" not in ids)
check("registrations_finds_top_level_macro", "demo/TopReal" in ids)

# 4. .github/ci_changes.sh runs the editor's tests for a change of what C++ and TypeScript share
ci_script = REPO_ROOT / ".github" / "ci_changes.sh"
if ci_script.exists():
    r1 = subprocess.run(
        [str(ci_script), "pull_request"],
        input="fw/include/fw/sim_protocol.hpp\nfw/tests/fixtures/agent_messages.json\n",
        capture_output=True,
        text=True,
    )
    check("ci_triggers_editor_on_protocol_change", "editor=true" in r1.stdout, r1.stdout.strip())

# 5. fw new writes the distribution fw is built for, whatever the shell's ROS_DISTRO says
proj_new_root = SCRATCH / "proj_new"
proj_new_root.mkdir(parents=True)
env_new = os.environ.copy()
env_new["ROS_DISTRO"] = "not_" + BUILT_DISTRO
r = run([FW_BIN, "new", "demo_distro", "--path", str(proj_new_root)], env=env_new)
proj_new = proj_new_root / "demo_distro"
ex_graph = (proj_new / "graphs" / "example.graph.yaml").read_text() if r.returncode == 0 else ""
ex_job = (proj_new / "graphs" / "example_job.graph.yaml").read_text() if r.returncode == 0 else ""
ex_readme = (proj_new / "README.md").read_text() if r.returncode == 0 else ""
check(
    "fw_new_writes_the_built_distro",
    r.returncode == 0
    and f"ros_distro: {BUILT_DISTRO}\n" in ex_graph
    and f"ros_distro: {BUILT_DISTRO}\n" in ex_job
    and f"/opt/ros/{BUILT_DISTRO}/setup.bash" in ex_readme
    and "@ROS_DISTRO@" not in (ex_graph + ex_job + ex_readme),
    f"rc={r.returncode} graph={ex_graph!r}",
)

sys.exit(1 if failures else 0)
