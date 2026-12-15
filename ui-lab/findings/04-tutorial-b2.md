# UI exploration: Tutorial chapter B2 in this project
Date: 2026-12-15. fw commit: 76b819e. Mission: ui-lab/missions/04-tutorial-b2.md.
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-15T05-32-49-117Z.jsonl (the whole trace, lines 1-78: the lab was started anew with `lab.sh up --start diffbot_fw@b1`; the trace of missions 01-03, trace-2026-12-14T20-16-45-942Z.jsonl, ends at its line 104)

## Findings

The chapter was followed to its end state without a question: `DriveHardware` and `BenchParams` scaffolded (lines 5-6), `config/bench.yaml` and `bench_motors.hpp` written (7-8), `Motors` scaffolded and replaced by the chapter's file, the example blocks removed (9-14), the types of B2.1 written afterwards (11-13: the tester's own order, see F5), built in a terminal (22), `motors` dropped and renamed (27-28), `config://bench.yaml` and the robot's **hardware** connected (29-33), the `encoders` tap published (34-36), `period: 2ms` added in the text view (37-44), the two Sim bindings drawn (50-53), `fw check` ok for both targets with the `motors.torque` warning (55), Run · real and Run · sim each giving `[0.0, 0.0]` (61-77). No console or extension-host errors.

`lab.sh compare diffbot_fw@b2` named four files; none is a step the chapter misses or an out-of-date answer (judged under Not a problem and F8).

### F1. B2.3's "Press **Build**" does not say where Build is; the command palette has none
- Kind: docs
- Where the tester was: B2.3, the last paragraph; lines 15-17
- Seen / expected: with no graph open, the tester looked for `fw: Build` in the command palette and found only VS Code's `Tasks: …Build Task`; Build is only a button on the canvas toolbar (B1.4 says so, B2.3 does not, and B2.3 is done with no graph open). The tester built with `colcon build` instead.
- Screens: ![16: the palette searched for "fw: Build": only Tasks: Configure Default Build Task / Run Build Task](04-tutorial-b2/0016-type.jpg)
- Cause: fw/editor/webview/graph/canvas.tsx:507 is the only Build (the canvas toolbar); fw/editor/package.json contributes no build command. The chapter assumed the canvas was open.
- Done: fw/docs/en/example/b2-motors.md and fw/docs/example/b2-motors.md (B2.3, last paragraph): "Press **Build** on the canvas toolbar (open any graph, such as `graphs/drive.graph.yaml`; the command palette has no Build), or run `colcon build` in a terminal." Later (fix/bug-hunt): `fw: Build` builds the graph in front; B2.3 names it.
- To test it again: rerun mission 04; at B2.3 the tester opens a graph and presses the toolbar's Build, no palette search.

### F2. B2.5's echo output is shown as a YAML list; Humble's `--field` prints `array('d', [0.0, 0.0])`
- Kind: docs
- Where the tester was: B2.5, the first echo; lines 61-64 (and 77 under Sim)
- Seen / expected: the chapter shows `- 0.0` / `- 0.0`; the terminal printed `array('d', [0.0, 0.0])` and `---`. Same values, but a reader comparing finds a different form.
- Screens: ![64: the terminal with array('d', [0.0, 0.0]); the motors details with writes 0 · reads 16999](04-tutorial-b2/0064-wait.jpg)
- Cause: `ros2 topic echo --field` on Humble prints the field's Python value (a float64[] is an `array('d', ...)`); the listing was written as the YAML form a whole-message echo gives.
- Done: the output block in B2.5 (both languages) is now `array('d', [0.0, 0.0])` / `---`. (A1, B1, B3-B5 echo `--field` of a message, not an array, so their listings are not affected.)
- To test it again: rerun mission 04; no finding on the echo's form.

### F3. B2.5's "reads per second (about 500)": the panel counts the reads, and under Sim the rate follows the world (250 /s at 0.50×)
- Kind: docs
- Where the tester was: B2.5, after each Run; lines 63-65 (real), 73-75 (sim)
- Seen / expected: the chapter says the details panel shows "the reads per second (about 500) and the writes (0)" under both targets. The panel's line is `writes 0 · reads 16999`, a running count; the rate is on the `encoders` row below (500 /s under real). Under Sim the tester saw 250 /s, with the robot node's world line `world mock · realtime · 250/s · 0.52×`: the bridge reads at the world's pace, and this mock world runs at half real time (B1.3 says a rate below 1.00× is fine, B2.5 did not carry that over).
- Screens: ![64: Real: writes 0 · reads 16999 (a count)](04-tutorial-b2/0064-wait.jpg) ![73: Sim: the robot node's world mock · realtime · 250/s · 0.52×](04-tutorial-b2/0073-screenshot.jpg)
- Cause: fw/editor/webview/graph/details.tsx:302 writes `writes {d.writes} · reads {d.reads}`, totals; the per-output rate comes from formatRate on the port rows. Under sim the device is the world bridge, fed at the world's `/clock`.
- Done: B2.5 (both languages): the panel counts the writes (0) and the reads, its `encoders` row shows the rate: about 500 /s under real; under sim 500 /s times the `/clock` rate the robot node shows (about 250 /s at `0.50×`).
- To test it again: rerun mission 04; the tester reads 500 /s (real) and the world's factor × 500 (sim) without a finding.

### F4. B2.5 assumes the B1.3 world is still up; nothing says what to do when it is not
- Kind: docs
- Where the tester was: B2.5, before Run · sim; lines 50-51, 67-70
- Seen / expected: in this lab the project started from B1's answer, so no world was running; the robot node under Sim said `no world running (ROS_DOMAIN_ID 77, RMW the default)`. The tester went back to B1.3 by himself. A reader who stopped the world between chapters is in the same place; the chapter says only "With the test world still up".
- Screens: ![51: Sim: the robot node's no world running (ROS_DOMAIN_ID 77 ...)](04-tutorial-b2/0051-drag.jpg)
- Cause: chapter text only (fw/editor/webview/graph/world.tsx:146 writes the node's `no world running`).
- Done: B2.5 (both languages): "if you stopped it, the robot node under **Sim** says `no world running`: start it again as there".
- To test it again: rerun mission 04 from `--start diffbot_fw@b1`; the tester starts the world from the chapter's pointer, no finding.

### F5. `fw scaffold` with flags writes `TODO_` types silently when the types do not exist yet
- Kind: ux
- Where the tester was: B2.3, `fw scaffold Motors --kind device ...`; lines 9-10 (the tester had not done B2.1 yet: his ordering, but the tool's silence is the problem)
- Seen / expected: the command printed only `wrote .../Motors.cpp` and `it has no PERIOD ...`; the file had `TODO_diffbot_fw_WheelAngles` and `TODO_diffbot_fw_WheelTorques` in its registration, found only by reading it. The same request through the editor's **New block…** (a spec) warns, per port: `fw cannot name diffbot_fw/WheelAngles (fw types does not list it): it is written as TODO_, which does not build`. Expected: the CLI prints the same warnings.
- Screens: ![9: the scaffold's output: wrote, no PERIOD, no word on the types](04-tutorial-b2/0009-type.jpg) ![10: Motors.cpp's FW_REGISTER_DEVICE with TODO_diffbot_fw_WheelAngles / WheelTorques](04-tutorial-b2/0010-type.jpg)
- Cause: fw/tools/fw/scaffold.cpp:1379 computes `out.warnings` (type_warnings :976, todo_warnings :1000) only `if (r.from_spec)`; the flag path leaves them empty, so the loop at :1403 that prints `fw scaffold: <path>: warning: ...` prints nothing. Fix: compute the warnings for both paths (scaffold_block's callers are the CLI and `fw scaffold --spec`; run impact on scaffold_block first).
- Done (after the run): fw/tools/fw/scaffold.cpp and scaffold_struct.cpp compute the type and TODO_ warnings for flags as for a spec, and print them as `fw scaffold: warning: <message>` (print_warnings; a spec's keep their JSON pointer). The tester's command now prints `warning: fw cannot name diffbot_fw/WheelAngles ...` for each of the four types. tests/check_fw_scaffold.py checks the warnings (an unknown type, a port with no type, roles and access to decide, no period; none when every type is known). Docs: B2.3 (both languages) says the types come first and that fw scaffold warns; reference/tools.md (both) says fw scaffold prints the warnings; the skill template says the flags warn the same way.
- To test it again: in a fresh project, `fw scaffold X --kind device --output o=nope/Missing` must print a warning naming `nope/Missing`; a test in fw's CLI tests comparing stderr of the flag path with `fw scaffold --spec -` for the same block.

### F6. A block dropped near the robot node lands over it; under Sim the robot's resource ports are hidden under the block
- Kind: ux
- Where the tester was: B2.4 step 1 and the Sim bindings; lines 27, 50-51
- Seen / expected: the tester dropped `Motors` inside the box `drive`, near its right edge (line 27); the block's top-left went to the pointer, its body over the robot node's left edge, and the box grew to wrap it. Under Real that hides nothing (the **hardware** port is on the node's right). Under Sim the robot node lists its resources with their ports on its left edge, and `encoders`/`motors` were under `motors` until the tester dragged the block left (line 51). Expected: a dropped block is placed clear of other nodes (or the robot node moves off a box).
- Screens: ![27: the drop: motors_1 over the robot node's left edge](04-tutorial-b2/0027-drag.jpg) ![50: Sim: motors covering the robot node's resource ports](04-tutorial-b2/0050-click.jpg)
- Cause: fw/editor/webview/graph/canvas.tsx:221-222 (onDrop) sends the pointer's flow position as the block's top-left, with no overlap check; the same cause as 03-tutorial-b1 F4 (open), seen here with the robot node.
- Done (fixed later, on fix/bug-hunt): as 02-extend-example F2 (webview/free_spot.ts): dropped over the robot node, the block goes beside it.
- To test it again: lines 27 and 50 of this trace; an e2e test that drops a block at a box's edge beside the robot node and asserts the two nodes' rectangles do not intersect.

### F7. The tester's project tools read another project (`demo`), not `diffbot_fw`
- Kind: lab
- Where the tester was: throughout; the tester's list_files/read_file of `project/`
- Seen / expected: `project/` showed package `demo` and no `devices/`: a previous mission's project. The tester checked files in the terminal instead.
- Screens: none (the tool's answers are not on screen).
- Cause: ui-lab/mcp/server.mjs:24 takes the project from `LAB_PROJECT` when the MCP server starts (default `demo`); `lab.sh up --start diffbot_fw@b1` sets the project name only inside lab.sh, so the server keeps `~/fw-ui-lab/work/demo`.
- Done (after the run): `lab.sh up` writes the project to `~/fw-ui-lab/state/project`; ui-lab/mcp/server.mjs reads it at each `list_files`/`read_file` (`LAB_PROJECT`, then `demo`, before any), so a lab started again with another project is followed without restarting the server. Checked: the server's root for this lab is `work/diffbot_fw`; it takes effect in the next Claude Code session (the running server is the old one).
- To test it again: `lab.sh up --start diffbot_fw@b1`, then the tester's `list_files project` must show `robots/diffbot` and package `diffbot_fw`.

### F8. `lab.sh compare` reports two differences that are not differences: the edges' spacing and the order of package.xml's lines
- Kind: lab
- Where the tester was: after the mission, `lab.sh compare diffbot_fw@b2`
- Seen / expected: `graphs/drive.graph.yaml (as data)` differs only by the answer's aligned edge strings (`config://bench.yaml      -> motors.params`) against the editor's single spaces; fw trims both sides of `->` (fw/src/graph_file.cpp:1500), so they are the same graph. (The editor's `edges:` after `taps:` and `truth:` with one space do not count as data.) `package.xml` differs only in the order of `<depend>sensor_msgs</depend>` and `<buildtool_depend>`, which ament does not care about; the tester added the line himself with sed, as B2.1 says.
- Screens: none.
- Cause: ui-lab/answer.py:58 (`data`) compares edge strings verbatim, and package.xml is compared as bytes.
- Done (after the run): ui-lab/answer.py `data()` writes an edge's string with one space each side of `->` (as fw trims it), and reads `*.xml` as elements (tag, attributes, text) in any order. `lab.sh compare diffbot_fw@b2` now prints only the two params files; a copy with an extra `<depend>` and an edge to another port still differs in both files.
- To test it again: `ui-lab/lab.sh compare diffbot_fw@b2` on this project prints only the two params files.

Not a problem:
- `params/bench_params.hpp` and `params/drive_hardware.hpp` differ from the answer (compare): fields, types, units and defaults are the same (inertia 0.01, damping 0.02, friction 0.05, encoder_cpr 4096; wheel_radius/track m, max_speed rad/s, max_torque N*m); the differences are comments, `DESC` and `RANGE`, which the chapter says the example adds.
- "The drop names the block `motors_1` and opens a rename field; the chapter does not mention the rename" ([ux]): B2.4 step 1 says "Drag `Motors` into the box `drive` and name it `motors`": the field the drop opens is where it is named (line 28, one typed word).
- "Closing the text split and switching Real/Sim moved the toolbar; the first click on Sim landed on empty canvas" ([ux]): the toolbar did not move. Line 47 is an editor-area screenshot, whose picture has its own origin and scale; the clicks at lines 48-49 used positions read from it on the whole screen and landed on the box's top edge and on empty canvas (0048, 0049), while the toolbar stood where it was in 0046. Line 50, aimed in screen coordinates, hit Sim.
- "The terminal tab flips between bash and python3; the first command after an Escape went to a python3 shell" ([ux]): the tab names the terminal's foreground process: at line 19 `colcon build` (a Python program) was running with its output held by `| tail`, so the terminal showed `python3` and nothing else (0019); the tester's Ctrl+C at line 20 stopped that build, and line 22 ran it again. The command did not go to a Python shell. VS Code's behaviour, not fw's.
- B2.1 done after B2.3: the tester's own order (he said so); its only effect is F5.
