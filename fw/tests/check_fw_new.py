# fw new (§5, §4.9): the project's files, the development container, the Claude Code skill, and what it refuses;
# fw docs; fw skill [--update].
#   check_fw_new.py <fw> <scratch dir> <fw version>
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

fw, scratch, version = sys.argv[1], pathlib.Path(sys.argv[2]), sys.argv[3]
shutil.rmtree(scratch, ignore_errors=True)
scratch.mkdir(parents=True)


def new(*args):
    return subprocess.run([fw, "new", *args], cwd=scratch, capture_output=True, text=True, timeout=30)


made = new("demo")
assert made.returncode == 0, made.stderr
root = scratch / "demo"
for rel in ["package.xml", "CMakeLists.txt", ".gitignore", "graphs/example.graph.yaml", "graphs/example_job.graph.yaml",
            "drivers/example_count/example_count.cpp", "algorithms/example/example_print.cpp", "types/.gitkeep", "graphs/trees/.gitkeep", "systems/.gitkeep"]:
    assert (root / rel).exists(), rel

# The project's README: its name and this fw version, how to check, run in the world, and rebuild after an upgrade
readme = (root / "README.md").read_text()
assert readme.startswith("# demo\n") and f"fw {version}" in readme, readme[:200]
for needed in ["fw doctor", "colcon build", "fw check graphs/example.graph.yaml", "--target sim", "estop", "WATCHDOG",
               "rm -rf build install log", "fw skill --update", "fw pack"]:
    assert needed in readme, needed
package_xml = (root / "package.xml").read_text()
assert "fw pack refuses this file while the maintainer or the license say TODO" in package_xml, package_xml
assert f"fw {version}" in package_xml, package_xml

ignored = (root / ".gitignore").read_text().splitlines()
for entry in ["build/", "install/", "log/", ".fw/", "graphs/*.launch.py", "graphs/__pycache__/", "systems/*.launch.py"]:
    assert entry in ignored, entry

# The base image of this very version, and nothing of @...@ left
dockerfile = (root / ".devcontainer/Dockerfile").read_text()
# fw's release on the registry, which FW_IMAGE (from devcontainer.json) replaces with a local build
assert re.search(rf"^ARG FW_IMAGE\nFROM \$\{{FW_IMAGE:-[^}}\s]+/fw-humble:{re.escape(version)}\}}$", dockerfile, re.M), dockerfile
for file in root.rglob("*"):
    if file.is_file():
        assert all(t not in file.read_text() for t in ("@NAME@", "@VERSION@", "@IMAGE@")), file

# JSON with comments, as devcontainer.json allows
text = (root / ".devcontainer/devcontainer.json").read_text()
config = json.loads(re.sub(r"^\s*//.*$", "", text, flags=re.M))
assert config["name"] == "demo"
assert config["build"] == {"dockerfile": "Dockerfile", "args": {"FW_IMAGE": "${localEnv:FW_IMAGE}"}}, config["build"]
assert config["remoteUser"] == "fw"
assert config["runArgs"] == ["--network=host", "--ipc=host", "--cap-add=SYS_NICE", "--ulimit=rtprio=99"], config["runArgs"]
assert config["customizations"]["vscode"]["extensions"] == ["/usr/local/share/fw/fw-editor.vsix", "/usr/local/share/fw/fw-viewer.vsix", "anthropic.claude-code"]

# The Claude Code skill: names this version and points to its documentation, which fw docs finds
skill = (root / ".claude/skills/fw/SKILL.md").read_text()
assert skill.startswith("---\nname: fw\ndescription: "), skill[:80]
assert f"# fw {version}" in skill and "fw docs --path" in skill, skill
docs = subprocess.run([fw, "docs", "--path"], capture_output=True, text=True, timeout=30)
assert docs.returncode == 0, docs.stderr
folder = pathlib.Path(docs.stdout.strip())
assert (folder / "README.md").is_file() and (folder / "en/README.md").is_file(), folder
for rel in ["en/reference/errors.md", "en/reference/tools.md", "en/reference/spec.md", "en/concepts/params.md"]:  # the pages the skill names
    assert (folder / rel).is_file(), rel
assert subprocess.run([fw, "docs"], capture_output=True, text=True, timeout=30).stdout == docs.stdout
assert subprocess.run([fw, "docs", "--bad"], capture_output=True, text=True, timeout=30).returncode == 2
missing = subprocess.run([fw, "docs", "--path"], capture_output=True, text=True, timeout=30,
                         env={**os.environ, "FW_DOCS_DIR": str(scratch)})  # no README.md there: falls through to the others
assert missing.returncode == 0 and missing.stdout == docs.stdout, missing

# fw skill prints what fw new wrote; --update renews a project's copy, from the project or with --root
def fw_skill(*args, cwd=scratch):
    return subprocess.run([fw, "skill", *args], cwd=cwd, capture_output=True, text=True, timeout=30)


printed = fw_skill()
assert printed.returncode == 0 and printed.stdout == skill, printed
same = fw_skill("--update", cwd=root / "graphs")  # the project above this folder
assert same.returncode == 0 and "up to date" in same.stdout, same
skill_file = root / ".claude/skills/fw/SKILL.md"
skill_file.write_text("---\nname: fw\ndescription: an older version\n---\n")
renewed = fw_skill("--update", "--root", str(root))
assert renewed.returncode == 0 and "updated" in renewed.stdout, renewed
assert skill_file.read_text() == skill and not skill_file.with_name("SKILL.md.tmp").exists()
shutil.rmtree(root / ".claude")
written = fw_skill("--update", cwd=root)
assert written.returncode == 0 and "wrote" in written.stdout and skill_file.read_text() == skill, written
with tempfile.TemporaryDirectory() as away:  # no package.xml there or above
    outside = fw_skill("--update", cwd=away)
assert outside.returncode == 1 and "no package.xml" in outside.stderr, outside
for bad in (["--bad"], ["--root", str(root)]):  # --root only with --update
    assert fw_skill(*bad).returncode == 2, bad

# The robots root (plan isaac-sim D10): one read-only mount at /robots, set with fw robots root
def robots(*args, cwd=root):
    return subprocess.run([fw, "robots", "root", *args], cwd=cwd, capture_output=True, text=True, timeout=30)
dc = root / ".devcontainer/devcontainer.json"
assert '// "mounts": ["source=<host folder>,target=/robots,type=bind,readonly"]' in dc.read_text()
shown = robots()
assert shown.returncode == 0 and "no robots root is set" in shown.stdout, shown
set_ = robots("/home/me/robots")
assert set_.returncode == 0 and "mounted at /robots after Rebuild Container" in set_.stdout, set_
t = dc.read_text()
assert '  "mounts": ["source=/home/me/robots,target=/robots,type=bind,readonly"],\n' in t, t
json.loads(re.sub(r"^\s*//.*$", "", t, flags=re.M))  # still JSON (with comments)
assert robots().stdout.strip() == "/home/me/robots"
assert robots("/srv/robots").returncode == 0 and "source=/srv/robots,target=/robots" in dc.read_text()
assert dc.read_text().count("target=/robots") == 1
assert robots("/a,b").returncode == 1
dc.write_text('{\n  "name": "x"\n}\n')
missing = robots("/srv/robots")
assert missing.returncode == 1 and "has no mount at /robots to set" in missing.stderr, missing

# A folder with something in it stays as it is
again = new("demo")
assert again.returncode == 1 and "nothing was written" in again.stderr, again.stderr
assert new("Bad-Name").returncode == 1

# --path
assert new("other", "--path", "sub").returncode == 0
assert (scratch / "sub/other/.devcontainer/devcontainer.json").exists()
print("ok")
