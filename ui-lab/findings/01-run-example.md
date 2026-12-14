# UI exploration: Run the example
Date: 2026-12-15. fw commit: d8b613d. Mission: ui-lab/missions/01-run-example.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T18-23-57-777Z.jsonl
Previous run: 45f2f32:ui-lab/findings/2026-12-13-01-run-example.md

## Findings

### F1. The "build first" banner still names `colcon build`, not the canvas's Build, and has no button
- Kind: ux (the previous run's F1, unchanged)
- Where the tester was: opening graphs/example.graph.yaml in a fresh project; trace lines 4-6 (18:24:59-18:25:04)
- Seen / expected: banner "fw check did not run: /lab/work/demo/install/setup.bash does not exist: build the project first (colcon build), or set fw.setupScript". The tester found Build from the README this time (README now says Build, Run · real, Stop), but noted that the banner itself has no button and does not point to the toolbar's Build. Expected the banner to name **Build** on the canvas toolbar, or to carry a Build button.
- Screens: ![5: the banner before the first build, Build on the toolbar beside it](01-run-example/0005-mark.jpg)
- Cause: fw/editor/src/project_env.ts:46 writes the missing-setup-script text in terminal terms ("colcon build"); the graph editor shows it as a plain check banner without an action. Build's first-build path: fw/editor/src/block_ui.ts (firstEnv) and graph_editor.ts.
- Done: open
- To test it again: fresh `fw new`, open graphs/example.graph.yaml: the banner should name (or offer) the toolbar's Build. Unit test on project_env's failure text for a missing script.

### F2. The red "recording" session button still shows on a run that records nothing; its folder is gone after Stop
- Kind: ux (the previous run's F4, unchanged)
- Where the tester was: running the example and after Stop; trace lines 9-12 (18:25:15-18:25:24)
- Seen / expected: while running, the toolbar shows a red-dotted "20261214-182507_example" button (title "Recording to ...") and the terminal says "recording to .../out/runs/20261214-182507_example". After Stop, project/out/runs/ is empty: nothing was recorded and the folder was removed at exit. The tester noted that nothing tells where the output goes or that a session folder is written; the red indicator says something is recorded when nothing is.
- Screens: ![9: running, red session button on the toolbar](01-run-example/0009-wait.jpg) ![12: after Stop, out/ in the Explorer but out/runs is empty](01-run-example/0012-wait.jpg)
- Cause: fw/src/launch_file.cpp:106-110 (generated `_session()` prints "recording to" for every launch, `_remove_if_empty` at exit); fw/editor/src/run_state.ts:33 sets `recording` from any live box's session; fw/editor/webview/graph/panels.tsx:249-253 draws it as a red recording button.
- Done: open
- To test it again: run the example: a red recording button appears; Stop: out/runs/ has no session folder. The indicator (and the "recording to" line) should appear only when a tap or block records.

Not a problem:
- "The robot box (No robot configured (required for Sim), robots root: not set) may look like something the run needs": the card itself says it is for Sim, Real is the selected target, and Real's tooltip now says "On this machine: the graph names no robot" (concepts/project.md says the same). The tester ran Real without touching it. No change.
- "[docs] README says Run · real, Stop, output in the terminal; no note on where the output goes or on out/runs": the output appeared in the terminal named `fw: example.graph.yaml`, as both the README and concepts/project.md ("Build and run": the terminal's name, the fw build Output channel) say; the project tree in concepts/project.md describes out/runs/. The session folder part is F2 (a folder that is announced and then removed), not a docs gap.
- "No errors during the whole run": a note. The tester's account of the example (pulse emits n each tick, ExamplePrint logs "n -> 2n", runs until stopped) is right.

## Previous findings

Of 45f2f32:ui-lab/findings/2026-12-13-01-run-example.md (fw 12cbc21). No regression: everything that worked then worked now, and the mission went straight through (README -> Build -> Run · real -> Stop, 12 trace lines against 17 before).

- **F1 (banner names colcon build, not Build): still there.** Same text, no button (this run's F1). The tester got past it only because the README now names Build.
- **F2 (Build shows no progress): fixed, as far as this run can show.** The build took 1 s here, so the progress notification had no time to show; the end is now visible: the status bar says "demo built in 1 s", the banner goes and the palette fills. ![7: "demo built in 1 s" in the status bar after Build](01-run-example/0007-mark.jpg) To see the progress itself, a mission with a longer build (a new block) is needed.
- **F3 (Real / Run · real tooltips speak of robot hardware): fixed in the code (panels.tsx RunButtons/TargetSwitch, b371a1c), not seen on screen this run.** The tester did not hover, and the button titles are not in the accessibility tree; it did not need them, and did not ask what Real meant this time.
- **F4 (red recording indicator on every run): still there** (this run's F2): the red session button and "recording to" line on a run that records nothing; out/runs/ empty after Stop.
- **F5 (README only gives the terminal way): fixed.** The new project's README.md "Check and run" ends with the editor's way (open the example, Build with no sourcing, Run · real, Stop), and the tester read it first and followed it (progress step 1). concepts/project.md (both languages) says the same, with where the output appears.
