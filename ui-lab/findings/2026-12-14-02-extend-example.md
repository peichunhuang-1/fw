# UI exploration: Add a second counter to the example
Date: 2026-12-14. fw commit: 45f2f32. Mission: ui-lab/missions/02-extend-example.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-13T14-07-35-163Z.jsonl

## Findings

### F1. Nothing tells a user how to see, from the screen, which block's numbers a printed line is, or what a block received
- Kind: docs (the tester's reading of the output was also wrong, see Seen)
- Where the tester was: done-check "the output shows the numbers of both producers"; trace lines 27-35 (16:34:30-16:35:03)
- Seen / expected: the tester could not tell whether example_count's numbers reached example_print_1, because both printers print `example_print: N -> 2N`, and thought no value appeared twice. The run did print both: in `.fw/launch/example.graph.yaml-ed944b2c.log` every value 1..20 appears twice, two interleaved sequences: example_count_1 (every 100 ms, 1..20, then EOS) into example_print_1, and example_pulse (every 500 ms, endless) into print. `example_print: done after 20 value(s)` is example_print_1's ON_EOS after example_count's 20 values; after it only the slow pulse sequence goes on (to 74 at Stop). The graph saved is right (pulse.n -> print.n, example_count_1.n -> example_print_1.n). The same prefix is not a framework prefix: the text is the printf of the project's own algorithms/example/example_print.cpp:11, and `[fw_container_main-1]` is the box's process (all blocks of box main). What a user needs and no page said: the lines are the block's own text, and the editor shows per block what arrived (select a running block: details panel `in n  rate · count`; hover a connection: its rate).
- Cause: fw/docs/concepts/project.md and en/ ("Build and run") described only the single-printer output; fw/docs/reference/tools.md and en/ ("Statistics and taps") did not mention the hover rate and put the details panel "bottom right", while the row above (and the canvas) has it top right. Live numbers: fw/editor/webview/graph/details.tsx:121-160 (BlockNumbers), fw/editor/webview/graph/canvas.tsx:362-370 (edge hint on hover, shared/live_stats.ts:302 edgeText).
- Done: fw/docs/concepts/project.md and fw/docs/en/concepts/project.md (a paragraph after "Build and run": whose text the lines are, the box process prefix, two blocks of one algorithm print alike, select a running block / hover a connection to see what it receives, int values are not shown in fw viewer); fw/docs/reference/tools.md and fw/docs/en/reference/tools.md ("Statistics and taps": while it runs, rate and count, top right, hover a connection).
- To test it again: rerun mission 02; during the run the tester should select example_print_1 and read `in n ... · 20`, and print's count growing. An e2e probe: run the extended example, select example_print_1, assert `[data-stat="in.n"]` shows a count of 20 after EOS.

### F2. The editor docs say nothing of the one-connection-per-input rule, and say "a new box's name" for a drop outside the boxes
- Kind: docs
- Where the tester was: wiring example_count_1.n -> print.n and dropping the first block; trace lines 13-21 (16:33:48-16:34:11)
- Seen / expected: the second edge into print.n was drawn, then marked "input 'print.n' has more than one upstream connection; fan-in is not supported, add another input port or merge with fw/Merge (§4.3)". The rule is in Basics ("an input port can have only one upstream connection"), but the editor's quick reference says only that type mismatches are refused, so a user of the canvas expects a drawn edge to be fine. The tester deleted the edge and added a second ExamplePrint, which is the right fix for this mission. The tester's wish that the canvas offer a second printer is not a problem: the error names both ways. Separately, a drop outside the boxes asks to choose one of the boxes or New box… (graph_editor.ts:197 pickBox), while the docs said it asks for a new box's name.
- Cause: fan-in is checked at load time, not refused while dragging (fw/docs/plans/framework/04-09-editor.md:50 leaves it to fw check, by design); fw/docs/reference/tools.md and en/ rows "Connecting" and "Adding a block".
- Done: fw/docs/reference/tools.md and fw/docs/en/reference/tools.md: "Connecting" says an input takes one connection, a second is drawn but marked as an error, and what to do (another block, or fw/Merge, link to Basics); "Adding a block" says you choose a box or New box….
- To test it again: trace lines 17-19 (wire a second edge into print.n). A user who read tools.md should go straight to a second printer or fw/Merge.

### F3. fw viewer's Live bar says "0 of 0 streams active" with no reason
- Kind: ux
- Where the tester was: looking for another place to see the numbers during the run; trace lines 34-36 (16:34:55-16:35:03)
- Seen / expected: the Live bar showed "0 of 0 streams active"; nothing says why. The example's ports are `int`, which cannot be tapped (docs: recording.md "tap": basic types such as fw/int32 cannot be tapped), so there is nothing to stream; the tester took it as "no data". Expected, when the graph runs but nothing is tappable, a line such as "nothing in this graph can be streamed: its outputs are basic types; select a block in the graph editor for its numbers".
- Cause: fw/viewer/webview/main.tsx:295 (LiveBar summary prints `{watched} of {live.tappables.length} streams active` and an empty table); the list comes from fw/viewer/src/core/live.ts:415 tappables().
- Done: fixed. With a graph running and nothing tappable, the Live bar says so instead of "0 of 0 streams active": only outputs of a message type (or a type with a VIEW) can be streamed, basic types such as int cannot, and their numbers are in the graph editor's details while it runs (viewer/webview/main.tsx LiveBar). Checked in the lab (Build, Run, Live on graphs/example.graph.yaml). The docs paragraph of F1 says the same.
- To test it again: run graphs/example.graph.yaml, open fw viewer's Live: with zero tappables the bar should say why. A viewer unit test on LiveBar with live.boxes non-empty and tappables empty.

Not a problem:
- "out/runs/<run>/ is empty": the session folder is removed at exit when nothing was recorded (out/runs/ has no folder now); already F4 of mission 01 (2026-12-13-01-run-example.md).
- "The Build button clears the banner": a positive note.
- "Dropped outside the boxes" dialog on the first drop: the drop (trace line 13, to 1150,600) was outside main, so the dialog was right; only the docs' description of it was wrong (F2).
- "[docs] did not need the docs": a misreading. The fan-in rule (concepts/basics.md) and how to read the output (now concepts/project.md, reference/tools.md) are where the mission got stuck; the skill file the tester read is for writing code and graphs with Claude Code and points to the docs' README for the rest. No skill gap: the fan-in error comes from fw check with its fix, which is what a Claude Code user sees.

### F4. The toolbar and the details panel float over the canvas and hide blocks; fitting the view does not leave room for them
- Kind: ux
- Where the tester was: second run (session 20261213-163815_example), opening the details of print and example_print_1; trace lines 41-48 (16:38:15-16:38:51)
- Seen / expected: the top-right panel (Real/Sim, Run · real, Build, New box, New group, Auto layout, cores) and, under it, the open details panel are drawn on top of the canvas. In the lab's screen after the run (editor screenshot at 1084x537): the toolbar covers the right edge of print's node (title row included), and the details panel (print, ExamplePrint) covers example_print_1 completely and the edge into it; only example_count_1 is visible below it. To click example_print_1 the user has to fold the details, pan, or click a part of a node that sticks out, which is what the tester did ("had to click the node body"). Expected: the view after a fit (and after Auto layout) keeps nodes clear of the toolbar, and an open details panel does not sit over the block it describes, or the canvas pans so the selected node stays visible.
- Cause: fw/editor/webview/graph/canvas.tsx:41 `FIT = { maxZoom: 1 }` (no padding for the overlays) used by fitView at :141, :494 and GlassControls :498; the toolbar and the details stack are one react-flow `<Panel position="top-right">` over the canvas (canvas.tsx:499-565, details-stack :549), with no offset of the viewport for its size.
- Done: open
- To test it again: open graphs/example.graph.yaml after mission 02's change (four blocks in main), Run · real, select print and open the details: example_print_1 is not visible. A Playwright probe: after fit and opening the details, check that each node's box does not intersect the `.side` panel's box (or that elementFromPoint at the node's centre is the node).

Second report of the tester (after the rerun, in which example_print_1's details showed in n 20, on_n 20, on_eos 1 and print's in n grew 2.0 /s · 27 -> 39):
- "The terminal can't tell the two printers apart": F1 (the text is the printer's own; the docs now say so and point to the details panel).
- "The details bar sits over the Run toolbar and covers print's title": F4. Checked against the screen. The details bar is under the toolbar, not over it. What really covers things is the toolbar and the details panel over the nodes.
- "Fan-in refusal after the edge is drawn, no one-click fix": F2 (and its "not a problem" part: the error names both fixes).
- "Live says 0 of 0 streams active, nothing explains int": F3.
- "[docs] did not open the docs": not a problem. As noted under F1/F2, the docs pages now hold what this mission needed.
