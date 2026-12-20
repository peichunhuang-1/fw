# UI exploration: Tutorial chapter B3 in this project
Date: 2026-12-20. fw commit: 43de941 (v0.2.1-rc.2). Mission: ui-lab/missions/05-tutorial-b3.md.
Trace: ~/fw-ui-lab/out/trace-2026-12-20T05-30-10-739Z.jsonl

## Findings

### F1. B3.4 step 4 does not match the New group prompts or the node they make: grey examples, five prompts, a "magenta" outline that is grey (red until step 5)
- Kind: docs
- Where the tester was: B3.4 step 4, New group; lines 96-106 (06:30:50-06:31:31), then 117-135 (rt_priority added by hand)
- Seen / expected: the chapter says "name `wheel_loop`, period `2ms`, `rt_priority` `80`" and "a magenta dashed outline". The toolbar's New group asks five things in turn (name, period, jitter warning, realtime priority, CPU), each field with grey example text (`control_loop`, `2ms`, `10%`, `80`, `3`). The tester took the grey text for filled-in values: Enter on the period's empty field was refused (`a whole number above 0 and ns, us, ms or s, as 100ms`, line 99) until "2ms" was typed, and Enter on the priority's empty field wrote no `rt_priority` (the tester added `rt_priority: 80` in the text, lines 118-134). The folded node's outline is grey and dashed, and red with one error (`block 'motors' runs in group 'wheel_loop', at its period; its own period does not apply`) until step 5 removes `motors`' period; nothing is magenta.
- Screens: ![99: Enter on the empty period field, "2ms" grey, refused](05-tutorial-b3/0099-press.jpg) ![104: the priority prompt, "80" is grey example text](05-tutorial-b3/0104-press.jpg) ![106: the group just made: dashed outline, red, "1 error"](05-tutorial-b3/0106-press.jpg)
- Cause: fw/editor/src/graph_editor.ts:1075-1086 (newGroup) passes each example as the input box's placeHolder (`ask`, :156-157), not as its value; an empty optional answer writes nothing. fw/editor/webview/style.css:534-537 and :1449-1451 draw the group with `1px dashed var(--ui-border-strong)` (the comment at :526 says the magenta was dropped); nodes.tsx:256 adds the error mark (red) from fw/src/validate.cpp:1218-1220.
- Done: fw/docs/en/example/b3-wheel-loop.md and fw/docs/example/b3-wheel-loop.md step 4: Shift-drag or Ctrl-click; the five prompts in order, "the grey text in each field is only an example: type each value", jitter and CPU left empty, realtime priority `80` (this is `rt_priority`); the outline is dashed and red with the quoted error until step 5; with the figure b3-new-group.png.
- To test it again: lines 96-106 of this trace; a run of B3.4 step 4 following the new text must leave `groups: wheel_loop: { period: 2ms, blocks: [motors, estimator, pid], rt_priority: 80 }` with no text editing.

### F2. New group's prompts show examples that look like values; Enter on them is refused (period) or writes nothing (priority)
- Kind: ux
- Where the tester was: B3.4 step 4; lines 99-106
- Seen / expected: see F1. The same grey text means two things: in the jitter prompt `10%` is what an empty answer gives (the prompt says `empty: 10%`), in the priority and CPU prompts `80` and `3` are examples while empty means none, and in the period prompt `2ms` cannot be taken at all. Other prompts of the same editor (a ROS block's topic, lines 53/60) put a selected value in the field that Enter accepts. Expected: one convention, for example the period's `2ms` as a selected value, and the optional prompts' examples in the prompt text ("e.g. 80") with an empty field.
- Screens: ![99: period refused](05-tutorial-b3/0099-press.jpg) ![103: "10%" grey: here it is the default](05-tutorial-b3/0103-press.jpg) ![53: the ROS topic prompt: a selected value Enter accepts](05-tutorial-b3/0053-screenshot.jpg)
- Cause: fw/editor/src/graph_editor.ts:1077 (period), :1079, :1082, :1085 pass `"2ms"`, `"10%"`, `"80"`, `"3"` as placeHolder; askRosBinding :2118/:2127 passes `/${port}` as value. The group's Change… prompts (:1164-1168, `hint`) use the same placeholders.
- Done: fixed (2026-12-20, ui-lab/tutorial-b3-b6): every input box's example is shown as `e.g. <example>` (fw/editor/src/input_hint.ts), what an empty answer means stays in the prompt, and the jitter example is 20% (not the empty answer's 10%). Unit test: exampleHint.
- To test it again: an e2e test that runs New group, presses Enter at each prompt, and asserts either that the period is written as 2ms or that the prompt's text says the field is empty.

### F3. B3.4 step 6 says "In **Taps**": there is no Taps control; the switches are in each block's details, and the group's members are reached through its own tab
- Kind: docs
- Where the tester was: B3.4 step 6; lines 136-176 (06:33:00-06:35:16, about 35 actions)
- Seen / expected: after step 4 `motors`, `estimator` and `pid` are folded into the group node and cannot be clicked on the graph's canvas. The tester found the switches under **Startup taps (saved in graph file)** in a block's details, after opening the group's tab by double-clicking its node (line 143). The chapter names neither.
- Screens: ![141: the graph's canvas: the group is one node, its members not clickable](05-tutorial-b3/0141-click.jpg) ![146: the group's tab: estimator's details, Startup taps, record ticked](05-tutorial-b3/0146-click.jpg)
- Cause: fw/editor/webview/graph/details.tsx:70-92 (BlockFileTaps, title "Startup taps (saved in graph file)"); the members are only on the group's tab (graph_editor.ts:268-277, openGroup).
- Done: both chapters' step 6: the switches are in each block's details under **Startup taps (saved in graph file)**; double-click `wheel_loop` to open the group's tab and click the members there; save from the graph's tab (F4); with the figure b3-startup-taps.png.
- To test it again: lines 136-176; a reader following the new step 6 reaches the switches in under 10 actions.

### F4. Ctrl+S in a group's tab does not save the graph changed there
- Kind: ux
- Where the tester was: B3.4 step 6; lines 170-176
- Seen / expected: the tester unticked `motors.encoders` publish in the group's tab (line 170) and pressed Ctrl+S there (172): nothing was saved, the graph's tab `drive.graph.yaml` kept its unsaved dot (174). Clicking the graph's tab and Ctrl+S saved (175-176). The group's tab shows no unsaved mark of its own. Expected: Ctrl+S in a group's tab saves its graph (the tester's report said "the canvas focused"; Ctrl+S on the graph's own canvas does save, line 88).
- Screens: ![170: the change made in the group's tab](05-tutorial-b3/0170-click.jpg) ![174: after Ctrl+S there: drive.graph.yaml still unsaved](05-tutorial-b3/0174-screenshot.jpg)
- Cause: fw/editor/src/graph_editor.ts:273 opens the group's tab with `vscode.window.createWebviewPanel`, a panel with no document; VS Code's Save acts on the active editor's document, so it does nothing there. Fix: a keybinding on Ctrl+S/Cmd+S `when` a group tab is active (activeWebviewPanelId) that saves `this.doc`, or forward the key from the webview; run impact on openGroup/attach first.
- Done: fixed (2026-12-20): Ctrl+S / Cmd+S while a group's tab is in front runs fw.saveGraph (context key fw.groupTab), which saves the graph; with no group's tab in front it is VS Code's own Save. Suite test: Save in a group's tab saves its graph.
- To test it again: lines 170-176; an e2e test that ticks a tap in a group's tab, presses Ctrl+S there, and asserts the document is not dirty.

### F5. The tap switches' tooltip reads "Written in taps:: every run records it"
- Kind: ux
- Where the tester was: B3.4 step 6, hovering record/publish in a block's details
- Seen / expected: the YAML key `taps:` followed by the sentence's colon reads as a typo. Expected, e.g., "Written in the graph's taps: every run records it" (as the behavior tree's switch says, webview/tree.tsx:634).
- Screens: none (a tooltip; no shot of it).
- Cause: fw/editor/webview/graph/details.tsx:51-53.
- Done: fixed (2026-12-20): "Written in the graph's taps; every run records it".
- To test it again: hover a block's Startup taps record switch.

### F6. The lab's container has no realtime permissions, unlike the chapter's dev container: a SCHED_FIFO warning at every Run, and "late" warnings at idle
- Kind: lab
- Where the tester was: B3.5 Run · real; lines 204-258
- Seen / expected: every Run prints `group 'wheel_loop': cannot use realtime scheduling (SCHED_FIFO 80): Operation not permitted ... it runs with normal scheduling`, followed by `a cycle started 0.4 ms late, more than 10% of its period` about once a second on an idle machine. The project's .devcontainer/devcontainer.json (written by `fw new`) has `--cap-add=SYS_NICE` and `--ulimit=rtprio=99`, so the chapter's reader runs the group at SCHED_FIFO 80 and sees neither; the chapter is right for its environment.
- Screens: ![258: the realtime warning in the run's terminal](05-tutorial-b3/0258-click.jpg)
- Cause: ui-lab/lab.sh:69 `docker run` has no `--cap-add=SYS_NICE --ulimit rtprio=99` (the mission says the tester is "in the environment the chapter's dev container gives").
- Done: proposal (user, 2026-12-20), not changed: give lab.sh's docker run the dev container's `--cap-add=SYS_NICE --ulimit rtprio=99`, with `--cpuset-cpus` so that a realtime thread in the lab cannot take every core of the host the lab's VS Code and agents run on.
- To test it again: `ui-lab/lab.sh up`, Run · real a graph with `rt_priority`: no "cannot use realtime scheduling" line.

### F7. `lab.sh compare` reports drive.graph.yaml as different when only the order of edges and taps and a fan-out list differ
- Kind: lab
- Where the tester was: after the mission, `lab.sh compare diffbot_fw@b3`
- Seen / expected: the tester's graph has the answer's blocks, groups and settings; its edges are the same 12 connections, written one per line in the order they were drawn (`robot://diffbot/hardware -> pid.hw` and `-> kinematics.hw` as separate lines where the answer writes `-> [motors.hw, pid.hw, kinematics.hw]`), and its record taps are in another order. Compared as sets (a fan-out list expanded), edges and taps are equal. The editor writes one edge per connection and appends; nothing in the chapter asks for an order.
- Screens: none.
- Cause: ui-lab/answer.py:58-74 (`data`) compares lists in order and edges as strings, so order and the `-> [a, b]` form differ.
- Done: proposal (user, 2026-12-20), not changed: answer.py compares `edges` as a set of (from, to) pairs, a fan-out `x -> [a, b]` counted as two, and `taps` and a group's `blocks` as sets; lists whose order means something stay compared in order.
- To test it again: `ui-lab/lab.sh compare diffbot_fw@b3` on this project must print only the two params files (which are not a finding: same fields and defaults, they differ in comments, DESC and RANGE as the mission says; checked).

Not a problem:
- "Shift-drag to select blocks did not multi-select; Control-click did" ([ux]): the tester Shift-clicked (lines 90-92: clicks with Shift), it did not drag; the lab's drag takes no modifier. The canvas uses React Flow's defaults: Shift-drag draws a selection box, Ctrl-click (Cmd on macOS) adds to the selection. The chapter now names both (F1).
- "Choosing lockstep by mouse in the mode select did not apply; ArrowDown, Enter did" ([ux]): the mode is a native drop-down list (0183); its open list is drawn by Chromium outside the page, and the lab's clicks (Playwright, ui-lab/mcp/server.mjs:414) go to the page, so the click at line 184 closed the list. A user's mouse click works. Lab limitation.
- "cmd_in and estop_in topic prompts are pre-filled with /cmd and /stop" ([ux]): by design (graph_editor.ts:2111-2112): the port's name as a selected value, which typing replaces (0053, 0060); the chapter says to answer `/cmd_vel` and `/estop`, and the tester's one typed line did.
- "Dropping cmd_in outside the boxes opened a which-box picker" ([ux]): a block must be in a box; the picker says "Dropped outside the boxes: the box for it" (0050). Clear on screen.
- "graphs/drive.graph.layout.json appeared after the first drop" ([ux]): it was there from B1/B2; the project page (concepts/project.md) lists `graphs/*.graph.layout.json`, "where the canvas places each graph's nodes".
- "scaffold added find_package/depend for std_msgs and geometry_msgs" ([docs]): fw scaffold prints each line it adds (0019), and the answer has them (compare finds no difference in CMakeLists.txt or package.xml).
- "After Stop and Run · real again, pid's torque record switch showed unticked" ([ux]): at 0258 the box was still `inactive`, before its first statistics; while a box runs the switches show what it reports (shared/live_stats.ts:543, tapOf). Seen on screen later in the same run: `out torque 500 /s`, record ticked, and the recording has `pid.torque`.
- "The pid error and safe stops lines are clear" ([ux]): a positive note; it matches the chapter.
- "The Check section needs the mcap plot and the sim run" ([docs]): B3.5 says how (open `drive-*.mcap` in fw viewer, plot `estimator.speeds` with `kinematics.setpoint`; Run · sim with the test world from B1); the tester skipped those steps (not done in this run).
- `params/estimator_params.hpp`, `params/pid_params.hpp` differ from the answer: same fields, types and defaults (cutoff 25.0; kp 0.25, ki 2.5, kd 0.0, friction 0.05, setpoint_timeout 0.3); only comments and RANGE differ.

## Figures added to the tutorial

- fw/docs/img/b3-new-group.png (shot 0106): linked in B3.4 step 4 of both chapters. The node New group makes, red with one error until step 5: the tester was misled by "magenta", and the reader has to match this screen.
- fw/docs/img/b3-startup-taps.png (shot 0146): linked in B3.4 step 6. The group's own tab with a block's details and **Startup taps (saved in graph file)**: where the switches are, which took the tester about 35 actions to find.
- fw/docs/img/b3-group-details.png (shot 0243): linked in B3.5, the `wheel_loop` details bullet. The panel the text describes (cycles, periods missed, late start, cycle time, longest gap).
- fw/docs/img/b3-estop.png (shot 0251): linked after B3.5's emergency stop paragraph. pid's details after `/estop`: the error, latched, `safe stops: emergency 1`, `not handled`.

Not added:
- The New group prompts (0099, 0104): the fixed text lists them; a picture of one prompt shows little.
- The ROS topic prompt (0053) and the box picker (0050): the screen says what to do.
- Build / the palette with the new blocks (0037): nothing to match.
- The lockstep mode select (0187): the canvas is zoomed out, unreadable; the text is enough.
- The connected graph before New group (0092): useful but a fifth; b3-new-group shows the same blocks.
- The run's terminal warnings (0258): lab-only (F6).

Checked: every relative .md and .png link under fw/docs resolves; fw/tests/check_tutorial.py passes for B3's listings (unchanged). Its one failure is older and not from this change: `diffbot_fw: main (c5b92c4) differs from b6's commit in files not under beyond: .devcontainer/Dockerfile, .devcontainer/devcontainer.json, .github/dependabot.yml, .github/workflows/*.yml`.

## Unlinked pictures in fw/docs/img

All 34 `ui-*.png` are linked by no file in the repo. They come from the retired ekf_nav example (nav.graph.yaml, the mission/patrol/dock trees, WheelBus/SpeedPid/WheelMotors) and an older UI, so none fits a current chapter as it is.
- ui-canvas-flow.png, ui-canvas-full.png, ui-canvas-stage4.png, ui-canvas-stage6.png, ui-canvas-stage7.png, ui-canvas-stage8.png: the ekf_nav graph by stage. Remove.
- ui-canvas-stage11.png, ui-canvas-stage11-group.png: the old drive_loop group. Remove (B3 has b3-new-group.png and b3-startup-taps.png).
- ui-run-details.png, ui-run-group.png, ui-run-estop.png: a block's, a group's and an emergency-stopped actuator's details. Remove (superseded by b3-group-details.png and b3-estop.png).
- ui-params-panel.png: unsaved params with Commit/Discard (config/ekf.yaml). Fits B3.5 "Tuning the gains"; re-shoot with config/wheel_pid.yaml.
- ui-wizard-effector.png, ui-wizard-watchdog.png: New block…'s ports menu with the emergency input, and the watchdog prompt. Fit B3.2 (WheelPid in the UI); re-shoot (names and menu text have changed: the chapter says "Add an output to a device").
- ui-wizard-ports.png, ui-wizard-role.png, ui-wizard-type.png, ui-wizard-ekf-ports.png: New block…'s ports, role and type prompts. Fit B2.3 (the device Motors through New block…); re-shoot.
- ui-new-project.png, ui-first-run.png: a new project with "Reopen in Container", and a first Run. Fit B1.1/B1.5 (or A0.3); re-shoot with diffbot_fw.
- ui-tree-control.png, ui-tree-data.png, ui-tree-dock-control.png, ui-tree-dock-data.png, ui-tree-mission-control.png, ui-tree-mission-data.png, ui-tree-patrol-control.png, ui-tree-patrol-data.png: the behavior tree editor's control and data views of ekf_nav's trees. Fit A3.2 (the tracking tree) only if re-shot; else remove.
- ui-tree-live.png, ui-tree-replay.png: a tree live and in replay. Fit A3.8 / A5.5 if re-shot; else remove.
- ui-viewer-live.png, ui-viewer-plot.png, ui-viewer-replay.png: fw viewer live, plot, replay. Fit A1 "Live view", A5.5, and B3.5's mcap plot if re-shot; else remove.
- ui-crash-list.png: the list of crashed processes. No chapter; concepts/health.md at most. Remove.
