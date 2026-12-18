---
name: ui-explore
description: Run a UI exploration of fw's VS Code extensions - an fw-tester agent operates the UI lab's real VS Code like a first-time user towards a mission, an fw-mentor agent who knows the source answers when it gets stuck and records bugs, UX problems and gaps of the docs and the skill. Use when the user asks to explore, test or find bugs in the fw UI with agents, or names a mission in ui-lab/missions/.
---

# UI exploration: tester and mentor

You coordinate. The tester (agent `fw-tester`) sees only the screen, its project and the installed docs; the mentor
(agent `fw-mentor`) sees fw's source. They do not talk to each other directly: you carry the messages.

The argument is a mission: a file in `ui-lab/missions/` (by name or number), or a goal in the user's words.

## 0. Ready

1. The agents and this skill are linked into `.claude/` by `ui-lab/lab.sh link` (once per checkout); the MCP server
   `fw-ui-lab` is registered in `.mcp.json`. If the tools `mcp__fw-ui-lab__*` are missing, tell the user to run
   `ui-lab/lab.sh link`, run `npm install` in `ui-lab/mcp`, and restart Claude Code, then stop.
2. `ui-lab/lab.sh status`. If it is down, `ui-lab/lab.sh up` (a fresh profile and a fresh `fw new` project; the first
   run builds fw and the extensions, several minutes). A mission that needs an existing state says so; otherwise
   every mission starts fresh: run `ui-lab/lab.sh up --no-build` before it if the lab was used by another mission.
   `--no-build` skips building fw and the extensions again; leave it out when fw's code changed since the last run.
   A mission's **Lab.** line is the command to start it with, run as it is (`LAB_PROJECT=diffbot_fw ui-lab/lab.sh up`,
   or `ui-lab/lab.sh up --start diffbot_fw@b1`: the project as the tutorial leaves it after B1, built, from
   `fw/examples/tutorial.yaml`), with `--no-build` added when fw did not change. A `--deb` in it installs a
   package the project needs (orb_slam3_fw's .deb for B6): `--deb orb_slam3_fw` downloads the release fw's submodule
   records (lab.sh needs GH_TOKEN for it, ui-lab/README.md); if it says there is no token, ask the user to set one.
3. The findings file is `ui-lab/findings/<mission>.md` (the mission file's name, `03-tutorial-b1.md`; a goal in the
   user's words gets a short name of its own). One file per mission: a re-run rewrites it, git keeps the runs before.
   If it exists, it is the previous run: note `git log -1 --format=%h -- <file>`, keep its findings in mind for the
   comparison at the end, then empty the file and its pictures folder (`rm -rf ui-lab/findings/<mission>/`) and write
   this header (no new file with a date or "-rerun" in its name):

   ```
   # UI exploration: <mission title>
   Date: <date>. fw commit: <git rev-parse --short HEAD>. Mission: ui-lab/missions/<file>.
   Trace: <newest ~/fw-ui-lab/out/trace-*.jsonl once the run started>
   Previous run: <commit>:ui-lab/findings/<mission>.md   (only when there was one)

   ## Findings
   ```

   A file that is not committed yet (a re-run in the same session) has no commit: compare against what it says, and
   tell the user that the earlier version is gone unless they commit between runs.

## 1. The loop

1. Start the tester (Agent, `subagent_type: fw-tester`) with: the mission's text (goal, start, done-when, limits;
   not its **Lab.** and **Answer.** lines, which are yours). Nothing else: no hints from the source, no names of
   internal things. The tester runs on a small model on purpose
   (`model: haiku` in its definition): a user is not expected to be clever, and what a small model cannot work out
   from the screen and the docs is worth knowing. Pass `model` only when the user asks for another tester.
2. When it returns:
   - `STATUS: done`: go to 2.
   - `STATUS: stuck`: start the mentor (Agent, `subagent_type: fw-mentor`, or SendMessage to the one already running
     in this run) with the mission, the tester's whole report, and the findings file's path. When the mentor
     returns, send its `ANSWER FOR THE TESTER` to the tester with SendMessage (the tester keeps its context); not
     the mentor's RECORDED part, nothing about the source. Then wait for the tester again.
   - `STATUS: blocked`: give the report to the mentor to record; stop the mission unless the mentor's answer gives
     the tester a way around.
3. A mission has a budget: stop after 6 rounds of questions, or when the tester reports the same question twice.

## 2. The end

1. Give the mentor the tester's last report (its FINDINGS) to record, even when the mission was done without asking.
   A mission with an **Answer.** line (`diffbot_fw@b2`): run `ui-lab/lab.sh compare diffbot_fw@b2` and give the
   mentor its output too: each file where the tester's project ended up other than the tutorial's answer, for the
   mentor to find why (a step the chapter does not say, a screen that led elsewhere, an answer that is out of date).
   With a previous run, also ask for a `## Previous findings` section at the end: each finding of that run (`git show
   <commit>:ui-lab/findings/<mission>.md`), fixed, still there or not exercised.
2. Read the findings file and the docs/skill changes the mentor made (`git diff --stat fw/docs fw/tools/templates`).
   Run `node ui-lab/mcp/shots.mjs pick <findings file>` (the pictures the findings link, into the folder next to it;
   fix or drop a link it reports missing) and `node ui-lab/mcp/shots.mjs sheet <trace>` (the whole run as a page:
   every trace line with its picture, for a reviewer who wants more than the findings show).
3. Report to the user: done or not; the findings by kind (bug, ux, docs, skill), one line each with its F-number;
   what was changed in the docs and the skill; the findings file, its pictures folder, the trace file and the
   sheet (`shots-<time>/index.html`).
4. Do not fix bugs here and do not commit: the user decides. For a bug the user wants kept fixed, the trace lines
   and the mentor's "To test it again" are the start of a regression test (`fw/editor/test/e2e` or a tour script).

## Notes

- Watching: there is no remote desktop. To see the screen yourself, call `mcp__fw-ui-lab__screenshot`; to see what
  it looked like at a trace line, read that line's `shot` in the run's `shots-<time>/`.
- The lab's project is `~/fw-ui-lab/work/<project>` on the host (`demo` unless the mission's **Lab.** line names
  another); what the tester changed stays there until the next
  `lab.sh up` (without `--keep`).
