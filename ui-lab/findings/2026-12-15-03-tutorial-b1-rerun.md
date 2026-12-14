# UI exploration: Tutorial chapter B1 in this project (re-run after the Add robot… fix)
Date: 2026-12-15. fw commit: fa8c8c4. Mission: ui-lab/missions/03-tutorial-b1.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T18-23-57-777Z.jsonl (this run's part starts at line 155)
Previous run: ui-lab/findings/2026-12-15-03-tutorial-b1.md

## Findings

## The fix of F1

Fixed as intended. With the world of B1.3 up and the project built (line 183, "demo built in 1 s"), **Add robot…** (line 185) opened with two rows, **A robot.yaml…** highlighted. The tester waited 5 s (line 187): `r1 (diffbot)`, "in the running world: 8 resources", had been added as the third row, at the bottom, and the highlight was still on **A robot.yaml…**. The tester clicked **A robot.yaml…** (line 189): the file dialog opened, so the chosen entry was the one meant. After the path (lines 193-195) the robot node read `diffbot · ../robots/diffbot` and the saved file has `diffbot: { kind: diffbot, path: ../robots/diffbot }`, with no `instance:` and no `sim: mode:`, and the name `diffbot` was never edited in the text.
Not exercised: a click or an Enter *while* the world's row is being added (the tester acted 9 s after the list opened, after it had settled). The click-straddles-the-re-render half of the old F1 is therefore not retested; the unit test named in F1 is still the way to cover it.

![185: the list opens with A robot.yaml… highlighted, two rows](2026-12-15-03-tutorial-b1-rerun/0185-click.jpg) ![187: r1 (diffbot) added at the bottom, highlight unmoved](2026-12-15-03-tutorial-b1-rerun/0187-wait.jpg) ![189: the click on A robot.yaml… opened the file dialog](2026-12-15-03-tutorial-b1-rerun/0189-click.jpg) ![195: the robot node is diffbot · ../robots/diffbot](2026-12-15-03-tutorial-b1-rerun/0195-press.jpg)

The rest of the chapter matched: the tap printed 0.0 0.0 0.0, `fw check ... --target sim` printed `ok (1 box(es), 1 block(s))` and `fw sim world` listed six resources (lines 219-229). ![229: the tap at 0.0, fw check ok, fw sim world with six resources](2026-12-15-03-tutorial-b1-rerun/0229-screenshot.jpg)

### F1. The world's entry and the robot node count 8 resources, `fw sim world` and the chapter say six
- Kind: ux
- Where the tester was: B1.4 step 1 (line 187) against B1.3 and Check (lines 173-175, 227-229)
- Seen / expected: the **Add robot…** row reads `r1 (diffbot)` "in the running world: 8 resources"; the terminal under it, `fw sim world`, lists six (encoders, imu, cam_left, cam_right, motors, truth/base_link), and the chapter's Check says "its six resources". The robot node in Sim has eight rows: each camera has an extra `<cam>/camera_info` row. Both counts are right in their own terms (the editor counts what a binding can name, the CLI what the robot.yaml declares) but nothing says so, so a reader sees a mismatch with the chapter.
- Screens: ![187: "8 resources" in the list, six in fw sim world below it](2026-12-15-03-tutorial-b1-rerun/0187-wait.jpg) ![199: the robot node's eight rows, with cam_left/camera_info and cam_right/camera_info](2026-12-15-03-tutorial-b1-rerun/0199-screenshot.jpg)
- Cause: fw/editor/src/sim_world.ts:12-13 worldResources adds a `<name>/camera_info` resource for each camera or depth sensor; fw/editor/src/graph_editor.ts:1499 labels the entry with `i.resources.length`. fw/tools/fw/sim_world.cpp:86-91 prints the world's sensors, actuators and truth by name, without the camera_info topics (which sim-protocol.md lists per camera).
- Done: fixed after the run: the list's entry counts as `fw sim world` lists (`6 resources`: a camera's `camera_info` is a row of the node, not a resource more, graph_editor.ts chooseRobot); the node keeps its eight rows, each a port a binding may name. B1.4 step 2 (both languages) says the six resources are eight rows.
- To test it again: rerun mission 03, line 187's moment: no finding on the count. An editor unit test on the entry's description for a world with two cameras, against `fw sim world`'s listing.

### F2. A robot.yaml… opens its file dialog in `graphs/`; the robot is in `robots/`, and typing a path appends to the prefilled folder (second run that flags it)
- Kind: ux
- Where the tester was: B1.4 step 1; lines 189-195
- Seen / expected: the dialog's box holds `/lab/work/demo/graphs/` with `..`, `trees`, `drive.graph.yaml` below; the tester typed the full path, which made `/lab/work/demo/graphs//lab/work/demo/robots/...` ("The path does not exist"), then selected all and retyped. The previous run's file put this under "Not a problem" (VS Code's simple file dialog, used in a container window); it is recorded now because two testers in a row lost steps there and the chapter said only "pick `robots/diffbot/robot.yaml`". Expected: the dialog starts where robots are (the project's `robots/` when it exists, else the project folder).
- Screens: ![189: the dialog starts in graphs/](2026-12-15-03-tutorial-b1-rerun/0189-click.jpg) ![191: the typed path appended to graphs/, "The path does not exist"](2026-12-15-03-tutorial-b1-rerun/0191-type.jpg)
- Cause: fw/editor/src/graph_editor.ts:194-196 pickRobot calls showOpenDialog with `defaultUri` = `from`; its caller (:1515) passes the graph file's folder. The append is VS Code's simple dialog.
- Done: fixed after the run: the dialog starts in the project's `robots/` when it exists, else the graph's folder (graph_editor.ts chooseRobot; e2e: "A robot.yaml…: the file dialog starts in the project's robots/"). B1.4 step 1 (both languages) says to pick `diffbot/robot.yaml` there. Not seen in the lab yet.
- To test it again: rerun mission 03 step 1; the tester picks the file in the dialog without retyping. An e2e asserting pickRobot's defaultUri.

### F3. The robot node's "robots root: not set" button is not explained in B1
- Kind: docs
- Where the tester was: B1.4, from the new graph on; lines 182, 185, 195
- Seen / expected: the robot node shows a **robots root: not set** button from the start and after the robot is added; the chapter never mentions it, so the reader cannot tell whether B1 needs it. It does not: the robot is in the project and `path: ../robots/diffbot`.
- Screens: ![185: robots root: not set beside Add robot…](2026-12-15-03-tutorial-b1-rerun/0185-click.jpg)
- Cause: fw/docs/{,en/}example/b1-robot-sim.md B1.4 step 1; the robots root is explained only in concepts/sim.md (The robot and the world, In the editor).
- Done: B1.4 step 1 (both languages): the node's **robots root: not set** is for robots kept in repositories of their own (link to Simulation); B1 does not need it.
- To test it again: rerun mission 03; no finding on the button.

### F4. A resource dropped into an empty box lands with its top-left at the pointer; the box jumps to wrap it, and the new block sits at the canvas's bottom edge
- Kind: ux
- Where the tester was: B1.4 step 3; lines 206-210
- Seen / expected: the drag from `truth/base_link` ended inside the empty `drive` box, on "Empty: drop blocks here" (line 206, pointer in 0206). The new block was placed with its top-left corner at the drop point; the box, whose frame is drawn around its blocks, moved right and down to wrap it, and the block was half under the panel's edge (0208, 0210). It worked on the first try, but the box moving away from where it was dropped looks like a misplaced drop. Expected: the block centred on the drop point, or placed at the empty box's top-left, so the box stays where it was.
- Screens: ![205: the empty drive box before the drag](2026-12-15-03-tutorial-b1-rerun/0205-mark.jpg) ![210: after it: the box moved to wrap truth, which is at the canvas's bottom edge](2026-12-15-03-tutorial-b1-rerun/0210-click.jpg)
- Cause: fw/editor/src/graph_editor.ts:1710 newSimBlock calls placeNew(name, at.x, at.y) with the drop point as the node's position (its top-left); fw/editor/webview/graph/layout.ts:54-86 computes a box's frame from its members' bounds plus MARGIN and TITLE, so an empty box's own placeholder place is dropped once it has a block. Same for blocks from the palette (graph_editor.ts:2088, 2098).
- Done: open
- To test it again: lines 205-210. A webview test: drop on an empty box's centre; the box's frame after the edit must contain the drop point and its top-left must not move by more than a margin.

### F5. `graphs/<name>.graph.layout.json` appears in the Explorer; Project layout does not list it
- Kind: docs
- Where the tester was: B1.4 step 1; line 196 (and its finding "undocumented artifacts")
- Seen / expected: after **Add robot…** the Explorer shows `graphs/drive.graph.layout.json`. Tools and Reference explain it (the canvas's positions, best version-controlled) but Project layout, where a reader looks for what a file in the project is, did not. The other two artifacts the tester named, `.fw/launch/drive.launch.py` and `out/runs/<session>`, are in Project layout already (`.fw/`, `out/runs/`), as the previous file's "Not a problem" says.
- Screens: ![195: drive.graph.layout.json in graphs/](2026-12-15-03-tutorial-b1-rerun/0195-press.jpg)
- Cause: fw/docs/{,en/}concepts/project.md, the layout tree.
- Done: fw/docs/concepts/project.md and fw/docs/en/concepts/project.md list `graphs/*.graph.layout.json`: where the canvas places each graph's nodes, written by the graph editor, does not change a run.
- To test it again: rerun mission 03; no finding on the file.

Not a problem:
- "B1.2's URDF copy must run on the host; no in-container way" ([docs]): previous F5, fixed as intended: the tester read that B1–B5 run without the URDF, went on, and nothing broke. The container not seeing the fw clone is by design; the lab has no host terminal and its fw checkout's submodules are not initialised (F5's lab note), unchanged.
- "No in-editor way to create robot.yaml" ([docs/ux]): the chapter gives the file's content to write; the Explorer's New File (or File > New File) makes it, as for any file of the project. Using a heredoc was the tester's choice.
- "The running world's robot appears in the list only after a delay" ([docs]): the tester says the chapter describes it; it does (B1.4 step 1, the busy bar), and the fix of F1 makes the delay harmless.
- "The fw_sim_mock terminal tab is named python3" ([ux]): VS Code names a terminal after its foreground process, and `fw_sim_mock` is a Python script; hovering the tab shows the command. fw does not create this terminal (the reader types the command). A nicety at most (the script could set the terminal title), not a problem for B1.
- "Build compiled the example blocks although the example graphs were deleted" ([ux]): as in the previous file's "Not a problem": B1.1 says why the blocks stay until B2.
- No console or extension-host errors (the tester's errors check at the end).

## Previous findings

Against ui-lab/findings/2026-12-15-03-tutorial-b1.md (d8b613d, F1 fixed in fa8c8c4):

- **F1 (bug, the list re-sorts under the user)**: fixed, see "The fix of F1" above; the click during the re-render is not retested.
- **F2 (docs, B1.4 step 1 and the world's entry)**: fixed: the tester read that the world's row comes at the bottom, waited for it, saw it, and did not pick it (lines 186-189).
- **F3 (ux, the world's entry does not say what it writes; no rename of the robot)**: not exercised (the world entry was not chosen), open, unchanged.
- **F4 (docs, "Startup taps (saved in graph file)")**: fixed: the tester found the section by its name and ticked publish (lines 210-212). ![212: Startup taps (saved in graph file), publish ticked for pose](2026-12-15-03-tutorial-b1-rerun/0212-click.jpg)
- **F5 (docs, the URDF and whether it matters)**: fixed: the tester skipped the copy knowing B1–B5 do not need it (line 166); flagged again only as "no in-container way" (Not a problem above).
- **F6 (docs, `ROS_DOMAIN_ID` in the sample)**: fixed: "ROS_DOMAIN_ID differs, as the chapter says is fine" (line 176).

Worse than before: nothing.
