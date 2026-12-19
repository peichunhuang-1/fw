# Changes and CI

How a change reaches `main`, what fw's checks (`.github/workflows/ci.yml`) run for it, and what to do when one fails.
Releases are [RELEASING.md](RELEASING.md).

## How a change reaches main

- **By pull request**, merged once `ci` passes: everything CI checks (all but the first row of the table below).
  A rule on `main` (RELEASING.md, "Once, before the first release", item 6) requires the checks; never merge on red.
- **Pushed straight to `main`**, or by pull request if you like: what CI runs nothing for. That covers plans and
  notes (`docs/`), the UI lab (`ui-lab/`), agents' settings (`.claude/`, `.mcp.json`) and the notes at the top
  (`*.md`).

## What CI runs

`.github/ci_changes.sh` reads the files a change touches and turns on the jobs they need. For a pull request, that is
everything it changed since it left `main`; for a push, what it added to `main`. Its rules are the source; this table
says the same. A change that touches several rows runs what each needs.

| The change touches | Pull request | Push to `main` |
|---|---|---|
| `docs/`, `ui-lab/`, `.claude/`, `*.md` at the top, `.gitignore`, `.mcp.json`, `fw/.editorconfig`, `.github/dependabot.yml`, `.github/workflows/release.yml` | nothing | nothing |
| `fw/docs/`, `fw/examples/tutorial.yaml` | C++, the docs' tests only | the same |
| `fw/editor/`, `fw/viewer/`, `fw/shared/` | editor | the same |
| `fw/viewer/test/fixtures/` | C++, editor | the same |
| `fw/tests/`, `fw/bench/`, `fw/examples/*.cpp`, `fw/examples/*.hpp` | C++ | C++ on both architectures |
| `fw/src/`, `fw/include/`, `fw/tools/`, `fw/fw_msgs/`, `fw/cmake/`, `fw/CMakeLists.txt`, `fw/third_party/` | C++, `.deb` | C++ on both architectures, `.deb`, examples |
| `fw/examples/diffbot_fw`, `fw/examples/orb_slam3_fw` (the submodules' commits), `.gitmodules` | nothing | examples |
| `.github/workflows/ci.yml`, `.github/ci_changes.sh`, `fw/docker/`, and any path no rule names | C++, `.deb`, editor | everything |

| Job | What it checks | Minutes (December 2026) |
|---|---|---|
| what the change needs | the table above | under 1, on every run |
| C++ (amd64; arm64 on `main`) | the build in `fw-dev` (a compiler warning fails it), then ctest: every test, or the 6 with the label `docs` | 11–15 each, most of it the tests |
| `.deb` | the package, installed and run in a plain ROS 2 Humble (`accept.sh`) | 4–12 |
| editor | the editor's and the viewer's typecheck, unit tests and `.vsix` | 1 |
| examples | diffbot_fw and orb_slam3_fw built and tested on this fw | 22–32 |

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
  one, add it to `kind()` in `.github/ci_changes.sh` and to the table here.

What a change would run: `git diff --no-renames --name-only origin/main... | .github/ci_changes.sh pull_request`
prints the jobs, and on stderr which files decided it.

## Running more than that

- **Everything on a branch**, both architectures and the examples: Actions > ci > *Run workflow* on the branch, or
  `gh workflow run ci.yml --ref <branch>`.
- **The release, without publishing**: Actions > release > *Run workflow* on the branch, with a tag that names the
  source's version and is not published yet (`v0.2.0-rc.3` while the source is `0.2.0`). Do this for a change to
  `release.yml` or to a script only it runs, and for a Dependabot pull request that updates an action only
  `release.yml` uses (`actions/download-artifact`).
- **On this machine**: `fw/docker/test_all.sh [ctest args]` (the C++ build and ctest in `fw-dev`, then the editor's
  and the viewer's tests), as before a commit.

Dependabot proposes the actions' updates in one pull request a month. It touches `ci.yml`, so everything runs on it.

## When a check fails

1. **Read the log.** For ctest, the `[FAIL]` lines and the output under them; each C++ test prints `[ ok ]` or
   `[FAIL]` and the case's name.
2. **The network** (pulling an image, apt's mirrors, rosdep, GitHub's raw files): the scripts try again on their
   own. `apt-get update` and rosdep try 5 times, 15 s apart (the Dockerfiles, `accept.sh`, `compat.sh`,
   `project_ci.sh`); the ROS image's pull tries 6 times, waiting longer each time (`ros_image.sh`). One that still
   fails is an outage: *Re-run failed jobs* later.
3. **A test that fails now and then** is a bug in fw or in the test until shown otherwise, never "CI being flaky".
   - Write it down first: the job's link, the architecture and the `[FAIL]` lines, in a note in `docs/plans/issues/`
     (the notes there show the form: what was seen, the cause, the fix, how it was checked).
   - Reproduce it under load on this machine: `docker run --cpus 2 …`, `ctest -R <test> --repeat until-fail:200`,
     `FW_TEST_ONLY=<case>` for one case of a C++ test.
   - Fix the cause. A test that waits for something gets a condition to wait for, not a longer sleep. A fix of a
     race comes with a test that fails without it.
   - Re-running the job to get a merge through is fine once the failure is written down.
4. **A failure the change caused**: fix it on the branch. A new push to a pull request cancels its run in progress.

## Minutes

fw is public: GitHub's standard runners (amd64 and arm64) cost it nothing and have no monthly limit. diffbot_fw and
orb_slam3_fw, while private, use the account's free allowance (2,000 minutes a month on GitHub Free; Settings >
Billing and plans shows what is used). How long a run takes, with the table above:

- A note or a plan: under a minute.
- A change to the docs or the editor: a few minutes for each push to its pull request.
- A change to the code: 20–30 minutes for each push to its pull request; about an hour when it is merged (both
  architectures and the examples).

Not self-hosted runners for fw: on a public repository a pull request's code would run on that machine.

## License

fw is licensed under the GNU General Public License version 3 only ([LICENSE](LICENSE)), as diffbot_fw and
orb_slam3_fw are. A contribution is under the same license. The editor adds one permission, to ship with elkjs
(Eclipse Public License 2.0): [fw/editor/NOTICE](fw/editor/NOTICE). Each `.vsix` carries the licenses of the npm
packages in it (`dist/THIRD_PARTY_NOTICES.txt`, written by the build: `fw/shared/notices.mjs`).
