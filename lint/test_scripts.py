#!/usr/bin/env python3
"""The repository's own scripts do what CONTRIBUTING.md and RELEASING.md say: which jobs a change runs
(.github/ci_changes.sh), the version and its bump (fw/docker/version.sh, bump_version.sh), what the ABI check
(fw/docker/abi_check.sh) refuses, and where the ROS image comes from (fw/docker/ros_image.sh). Needs git, npm and
dpkg-deb; no container and no network.

usage: lint/test_scripts.py
"""

import fnmatch
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print("FAIL:", what)


def run(*cmd, cwd=ROOT, env=None, stdin=""):
    env = dict(os.environ, **(env or {}))
    return subprocess.run([str(c) for c in cmd], cwd=cwd, env=env, input=stdin, capture_output=True, text=True)


def ci_changes():
    def switches(event, *paths):
        r = run(".github/ci_changes.sh", event, stdin="".join(p + "\n" for p in paths))
        check(r.returncode == 0, f"ci_changes.sh {event} {paths}: {r.stderr}")
        return dict(line.split("=", 1) for line in r.stdout.splitlines()), r.stderr

    def on(event, *paths):
        got, _ = switches(event, *paths)
        return (
            {k for k in ("cpp", "deb", "editor", "examples", "lint") if got[k] == "true"},
            got["ctest"],
            got["arches"],
        )

    one, both = '["amd64"]', '["amd64","arm64"]'
    everything = {"cpp", "deb", "editor", "lint"}
    for event, paths, want in (
        ("pull_request", ["fw/src/container.cpp"], ({"cpp", "deb", "lint"}, "", one)),
        ("push", ["fw/src/container.cpp"], ({"cpp", "deb", "examples", "lint"}, "", both)),
        ("pull_request", ["fw/tests/test_sync.cpp"], ({"cpp", "lint"}, "", one)),
        ("push", ["fw/tests/test_sync.cpp"], ({"cpp", "lint"}, "", both)),
        ("pull_request", ["fw/docs/en/README.md"], ({"cpp"}, "-L docs", one)),
        ("push", ["fw/docs/README.md"], ({"cpp"}, "-L docs", one)),
        # with the docs' tests only, unless code changed too
        ("pull_request", ["fw/docs/README.md", "fw/src/rec.cpp"], ({"cpp", "deb", "lint"}, "", one)),
        ("pull_request", ["fw/editor/src/extension.ts"], ({"editor", "lint"}, "", one)),
        ("pull_request", ["fw/shared/icons.tsx"], ({"editor", "lint"}, "", one)),
        ("pull_request", ["fw/viewer/test/fixtures/expected.json"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/tests/fixtures/agent_messages.json"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/tests/fixtures/graph_operations.json"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/tests/fixtures/tree_operations.json"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/tests/fixtures/graph_keys.yaml"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/docs/en/reference/commands.md"], ({"cpp", "editor"}, "-L docs", one)),
        ("pull_request", ["fw/include/fw/sim_protocol.hpp"], ({"cpp", "deb", "editor", "lint"}, "", one)),
        ("push", ["fw/src/units.cpp"], ({"cpp", "deb", "editor", "examples", "lint"}, "", both)),
        ("pull_request", ["fw/tests/fixtures/rules/bindings.yaml"], ({"cpp", "editor"}, "", one)),
        ("pull_request", ["fw/tools/fw/spec.cpp"], ({"cpp", "deb", "lint"}, "", one)),
        ("pull_request", ["fw/CMakeLists.txt"], ({"cpp", "deb"}, "", one)),
        ("pull_request", ["fw/examples/demo/graphs/average.graph.yaml"], ({"cpp"}, "", one)),
        ("pull_request", ["fw/examples/diffbot_fw"], (set(), "", one)),
        ("push", ["fw/examples/diffbot_fw"], ({"examples"}, "", one)),
        ("pull_request", ["docs/plans/framework/README.md", "README.md", "ui-lab/README.md"], (set(), "", one)),
        ("pull_request", ["ui-lab/answer.py"], ({"lint"}, "", one)),
        ("pull_request", ["lint/lint.sh"], ({"lint"}, "", one)),
        ("pull_request", [".github/workflows/ci.yml"], (everything, "", one)),
        ("push", ["fw/docker/test.sh"], (everything | {"examples"}, "", both)),
        ("pull_request", ["some/new/place.txt"], (everything, "", one)),  # until a rule names it
        ("pull_request", [], (set(), "", one)),
        ("all", [], (everything | {"examples"}, "", both)),
    ):
        got = on(event, *paths)
        check(got == want, f"ci_changes.sh {event} {paths}: {got}, not {want}")
    check(run(".github/ci_changes.sh", "release").returncode == 2, "an unknown event is refused")

    # The rule on main requires "ci passed" only, so a job it does not wait for could fail unseen
    jobs = (ROOT / ".github/workflows/ci.yml").read_text().split("\njobs:\n")[1]
    waited = re.search(r"^  passed:\n.*?^    needs: \[(.*?)\]", jobs, re.M | re.S)[1].split(", ")
    others = set(re.findall(r"^  ([\w-]+):$", jobs, re.M)) - {"passed"}
    check(
        len(others) >= 7 and set(waited) == others,
        f"ci passed waits for {sorted(waited)}, the jobs are {sorted(others)}",
    )

    tracked = run("git", "ls-files").stdout.split("\n")
    _, seen = switches("pull_request", *filter(None, tracked))
    unknown = [line for line in seen.splitlines() if line.startswith("- unknown")]
    check(not unknown, f"every file has a rule in kind() of ci_changes.sh: {unknown}")

    # What the editor's, the viewer's and the host's tests read outside their packages ("../../../tests/...",
    # path.join(<package>, "../src/..."), `../tests/fixtures/${what}.yaml`): a change to it runs those tests too
    package = re.compile(r"^fw/(editor|viewer|host)/(test|bench)/.*\.tsx?$")
    read = re.compile(r'(["`])(?:\.\./)+((?:include|src|tests|tools|docs|examples|fw_msgs|cmake)/[^"`]+)\1')
    outside = set()
    for ts in filter(package.match, tracked):
        for line in (ROOT / ts).read_text().splitlines():
            if re.match(r"\s*(import|export)\b", line) or ' from "' in line or "import(" in line:
                continue
            outside |= {"fw/" + re.sub(r"\$\{[^}]*\}", "*", m[1]).rstrip("/") for m in read.findall(line)}
    check(len(outside) >= 5, f"the reads outside the packages were found: {sorted(outside)}")
    for target in sorted(outside):
        files = [f for f in tracked if fnmatch.fnmatch(f, target) or f.startswith(target + "/")]
        check(files, f"{target}, read by a TypeScript test, is in git")
        for f in files:
            got = on("pull_request", f)
            check(
                {"cpp", "editor"} <= got[0], f"{f} is read by a TypeScript test: it runs C++ and editor, not {got[0]}"
            )


def copy_of_the_version(folder):
    """The files that hold fw's version, in a repository of their own, with the two scripts"""
    for f in (
        "fw/CMakeLists.txt",
        "fw/include/fw/descriptor.hpp",
        "fw/docker/version.sh",
        "fw/docker/bump_version.sh",
        *(f"fw/{p}/{n}" for p in ("editor", "viewer") for n in ("package.json", "package-lock.json")),
    ):
        (folder / f).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(ROOT / f, folder / f)
    for args in (["init", "-q"], ["add", "."], ["commit", "-q", "-m", "x"]):
        r = run("git", "-c", "user.name=t", "-c", "user.email=t@localhost", *args, cwd=folder)
        check(r.returncode == 0, f"git {args}: {r.stderr}")


def versions(scratch):
    folder = scratch / "version"
    copy_of_the_version(folder)
    script = folder / "fw/docker/version.sh"
    version = run(script).stdout.strip()
    check(re.fullmatch(r"\d+\.\d+\.\d+", version) is not None, f"version.sh prints X.Y.Z: '{version}'")
    check(run(ROOT / "fw/docker/version.sh").stdout.strip() == version, "the same as in the repository")

    r = run(script, "--tag", f"v{version}")
    check(
        r.stdout.split() == [f"version={version}", f"deb={version}", f"image={version}", "prerelease=false"], r.stdout
    )
    r = run(script, "--tag", f"v{version}-rc.12")
    want = [f"version={version}", f"deb={version}~rc.12", f"image={version}-rc.12", "prerelease=true"]
    check(r.stdout.split() == want, r.stdout)
    for tag in (version, f"v{version}-rc", f"v{version}-rc.x", f"v{version}.1", f"v{version}-beta.1", "v0.0.1"):
        check(run(script, "--tag", tag).returncode != 0, f"the tag {tag} is refused")
    abi = run(script, "--abi").stdout.strip()
    check(abi.isdigit() and run(script, "--abi", "HEAD").stdout.strip() == abi, f"version.sh --abi: '{abi}'")

    bump = folder / "fw/docker/bump_version.sh"
    major, minor, patch = map(int, version.split("."))
    later = f"{major}.{minor}.{patch + 1}"
    for wrong in (version, f"{major}.{minor}", f"v{later}", f"{later}-rc.1", "0.0.1"):
        check(run(bump, wrong).returncode != 0, f"bump_version.sh {wrong} is refused")
    check(run(script).stdout.strip() == version, "a refused bump changes nothing")

    # A patch version of a released minor keeps its ABI; the next minor may change it
    run("git", "tag", f"v{version}", cwd=folder)
    header = folder / "fw/include/fw/descriptor.hpp"
    text = header.read_text()
    header.write_text(text.replace(f"#define FW_ABI_VERSION {abi}", f"#define FW_ABI_VERSION {int(abi) + 1}"))
    r = run(bump, later)
    check(r.returncode != 0 and "the ABI changed" in r.stderr, f"a patch version with another ABI: {r.stderr}")
    header.write_text(text)
    r = run(bump, later)
    check(r.returncode == 0 and run(script).stdout.strip() == later, f"bump_version.sh {later}: {r.stderr}")
    header.write_text(text.replace(f"#define FW_ABI_VERSION {abi}", f"#define FW_ABI_VERSION {int(abi) + 1}"))
    r = run(bump, f"{major}.{minor + 1}.0")
    check(r.returncode == 0, f"a minor version may change the ABI: {r.stderr}")

    package = folder / "fw/editor/package.json"
    package.write_text(package.read_text().replace(f'"version": "{major}.{minor + 1}.0"', '"version": "9.9.9"'))
    r = run(script)
    check(r.returncode != 0 and "9.9.9" in r.stderr, f"an editor of another version is refused: {r.stderr}")


# What abidiff says of a library, by its file's text; its exit status is a bit mask (abi_check.sh)
FAKE_ABIDIFF = r"""#!/bin/bash
case "$(cat "${@: -1}")" in
same) exit 0 ;;
fw) echo "  1 Removed function:"; echo "  [D] 'method void fw::Container::stop()'    {_ZN2fw9Container4stopEv}"; exit 12 ;;
long) for i in {1..5000}; do echo "  [D] 'method void fw::Container::stop$i()'    {_ZN2fw9Container4stopEv}"; done; exit 12 ;;
other) echo "  [D] 'function std::string fmt::format()'    {_ZN3fmt6formatEv}"; exit 12 ;;
added) exit 4 ;;
broken) echo "abidiff: could not read"; exit 1 ;;
esac
"""


def abi_check(scratch):
    folder = scratch / "abi"
    (folder / "bin").mkdir(parents=True)
    fake = folder / "bin" / "abidiff"
    fake.write_text(FAKE_ABIDIFF)
    fake.chmod(0o755)

    def deb(name, libraries):
        root = folder / name
        (root / "DEBIAN").mkdir(parents=True)
        (root / "DEBIAN/control").write_text(
            f"Package: fw\nVersion: 1\nArchitecture: all\nMaintainer: t <t@localhost>\nDescription: {name}\n"
        )
        (root / "opt/fw/lib").mkdir(parents=True)
        for lib, text in libraries.items():
            (root / "opt/fw/lib" / lib).write_text(text)
        r = run("dpkg-deb", "--root-owner-group", "-b", root, folder / f"{name}.deb")
        check(r.returncode == 0, f"dpkg-deb: {r.stderr}")
        return folder / f"{name}.deb"

    def compare(new):
        name = "new_" + "_".join(new.values() or ["none"])
        old = folder / "old.deb"
        r = run(
            ROOT / "fw/docker/abi_check.sh",
            old,
            deb(name, new),
            env={"PATH": f"{folder}/bin:{os.environ['PATH']}"},
        )
        return r.returncode, r.stdout

    deb("old", {"libfw_core.so": "old", "libfw_ros.so.1": "old"})
    for new, code, said in (
        ({"libfw_core.so": "same", "libfw_ros.so.1": "same"}, 0, "/opt/fw/lib/libfw_core.so: compatible"),
        ({"libfw_core.so": "added", "libfw_ros.so.1": "same"}, 0, "/opt/fw/lib/libfw_core.so: compatible"),
        ({"libfw_core.so": "same", "libfw_ros.so.1": "fw"}, 1, "/opt/fw/lib/libfw_ros.so.1: incompatible"),
        # more lines than a pipe holds
        ({"libfw_core.so": "same", "libfw_ros.so.1": "long"}, 1, "/opt/fw/lib/libfw_ros.so.1: incompatible"),
        ({"libfw_core.so": "other", "libfw_ros.so.1": "same"}, 0, "only other libraries' inline symbols differ: 1"),
        ({"libfw_core.so": "broken", "libfw_ros.so.1": "same"}, 1, "abidiff failed (1)"),
        ({"libfw_core.so": "same"}, 1, "/opt/fw/lib/libfw_ros.so.1: in old.deb, not in"),
    ):
        got, out = compare(new)
        check(
            got == code and said in out,
            f"abi_check.sh of {new}: exit {got}, not {code}, or without '{said}': {out[:400]}",
        )


# Docker as ros_image.sh uses it: each call is a line of $LOG. REFUSED has the images whose registry refuses them, each
# as often as it is there; DIGESTS says which digest an image has ("<image>=<digest> ...")
FAKE_DOCKER = r"""#!/bin/bash
echo "$*" >> "$LOG"
image=${@: -1}
if grep -qxF -- "$image" "$REFUSED"; then
    n=$(grep -nxF -- "$image" "$REFUSED" | head -1 | cut -d: -f1)
    sed -i "${n}d" "$REFUSED"
    echo "toomanyrequests: Data limit exceeded" >&2
    exit 1
fi
case "$*" in
*" inspect "*) for d in $DIGESTS; do [ "${d%%=*}" != "$image" ] || { echo "${d#*=}"; exit 0; }; done; exit 1 ;;
esac
"""


def ros_image(scratch):
    folder = scratch / "ros"
    (folder / "bin").mkdir(parents=True)
    for name, text in (("docker", FAKE_DOCKER), ("sleep", '#!/bin/bash\necho "sleep $*" >> "$LOG"\n')):
        (folder / "bin" / name).write_text(text)
        (folder / "bin" / name).chmod(0o755)

    froms = {
        f: re.findall(r"^FROM (\S+)", (ROOT / "fw/docker" / f).read_text(), re.M)
        for f in ("Dockerfile", "Dockerfile.base")
    }
    image = froms["Dockerfile.base"][0]
    check(froms["Dockerfile"] == [image], f"both images start FROM the one ros_image.sh pulls: {froms}")
    repository = "ghcr.io/o/ros"
    copy = f"{repository}:{image.rsplit(':', 1)[1]}"

    def script(*args, mirror=repository, refused=(), digests=""):
        log, refuse = folder / "log", folder / "refused"
        log.write_text("")
        refuse.write_text("".join(f"{i}\n" for i in refused))
        env = {"PATH": f"{folder}/bin:{os.environ['PATH']}", "LOG": str(log), "REFUSED": str(refuse)}
        r = run(ROOT / "fw/docker/ros_image.sh", *args, env=env | {"DIGESTS": digests, "ROS_MIRROR": mirror})
        return r.returncode, r.stdout.strip(), r.stderr, log.read_text().splitlines()

    def waits(calls):
        return [int(c.split()[1]) for c in calls if c.startswith("sleep ")]

    code, out, _, calls = script(mirror="")
    check((code, out, calls) == (0, image, [f"pull -q {image}"]), f"without a copy, the image itself: {calls}")
    code, out, _, calls = script("--platform", "linux/arm64")
    want = [f"pull -q --platform linux/arm64 {copy}", f"tag {copy} {image}"]
    check((code, out, calls) == (0, image, want), f"the copy, under the name the Dockerfiles have: {calls}")
    code, out, err, calls = script(refused=[copy])
    check((code, out, calls) == (0, image, [f"pull -q {copy}", f"pull -q {image}"]), f"no copy yet: {calls}")
    check(copy in err, f"it says which one is missing: {err}")
    code, out, _, calls = script(refused=[copy, image] * 2)
    check((code, out, waits(calls)) == (0, image, [10, 20]), f"both refuse twice, then answer: {calls}")
    code, out, err, calls = script(refused=[copy, image] * 6)
    check((code, out, waits(calls)) == (1, "", [10, 20, 30, 40, 50]), f"both refuse 6 times: {code} '{out}' {calls}")
    check("failed 6 times" in err, err)

    create = f"buildx imagetools create -t {copy} {image}"
    for digests, copied in (
        (f"{image}=sha256:new {copy}=sha256:old", True),
        (f"{image}=sha256:new", True),  # the first time
        (f"{image}=sha256:new {copy}=sha256:new", False),
    ):
        code, out, err, calls = script("--mirror", digests=digests)
        check((code, out, create in calls) == (0, "", copied), f"--mirror, {digests}: {code} {calls} {err}")
    code, _, err, calls = script("--mirror", refused=[image] * 12)
    check(code == 1 and create not in calls, f"--mirror, and the registry refuses: {code} {calls}")
    check(script("--mirror", mirror="")[0] == 2, "--mirror needs ROS_MIRROR")

    for workflow in ("ci.yml", "release.yml"):
        text = (ROOT / ".github/workflows" / workflow).read_text()
        named = re.search(r"^  ROS_MIRROR: ghcr\.io/\$\{\{ github\.repository_owner \}\}/ros(\s|$)", text, re.M)
        check(named, f"{workflow} asks fw's copy first")


def tsconfigs():
    def options(path):
        text = "\n".join(line for line in path.read_text().splitlines() if not line.lstrip().startswith("//"))
        return json.loads(text)

    base = options(ROOT / "fw/shared/tsconfig.base.json")["compilerOptions"]
    check(base.get("strict") is True and base.get("noUncheckedIndexedAccess") is True, f"the shared checks: {base}")
    for pkg in ("editor", "viewer", "host"):
        own = options(ROOT / "fw" / pkg / "tsconfig.json")
        check(own.get("extends") == "../shared/tsconfig.base.json", f"fw/{pkg}/tsconfig.json extends the shared one")
        again = set(own["compilerOptions"]) & set(base)
        check(not again, f"fw/{pkg}/tsconfig.json sets the shared options {sorted(again)} again")


with tempfile.TemporaryDirectory(prefix="fw_scripts_") as tmp:
    ci_changes()
    tsconfigs()
    versions(pathlib.Path(tmp))
    abi_check(pathlib.Path(tmp))
    ros_image(pathlib.Path(tmp))
print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
