"""examples/demo, the tutorial's blocks, as a user's project: built with colcon on this build of fw, its own tests (each
block by itself, then each graph run and what it wrote compared) and fw check, by the script that checks any project
(tools/project_ci.sh).

check_demo_project.py <scratch> <fw's build directory> <fw's source folder>
"""

import os
import pathlib
import shutil
import subprocess
import sys

from checks import check, finish

SCRATCH, BUILD, SOURCE = pathlib.Path(sys.argv[1]), sys.argv[2], pathlib.Path(sys.argv[3])

shutil.rmtree(SCRATCH, ignore_errors=True)
SCRATCH.mkdir(parents=True)
prefix = SCRATCH / "fw"
r = subprocess.run(["cmake", "--install", BUILD, "--prefix", str(prefix)], capture_output=True, text=True)
assert r.returncode == 0, r.stderr
project = SCRATCH / "demo"
shutil.copytree(
    SOURCE / "examples" / "demo",
    project,
    ignore=shutil.ignore_patterns("build", "install", "log", ".fw", "bags", "data", "out"),
)
r = subprocess.run(
    ["bash", str(prefix / "share" / "fw" / "project_ci.sh")],
    cwd=project,
    env=dict(os.environ, FW_PREFIX=str(prefix)),
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
    text=True,
)
print(r.stdout)
check(r.returncode == 0 and "== passed" in r.stdout, f"examples/demo: exit {r.returncode}")
for name in ("test_algorithms", "test_hardware", "test_files"):
    found = list(project.glob(f"build/demo/test_results/demo/{name}.gtest.xml"))
    check(len(found) == 1, f"{name} was run")
check("graphs/replay.graph.yaml: ok" in r.stdout, "the graphs were checked")
finish()
