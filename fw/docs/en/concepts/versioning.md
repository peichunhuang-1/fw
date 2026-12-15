# Versions and the ABI

fw has two version numbers: the **fw version** and the **ABI tag**. The first says which release of fw this is; the second says whether block libraries built with it can be loaded by another fw. This page gives the rules for both, where they are checked, and what to do after upgrading fw.

## The two version numbers

| | Where it is written | Where you see it |
|---|---|---|
| fw version | `project(fw VERSION …)` in `fw/CMakeLists.txt`, semantic versioning (`major.minor.patch`) | `fw doctor` (`fw_version` with `--json`), a recording's `fw_run`, a `.deb`'s dependencies |
| ABI tag | `FW_ABI_VERSION` in `fw/include/fw/descriptor.hpp`, with the CPU architecture and the compiler's major version | `abi` in `fw manifest` and `fw packages --json` (`version` / `arch` / `compiler`) |

The three parts of the ABI tag are compared together: `FW_ABI_VERSION`, the architecture (`arm64`, `x86_64`) and the compiler (for example `gcc11`). The same fw built with compilers of different major versions has different ABIs.

## The check at load time

There are two layers, both when a block library is loaded:

- The library refers to a symbol named after the ABI version (`fw_abi_v13`), which only an fw of that same ABI version defines, so a library of another ABI version fails to load: the symbol is not found.
- Each block's descriptor carries the full ABI tag it was built with; when fw registers the block it compares that with its own, and **rejects the block when they differ**, with both tags in the message (`descriptor ABI … , framework ABI …`).

So a library is never loaded and then misbehaves.

`fw packages` loads no library: it reads each package's `fw_manifest.json` and marks each package beforehand:

| Status | Meaning |
|---|---|
| `ok` | compatible with this fw |
| `mismatch` | built with another ABI, both tags in `abi_detail`; it would be refused when loaded, and needs rebuilding |
| `v1-legacy` | a package in the old format (manifest v1), with the same tag or none recorded; it lacks what only v2 has (sub-graphs, trees, type docs), and the check at load time decides whether it is compatible |
| `unknown` | a manifest v2 or later that records no ABI; nothing can be told beforehand, and the check at load time decides |

The editor's fw Library marks each package under Installed Packages with the same status.

## What raises the ABI

`FW_ABI_VERSION` is raised when the binary agreement between block libraries and fw changes, that is, a change after which a `.so` built with the old fw would go wrong in the new one:

- the descriptor's structure (fields, order, size) changes, for example port type information, source locations, or kinds of handlers being added;
- what the registration macros expand to changes, so that a block hands fw different functions or data;
- the memory layout of a type inline in the headers (messages, resources, `Msg<T>` and so on) changes.

The comment in `descriptor.hpp` records the reason for each raise (12 now).

Changes to the CLI, the editor, the documentation, the rules of `fw check`, or fw's internals (not inline in headers) leave the ABI as it is.

## fw versions and the ABI

- **Patch releases** (`0.2.0` → `0.2.1`) do not raise the ABI, and do not change what blocks use. fw's release checks it: a patch release whose `FW_ABI_VERSION` differs from its minor version's first release (`0.2.0`), or whose libraries `abidiff` finds incompatible with it, is not published.
- **Minor releases** (`0.2` → `0.3`) may raise it; the release notes say so. Anything incompatible goes into a new minor version.
- A pre-release of a version is `X.Y.Z-rc.N` (its package's version is `X.Y.Z~rc.N`, which apt places before `X.Y.Z`).
- Before 1.0, a minor release may also change graph files or the API; `fw check` points out what has to change.

Whether the ABI changed or not, rebuilding the project after upgrading fw is simplest: see the steps below.

## A .deb's dependencies

A `.deb` made by `fw pack` always declares the fw it works with: **from the fw that built it up to the next minor version**. Built with fw 0.2.1, it says `Depends: fw-humble (>= 0.2.1), fw-humble (<< 0.3~)`. So:

| fw installed | the package built with 0.2.1 |
|---|---|
| 0.2.1, 0.2.2, … (a later patch) | installs: patch releases keep the ABI |
| 0.2.0 (older) | refused: it may use something 0.2.1 added |
| 0.3.0, or its pre-release 0.3.0-rc.1 | refused: a minor version may change the ABI |

- On a machine with an fw it does not work with, `apt-get install` refuses the package, instead of installing it and failing at load time.
- Upgrading fw to a new minor version (`apt-get install fw-humble`) makes apt remove or update the packages built for the old one.

The lower bound is the version of the installed `fw-humble` package (a pre-release's too); when fw is not installed as a package (built from its source), the fw version. After upgrading fw to a new minor version, run `fw pack` again with it to make a new `.deb`; after a patch upgrade the old `.deb` still installs. `fw pack --verify` checks that the package it made has this dependency.

The other dependencies come from two places:

- The system libraries the executables and libraries link to (`libopencv-core4.5d`, for example), as `dpkg-shlibdeps` finds them.
- The `<depend>`s of `package.xml`, which `rosdep` turns into apt package names (`eigen` is `libeigen3-dev`). When rosdep gives no answer, a dependency becomes `ros-humble-<name>` only if a ROS package of that name is installed on this machine (`share/<name>/package.xml` in `/opt/ros/humble` or on `AMENT_PREFIX_PATH`). Otherwise `fw pack` stops before building and lists those dependencies. The usual cause is a rosdep that has not been initialized: run `sudo rosdep init` (once per machine) and `rosdep update`, then pack again.

A use written only in YAML is linked by nothing, so the build cannot see it: a graph, sub-graph or tree file under `graphs/` that places another installed package's sub-graph (`pkg://<package>/...`), uses its block types, its tree files or its URI prefix. Such a package must be a dependency in `package.xml` (`<exec_depend>` when it is needed only at run time, `<depend>` when the project also builds against it). When it is missing, `fw check` warns (`package_depend`) and `fw pack` stops before building, listing where the package is used. Only what the project's own files write counts: a package used inside another package's sub-graph is that package's dependency, which apt installs with it, so however deep sub-graphs are nested, each package names only what it uses itself. Graphs under `systems/` are not installed and are not checked ([B6](../example/b6-system.md#b61-why-systems)).

The machine that installs the `.deb` must be able to get these packages from its apt sources. In a new container, run `sudo apt-get update` first; otherwise apt's package lists are empty and every dependency not yet installed shows as "not installable".

## After upgrading fw

In the project folder, rebuild with the new environment:

```bash
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash
rm -rf build install log
colcon build
source install/setup.bash
fw packages          # every package should be ok
fw check graphs/<graph>.graph.yaml
fw skill --update    # renews .claude/skills/fw/SKILL.md to point at the new version's documentation
```

`build/`, `install/` and `log/` are removed so that no `.so` is left built with the old headers. A package still `mismatch` in `fw packages` is one installed under another prefix (`/opt/ros/humble`, say): it has to be rebuilt and packed again with the new fw.

The development container's base image (`.devcontainer/`) is fw's release of a version, `ghcr.io/peichunhuang-1/fw-humble:<version>`, named in `FROM` in `.devcontainer/Dockerfile`: when upgrading, change the version there too and rebuild the container. While fw's repository is private, run `docker login ghcr.io` once on each machine, with a token that can read packages (`read:packages`). To try an fw built on this machine (`fw-humble:<version>`, from `fw/docker/build_base.sh`) without changing the file, set `FW_IMAGE=fw-humble:<version>` on the host and rebuild the container: `devcontainer.json` passes it to the Dockerfile.
