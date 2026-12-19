# Releasing fw and its example projects

How a version of fw, diffbot_fw or orb_slam3_fw is made and published. The rules behind it (which version number
changes when, what a project's `.deb` works with) are in [fw/docs/en/concepts/versioning.md](fw/docs/en/concepts/versioning.md);
the design is [docs/plans/2026-12-15-plan-release-ci.md](docs/plans/2026-12-15-plan-release-ci.md). What CI checks on
a change before any of this is [CONTRIBUTING.md](CONTRIBUTING.md).

## What is where

| | fw | diffbot_fw, orb_slam3_fw |
|---|---|---|
| Version | `project(fw VERSION …)` in `fw/CMakeLists.txt` (editor and viewer `package.json` equal to it) | `<version>` in `package.xml` |
| Release tag | `vX.Y.Z`, pre-release `vX.Y.Z-rc.N`, on a commit of `main` | the same |
| Published | GitHub Release: `fw-humble_<v>_{amd64,arm64}.deb`, `fw-editor-<v>.vsix`, `fw-viewer-<v>.vsix`, `SHA256SUMS`; image `ghcr.io/peichunhuang-1/fw-humble:<v>` (both architectures; `X.Y` and `latest` follow final releases; `<v>-<arch>` each) | GitHub Release: `ros-humble-<name>_<v>_{amd64,arm64}.deb`, `SHA256SUMS`; notes say "Works with fw X.Y.x" |
| fw it uses | — | the `FROM` of `.devcontainer/Dockerfile`: its one pin of fw |
| Workflows | `ci.yml` (pull requests, `main`; what runs: [CONTRIBUTING.md](CONTRIBUTING.md)), `release.yml` (tags) | `ci.yml`, `release.yml`, `bump-fw.yml` (by hand) |

Nothing is published by a commit or a pull request; only a release tag publishes. A published version is never
published again: a fix is a new version.

## Once, before the first release

On GitHub, in each of the three repositories unless it says otherwise:

1. **Settings > General > Releases: Enable release immutability** (a published release's files and tag cannot change).
2. fw only, **Settings > Secrets and variables > Actions > Secrets**: `EXAMPLES_TOKEN`, a fine-grained personal
   access token with *Contents: Read-only* on diffbot_fw and orb_slam3_fw and nothing else. fw's CI checks out the
   submodules with it, and its release reads the projects' released `.deb`. It expires: renew it before then.
3. The projects only, **Settings > Actions > General > Workflow permissions: Allow GitHub Actions to create and
   approve pull requests** (for `bump-fw.yml`).
4. After fw's first release has published the image, on the package `fw-humble` (and `fw-dev`) of your account
   (github.com > your profile > Packages): **Package settings > Manage Actions access > Add repository**:
   diffbot_fw and orb_slam3_fw, role *Read*. Their workflows build on fw's image with it.
5. **Settings > Secrets and variables > Actions > Variables**: `RUNNER_AMD64`, `RUNNER_ARM64` name self-hosted runners
   to use instead of GitHub's (`ubuntu-24.04`, `ubuntu-24.04-arm`). Not for fw, which is public: a pull request's
   code would run on that machine, and GitHub's runners cost a public repository nothing. fw only, **Settings >
   General > Pull requests: Collaborators only**, and **Settings > Actions > General**: require approval for fork
   pull request workflows from all external contributors.
6. Recommended, **Settings > Rules**: on `main`, require the `ci` checks to pass before merging; on tags `v*`, only
   you may create them. fw, public, has them; the projects, private on a free plan, do not (GitHub Pro or a public
   repository is needed): there, merge only after `ci` passes and push tags only by hand.
7. fw only, on the packages `fw-humble` and `fw-dev` (github.com > your profile > Packages): **Package settings >
   Change visibility: Public**, so that anyone pulls them without logging in, a fork's pull request too.

fw's images are public: pulling them needs no login. The projects' images, while those repositories are private:
on each machine that pulls them (computers, robots), `docker login ghcr.io -u <GitHub user>` with a classic token that
has `read:packages`.

## Releasing fw

1. **Version.** First `fw/docker/stress.sh` on `main` ([CONTRIBUTING.md](CONTRIBUTING.md), "Before a pull
   request"): a race CI meets after the tag costs another pre-release. On a branch: `fw/docker/bump_version.sh
   X.Y.Z`, commit (`release: fw X.Y.Z`), pull request, merge into `main` once `ci` passes. The script refuses a patch
   release when `FW_ABI_VERSION` changed since `vX.Y.0`: then it is a new minor version. Update the tutorial's
   version mentions too (`grep -rn 'fw-humble:' fw/docs`).
2. **Before the tag**, wait for `ci` on `main` after the merge: there it also runs arm64 and the example projects,
   which a pull request leaves out (Actions > ci > *Run workflow* runs them on the branch before the merge).
   Optional: Actions > release > *Run workflow* with the tag `vX.Y.Z` is a dry run of everything but publishing.
3. **Tag** the merge commit on `main`: a pre-release first is cheaper to get wrong.
   ```bash
   git switch main && git pull
   git tag -a vX.Y.Z-rc.1 -m "fw X.Y.Z-rc.1" && git push origin vX.Y.Z-rc.1
   ```
4. **Watch** Actions > release. It checks the tag, builds both architectures, tests the `.deb` in a plain ROS 2
   Humble (`accept.sh`), the image as a project's dev container (`accept_base.sh`), a patch release's ABI against
   `vX.Y.0` (`abi_check.sh`), and the projects' released `.deb` of this minor version on the new fw (`compat.sh`).
   Only then it pushes the image and publishes the Release.
5. When the pre-release is good, tag `vX.Y.Z` on the same commit and watch it the same way.

If the release failed before *publish*, nothing is published: fix on `main` (a new commit), then delete the tag
(`git push --delete origin <tag>`, `git tag -d <tag>`) and tag the new commit. Pre-release numbers are cheap:
`-rc.2` instead of reusing `-rc.1` is simpler.

## Releasing a project on a new fw

A new fw **patch** release needs nothing: the projects' `.deb` accept any fw of their minor version. A new **minor**
version (or a pre-release the project should try):

1. In the project: Actions > bump-fw > *Run workflow*, fw version `X.Y.Z` (or `X.Y.Z-rc.N`), project bump `minor`.
   It moves the `FROM` pin, sets `package.xml`'s version, opens a pull request and runs `ci` on it.
2. Merge when `ci` passes; tag `v<package.xml version>` on `main` (`-rc.N` while fw is a pre-release); watch
   Actions > release.
3. In fw: move the submodule to the released commit (`git -C fw/examples/<name> checkout v<version>`, commit
   `fw/examples/<name>`), so the tutorial and ui-lab use the set that was released together.

## Trying fw's changes in a project, without releasing

`fw/docker/build_base.sh` builds `fw-humble:<version>` on this machine. Set `FW_IMAGE=fw-humble:<version>` on the
host and **Dev Containers: Rebuild Container**: the project builds on it instead of the release its `FROM` names.
`fw/docker/ci_examples.sh` does the same for both examples from a terminal.
