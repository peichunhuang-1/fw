#!/usr/bin/env python3
# fw new (§5, §4.9): the project's files, the development container, and what it refuses.
#   check_fw_new.py <fw> <scratch dir> <fw version>
import json
import pathlib
import re
import shutil
import subprocess
import sys

fw, scratch, version = sys.argv[1], pathlib.Path(sys.argv[2]), sys.argv[3]
shutil.rmtree(scratch, ignore_errors=True)
scratch.mkdir(parents=True)


def new(*args):
    return subprocess.run([fw, "new", *args], cwd=scratch, capture_output=True, text=True, timeout=30)


made = new("demo")
assert made.returncode == 0, made.stderr
root = scratch / "demo"
for rel in ["package.xml", "CMakeLists.txt", ".gitignore", "graphs/example.graph.yaml", "graphs/example_job.graph.yaml",
            "drivers/example_count/example_count.cpp", "algorithms/example/example_print.cpp", "types/.gitkeep", "graphs/trees/.gitkeep"]:
    assert (root / rel).exists(), rel

ignored = (root / ".gitignore").read_text().splitlines()
for entry in ["build/", "install/", "log/", ".fw/", "graphs/*.launch.py", "graphs/__pycache__/"]:
    assert entry in ignored, entry

# The base image of this very version, and nothing of @...@ left
dockerfile = (root / ".devcontainer/Dockerfile").read_text()
assert re.search(rf"^FROM fw-humble:{re.escape(version)}$", dockerfile, re.M), dockerfile
for file in root.rglob("*"):
    if file.is_file():
        assert "@NAME@" not in file.read_text() and "@VERSION@" not in file.read_text(), file

# JSON with comments, as devcontainer.json allows
text = (root / ".devcontainer/devcontainer.json").read_text()
config = json.loads(re.sub(r"^\s*//.*$", "", text, flags=re.M))
assert config["name"] == "demo"
assert config["build"]["dockerfile"] == "Dockerfile"
assert config["remoteUser"] == "fw"
assert config["runArgs"] == ["--network=host", "--ipc=host", "--cap-add=SYS_NICE", "--ulimit=rtprio=99"], config["runArgs"]
assert config["customizations"]["vscode"]["extensions"] == ["/usr/local/share/fw/fw-editor.vsix", "/usr/local/share/fw/fw-viewer.vsix"]

# A folder with something in it stays as it is
again = new("demo")
assert again.returncode == 1 and "nothing was written" in again.stderr, again.stderr
assert new("Bad-Name").returncode == 1

# --path
assert new("other", "--path", "sub").returncode == 0
assert (scratch / "sub/other/.devcontainer/devcontainer.json").exists()
print("ok")
