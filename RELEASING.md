# Releasing fw and its example projects

How a version of fw, diffbot_fw or orb_slam3_fw is made and published. The rules behind it (which version number
changes when, what a project's `.deb` works with) are in [fw/docs/en/concepts/versioning.md](fw/docs/en/concepts/versioning.md);
the design is [docs/plans/2026-12-15-plan-release-ci.md](docs/plans/2026-12-15-plan-release-ci.md). What CI checks on
a change before any of this is [CONTRIBUTING.md](CONTRIBUTING.md).

## What is where

| | fw | diffbot_fw, orb_slam3_fw |
|---|---|---|
| Version | `project(fw VERSION …)` in `fw/CMakeLists.txt` (editor and viewer `package.json` equal to it). fw-host (`fw/host/package.json`) has a version of its own, which `bump_version.sh` leaves alone: raise it by hand in the pull request that changes `fw/host/` | `<version>` in `package.xml` |
| Release tag | `vX.Y.Z`, pre-release `vX.Y.Z-rc.N`, on a commit of `main` | the same |
| Published | GitHub Release: `fw-humble_<v>_{amd64,arm64}.deb`, `fw-editor-<v>.vsix`, `fw-viewer-<v>.vsix`, `fw-host-<h>.vsix` (`<h>`: fw-host's own version; every release carries the current one), `SHA256SUMS`; image `ghcr.io/peichunhuang-1/fw-humble:<v>` (both architectures; `X.Y` and `latest` follow final releases; `<v>-<arch>` each) | GitHub Release: `ros-humble-<name>_<v>_{amd64,arm64}.deb`, `SHA256SUMS`; notes say "Works with fw X.Y.x" |
| fw it uses | — | the `FROM` of `.devcontainer/Dockerfile`: its one pin of fw |
| Workflows | `ci.yml` (pull requests, `main`; what runs: [CONTRIBUTING.md](CONTRIBUTING.md)), `release.yml` (tags) | `ci.yml`, `release.yml`, `bump-fw.yml` (by hand) |

Nothing is published by a commit or a pull request; only a release tag publishes. A published version is never
published again: a fix is a new version.

## When to release, and which number

fw follows semantic versioning; before 1.0, the minor number does what the major one will after it.

| Release | When | What it may change |
|---|---|---|
| Patch `X.Y.Z+1` | Bug fixes that users of `X.Y` should have; or a fix ui-lab needs to test as released | Nothing a project builds against: the ABI stays (`abi_check.sh` refuses otherwise), so are the graph files and the API. Projects need nothing (next section) |
| Minor `X.Y+1.0` | New features, a raised `FW_ABI_VERSION`, a change to the graph files, the API or the sim protocol | Anything, said in the release notes; `fw check` points out what a project has to change |
| Major | After 1.0 only: what the minor number does now | |

- A change that would break the ABI goes into the next minor version; while `main` is on a patch version, keep the ABI instead (add an
  overload, keep a member's layout: [docs/plans/issues/2026-12-19-release-abi-check-never-ran.md](docs/plans/issues/2026-12-19-release-abi-check-never-ran.md)).
- Every release starts as a pre-release `-rc.N`; the final tag goes on the same commit once the pre-release is good
  (installed, its ui-lab missions run).
- Releases are tagged on `main` only (`release.yml` refuses another tag), so only the newest minor line gets patch
  releases; a fix for an older line is not supported yet.
- No release with a known failing check: a failure CI met on the commit is fixed first ([CONTRIBUTING.md](CONTRIBUTING.md), "When a check fails").

## The example projects and fw's versions

diffbot_fw and orb_slam3_fw have version numbers of their own; their release notes say which fw they work with
("Works with fw X.Y.x"). The rules:

- **A new fw minor version: both projects follow.** Each gets a release on it (bump-fw, below: the project's own
  minor number goes up), and fw's submodules move to those releases' tags, so that the tutorial and ui-lab use a set
  released together. Until then, the tutorial's chapters (fw/docs/example) and the released projects disagree.
- **A new fw patch version: the projects need nothing.** Their `.deb` installs on any fw of its minor version, and
  their dev container's `FROM` may stay. A project makes a patch release of its own only when it changed itself.
- **fw's submodules always point at a released tag of the project**, never at a commit between releases.
- **The tutorial's answers** (`fw/examples/tutorial.yaml`) are commits of the project's branch `tutorial`; a project's
  `main` is the last chapter plus the files under `beyond` (its CI, its dev container's pin, its README).
  `fw/tests/check_tutorial.py` checks it, on a machine with the submodules checked out (CI skips it). A version bump
  moves only main's dev container pin, which is under `beyond`; the `tutorial` branch changes only when a chapter's
  code does (`fw/examples/tutorial.yaml` says how).

## Once, before the first release

On GitHub, in each of the three repositories unless it says otherwise:

1. **Settings > General > Releases: Enable release immutability** (a published release's files and tag cannot change).
2. fw only, **Settings > Secrets and variables > Actions > Secrets**: `EXAMPLES_TOKEN`, a fine-grained personal
   access token with *Contents: Read-only* on diffbot_fw and orb_slam3_fw and nothing else. fw's CI checks out the
   submodules with it, and its release reads the projects' released `.deb`. It expires: renew it before then.
3. The projects only, **Settings > Actions > General > Workflow permissions: Allow GitHub Actions to create and
   approve pull requests** (for `bump-fw.yml`).
4. Not needed while fw's images are public (item 7): the projects' workflows pull them without access. Were they
   private again: on the package `fw-humble` (and `fw-dev`), **Package settings > Manage Actions access > Add
   repository**: diffbot_fw and orb_slam3_fw, role *Read*.
5. **Settings > Secrets and variables > Actions > Variables**: `RUNNER_AMD64`, `RUNNER_ARM64` name self-hosted runners
   to use instead of GitHub's (`ubuntu-24.04`, `ubuntu-24.04-arm`). Set neither: the three repositories are public,
   so a pull request's code would run on that machine, and GitHub's runners cost a public repository nothing.
   **Settings > General > Pull requests: Collaborators only**, and **Settings > Actions > General**: require approval
   for fork pull request workflows from all external contributors.
6. **Settings > Rules**: on `main`, require the check `ci passed` (only that one: the other jobs run only when a change
   needs them, CONTRIBUTING.md) before merging; on tags `v*`, only you may create them. All three repositories have them (rulesets need a public repository or GitHub Pro).
7. fw only, on the packages `fw-humble`, `fw-dev` and `ros` (github.com > your profile > Packages): **Package
   settings > Change visibility: Public**, so that anyone pulls them without logging in, a fork's pull request too.
   `ros` is CI's copy of the ROS image (`fw/docker/ros_image.sh`); the first push to `main` with the job *fw's copy
   of the ROS image* makes it.

fw's images are public: pulling them needs no login. The projects publish no images, only their `.deb`.

## Releasing fw

1. **Version.** First `fw/docker/stress.sh` on an up-to-date checkout of `main` ([CONTRIBUTING.md](CONTRIBUTING.md), "Before a pull
   request"): a race CI meets after the tag costs another pre-release. On a branch: `fw/docker/bump_version.sh
   X.Y.Z`, commit (`release: fw X.Y.Z`), pull request, merge into `main` once `ci` passes. The script refuses a patch
   release when `FW_ABI_VERSION` changed since `vX.Y.0`: then it is a new minor version. On a minor version,
   the tutorial's version mentions follow when the projects do (`grep -rn '<old X.Y.Z>' fw/docs`): the tutorial
   names the fw the projects' dev containers are built on, which a patch release does not move.
2. **Before the tag**, wait for `ci` on `main` after the merge: there it also runs arm64 and the example projects,
   which a pull request leaves out (Actions > ci > *Run workflow* runs them on the branch before the merge).
   Optional: Actions > release > *Run workflow* with the tag `vX.Y.Z` is a dry run of everything but publishing.
3. **Tag** the merge commit on `main`: a pre-release first is cheaper to get wrong.
   ```bash
   git switch main && git pull
   git tag -a vX.Y.Z-rc.1 -m "fw X.Y.Z-rc.1" && git push origin vX.Y.Z-rc.1
   ```
4. **Watch** Actions > release. It checks the tag, builds both architectures, tests the `.deb` in a plain ROS 2
   Humble (`accept.sh`), the image as a project's dev container (`accept_base.sh`; again on a project made by the
   newest earlier final release, upgraded: `ACCEPT_FROM`), a patch release's ABI against
   `vX.Y.0` (`abi_check.sh`), and the projects' released `.deb` of this minor version on the new fw (`compat.sh`).
   Only then it pushes the image and publishes the Release. When `FW_ABI_VERSION` changed since the last pre-release of
   `vX.Y.0`, the projects' pre-releases built on the earlier one only get a warning: they are rebuilt on this one.
5. When the pre-release is good, tag `vX.Y.Z` on the same commit and watch it the same way. The final release refuses
   a project's `.deb` built with another `FW_ABI_VERSION`: first release the projects' pre-releases on the newest
   `-rc.N` (next section).

If the release failed before *publish*, nothing is published: fix on `main` (a new commit), then delete the tag
(`git push --delete origin <tag>`, `git tag -d <tag>`) and tag the new commit. Pre-release numbers are cheap:
`-rc.2` instead of reusing `-rc.1` is simpler.

## Releasing a project on a new fw

The rules are above ("The example projects and fw's versions"). For a new **minor** version of fw (or a
pre-release the project should try):

0. fw's release comes first: its final `vX.Y.0` for the projects' final releases, or its `-rc.N` for a pre-release
   of theirs that tries it.
1. In the project: Actions > bump-fw > *Run workflow*, fw version `X.Y.Z` (or `X.Y.Z-rc.N`), project bump `minor`.
   It moves the `FROM` pin, sets `package.xml`'s version, opens a pull request and runs `ci` on it. Its pull-request
   step has not run on GitHub yet ([plan §7](docs/plans/2026-12-15-plan-release-ci.md)): watch it the first time.
2. Merge when `ci` passes; tag `v<package.xml version>` on `main` (`-rc.N` while fw is a pre-release); watch
   Actions > release.
3. In fw: move the submodule to the released commit (`git -C fw/examples/<name> checkout v<version>`, commit
   `fw/examples/<name>`), so the tutorial and ui-lab use the set that was released together.

## Trying fw's changes in a project, without releasing

`fw/docker/build_base.sh` builds `fw-humble:<version>` on this machine. Set `FW_IMAGE=fw-humble:<version>` on the
host and **Dev Containers: Rebuild Container**: the project builds on it instead of the release its `FROM` names.
`fw/docker/ci_examples.sh` does the same for both examples from a terminal.
