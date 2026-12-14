# UI exploration: Add a second counter to the example
Date: 2026-12-15. fw commit: d8b613d. Mission: ui-lab/missions/02-extend-example.md. Tester: fw-tester (haiku).
Trace: /home/peichun/fw-ui-lab/out/trace-2026-12-14T18-23-57-777Z.jsonl (this mission's part starts after mission 01's)
Previous run: ui-lab/findings/2026-12-14-02-extend-example.md

## Findings

The mission went through: Build, example_count from the palette into main, the second wire into print.n refused as fan-in, then fw/Merge between the two producers and print, "No Problems", saved, Run · real, Stop (trace lines 14-58). The saved graph and the run log (`.fw/launch/example.graph.yaml-ed944b2c.log`) are right: values 1..20 appear twice, interleaved (example_count_1 every 100 ms, then EOS; pulse every 500 ms), then only pulse's sequence goes on to 45 at Stop. So the done-check "the output shows the numbers of both producers" is met.

### F1. Before the first build the palette is empty, built-in blocks too, and says nothing about why
- Kind: ux (and docs, fixed)
- Where the tester was: looking for example_count to add it; trace lines 19-24 (18:27:40-18:27:50)
- Seen / expected: the palette under New block… is blank; typing example_count gives "No matching blocks". Not even the built-in blocks (fw/Merge, fw/Add, …) are listed, though they need no build of the project. Only the banner above ("fw check did not run: …/install/setup.bash does not exist: build the project first (colcon build) …") hints at it, and it does not mention the palette or the toolbar's Build. The tester guessed right and pressed Build; after "demo built in 1 s" the palette listed demo (ExamplePrint, example_count, example_pulse), fw and built-in. Expected: an empty palette that says "Build the project to list its blocks" with a Build button (or at least the built-in blocks listed).
- Screens: ![20: "No matching blocks" for example_count before the first build, the banner above](2026-12-15-02-extend-example/0020-type.jpg) ![25: after Build, the palette lists demo, fw and built-in blocks](2026-12-15-02-extend-example/0025-mark.jpg)
- Cause: fw/editor/src/graph_editor.ts:2308-2313 (loadProject): with no environment, `fw manifest` is not run at all and `manifestFailure` stays null ("the check's banner already says why"), so the palette message has no items and no failure; fw/editor/webview/main.tsx:116 shows the manifest banner only when there is a failure, :123 passes only the items; fw/editor/webview/graph/palette.tsx:76 shows "No matching blocks" only with a query, and nothing at all without one. The banner's text (colcon build, not Build) is mission 01's F1 (2026-12-15-01-run-example.md).
- Done: docs: fw/docs/reference/tools.md and fw/docs/en/reference/tools.md (the paragraph before the canvas table): before a build the palette is empty, built-in blocks too; press Build in the canvas toolbar, then it lists the project's and the built-in blocks. Code: open.
- To test it again: trace lines 19-24 on a fresh `fw new` project. A webview test: palette message with items [] and no failure, with the check banner set: the palette should show a hint (and Build), not a blank column.

### F2. fw check's messages cite "§4.3", "§4.6": sections no user can look up
- Kind: ux
- Where the tester was: reading the fan-in error and merge_1's error; trace lines 31-33 and 40-42 (18:28:10, 18:28:36)
- Seen / expected: "… fan-in is not supported, add another input port or merge with fw/Merge (§4.3)" and "block 'merge_1' (fw/Merge): its type T cannot be resolved; connect it to a port of a concrete type (§4.6)". The tester called the § "internal jargon": the sections are of the framework's design plan, which is not in the installed docs (the docs have no § numbering). The rest of the messages is clear and was enough (both fixes worked). Expected: no § reference, or a link to the docs page that explains the rule (concepts/basics.md for fan-in, concepts/builtin-blocks.md for the generic type of fw/Merge).
- Screens: ![31: the fan-in error with (§4.3)](2026-12-15-02-extend-example/0031-click.jpg) ![40: merge_1 just added, "1 error" (its type T unresolved, §4.6)](2026-12-15-02-extend-example/0040-press.jpg)
- Cause: the message texts in fw/src/validate.cpp:785 (fan_in) and :598-599 (generic type); § references of the design plan appear in the messages of 50-odd files of fw/src. Merge's error until both sides are wired is by design (the type comes from the connections), and it went away as soon as they were.
- Done: open
- To test it again: trace lines 30-31 and 39-40. A test over fw check's messages that no user-facing message contains "§" (or that each has a docs link).

### F3. A block dropped on another block lands on top of it; the drag the tester then tried did not move it
- Kind: ux (minor)
- Where the tester was: adding fw/Merge; trace lines 39-42 (18:28:31-18:28:41)
- Seen / expected: fw/Merge was dropped at a point on print's right half; merge_1 was placed with its top-left at the pointer and covers the right part of print (its title "ExamplePrint" cut to "Exampl"), and it stayed so in the saved layout and during the run. The tester then dragged merge_1 up-left (line 41) but the drag started on its "real+sim" chip, which is a button and does not move the node; nothing moved, and the tester left the overlap ("cosmetic"). Auto layout would have tidied it; the tester did not try it. Expected: a drop onto a block shifts the new block to free space beside it (or the overlap is shown); a drag from a node's chip moves the node, or the chip's pointer shows it is a button.
- Screens: ![40: merge_1 placed over print](2026-12-15-02-extend-example/0040-press.jpg) ![41: the drag from merge_1's real+sim chip, nothing moved](2026-12-15-02-extend-example/0041-drag.jpg) ![58: still overlapping during the run](2026-12-15-02-extend-example/0058-click.jpg)
- Cause: fw/editor/webview/graph/canvas.tsx:217-222 (onDrop): the new block's position is the flow position of the pointer, no check against the nodes there; fw/editor/webview/graph/nodes.tsx:158 the targets chip (`real+sim`) is a `nodrag` button, so a drag that starts on it does nothing.
- Done: open
- To test it again: trace lines 39-41. A Playwright probe: drop a palette item on the centre of an existing node, assert the new node's box does not intersect it.

Not a problem (the tester's other FINDINGS):
- "Print outputs have no source name; both producers can only be told apart by timing": the docs already say how (concepts/project.md, after "Build and run", and reference/tools.md "Statistics and taps", fixed for the previous run's F1): the lines are the printer's own text, and while it runs selecting example_count_1 or pulse shows the rate and count of what each sends, hovering a connection shows its rate. Here both go into one printer through fw/Merge, so the printer's lines cannot carry a source; the tester's reading of the timing (1..20 twice, then pulse alone) was correct, as the log shows. The tester did not open the docs for it. See "Previous findings", F1.
- "The banner is clear but nothing links it to Build": mission 01's F1 of this date (2026-12-15-01-run-example.md), same banner, still open; the empty palette part is F1 here.
- "[docs/ux] The docs do not say up front that two producers into one input need fw/Merge": they do now, in reference/tools.md "Connecting" (an input takes one connection; a second is drawn but marked as fan-in; use another block or fw/Merge, link to Basics), added for the previous run's F2. The error itself names fw/Merge, and the tester found its ports in concepts/builtin-blocks.md and wired it right the first time.
- "Dropped outside the boxes: the box for it, with main and New box…: clear": positive; matches the docs now (previous F2).
- "Deleting an edge: click, Delete, the error went away immediately": positive.
- "fw/Merge shown as 1 error until both inputs were wired": by design (its type comes from its connections) and the message says what to do; only its § reference is a problem (F2).

## Previous findings

Of ui-lab/findings/2026-12-14-02-extend-example.md (fw 45f2f32). No regression: everything that worked then worked now, and the mission went through in fewer steps (the tester used fw/Merge, a one-printer solution, instead of a second printer).

- **F1 (nothing tells how to see which block's numbers a line is): fixed in the docs, not used this time.** concepts/project.md and reference/tools.md (both languages) now say the lines are the block's own printf, two blocks of one algorithm print alike, and select a running block / hover a connection for its rate and count. The tester did not open them and did not select a block while it ran; it read the timing instead, correctly (log: 1..20 twice, then only pulse). Unlike last time, the tester did not misread the output. ![56: the terminal, consecutive values past 20 = pulse alone after example_count's EOS](2026-12-15-02-extend-example/0056-screenshot.jpg)
- **F2 (docs say nothing of one connection per input; the drop outside the boxes): fixed.** The picker "Dropped outside the boxes: the box for it" with main and New box… is what tools.md now describes, and the tester called it clear. ![26: the picker after a drop outside main](2026-12-15-02-extend-example/0026-drag.jpg) The fan-in error came as before (by design, it is checked after the wire is drawn); the docs' "Connecting" row now gives both fixes, and the tester went to fw/Merge directly. Its "§4.3" is new F2.
- **F3 (fw viewer's Live bar "0 of 0 streams active"): not reached.** The tester did not open fw viewer this run; the fix (5c8e87c) was checked in the lab when it landed.
- **F4 (the toolbar and details panel float over the canvas and hide blocks): still there, not hit.** The fit is unchanged (fw/editor/webview/graph/canvas.tsx:41 `FIT = { maxZoom: 1 }`). The tester did not open the details panel. The toolbar, wider while running (session name, "Stopping…"), covers the top-right corner of box main's frame but no block here. ![58: the running toolbar over main's top-right corner](2026-12-15-02-extend-example/0058-click.jpg)
