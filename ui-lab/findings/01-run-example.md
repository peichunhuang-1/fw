# UI exploration: Run the example
Date: 2026-12-15. fw commit: affcd94. Mission: ui-lab/missions/01-run-example.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T20-16-45-942Z.jsonl
Previous run: affcd94:ui-lab/findings/01-run-example.md

## Findings

### F1. The "build first" banner still names `colcon build`, not the canvas's Build, and has no button
- Kind: ux (the previous runs' F1, unchanged)
- Where the tester was: opening graphs/example.graph.yaml in a fresh project; trace lines 6-8 (20:22:00-20:22:05)
- Seen / expected: banner "fw check did not run: /lab/work/demo/install/setup.bash does not exist: build the project first (colcon build), or set fw.setupScript" above the canvas, with Run · real enabled beside it. The tester found Build on the toolbar themself, but reported that the banner is the only hint, does not point to the toolbar's Build and has no button, and that Run · real looks ready before any build. Pressing Run · real before a build is refused with the same text (the run's failure is the same environment message), so the user is again sent to a terminal. Expected: the banner (and a Run refused for this reason) names **Build** on the canvas toolbar, or carries a Build button.
- Screens: ![7: the banner before the first build, Build and an enabled Run · real on the toolbar](01-run-example/0007-mark.jpg)
- Cause: fw/editor/src/project_env.ts:46 writes the missing-setup-script text in terminal terms ("colcon build"); the graph editor shows it as a plain check banner without an action; fw/editor/src/graph_editor.ts:1319-1330 (startRun) shows the same text as the run's failure when Run is pressed unbuilt. The first-build path the Build button takes: graph_editor.ts firstBuildEnv (around :1997).
- Done (fixed later, on fix/bug-hunt): the banner says `build the project first (Build on the canvas, or fw: Build)` and has a **Build** button when the setup script is not there (fw/editor/src/project_env.ts, graph_editor.ts check(), webview/main.tsx #status-build); a `fw: Build` command builds the graph in front. Tested: editor suite "a project not built yet says so".
- To test it again: fresh `fw new`, open graphs/example.graph.yaml: the banner should name (or offer) the toolbar's Build; press Run · real before Build: the failure should do the same. Unit test on project_env's failure text for a missing script.

### F2. The red "recording" session button still shows on a run that records nothing
- Kind: ux (the previous runs' F2/F4, unchanged)
- Where the tester was: running the example; trace lines 11-13 (20:22:10-20:22:19)
- Seen / expected: while running, the toolbar shows a red-dotted "20261214-202209_example" button and the terminal says "fw: session 20261214-202209_example, recording to /lab/work/demo/out/runs/20261214-202209_example", though the example has no tap or recording block. The tester did not comment on it this time (they called it "a session name"), but the indicator still claims a recording. Expected: no red recording indicator or "recording to" line unless something records.
- Screens: ![11: running, red session button on the toolbar, "recording to" in the terminal](01-run-example/0011-mark.jpg)
- Cause: fw/src/launch_file.cpp:106-110 (generated `_session()` prints "recording to" for every launch, `_remove_if_empty` at exit); fw/editor/src/run_state.ts:33 sets `recording` from any live box's session; fw/editor/webview/graph/panels.tsx:249-253 draws it as a red recording button.
- Done (fixed later, on fix/bug-hunt): the button is red only when a running box writes into the session (`tap_record: true`, or a block path with `{session}`), gray otherwise, its title saying nothing is recorded and the folder goes at the end (run_state.ts runView records, graph_edits.ts recordersOf). Tested: unit "Run and Stop". Docs: concepts/recording.md (both).
- To test it again: run the example: a red recording button appears; Stop: out/runs/ has no session folder. The indicator (and the "recording to" line) should appear only when a tap or block records.

Not a problem:
- "[ux] Run · real is enabled before a build; consider disabling it or offering Build inline": the part that is a problem is F1 (the message that sends the user to a terminal). Run staying enabled is fine as long as its refusal points to Build.
- "[ux] build/install/log/out/.fw folders appeared after Build and Run without a prompt": that is what Build and Run do; concepts/project.md (both languages) lists these folders in the project layout. The tester calls it "fine".
- "[docs] did not consult the docs; did not open example_job.graph.yaml": a note; the mission did not need either.
- "[ux] the robot box (No robot configured (required for Sim), robots root: not set) may look like it blocks the example": the card says it is for Sim, Real was selected, and the run went through without touching it (as in the previous run). No change.
- "[ux] the run panel moves when Running appears; Stop appears only in the moved state, so the layout changes under the cursor": the panel grows to the left (Running, session, Live), but Stop takes Run · real's place: the tester clicked Run · real and Stop at the same point (1372,124, trace lines 10 and 14) and both worked. ![14: after Stop, Run · real back at the same place](01-run-example/0014-click.jpg) No change.
- "No errors with any action": a note. The tester's account of the example (pulse emits n each tick, ExamplePrint logs "n -> 2n", stops cleanly on Stop with exit code 0) is right.

## Previous findings

Of affcd94:ui-lab/findings/01-run-example.md (fw d8b613d). No regression: the mission went straight through (open example -> Build -> Run · real -> Stop, 14 trace lines against 12 before; the tester did not read the README this time and still found Build on the toolbar).

- **F1 (banner names colcon build, not Build, no button): still there.** Same text, no button (this run's F1). ![7: the banner before the first build](01-run-example/0007-mark.jpg)
- **F2 (red recording session button on a run that records nothing): still there** (this run's F2). ![11: red session button and "recording to" line](01-run-example/0011-mark.jpg) The other half (out/runs/ empty after Stop) was not checked this run: out/ is in the Explorer after Stop (line 14) but the tester did not open it.
- Carried from the run before (45f2f32), as that file listed them:
  - **Build shows no progress: fixed, as far as this run can show.** The build again took 1 s; the end is visible ("demo built in 1 s", banner gone, palette filled), per the tester's step 2 and line 9. ![9: after Build, banner gone](01-run-example/0009-mark.jpg)
  - **Real / Run · real tooltips speak of robot hardware: not exercised.** The tester did not hover.
  - **README only gives the terminal way: fixed (as before), not exercised.** The tester did not open the README this run.
