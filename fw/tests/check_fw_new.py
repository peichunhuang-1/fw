# fw new: the project's files, the development container, the Claude Code skill, and what it refuses;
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


taken = new("assets")  # ~/.local/share/fw/assets is the shared robots' and worlds', not a package's runtime folder
assert taken.returncode == 1 and "shared robots and worlds" in taken.stderr and not (scratch / "assets").exists(), taken

made = new("demo")
assert made.returncode == 0, made.stderr
root = scratch / "demo"
for rel in [
    "package.xml",
    "CMakeLists.txt",
    ".gitignore",
    "graphs/example.graph.yaml",
    "graphs/example_job.graph.yaml",
    "drivers/example_count/example_count.cpp",
    "algorithms/example/example_print.cpp",
    "types/.gitkeep",
    "graphs/trees/.gitkeep",
    "systems/.gitkeep",
]:
    assert (root / rel).exists(), rel

# The project's README: its name and this fw version, how to check, run in the world, and rebuild after an upgrade
readme = (root / "README.md").read_text()
assert readme.startswith("# demo\n") and f"fw {version}" in readme, readme[:200]
for needed in [
    "fw doctor",
    "colcon build",
    "fw check graphs/example.graph.yaml",
    "--target sim",
    "estop",
    "WATCHDOG",
    "rm -rf build install log",
    "fw skill --update",
    "fw pack",
]:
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
assert re.search(
    rf"^ARG FW_IMAGE\nFROM \$\{{FW_IMAGE:-[^}}\s]+/fw-humble:{re.escape(version)}\}}$", dockerfile, re.M
), dockerfile
for file in root.rglob("*"):
    if file.is_file():
        assert all(
            t not in file.read_text() for t in ("@NAME@", "@VERSION@", "@IMAGE@", "@ROBOTS@", "@HOST_ASSETS@")
        ), file

# JSON with comments, as devcontainer.json allows
text = (root / ".devcontainer/devcontainer.json").read_text()
config = json.loads(re.sub(r"^\s*//.*$", "", text, flags=re.M))
assert config["name"] == "demo"
assert config["build"] == {"dockerfile": "Dockerfile", "args": {"FW_IMAGE": "${localEnv:FW_IMAGE}"}}, config["build"]
assert config["remoteUser"] == "fw"
assert config["runArgs"] == ["--network=host", "--ipc=host", "--cap-add=SYS_NICE", "--ulimit=rtprio=99"], config[
    "runArgs"
]
assert ".local/share/fw/assets/robots" in config["initializeCommand"] and "chmod o+rx" in config["initializeCommand"], (
    config["initializeCommand"]
)
assert config["mounts"] == ["source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind"], config[
    "mounts"
]
assert config["customizations"]["vscode"]["extensions"] == [
    "/usr/local/share/fw/fw-editor.vsix",
    "/usr/local/share/fw/fw-viewer.vsix",
    "llvm-vs-code-extensions.vscode-clangd",
    "anthropic.claude-code",
]

# The Claude Code skill: names this version and points to its documentation, which fw docs finds
skill = (root / ".claude/skills/fw/SKILL.md").read_text()
assert skill.startswith("---\nname: fw\ndescription: "), skill[:80]
assert f"# fw {version}" in skill and "fw docs --path" in skill, skill
docs = subprocess.run([fw, "docs", "--path"], capture_output=True, text=True, timeout=30)
assert docs.returncode == 0, docs.stderr
folder = pathlib.Path(docs.stdout.strip())
assert (folder / "README.md").is_file() and (folder / "en/README.md").is_file(), folder
for rel in [
    "en/reference/errors.md",
    "en/reference/tools.md",
    "en/reference/spec.md",
    "en/concepts/params.md",
]:  # the pages the skill names
    assert (folder / rel).is_file(), rel
assert subprocess.run([fw, "docs"], capture_output=True, text=True, timeout=30).stdout == docs.stdout
assert subprocess.run([fw, "docs", "--bad"], capture_output=True, text=True, timeout=30).returncode == 2
missing = subprocess.run(
    [fw, "docs", "--path"], capture_output=True, text=True, timeout=30, env={**os.environ, "FW_DOCS_DIR": str(scratch)}
)  # no README.md there: falls through to the others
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


# The fixed robots root: mounted at /robots, managed on the host by fw_sim
def robots(*args, cwd=root, env=None):
    return subprocess.run([fw, "robots", *args], cwd=cwd, env=env, capture_output=True, text=True, timeout=30)


dc = root / ".devcontainer/devcontainer.json"
shown = robots("root")
assert shown.returncode == 0 and "~/.local/share/fw/assets/robots" in shown.stdout, shown
j = json.loads(robots("root", "--json").stdout)
assert j["fw_robots_root"] == 1 and j["fixed"] is True and j["target"] == "/robots" and j["devcontainer"] == "fixed", j
# Custom host paths are refused; fw robots migrate upgrades older devcontainer.json files
custom = robots("root", "/home/me/robots")
assert custom.returncode == 1 and "fw robots migrate" in custom.stderr, custom
# Already up to date -> migrate is a no-op
assert robots("migrate").returncode == 0 and "already up to date" in robots("migrate").stdout
# Older commented-out mount -> migrate upgrades it to the fixed mount + initializeCommand
# (with the comment fw new 0.2 wrote above it, which said to set the root by hand: replaced)
dc.write_text(
    '{\n  "name": "demo",\n  "remoteUser": "fw",\n  // keep me\n  "x": 1,\n'
    "  // The robots root (plan isaac-sim D10): every robot repository, each in a folder named as its robot.yaml name, read\n"
    "  // at /robots. Set it with fw robots root <host folder> (then Rebuild Container).\n"
    '  // "mounts": ["source=<host folder>,target=/robots,type=bind,readonly"],\n  "runArgs": []\n}\n'
)
assert json.loads(robots("root", "--json").stdout)["devcontainer"] == "legacy"
mig = robots("migrate")
assert mig.returncode == 0 and "updated" in mig.stdout, mig
t = dc.read_text()
assert (
    "fw robots root <host folder>" not in t and "// keep me" in t and "fw writes there only in fw robots sync" in t
), t
migrated_cfg = json.loads(re.sub(r"^\s*//.*$", "", t, flags=re.M))
assert migrated_cfg["mounts"] == ["source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind"], (
    migrated_cfg
)
assert ".local/share/fw/assets/robots" in migrated_cfg["initializeCommand"], migrated_cfg
assert json.loads(robots("root", "--json").stdout)["devcontainer"] == "fixed"
# Minimal devcontainer without a mounts line -> migrate adds both mounts and initializeCommand
dc.write_text('{\n  "name": "x"\n}\n')
mig2 = robots("migrate")
assert mig2.returncode == 0, mig2
migrated_min = json.loads(re.sub(r"^\s*//.*$", "", dc.read_text(), flags=re.M))
assert migrated_min["mounts"] == ["source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind"], (
    migrated_min
)
assert "initializeCommand" in migrated_min, migrated_min


# migrate edits the file in place: a user's other mounts, comments and line endings stay, and the result is JSONC
# that Dev Containers reads (trailing commas allowed, comments; a key twice would drop the first one's mounts)
def jsonc(text):
    def strip(t):  # comments outside strings, then trailing commas
        out, i, s = [], 0, False
        while i < len(t):
            c = t[i]
            if s:
                out.append(c)
                if c == "\\":
                    out.append(t[i + 1])
                    i += 1
                elif c == '"':
                    s = False
            elif c == '"':
                s = True
                out.append(c)
            elif t.startswith("//", i):
                while i < len(t) and t[i] != "\n":
                    i += 1
                continue
            else:
                out.append(c)
            i += 1
        return re.sub(r",(\s*[\]}])", r"\1", "".join(out))

    def no_twice(pairs):
        keys = [k for k, _ in pairs]
        assert len(keys) == len(set(keys)), f"a key twice: {keys}"
        return dict(pairs)

    return json.loads(strip(text), object_pairs_hook=no_twice)


FIXED = "source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind"
cases = {
    # another mount, no /robots: the entry joins the array (not a second "mounts" key)
    "other mounts": (
        '{\n  "name": "p",\n  "mounts": [\n    "source=/data,target=/data,type=bind"\n  ],\n  "runArgs": []\n}\n',
        [FIXED, "source=/data,target=/data,type=bind"],
    ),
    # /robots inline with another mount: only that entry changes
    "inline mixed": (
        '{\n  "name": "p",\n  "mounts": ["source=/data,target=/data,type=bind", "source=/h,target=/robots,type=bind,readonly"]\n}\n',
        ["source=/data,target=/data,type=bind", FIXED],
    ),
    # the fixed root as fw 0.3 mounted it, read-only: fw robots sync writes there now
    "read-only": ('{\n  "name": "p",\n  "mounts": ["' + FIXED + ',readonly"]\n}\n', [FIXED]),
    "empty mounts": ('{\n  "name": "p",\n  "mounts": []\n}\n', [FIXED]),
    "multi-line empty": ('{\n  "name": "p",\n  "mounts": [\n  ]\n}\n', [FIXED]),
    # the last property has a comment after it: nothing is appended to that line
    "trailing comment": ('{\n  "name": "p",\n  "image": "x"  // a comment\n}\n', [FIXED]),
}
for what, (before, mounts) in cases.items():
    dc.write_text(before)
    mig = robots("migrate")
    assert mig.returncode == 0, (what, mig)
    after = jsonc(dc.read_text())
    assert after["mounts"] == mounts and ".local/share/fw/assets/robots" in after["initializeCommand"], (
        what,
        dc.read_text(),
    )
    assert "already up to date" in robots("migrate").stdout, (what, dc.read_text())
# The whole file as fw 0.3 wrote it: afterwards it is what fw new writes now, its comment too
new_comment = "// The robots this machine's projects and simulated worlds share, at /robots; fw writes there only in fw robots sync."
old_comment = (
    "// Shared robot repositories (plan 2026-12-20): read-only at /robots in fw; managed by fw_sim on the host."
)
assert new_comment in text and FIXED in text
dc.write_text(text.replace(new_comment, old_comment).replace(FIXED, FIXED + ",readonly"))
assert json.loads(robots("root", "--json").stdout)["devcontainer"] == "legacy"
assert robots("migrate").returncode == 0 and dc.read_text() == text, dc.read_text()
# A host folder of the user's own: replaced, and said so (its robots are no longer mounted)
dc.write_text('{\n  "name": "p",\n  "mounts": ["source=/home/me/robots,target=/robots,type=bind,readonly"]\n}\n')
mig = robots("migrate")
assert mig.returncode == 0 and "/home/me/robots is no longer mounted" in mig.stdout, mig
assert jsonc(dc.read_text())["mounts"] == [FIXED]
# CRLF stays CRLF
dc.write_bytes(b'{\r\n  "name": "p",\r\n  "remoteUser": "fw"\r\n}\r\n')
assert robots("migrate").returncode == 0
assert b"\n" not in dc.read_bytes().replace(b"\r\n", b""), dc.read_bytes()
assert jsonc(dc.read_text())["mounts"] == [FIXED]
# fw robots list with FW_ASSETS_DIR
assets_tmp = scratch / "assets_env"
(assets_tmp / "robots" / "rover").mkdir(parents=True)
(assets_tmp / "robots" / "rover" / "robot.yaml").write_text(
    "fw_robot: 1\nname: rover\nsensors:\n  imu: { kind: imu, rate: 100 }\n  x: { kind: radar }\nactuators:\n  wheels: { kind: base_twist }\n"
    "hardware:\n  wheel_radius: { value: 60, unit: mm }\n"
)
(assets_tmp / "robots" / "bad_name").mkdir(parents=True)
(assets_tmp / "robots" / "bad_name" / "robot.yaml").write_text("fw_robot: 1\nname: other\n")
listed = robots("list", "--json", env={**os.environ, "FW_ASSETS_DIR": str(assets_tmp)})
assert listed.returncode == 0, listed.stderr
ldata = json.loads(listed.stdout)
assert ldata["fw_robots_list"] == 1 and ldata["status"] == "env" and len(ldata["robots"]) == 2, ldata
by_name = {r["name"]: r for r in ldata["robots"]}
assert by_name["rover"]["valid"] is True and by_name["rover"]["sensors"] == 1 and by_name["rover"]["hardware"] == 1
assert len(by_name["rover"]["warnings"]) == 1 and "'x' is skipped" in by_name["rover"]["warnings"][0], by_name["rover"]
assert by_name["bad_name"]["valid"] is False and by_name["bad_name"]["errors"]
# Restore the clean fw new devcontainer for any further checks
dc.write_text(text)

# A folder with something in it stays as it is
again = new("demo")
assert again.returncode == 1 and "nothing was written" in again.stderr, again.stderr
assert new("Bad-Name").returncode == 1

# --path
assert new("other", "--path", "sub").returncode == 0
assert (scratch / "sub/other/.devcontainer/devcontainer.json").exists()
print("ok")
