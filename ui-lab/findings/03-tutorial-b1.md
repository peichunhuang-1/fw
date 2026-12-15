# UI exploration: Tutorial chapter B1 in this project
Date: 2026-12-15. fw commit: affcd94 (with the uncommitted change that takes the § citations out of fw's messages). Mission: ui-lab/missions/03-tutorial-b1.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T20-16-45-942Z.jsonl (this mission's part starts at line 45, after missions 01 and 02)
Previous run: affcd94:ui-lab/findings/03-tutorial-b1.md

## Findings

The chapter was followed to its end state without a question: the world up with `r1 (diffbot)` and its six resources (line 60), `drive` built (line 68), the robot added from `robots/diffbot/robot.yaml` in a dialog that started in `robots/` (lines 70-73), the world-only block `truth` with a published tap (lines 82-88), Run · sim at 250/s and the tap at `0.0 0.0 0.0` (lines 92-99), `fw check ... --target sim` printing `ok (1 box(es), 1 block(s))` (line 101). No console or extension-host errors.

### F1. B1.4 quotes texts the screen does not show: the robot node's "no robot yet", and `install/setup.bash does not exist` said by the robot node
- Kind: docs
- Where the tester was: B1.4, the paragraph before step 1; lines 66-69
- Seen / expected: the chapter says the robot node "says *no robot yet*"; the node reads `No robot configured (required for Sim)`. It also says the robot node says `install/setup.bash does not exist` until the build; that text is in the bar above the canvas (`fw check did not run: /lab/work/demo/install/setup.bash does not exist: build the project first ...`), the node meanwhile reads the same `No robot configured`. The tester matched both, but a reader looking for the chapter's words finds neither where it says. Concepts/sim.md (In the editor) has the same "no robot yet".
- Screens: ![67: the bar above the canvas with install/setup.bash does not exist, the node's No robot configured (required for Sim)](03-tutorial-b1/0067-mark.jpg)
- Cause: fw/editor/webview/graph/world.tsx:98 writes `No robot configured (required for Sim)`; the chapter paraphrased it.
- Done: fw/docs/example/b1-robot-sim.md and fw/docs/en/example/b1-robot-sim.md (B1.4 first paragraph) quote the node's text and say the bar above the canvas reports the missing `install/setup.bash`; fw/docs/concepts/sim.md and fw/docs/en/concepts/sim.md (In the editor, the robot node) quote the node's text.
- To test it again: rerun mission 03; no finding on the node's wording.

### F2. B1.4 step 4 sends the reader to "the details panel", which starts folded behind a small "Details truth" bar
- Kind: docs
- Where the tester was: B1.4 step 4; lines 86-88
- Seen / expected: after selecting `truth` (line 86) no panel opens; only a `> Details truth` bar at the top right of the canvas, under the toolbar. One click on it (line 87) opened the panel with **Startup taps (saved in graph file)**. Tools (the editor's table, "Seeing what is selected") explains the folded bar, but B1 is the first chapter of track B and a reader there has not met it; the tester asked for a hint.
- Screens: ![86: truth selected, only the folded "Details truth" bar at top right](03-tutorial-b1/0086-click.jpg) ![87: the bar clicked: the panel with Startup taps](03-tutorial-b1/0087-click.jpg)
- Cause: fw/editor/webview/graph/canvas.tsx:88 starts the details stack folded (`detailsFolded` true) by design; the chapter did not say so.
- Done: B1.4 step 4 (both languages) says the **Details** bar at the top right names the selection and starts folded; click it to open the panel.
- To test it again: rerun mission 03 step 4; no finding on the folded panel.

### F3. The saved `drive.graph.yaml` differs in form from the chapter's listing
- Kind: docs
- Where the tester was: B1.4, "The graph file"; lines 90-91
- Seen / expected: the editor's file has `ros_distro: "humble"` (quoted), an `edges: []` line, and `robots:` after `boxes:`; the chapter lists `ros_distro: humble`, no `edges:`, `robots:` first. Same graph (the blocks, bindings and taps match), but a reader comparing the two line by line, as the chapter invites, sees three differences and nothing says they do not matter.
- Screens: none (a file comparison; the project's `graphs/drive.graph.yaml` after line 90).
- Cause: fw/editor/src/graph_edits.ts:11 (`fw: New empty graph`'s template) writes `ros_distro: ${JSON.stringify(...)}` and `edges: []`; :416 Add robot… places `robots:` with `placed(...)`, which appends a missing top-level key at the end of the file, after `boxes:` and `edges:`. The chapter's listing is the example project's hand-written file.
- Done: after the listing, B1.4 (both languages) says the editor's file is the same graph in its own form (quoted distro, empty `edges: []`, `robots:` after `boxes:`; key order does not matter). Later (fix/bug-hunt): the template writes the distro unquoted and Add robot… inserts `robots:` after `ros_distro:` (a new `sim:` after `robots:`); B1.4 now names only `edges: []`.
- To test it again: rerun mission 03; no finding on the file's form.

Not a problem:
- "The URDF copy cannot be done from the container" ([docs]): judged in both previous runs: the chapter says the copy runs on the host and that B1–B5 run without the URDF; the tester read that and went on (line 54). The lab has no host terminal.
- "A new file graphs/drive.graph.layout.json appears; the chapter does not mention it" ([ux]): previous F5, fixed in Project layout (`graphs/*.graph.layout.json`, both languages); the tester himself called it expected. The unsaved dot after Add robot… is the edit itself (the chapter's step 4 is followed by a save).
- "Run writes out/runs/<session> and .fw/; the toolbar's `● 20261214-204827_drive` is not explained" ([ux]): Project layout lists `out/runs/` and `.fw/`, and Recording (Live view) explains the toolbar's `● <session>` (it opens the session's folder). B1 needs none of them.
- "A command typed right after Run · sim did not reach the terminal" ([ux]): at line 94 the tester clicked the `bash` entry of the terminal tab list (pointer in 0094-click.jpg), not the terminal itself; the typing at line 95 went nowhere and appeared after a click into the terminal (line 98). That is VS Code's terminal list taking the click, not fw: Run had finished two actions earlier and its own terminal (`fw: drive…`) did not take the focus.
- "ROS_DOMAIN_ID 77 instead of 0 (not set)" ([ux]): the chapter says the first line shows the machine's own settings (previous F6, fixed).
- "fw check and fw sim world match" and "no bug" ([ux], [bug?]): confirmations, nothing to record.

## Previous findings

Against affcd94:ui-lab/findings/03-tutorial-b1.md (fixes after it: 4cccba6, 5c824ea):

- **F1 (ux, the world's entry counts 8 resources, fw sim world six)**: the list's half not exercised: the tester clicked **A robot.yaml…** 3 s after the list opened (lines 70-71), before the world's row was added (0070 shows only **A robot.yaml…** and **Set robots root…**), so the entry's `6 resources` was not seen. The tester's "8 resource rows" in the Sim robot node (line 78) does not contradict the fix: the fix kept the node's eight rows (each camera's `camera_info` is a row a binding may name) and changed only the list entry's count; B1.4 step 2 says "eight rows for the six resources", and the tester's own words were "Matches chapter". ![78: the node's eight rows, with cam_left/camera_info and cam_right/camera_info](03-tutorial-b1/0078-mark.jpg)
- **F2 (ux, A robot.yaml…'s dialog starts in graphs/)**: fixed: the dialog opened at `/lab/work/demo/robots/` with `diffbot` listed, and the tester walked to `robot.yaml` in two clicks without typing a path (lines 71-73). ![71: the dialog starts in robots/](03-tutorial-b1/0071-click.jpg)
- **F3 (docs, robots root: not set)**: fixed: the button is on screen from line 67 on and the tester did not ask about it.
- **F4 (ux, a dropped resource's block lands with its top-left at the pointer and the box jumps)**: still there, open. The tester dropped `truth/base_link` just below the empty `drive` box (line 82, pointer in 0082); the block went into the box (the graph's only box) with its top-left near the drop point, and the box moved right and down to wrap it, the block at the canvas's bottom edge (0084). It worked, and the tester did not flag it this time. ![82: the drop point below the empty drive box](03-tutorial-b1/0082-drag.jpg) ![84: the box moved to wrap truth, at the bottom edge](03-tutorial-b1/0084-type.jpg)
- **F5 (docs, the layout file not in Project layout)**: fixed in the docs; the tester saw the file (line 74) and named it as expected after the docs change (Not a problem above).

Worse than before: nothing.
