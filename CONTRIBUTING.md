# Changes and CI

How a change reaches `main`, what fw's checks (`.github/workflows/ci.yml`) run for it, and what to do when one fails.
Releases are [RELEASING.md](RELEASING.md).

## How a change reaches main

- **By pull request**, merged once `ci` passes: everything CI checks (all but the first row of the table below).
  A rule on `main` (RELEASING.md, "Once, before the first release", item 6) requires the job `ci passed`, which
  waits for every other job and fails when one failed; a job the change does not need is skipped and counts as
  passed. Never merge on red.
- **Pushed straight to `main`**, or by pull request if you like: what CI runs nothing for. That covers plans and
  notes (`docs/`), the UI lab (`ui-lab/`), agents' settings (`.claude/`, `.mcp.json`) and the notes at the top
  (`*.md`).

## What CI runs

`.github/ci_changes.sh` reads the files a change touches and turns on the jobs they need. For a pull request, that is
everything it changed since it left `main`; for a push, what it added to `main`. Its rules are the source; this table
says the same. A change that touches several rows runs what each needs.

| The change touches | Pull request | Push to `main` |
|---|---|---|
| `docs/`, `ui-lab/`, `.claude/`, `*.md` at the top, `LICENSE`, `.gitignore`, `.mcp.json`, `.editorconfig`, `.github/dependabot.yml`, `.github/workflows/release.yml` | nothing | nothing |
| Code of any kind, wherever it is (`*.cpp`, `*.hpp`, `*.ts`, `*.tsx`, `*.mjs`, `*.css`, `*.py`, `*.sh`), and the style's rules (`lint/`, `fw/.clang-format`, `.prettierrc.json`, `ruff.toml`, `.shellcheckrc`) | style, besides what its row says | the same |
| `fw/docs/`, `fw/examples/tutorial.yaml` | C++, the docs' tests only | the same |
| The pages the editor's tests read: `fw/docs/en/reference/commands.md`, and `reference/graph-file.md` in both languages | C++, the docs' tests only; editor | the same |
| `fw/editor/`, `fw/viewer/`, `fw/host/`, `fw/shared/` | editor | the same |
| `fw/viewer/test/fixtures/`, `fw/tests/fixtures/agent_messages.json`, `fw/tests/fixtures/*_operations.json`, `fw/tests/fixtures/*_keys.yaml`, `fw/tests/fixtures/rules/`, `fw/tests/fixtures/ekf_nav/graphs/` | C++, editor | the same |
| `fw/include/fw/sim_protocol.hpp`, `fw/src/units.cpp`: what fw installs that the editor's tests read too | C++, `.deb`, editor | C++ on both architectures, `.deb`, editor, examples |
| `fw/tests/`, `fw/bench/`, `fw/examples/*.cpp`, `fw/examples/*.hpp`, `fw/examples/demo/` | C++ | C++ on both architectures |
| `fw/src/`, `fw/include/`, `fw/tools/`, `fw/fw_msgs/`, `fw/cmake/`, `fw/CMakeLists.txt`, `fw/third_party/` | C++, `.deb` | C++ on both architectures, `.deb`, examples |
| `fw/examples/diffbot_fw`, `fw/examples/orb_slam3_fw` (the submodules' commits), `.gitmodules` | nothing | examples |
| `.github/workflows/ci.yml`, `.github/ci_changes.sh`, `fw/docker/`, and any path no rule names | C++, `.deb`, editor | everything |

| Job | What it checks | Minutes (December 2026) |
|---|---|---|
| what the change needs | the table above, and that every shell script is executable | under 1, on every run |
| ci passed | that no other job failed or was cancelled; the one check the rule on `main` requires | under 1, on every run |
| style | `lint/lint.sh`: the layout and the simple rules of C++, TypeScript, Python and shell (["Style"](#style)); `lint/test_scripts.py`: that the scripts behind this table, the version numbers and the ABI check do what they say | under 1 |
| C++ (amd64; arm64 on `main`) | the build in `fw-dev` (a compiler warning fails it), then ctest: every test, or the 6 with the label `docs` | 11–15 each, most of it the tests |
| `.deb` | the package, installed and run in a plain ROS 2 Humble (`accept.sh`); its ABI against the first release of the minor version the source is on (`abi_check.sh`) | 4–12 |
| editor | the editor's and the viewer's typecheck, unit tests and `.vsix` | 1 |
| examples | diffbot_fw and orb_slam3_fw built and tested on this fw | 22–32 |
| fw's copy of the ROS image (`main` only, with the `.deb`) | nothing: it refreshes the copy on ghcr.io that the other jobs start from (`fw/docker/ros_image.sh`), and only warns when it cannot | under 1 |

Why the table is as it is:

- A pull request runs on amd64 only, and never the example projects: `main` runs them after the merge. A change
  they could break (the ABI, the sim protocol, `fw/docker/`, anything just before a release) runs them on its branch
  first (next section).
- `fw/docs/` runs only the tests that read the docs. They check that every command and every spec key is documented
  in both languages, that the protocol page has the code's constants, and that the pages `fw new`'s skill names are
  there. They also check that the tutorial's listings are the example projects' files, but only where the submodules
  are checked out: on your machine, not in CI. A new test that reads `fw/docs/` or `fw/examples/tutorial.yaml` needs
  the label too (`set_tests_properties(… LABELS docs)` in `fw/CMakeLists.txt`); without it, a change to the docs
  does not run it.
- A submodule's commit is checked in its own repository's CI. On `main`, the examples job checks the pair on this fw.
- `release.yml` is not something `ci.yml` can try: a dry run does (next section).
- A path no rule names runs everything, so a new directory is checked until a rule says otherwise. When you add
  one, add it to `kind()` in `.github/ci_changes.sh` and to the table here; `lint/test_scripts.py` fails until
  every file has a rule.

What a change would run: `git diff --no-renames --name-only origin/main... | .github/ci_changes.sh pull_request`
prints the jobs, and on stderr which files decided it.

## Running more than that

- **Everything on a branch**, both architectures and the examples: Actions > ci > *Run workflow* on the branch, or
  `gh workflow run ci.yml --ref <branch>`.
- **The release, without publishing**: Actions > release > *Run workflow* on the branch, with a tag that names the
  source's version and is not published yet (`v0.2.0-rc.3` while the source is `0.2.0`). Do this for a change to
  `release.yml` or to a script only it runs, and for a Dependabot pull request that updates an action only
  `release.yml` uses (`actions/download-artifact`).
- **Against Isaac Sim**, with a world up, from `fw/`: `docker run --rm --network host -e ROS_DOMAIN_ID=<the world's>
  -v fw-sim-cache:/cache -v $PWD:/src:ro fw-dev:humble bash /src/docker/isaac_smoke.sh s1`. Stages `s1` (connection
  and clock) to `s7` (lockstep); `--mock` uses the test world instead of Isaac. The stages and the world's control
  channel are described at the top of `fw/tests/check_fw_isaac.py`.
- **The ABI check on this machine**: build the `.deb` (`fw/docker/package.sh`, as the `.deb` job does), download the
  first release of the minor version (`gh release download v0.2.0 -p 'fw-humble_*_amd64.deb'`), and run
  `fw/docker/abi_check.sh <old .deb> <new .deb>` where `abigail-tools` is installed (an `ubuntu:24.04` container).
  It compares the libraries' symbols: a change that keeps them but breaks code that compiles against the headers
  (a default argument, an inline function) it cannot see.
- **On this machine**: `fw/docker/test_all.sh [ctest args]` (the C++ build and ctest in `fw-dev`, then the editor's
  and the viewer's tests), as before a commit; `fw/docker/stress.sh` before a pull request (next section).

Dependabot proposes the actions' updates in one pull request a month. It touches `ci.yml`, so everything runs on it.

## Style

`lint/lint.sh` checks it, `lint/lint.sh --fix` writes what the tools can. It takes `cpp`, `ts`, `py` or `sh` for one kind
only. The first run installs the tools, at the versions pinned in `lint/`, into `lint/.venv` and `lint/node_modules`
(it needs `python3` with venv, and `npm`).

| Code | Layout | Rules |
|---|---|---|
| C++ | clang-format (`fw/.clang-format`) | the compiler's warnings, which fail the build |
| TypeScript, JavaScript, CSS | prettier (`.prettierrc.json`) | eslint (`lint/eslint.config.mjs`), and `tsc` in each extension's `npm run typecheck` |
| Python | ruff format (`ruff.toml`) | ruff |
| Shell | shfmt | shellcheck (`.shellcheckrc`) |

- 120 columns everywhere; 4 spaces in C++, Python and shell, 2 in the rest.
- `fw/third_party/` and `fw/tests/fixtures/` stay as they are: other projects' code, and projects as users write them,
  which `fw spec` and `fw rename` must be able to edit whatever their style.
- A rule turned off for one line says why beside it.
- The commits that only changed the layout are in `.git-blame-ignore-revs`: `git config blame.ignoreRevsFile
  .git-blame-ignore-revs` makes `git blame` look past them (GitHub does by itself).

## Comments

A comment says what the code cannot: the contract of a function or a field (units, ranges, what an empty value means),
an invariant another place relies on (which mutex guards it, what must have happened first), or why it is done this
way when a simpler way looks possible.

- It describes the code as it is. What it was before, what changed and when is in git.
- It does not cite the plans: no section numbers, milestones, dates or findings of a review. Which design rules a part
  of the code follows is in the table of [docs/plans/framework/README.md](docs/plans/framework/README.md) §0.3. One
  exception: a test or a fix that is there because of a failure names its note in `docs/plans/issues/`.
- It does not repeat the line beside it.
- The same goes for what fw prints and what it writes into a user's files: an error says what is wrong and what to write
  instead, never where the plans say so.

## Before a pull request

CI runs each test once, on runners with 2 CPUs (amd64, and arm64 on `main`). A race that fails one run in twenty
there passes almost every time on a machine with many fast CPUs. It then turns up on CI a few merges later, or just
before a release. So run the tests that can race on this machine first, the way the runners do, many times:

- `fw/docker/stress.sh [repeats] [ctest args]` runs the tests with the label `timing`, each until it fails or has
  passed `repeats` times (10 by default). It uses the first 2 CPUs only, as a runner has, and two tests at a time,
  so each has about one CPU: slower than CI, so a race shows sooner. All of them take about half an hour.
- For what a change is about, take fewer tests and more runs: `fw/docker/stress.sh 50 -R '^fw_sim'`.
- Run it for a change to `fw/src/`, `fw/include/`, `fw/tools/`, or to a test that runs boxes. A test that fails
  there is handled as one that failed on CI (next section): CI would have met it some day.
- For a change to threads, locks or who owns what (`fw/src/container*`, `fw/src/ros/`), also
  `fw/docker/sanitize.sh thread` and `fw/docker/sanitize.sh address`: every test in a build with the compiler's
  run-time checks, which name a race or a use after free even when nothing went wrong. Each takes a few minutes, and
  the first time as long as a build of everything. A report about a library that is not fw's goes into
  `fw/tests/tsan.supp`, with why it is no race; one about fw's code is fixed.
- For a change of the simulator protocol, or of either side of it (`fw/src/ros/sim_world.cpp`,
  `fw/tools/fw_sim_mock.py`): change its model first (`fw/tests/model/lockstep.tla`), then `fw/docker/check_model.sh`,
  which tries every order in which the world and the boxes can act (seconds). It has found what no test had met. The
  same for the buffers of the shared memory link (`fw/src/ros/shm_ring.cpp`): `fw/tests/model/ring.tla`.
- For a change of the editor's pages or of what is behind them (`fw/editor/webview/`, `fw/editor/src/*editor*.ts`,
  `*_edits.ts`), also Bombadil: it clicks, types and drops at random on the real pages, with the real extension and the
  real `fw` behind them, and checks after each step that the page is drawn, shows every block, and that no edit
  leaves a file that is no YAML. A few minutes; another `--seed` tries other things:

  ```bash
  docker run --rm --shm-size=1g -v fw-editor-cache:/cache -v "$PWD/fw:/src:ro" fw-dev-editor:humble \
      bash /src/docker/test_editor.sh --explore --seconds 60 --seed 1
  ```

  What it finds gets a unit test like any other bug (`fw/editor/test/unit_*.ts`). It is no check of CI: a random run
  that fails says nothing about the change it ran on.
- The label `timing` is on every test but the docs' and those `fw_untimed_tests` names in `fw/CMakeLists.txt`
  (compile checks, `fw spec`, data only): the tests that run threads, clocks, processes or DDS. A new test has it
  until it is named there; name it there only if it runs no box.

## When a check fails

1. **Read the log.** For ctest, the `[FAIL]` lines and the output under them; each C++ test prints `[ ok ]` or
   `[FAIL]` and the case's name.
2. **The network** (pulling an image, apt's mirrors, rosdep, GitHub's raw files): the scripts try again on their
   own. `apt-get update` and rosdep try 5 times, 15 s apart (the Dockerfiles, `accept.sh`, `compat.sh`,
   `project_ci.sh`); the ROS image is pulled from fw's copy on ghcr.io, or else from Amazon's registry, 6 times,
   waiting longer each time (`ros_image.sh`). One that still fails is an outage: *Re-run failed jobs* later.
3. **A test that fails now and then** is a bug in fw or in the test until shown otherwise, never "CI being flaky".
   - Write it down first: the job's link, the architecture and the `[FAIL]` lines, in a note in `docs/plans/issues/`
     (the notes there show the form: what was seen, the cause, the fix, how it was checked), and a row for it in
     `docs/plans/framework/07-08-risks-open-items.md`.
   - On `main` it is the next thing to fix: no release while it fails (RELEASING.md), and a pull request that
     meets it again re-runs once it is written down.
   - Reproduce it under load on this machine: `fw/docker/stress.sh 200 -R '^<test>$'` (2 CPUs, until it fails),
     `FW_TEST_ONLY=<case>` for one case of a C++ test.
   - Fix the cause. A test that waits for something gets a condition to wait for, not a longer sleep. A fix of a
     race comes with a test that fails without it.
   - Re-running the job to get a merge through is fine once the failure is written down.
4. **A failure the change caused**: fix it on the branch. A new push to a pull request cancels its run in progress.

## Problems that came back

The notes in [docs/plans/issues/](docs/plans/issues/) are the failures met so far. Most of them are one of a few
kinds; check a change against these before its pull request.

| Kind | Seen as | The rule | Notes |
|---|---|---|---|
| Sent before DDS matched | A box's first `done`, a world's first data, a latched topic: lost once, and lockstep waits for good or a step is short. A test that listens to a box misses its first messages | Before the first message that must arrive, wait until the other side's subscription has matched (`get_subscription_count`, `get_publisher_count`); the ROS graph showing it is not enough. Nobody waits for a test that only listens, and a match is no proof to it: have the box keep its messages (`durability: transient_local`), or compare only what comes after the first one it got | [first done](docs/plans/issues/2026-12-18-sim-first-done-lost.md), [first data](docs/plans/issues/2026-12-19-sim-first-data-before-match.md), [latched input](docs/plans/issues/2026-12-18-ros-latched-input-refused.md), [a listening test](docs/plans/issues/2027-01-01-sim-observer-misses-first-messages.md) |
| Counted before its work | A count says a message arrived while the work it starts is not yet seen; whoever waits on the count moves on too soon | Post the work first, then count it; read the count after the work it stands for | [readings shifted](docs/plans/issues/2026-12-19-sim-reset-readings-shifted.md), [group read](docs/plans/issues/2026-12-19-group-read-lost-to-a-write.md) |
| A test that waits a fixed time | Passes on a fast machine, fails on a runner with 2 CPUs | Wait for a condition (with a long limit), never a longer sleep; a thread a test starts may not have run yet | [thread names](docs/plans/issues/2026-12-19-thread-names-checked-before-they-run.md), [health reader](docs/plans/issues/2026-12-19-health-reader-never-ran.md), [SAFE_STOP at reset](docs/plans/issues/2026-12-19-sim-reset-stop-check-races-ready.md) |
| The ABI on a patch version | The `.deb` job fails (until December 2026, only the release found it) | Add an overload instead of changing a signature; keep a public class's members and their layout (a new member goes in the `Impl`, or at file scope) | [0.2.1](docs/plans/issues/2026-12-19-release-abi-check-never-ran.md); RELEASING.md, "When to release" |
| What only a release runs | A script without its executable bit (CI checks that now), a step of `release.yml` | A change to `release.yml` or a script only it runs gets a dry run of the release (above) | [0.2.1](docs/plans/issues/2026-12-19-release-abi-check-never-ran.md) |
| Tests sharing a DDS domain | Two tests (or two containers on Docker's default network) see each other's topics | Runs side by side get their own domain or their own network | `fw/docker/stress.sh` |

A failure that fits none of these gets its note like the others, and a row here when it comes back.

## Minutes

fw, diffbot_fw and orb_slam3_fw are public: GitHub's standard runners (amd64 and arm64) cost them nothing and have no
monthly limit. How long a run takes, with the table above:

- A note or a plan: under a minute.
- A change to the docs or the editor: a few minutes for each push to its pull request.
- A change to the code: 20–30 minutes for each push to its pull request; about an hour when it is merged (both
  architectures and the examples).

No self-hosted runners: on a public repository a pull request's code would run on that machine.

## License

fw is licensed under the GNU General Public License version 3 only ([LICENSE](LICENSE)), as diffbot_fw and
orb_slam3_fw are. A contribution is under the same license. The editor adds one permission, to ship with elkjs
(Eclipse Public License 2.0): [fw/editor/NOTICE](fw/editor/NOTICE). Each `.vsix` carries the licenses of the npm
packages in it (`dist/THIRD_PARTY_NOTICES.txt`, written by the build: `fw/shared/notices.mjs`).
