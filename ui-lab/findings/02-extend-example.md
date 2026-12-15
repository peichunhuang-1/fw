# UI exploration: Add a second counter to the example
Date: 2026-12-15. fw commit: affcd94. Mission: ui-lab/missions/02-extend-example.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T20-16-45-942Z.jsonl (this mission's part starts at line 15, after mission 01's)
Previous run: affcd94:ui-lab/findings/02-extend-example.md

## Findings

The mission went through, and its done-when was really met: Build, example_count from the palette into main (via the "Dropped outside the boxes" picker), the second wire into print.n refused as fan-in and deleted, a second ExamplePrint (example_print_1) fed by example_count_1, "0 errors 0 warnings" (shot 0038), saved, Run · real, Stop (trace lines 15-44). The saved graph (`graphs/example.graph.yaml`: `pulse.n -> print.n`, `example_count_1.n -> example_print_1.n`) and the run log (`.fw/launch/example.graph.yaml-ed944b2c.log`) agree with the screens: two sequences interleaved, example_count's 1..20 every 100 ms, then "done after 20 value(s)" (example_print_1 at example_count's EOS), and pulse's 1, 2, 3, … every 500 ms, which went on alone up to 31 until Stop; the log ends with "process has finished cleanly", no fw process is left. The tester's "1..20 from both producers" is not exact (pulse went to 31), but the claim that both producers' numbers were printed holds, and the terminal shows it (shot 0041: 5..9, then 1, then 10..14, then 2). The tester's other claim, that the output cannot say which block printed a line, is true and documented (see "Not a problem").

### F1. Before the first build the palette is empty, built-in blocks too, and says nothing about why (still there)
- Kind: ux
- Where the tester was: looking for example_count to add it; trace lines 18-25 (20:26:07-20:26:20)
- Seen / expected: as in the previous run's F1: the palette is blank, "example_count" gives "No matching blocks", fw/Merge and the other built-in blocks are not listed either; only the banner ("fw check did not run: …/install/setup.bash does not exist: build the project first (colcon build) …") hints at it. The tester pressed Build at once; after "demo built in 1 s" the palette listed demo, fw and built-in. Expected: the empty palette says "Build the project to list its blocks" with a Build button, or at least lists the built-in blocks. The docs say it since the previous run (reference/tools.md before the canvas table); the tester did not need them.
- Screens: ![21: "No matching blocks" for example_count before the first build, the banner above](02-extend-example/0021-type.jpg) ![25: after Build, the palette lists demo, fw and built-in blocks](02-extend-example/0025-click.jpg)
- Cause: fw/editor/src/graph_editor.ts:2318-2321 (loadProject): with no environment `fw manifest` is not run and `manifestFailure` stays null ("With no environment the check's banner already says why"), so the palette message (:2062) has no items and no failure; fw/editor/webview/graph/palette.tsx:76-77 shows "No matching blocks" only with a query, and nothing without one.
- Done (fixed later, on fix/bug-hunt): once the project is loaded with no manifest, the palette says `No blocks yet: the palette lists the project's blocks once it is built.` with a **Build** button (graph_editor.ts paletteMessage hint, webview/graph/palette.tsx #palette-hint). Tested: editor suite "a project not built yet says so".
- To test it again: trace lines 18-25 on a fresh `fw new` project. A webview test: palette message with items [] and no failure while the check banner is set: the palette should show a hint and Build, not a blank column.

### F2. A block dropped on another block lands on top of it (still there)
- Kind: ux (minor)
- Where the tester was: adding the second ExamplePrint; trace lines 36-38 (20:26:51-20:26:56)
- Seen / expected: ExamplePrint was dropped at a point on print's right half; example_print_1 was placed with its top-left at the pointer and covers the top-right of print, its name box open over it; the overlap was saved in `graphs/example.graph.layout.json` (print at 300,0, example_print_1 at 396,-52) and stayed during the run. The wire from example_count_1 into example_print_1.n then runs down into print's title, so it looks at a glance as if it went into print (the tester: "I had to move the view to see the connection"). Auto layout would tidy it; the tester did not try it. Expected: a drop onto a block shifts the new block to free space beside it.
- Screens: ![36: example_print_1 dropped over print, its name box open](02-extend-example/0036-drag.jpg) ![38: the new wire seems to end in print's title](02-extend-example/0038-drag.jpg)
- Cause: fw/editor/webview/graph/canvas.tsx:217-222 (onDrop): the new block's position is the flow position of the pointer, with no check against the nodes there. Same as the previous run's F3.
- Done (fixed later, on fix/bug-hunt): a drop is centered on the pointer, and when that covers a node it goes to the nearest place clear of all nodes (webview/free_spot.ts, canvas.tsx onDrop). Tested: unit "a dropped node", editor suite "a drop on a node places the new one clear of it".
- To test it again: trace lines 36-38. A Playwright probe: drop a palette item on the centre of an existing node, assert the new node's box does not intersect it.

### F3. The fan-in error still cites "(§4.3)", a section no user can look up (still there)
- Kind: ux
- Where the tester was: reading the fan-in error; trace lines 30-32 (20:26:37-20:26:39)
- Seen / expected: "input 'print.n' has more than one upstream connection; fan-in is not supported, add another input port or merge with fw/Merge (§4.3)". The tester noted the § and did not know where to find it ("[docs] … the error message points to §4.3"); the installed docs have no § numbering (the sections are of fw's design plan). The rest of the message was enough. Expected: no § reference, or a link to concepts/basics.md (which says one upstream connection per input and names fw/Merge).
- Screens: ![31: the fan-in error, its tooltip cut off at the toolbar's edge](02-extend-example/0031-click.jpg)
- Cause: fw/src/validate.cpp:785-786 (code fan_in); § references of the design plan are in user-facing messages of many files of fw/src. Same as the previous run's F2.
- Done: fixed after the run: fw's messages (fw check, run time, compile time, fw scaffold / fw spec) no longer cite the design plan's sections (§4.3, §4.6, ...); where a citation said something, it is now said in words or by a docs page. The docs quoting these messages follow (concepts/algorithm-function, algorithm-class, sim, tiled-map, both languages). Comments in the files fw writes still cite them
- To test it again: trace lines 30-32. A test over fw check's messages that no user-facing message contains "§" (or that each has a docs link).

Not a problem (the tester's other FINDINGS):
- "[ux] The terminal output cannot show which producer a number came from; the 'done after N value(s)' line does not say which block": true, and the docs say so and how to see it (concepts/project.md under "Build and run": each line is the block's own text, two blocks of one algorithm print alike, interleaved; select a block while it runs for its inputs' rate and count, hover a connection for its rate; reference/tools.md "Statistics and taps"). The tester did not open them. The output still shows both producers here: two sequences at different rates, one ending in "done after 20 value(s)" (shot 0041, log). Labelling lines by block would be a change to the example algorithm, not to fw.
- "[ux] A second wire into an input is drawn first, the error comes after, and the canvas offers no merge": by design (fw check checks the graph after the edit) and documented: reference/tools.md "Connecting" says the second connection is drawn but marked as fan-in, and to use another block or fw/Merge; the message names both fixes. The tester took "another block", which the mission allows; the previous run's tester took fw/Merge. An "insert fw/Merge" action on the error would be a nice-to-have, not a gap.
- "Dropped outside the boxes picker: clear": positive.
- "Deleting the edge (click, Delete) cleared the error": positive.
- "The banner says build first, but the user finds Build themselves": the banner names `colcon build`, not the toolbar's Build; that is mission 01's open finding on the same banner (01-run-example.md), the palette part is F1 here.

## Previous findings

Of affcd94:ui-lab/findings/02-extend-example.md (fw d8b613d). No regression: the mission went through again in 30 trace lines (15-44), this time with a second printer instead of fw/Merge.

- **F1 (palette empty before the first build, no reason given): still there in the canvas, fixed in the docs.** Same screen, same "No matching blocks" (line 21); the tester found Build without the docs. This run's F1. ![21: "No matching blocks" before the build](02-extend-example/0021-type.jpg)
- **F2 (fw check messages cite "§4.3", "§4.6"): still there for §4.3; §4.6 not exercised.** The fan-in message is unchanged (lines 30-32, fw/src/validate.cpp:786) and the tester tripped on the § again. fw/Merge was not used this run, so its §4.6 message (generic type) was not shown. This run's F3.
- **F3 (a block dropped on another lands on top of it; the drag from its chip did not move it): the overlap is still there; the chip drag not exercised.** example_print_1 landed over print (line 36) and stayed there in the saved layout. The tester did not try to move it. This run's F2. ![36: example_print_1 over print](02-extend-example/0036-drag.jpg)
- Its own "Previous findings" carried two open items:
  - **fw viewer's Live bar "0 of 0 streams active" (older F3): not exercised.** The tester did not open fw viewer.
  - **The toolbar floats over the canvas and hides blocks (older F4): still there, not hit.** While running, the wider toolbar (session name, Live, Stop) covers the top-right corner of box main's frame, but no block. ![41: the running toolbar over main's top edge](02-extend-example/0041-click.jpg)
- The "not a problem" items of that run held: the "Dropped outside the boxes" picker (line 26, called clear again), and the docs on telling two producers apart (concepts/project.md), which the tester again did not open. ![26: the picker after a drop outside main](02-extend-example/0026-drag.jpg)
