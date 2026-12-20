# UI exploration: Tutorial chapter B5 in this project
Date: 2026-12-20. fw commit: 68350c4 (v0.2.1-rc.2 plus this branch's B3, B4 doc fixes). Mission: ui-lab/missions/07-tutorial-b5.md.
Trace: ~/fw-ui-lab/out/trace-2026-12-20T05-30-10-739Z.jsonl, from line 401 (the lab session's earlier runs come before it)

## Findings

### F1. Extract to Subgraph silently drops the taps of the blocks it moves: the tap on `go.cmd` was lost
- Kind: bug
- Where the tester was: B5.2 step 4 then B5.3; line 493 (tap `go.cmd` written), 510-519 (extracted; the tap gone)
- Seen / expected: the graph had `- { output: go.cmd, record: true }` (494). After **Extract to Subgraph…** of `go` the taps list no longer had it, and nothing said so (no message, no warning). The rewrite exists: a tap on a moved block's output that became a port is `controller.cmd`, any other one `controller/go.cmd` (graph-file.md, sub-graphs: taps may name an instance's port or an inner block). Expected: the tap rewritten to one of those, or at least a message naming the taps dropped. This is why the tester's graph lacks the answer's `{ output: controller.cmd, record: true }` (see the comparison below).
- Screens: ![494: before: taps has go.cmd (with F2's error on it)](07-tutorial-b5/0494-press.jpg) ![516: after Extract: the instance controller; the saved file has no tap of it (mark 519)](07-tutorial-b5/0516-press.jpg)
- Cause: fw/editor/src/subgraph_extract.ts:172-173: the graph's side is `remove(text, { nodes: [...names] })`, whose taps pass (fw/editor/src/graph_edits.ts:759-772) drops every tap whose output/trace/key/probe names a removed node; extractSubgraph then only adds the instance and its edges, never the taps. The comment at :172 says "(their edges, taps and groups with them)": the dropping is deliberate, but the user is not told and the taps are not carried over.
- Done: fixed (2026-12-20): the graph's taps of the moved blocks stay the graph's and name the instance: an output that became a port by that port (controller.cmd), any other by the block inside (controller/go.debug); trace, key and probe the same. The sub-graph file gets no taps (what a graph records is its own). graph_edits.ts retargetTaps; unit test: extractSubgraph keeps the graph's taps.
- To test it again: lines 493-519. Unit test for extractSubgraph: a graph with `taps: [{ output: go.cmd, record: true }]` and an edge `go.cmd -> k.cmd`; after extracting `go` as `controller`, expect `{ output: controller.cmd, record: true }` (or `controller/go.cmd`) in the result, not nothing.

### F2. B5.2 step 4 "In **Taps**, tick record for `go.cmd`": no such control, and the tap written by hand needs `tap_record: true`, which the chapter never mentions
- Kind: docs
- Where the tester was: B5.2 step 4; lines 492-499
- Seen / expected: the tester wrote the tap as text (493) and got `tap: output 'go.cmd': recording needs tap_record: true, and box 'control' does not set it` (494). The block's **Startup taps (saved in graph file)** switch writes `tap_record: true` on the box itself (its tooltip says so), so the UI route has no such error; the chapter named a panel that does not exist (as 05 F3, 06 F4) and its B5.3 listing of `control` lacked `tap_record: true` and the tap (the answer has both).
- Screens: ![494: the tap written by hand, error "recording needs tap_record: true"](07-tutorial-b5/0494-press.jpg)
- Cause: fw/editor/webview/graph/details.tsx:50-53 (the switch's title: "sets tap_record: true on box ..."), :70-92 (BlockFileTaps); fw/editor/src/graph_edits.ts setTap (:575-584, adds `tap_record: true`).
- Done: fw/docs/en/example/b5-controller-slot.md and fw/docs/example/b5-controller-slot.md: B5.2 step 4 is only `workers: 1`; B5.3 says to click `controller` and, under **Startup taps (saved in graph file)**, tick **record** for `cmd`, "This writes the tap `controller.cmd` and `tap_record: true` on the box `control`, which recording needs"; the B5.3 graph listing gains `tap_record: true` and the `taps:` entry.
- To test it again: lines 492-499; a reader following B5.3 ticks it in the UI and gets no error.

### F3. B5.1: the scaffold writes `on_pose` in an `ON(...)`, the chapter's listing is an `operator()`; the chapter says neither to replace it nor that `config/go_to_goal.yaml` is the reader's to write
- Kind: docs
- Where the tester was: B5.1; lines 404-408
- Seen / expected: re-run in the lab container: the skeleton is `void on_pose(const fw::PoseStamped& pose, const fw::PoseStamped& goal, ..., fw::Optional<fw::Twist>& cmd)` with `ON(("pose", ..., trigger), &GoToGoal::on_pose, USES("goal", "params"), EMITS("cmd"))`; the listing is the single-handler form (`operator()`, `pose` in `INPUTS`). Both are valid; the reader has to guess that the listing replaces the skeleton. No command writes config files (as 06 F5).
- Screens: none (terminal text).
- Cause: fw/tools/fw/scaffold.cpp:937-938: `--class` sets only `as_class`; `call_operator` (:798) needs `form == "class"`, which only a spec sets (fw/tools/fw/spec.cpp:558-560), so from flags a class with one trigger always gets a handler per trigger, while the same block from a spec gets `operator()`. (Whether flags and spec should agree is open; not recorded as a bug.)
- Done: both chapters, B5.1, after the scaffold commands: "Write `config/go_to_goal.yaml` yourself ... The skeleton gives the trigger input `pose` a handler of its own, `on_pose` in an `ON(...)`. With one trigger input, the class can instead be called as a whole, `operator()` ... replace the skeleton with the listing below", linking algorithm-class.md#a-single-handler / #單一處理函式. Listings unchanged.
- To test it again: in diffbot_fw@b4, run B5.1's two scaffold commands; the text matches the skeleton.

### F4. On a graph without a layout file, the folded group `wheel_loop` is drawn on top of `kinematics`: the wire to `kinematics.cmd` lands on `pid.setpoint`
- Kind: bug
- Where the tester was: B5.2 step 3; lines 444-449
- Seen / expected: `diffbot.graph.yaml` is a fresh copy, so no `.layout.json` and every node is placed by the editor. `kinematics` is at (300,454) and `wheel_loop`'s members (motors 300,594; estimator 600,454; pid 900,454) fold into one node at their corner (300,454): exactly over `kinematics`, which is not visible at all (427, 443). The drag to `kinematics.cmd` was released on `pid.setpoint` (trace 446: "covered: span.port ... pid.setpoint"). Expected: no node drawn over another; `kinematics` visible and reachable. (The press of the same drag landed on `go`'s port label rather than its handle and moved `go` (a lab artefact of dragging by an element's centre); Ctrl+Z did not move it back: positions live in the .layout.json, outside the text's undo, as the editor's header comment says.)
- Screens: ![443: the drive box: kinematics nowhere, wheel_loop where it should be](07-tutorial-b5/0443-drag.jpg) ![446: the release on pid.setpoint; go moved into the drive box](07-tutorial-b5/0446-drag.jpg)
- Cause: fw/editor/webview/group_view.ts:57 (foldGroups: the group node at `min(x), min(y)` of its members) together with fw/editor/src/graph_model.ts:422-441 (place: default columns per block, not knowing that the group will be folded); the corner of the members' box can be a non-member's place. **Auto layout** may tidy it (not tried).
- Done: fixed (2026-12-20): the folded node goes where one of its blocks is when the corner would cover another node (group_view.ts foldedAt); unit test in the group fold test.
- To test it again: copy drive.graph.yaml of diffbot_fw@b4 without its layout, open it: `kinematics` must be visible. e2e: for each folded group node, assert no non-member node's rectangle intersects it.

### F5. The new instance `controller` is placed over `io`'s `tf`
- Kind: ux
- Where the tester was: B5.3; line 516
- Seen / expected: after Extract, `controller` sits on `tf` of the box `io` (516; the same in the live screen at the end). Expected: a free place.
- Screens: ![516: controller drawn over io's tf](07-tutorial-b5/0516-press.jpg)
- Cause: fw/editor/src/graph_model.ts:422-441: an unplaced node of a band that has placed nodes goes to its column at that band's top (`goal`'s y), looking only at its own band's nodes; `io`'s `tf` is at the same column and nearly the same y.
- Done: fixed (2026-12-20): a new node also goes below the nodes of other bands in its column (graph_model.ts place, clearOf); unit test: a new node goes clear of the nodes of other bands.
- To test it again: line 516; the same e2e check as F4 (no two nodes intersect after a structural edit).

### F6. B5.2 step 2 gives `goal_in`'s prompts in the wrong order (as 06 F3)
- Kind: docs
- Where the tester was: B5.2 step 2; lines 435-440
- Seen / expected: dropping `goal_in` asks the topic first (`/goal` in the field), then the name. The canvas writes `{ goal: /goal_pose }` without `stamp`; the chapter already says to write the stamp form in the text, and the editor has no control for it, so that part is fine.
- Screens: none (06 F3 shows the same prompts).
- Cause: fw/editor/src/graph_editor.ts askRosBinding (as 06 F3).
- Done: both chapters, B5.2 step 2: "it asks the topic first (replace the `/goal` in the field with `/goal_pose`), and then you name the block `goal`"; also where a new box appears (below the others; Fit View shows it) and step 3 says how to connect the config URI (Connect a URI..., as 06 F2).
- To test it again: lines 435-440.

### F7. B5.1 "Press **Build**" (as 06 F6)
- Kind: docs
- Where the tester was: B5.1; lines 409-418
- Seen / expected: palette `fw: Build` with no graph open: "open a graph ... first" (411); the canvas's Build worked (417).
- Screens: none (06 F6 shows it).
- Cause: fw/editor/src/extension.ts:109-112.
- Done: both chapters, B5.1: "Open a graph (`graphs/drive.graph.yaml`) and press **Build** on the canvas toolbar (`fw: Build` in the command palette needs the graph in front too); `GoToGoal` then appears in the palette."
- To test it again: lines 409-418.

### F8. B5.4 "With the test world up, **Run · sim**": no link to how, and the toolbar's Sim switch not named (as 06 F8)
- Kind: docs
- Where the tester was: B5.4; lines 530-545
- Seen / expected: without a world all three boxes exit with `no simulated world within 10 s` (536-538; the canvas banner says only "fw launch ended with exit code 1: see its terminal", and the terminal gives the reason). The tester found fw_sim_mock in B1.3 (540) and the run then worked (544).
- Screens: ![544: the terminal of the failed run: each box "no simulated world within 10 s"](07-tutorial-b5/0544-click.jpg)
- Cause: none in the product.
- Done: both chapters, B5.4: "Choose **Sim** on the canvas toolbar and, with the test world up ([B1.3](...); without it, every box stops with `no simulated world within 10 s`), press **Run · sim**."
- To test it again: lines 530-545.

### F9. B5.4 says `controller__go` turns degraded; the canvas shows it on `controller`, and the instance's `config` pin is not mentioned
- Kind: docs
- Where the tester was: B5.4 and B5.3's last paragraph; lines 556-563, 517
- Seen / expected: the folded instance node carries the inner block's health: its dot says `degraded: goal in frame 'map', pose in 'odom': standing still` (look at 563); `controller__go` is the name in `/diagnostics` (`fw/control/controller__go`, checked while the run was up). The tester's `/diagnostics | grep` printed nothing (561): `--once` takes one box's message of three, often not `control`'s; not a product fault. The chapter also said the node "lists the three ports"; it shows four rows: the built-in `config` pin first (graph-file.md, "An instance's config pin").
- Screens: none (the node is unreadably small in every picture of the run).
- Cause: fw/editor/src/graph_model.ts:135-139 (subgraphPortsOf: the config pin first).
- Done: both chapters: B5.4 "the dot at the top right of the `controller` node on the canvas turns `degraded` (point at it for the message ...) ... `/diagnostics` names the inner block: `fw/control/controller__go`"; B5.3 "lists the three ports, after a `config` pin that every instance has (for a file that overrides the sub-graph's parameters, not used here)".
- To test it again: lines 556-563.

### Not findings
- `graphs/diffbot.graph.layout.json` appearing: documented (05, 06).
- Enter merging two lines in the text editor (461): VS Code's own word suggestions ("abc params", 460) accepted on Enter, not fw's (fw registers no completion provider); the 4-space indent that followed was the tester's.
- The new box `control` low on the canvas (428): a box with no placed nodes starts below the others (graph_model.ts:422); Fit View shows it, now said in B5.2 step 2. Partly under the zoom controls is React Flow's fit padding.
- `go` moving during the drag (446): the lab's drag by ref pressed the port's label, inside the node, not its handle (F4).
- The parse-error banner keeping the last valid graph (479), diagnostics at the block (494): positives, as the tester says.
- SCHED_FIFO warnings at Run: the lab's container (05 F6).

### Compare with diffbot_fw@b5
`lab.sh compare diffbot_fw@b5`: `graphs/diffbot.graph.yaml (as data)` and `params/go_to_goal_params.hpp`. Checked by diff against `answer.py export diffbot_fw@b5`:
- diffbot.graph.yaml: one real difference: the answer's `taps:` ends with `- { output: controller.cmd, record: true }`, the tester's has no tap of the controller. That is F1 (Extract dropped the tester's `go.cmd` tap) plus F2 (the chapter never said to tap after extracting); both chapters now say it. The rest: comments (the tester's file keeps drive.graph.yaml's header), the box `control` after `io` instead of before `drive`, `controller` after `goal`, and the new edges' place in the list (05 F7). `control` has `workers: 1`, `tap_record: true`, the same blocks and goal topic with `stamp: header_or_receive`; the same edges.
- graphs/subgraphs/controller.subgraph.yaml: identical (the tester typed the chapter's listing).
- params/go_to_goal_params.hpp: the same fields and defaults; only the comments and the answer's `RANGE`s. Not a finding (mission).
- Everything else identical.

## Figures added to the tutorial

- fw/docs/img/b5-extract-subgraph.png (shot 0510): linked in B5.3 of both chapters, after the first paragraph. The context menu on `go` with **Extract to Subgraph…**: the chapter's new tool, which is only in a right-click menu.

Not added:
- The instance after extracting (0516): drawn over `io`'s `tf` (F5) and too small to read its ports; it would mislead.
- The degraded health on `controller` (563): no picture of the run shows the node readably (the whole graph is zoomed out); the text gives the message.
- The tap error (494) and the failed run (544): text, quoted in the chapter or no longer met by a reader following it.
- The `goal_in` topic prompt: the text gives the order (as in B4).

Checked: the relative .md and .png links of both B5 chapters resolve (including algorithm-class.md#a-single-handler / #單一處理函式 and b1-robot-sim.md#b13-starting-the-test-world / #b13-啟動測試世界); fw/tests/check_tutorial.py passes for B5's listings (config/go_to_goal.yaml, GoToGoal.cpp, controller.subgraph.yaml; unchanged; the edited B5.3 graph snippet is not a whole-file listing). Its one failure is older, as in 05/06 (diffbot_fw main vs b6: .devcontainer and .github files).
