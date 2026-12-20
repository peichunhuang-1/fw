# UI exploration: Tutorial chapter B6 in this project
Date: 2026-12-20. fw commit: 4abdf5b (v0.2.1-rc.2 plus this branch's B3-B5 doc fixes). Mission: ui-lab/missions/08-tutorial-b6.md.
Trace: ~/fw-ui-lab/out/trace-2026-12-20T05-30-10-739Z.jsonl, from line 567 (the lab session's earlier runs come before it)

## Findings

### F1. B6.2 step 7 "In **Taps**, tick **record**": there is no Taps panel, and the box's `tap_record: true` is not mentioned
- Kind: docs
- Where the tester was: B6.2 step 7; lines 677-680 (tap typed in the text), 708-709 (fw check fails), 710-721 (`tap_record: true` added to `slam`)
- Seen / expected: the tester found no "Taps" and typed `- { output: slam.pose, record: true }` in the text; `fw check` then said `error: tap: output 'slam__tracking.pose': recording needs tap_record: true, and box 'slam' does not set it` (708). The switch is in the block's details, under **Startup taps (saved in graph file)** (as B3-B5 call it), and ticking it there also writes `tap_record: true` on the box (so a reader using the canvas would not meet the error); the chapter neither named the panel nor said what recording needs when written as text.
- Screens: ![708: fw check: the tap error, naming slam__tracking.pose](08-tutorial-b6/0708-type.jpg)
- Cause: none in the product: fw/editor/src/graph_edits.ts:565-590 (setTap writes `tap_record: true` on the instance's box when record is ticked); fw/editor/webview/graph/details.tsx:70-91 (the switches, "Startup taps (saved in graph file)").
- Done: both chapters, B6.2 step 7: "Click `slam`, and in its details, under **Startup taps (saved in graph file)**, tick **record** for `pose` ... This writes the tap `slam.pose` and `tap_record: true` on the box `slam`, which recording needs; written as text, write both", with the error quoted and what its inner name is. Skill: "A `record: true` tap needs `tap_record: true` on the box of its block."
- To test it again: lines 677-721; with the canvas, click `slam` and tick `pose`'s record, then `fw check` passes and the text shows both lines.

### F2. The tap error names the inner block `slam__tracking.pose`, not the `slam.pose` the user wrote
- Kind: ux
- Where the tester was: B6.2 step 7; line 708
- Seen / expected: the user wrote `slam.pose`; the message says `output 'slam__tracking.pose'`, a name that is nowhere in their file (and the skill tells Claude never to write `<instance>__<block>` names). Expected: the name written (`slam.pose`), maybe with the inner one after it. Same for B5's instance: with `tap_record: false`, `output 'controller__go.cmd'` (checked in the lab container on a copy of the tester's project).
- Screens: ![708: the error with the inner name](08-tutorial-b6/0708-type.jpg)
- Cause: fw/src/graph_file.cpp:1072-1075: the taps of an instance's port are rewritten to the inner `block.port` when the sub-graphs are flattened (`t.output = r.front()`), and the written name is not kept; fw/src/validate.cpp:1539-1541 and tap_problem (:942-953) then build the message from the rewritten `t.output`. Fix: keep the written ref on TapSpec and use it in the tap messages (and the editor's marks).
- Done: fixed (2026-12-20): fw check's tap messages name the output as the graph can write it: the instance's port (slam.pose), else the block inside (slam/tracking.pose) (tools/fw/check.cpp tap_as_written; no ABI change). check_fw_check_json.py tests it. Other messages may still name inner blocks.
- To test it again: a graph with an instance tapped `- { output: <instance>.<port>, record: true }` in a box without `tap_record`; `fw check` should name `<instance>.<port>`. A unit test next to fw/tests/test_taps.cpp.

### F3. A box's `workers` has no control on the canvas; the chapter says "set `workers` to `6`" without saying where
- Kind: ux (and docs, fixed)
- Where the tester was: B6.2 step 2; lines 621-636 (right-click, hover, double-click on the box `slam`; then the text)
- Seen / expected: the box's header shows `N thread(s)` with the tooltip "workers + THREADS - 1 of its blocks"; clicking, right-clicking or double-clicking the box offers nothing for it. The tester set it in the text. B4 and B5 say "Open the graph as text and add `workers: ...`"; B6 did not.
- Screens: ![630: the new box slam, empty; its header the only box control](08-tutorial-b6/0630-click.jpg)
- Cause: fw/editor/webview/graph/nodes.tsx:320-339 (Box: name, state, a thread count label, badge; no workers or priority control); no box details panel exists.
- Done: fixed (2026-12-20): double-click the thread count in a box's header to set its workers (setBoxKey). Suite test: double-clicking a box's thread count sets its workers.
- To test it again: lines 621-636; a box details panel (workers, priority, tap_record) would make the step canvas-only.

### F4. `config://stereo_rig.yaml -> rig.params` was only in B6.3's prose, and `fw check` passes without it; B6.3 quoted a wrong error
- Kind: docs
- Where the tester was: B6.2 step 5 and B6.3; lines 683-698 (the six edges of step 5), 723 (`fw check` ok without the params edge), 726-735 (edge added, ok again)
- Seen / expected: step 5's list of connections left out `rig.params`; B6.3 said "Connect it to `rig.params`" in its last paragraph, and "Without `config/stereo_rig.yaml`, `fw check` names the port, for example `rig.params: config://stereo_rig.yaml: no such file`". Checked on a copy of the tester's project in the lab container: with the edge and without the file, the message is `error: /…/config/stereo_rig.yaml: cannot be read` (no port named); without the edge, `fw check` is silent ("ok (4 box(es), 22 block(s))").
- Decision on a warning: not a check bug. fw/src/validate.cpp:1636-1645: an unconnected parameter port is an error only when its struct has fields without DEFAULT (or it is hardware); with every field defaulted the block runs on its defaults, by design (§4.8), and many graphs rely on that. Warning on every such port would be noise. What is wrong is StereoRig's defaults (F5).
- Screens: ![723: fw check ok with rig.params unconnected (edges list has no stereo_rig line)](08-tutorial-b6/0723-type.jpg)
- Cause: the chapter text.
- Done: both chapters: step 5 ends "and `config://stereo_rig.yaml` to `rig.params` (right-click the port → **Connect a URI...**; the file is written in B6.3)"; B6.3: "Connected but missing, the file stops `fw check`: `error: …/config/stereo_rig.yaml: cannot be read`. Not connected, `rig.params` gives no word at all: every field of `StereoRig`'s parameters has a default ... Check that the edge is there." Skill: a parameter port whose fields all have DEFAULT may stay unconnected without a word; connect the `config://` file when the block needs this project's values.
- To test it again: lines 723-735; `fw check` with and without the edge, and with the edge and no file.

### F5. orb_slam3_fw's StereoRig defaults every extrinsic to 0, so a forgotten calibration file passes every check
- Kind: ux
- Where the tester was: B6.3; line 723
- Seen / expected: without `config://stereo_rig.yaml`, the rig puts both eyes and the IMU at `base_link`: a stereo pair with no baseline, which cannot work, and nothing says so. The extrinsics are per robot; a block whose values must come from the robot should not have defaults, so that `fw check` asks for a source (`parameter port 'rig.params' is not connected, and StereoRigParams has fields without DEFAULT ...; connect a source (config://...)`).
- Screens: none beyond F4's.
- Cause: fw/examples/orb_slam3_fw/params/stereo_rig_params.hpp:10-26: `left_x`..`imu_yaw` are `DEFAULT(0.0)`. (The frames and the IMU noise can keep theirs.) An example-package change, not fw's.
- Done: decision (user, 2026-12-20): not fw's to change. Leaving the calibration out is the project's mistake; a warning, if any, belongs to orb_slam3_fw (its StereoRig), not to fw.
- To test it again: drop the `config://stereo_rig.yaml -> rig.params` edge and run `fw check systems/diffbot_slam.graph.yaml --target sim`: it should be an error.

### F6. `config/stereo_rig.yaml` was only a link to the example's file, which the installed docs do not have
- Kind: docs
- Where the tester was: B6.3; lines 569-583 (written from the mission)
- Seen / expected: B6.3 said "its contents are in the example's [`config/stereo_rig.yaml`](../../../examples/...)": the installed documentation (the lab's `/opt/fw/share/fw/docs`) has no `examples/`, so a reader of the installed docs gets a dead link; the mission had to give the file. This is also why the mission gave `config/stereo_rig.yaml` and the answer has a `config/slam.yaml` too: they are different files (see the comparison below).
- Screens: none (the file is text).
- Cause: the chapter text.
- Done: both chapters, B6.3: the file as a listing (**`config/stereo_rig.yaml`**, the b6 commit's file, which fw/tests/check_tutorial.py now checks), written with **New File...** on `config`. Mission 08: the inline file removed (the chapter has it now) and the Answer note says where `config/slam.yaml` comes from.
- To test it again: `python3 fw/tests/check_tutorial.py fw` (ok for both chapters' `config/stereo_rig.yaml`); a rerun of mission 08 without the mission's listing.

### F7. B6.3's overrides example (`nfeatures: 1000`) is not what the answer's `config/slam.yaml` has, and the Isaac Sim run needs the answer's
- Kind: docs
- Where the tester was: B6.3 (not exercised); found in the comparison (`missing: config/slam.yaml`)
- Seen / expected: the answer's `config/slam.yaml` uncomments `orb_extractor.yaml: nfeatures: 1200` ("Tracking initializes only on a frame with > 500 keypoints: the extractor's cap [500] keeps it from ever starting") and `orb_tracking.yaml: init_min_accel: 0.0` ("diffbot waits for the SLAM pose before moving ... 0.5 would deadlock"). The chapter's example set only `nfeatures: 1000`; a reader following it in Isaac Sim would see the robot never start.
- Screens: none.
- Cause: the chapter text (fw/examples/diffbot_fw at c2a1e90, config/slam.yaml).
- Done: both chapters, B6.3: "This robot needs two, for the run in Isaac Sim: `nfeatures` (...) and `init_min_accel` (...)", with the YAML of both. The `fw params set ... 1000` sentence stays (it is "try a value").
- To test it again: the B6.4 Isaac Sim run (not verified, as the chapter says); `diff` of the chapter's YAML against the b6 commit's config/slam.yaml.

### F8. The `fw packages` sample shows `orb_slam3_fw v0.0.1`; the installed one says `v0.1.0`
- Kind: docs
- Where the tester was: B6 introduction; line 585 (also visible at 708)
- Seen / expected: the version is the package.xml's: a reader's own A-track package is `0.0.1` (fw new), the example's `.deb` (which the lab installs) `0.1.0` (fw/examples/orb_slam3_fw/package.xml:5).
- Screens: ![708: fw packages above the check: orb_slam3_fw v0.1.0](08-tutorial-b6/0708-type.jpg)
- Cause: the chapter text.
- Done: both chapters: "The version is the one in your `orb_slam3_fw`'s `package.xml`: `v0.0.1` as `fw new` wrote it in A1; the example's `.deb` says `v0.1.0`." A1/A6 keep `v0.0.1` (there it is the reader's own package).
- To test it again: line 585.

### F9. "Copy `graphs/diffbot.graph.yaml` to `systems/diffbot_slam.graph.yaml`": the Explorer's copy keeps the name, and a layout file appears
- Kind: docs
- Where the tester was: B6.2 first paragraph; lines 588-605
- Seen / expected: Copy / Paste on `systems` gives `systems/diffbot.graph.yaml` (598); the tester renamed it. Then `systems/diffbot_slam.graph.layout.json` appeared: the canvas's node places (documented in Project layout for `graphs/`; true for any graph).
- Screens: none (the Explorer is plain VS Code).
- Cause: VS Code's Explorer; fw/editor writes `<graph>.layout.json` beside the graph.
- Done: both chapters: "(in the Explorer: **Copy** on `graphs/diffbot.graph.yaml`, **Paste** on `systems`, which keeps the name `diffbot.graph.yaml`, then **Rename...** the copy) ... The canvas places the nodes afresh and keeps their places in `systems/diffbot_slam.graph.layout.json`".
- To test it again: lines 588-605.

### F10. Dropping the robot node's `imu`: the prompt asks the output's name, and the block comes out `imu_1`
- Kind: docs
- Where the tester was: B6.2 step 3; lines 655-664
- Seen / expected: the chapter said "name it `imu`". The drop first asks "The name of the block's output bound to imu" (field `imu`, 660), then makes `imu_1` with its name open for renaming (as B2's `motors_1`). The tester read the first prompt as the block's name. (The drop missing the box and the "Dropped outside the boxes" picker (659) are the lab's drag: the canvas had moved after the text editor opened beside it; the picker recovered it.)
- Screens: ![660: the prompt for the block's output name](08-tutorial-b6/0660-click.jpg)
- Cause: fw/editor/src/graph_editor.ts:1699-1723 (newSimBlock: asks the port name, then freshName(...) = `imu_1` and renameNow).
- Done: both chapters, B6.2 step 3: "It first asks the name of the block's output (keep `imu`), and then you name the block `imu` (it starts as `imu_1`)", with the figure b6-imu-output.png.
- To test it again: lines 655-664.

### Not findings
- The New box prompt's `sensing`: a placeholder (grey), not a value (fw/editor/src/graph_editor.ts:2071); recorded in 06 F3.
- Enter after typing being swallowed / lines joined in the YAML editor (574-581, 683-698): VS Code's word suggestions accepted on Enter, not fw's (fw registers no completion provider); as 07.
- The parse-error banner "Parse error — showing last valid graph": a positive. The terminal's `end of sequence not found` is the YAML parser's message for the half-typed flow list, with its line; not fw's wording to change.
- Double-clicking the empty tab bar opening Untitled-1: VS Code's.
- The lockstep note and the `--target real` errors of `slam__orb_extractor`'s sync inputs: what B6.4 says (mission).
- B6.3 (Config Overrides, `fw params`) not exercised: no finding beyond F7.

### Compare with diffbot_fw@b6
`lab.sh compare diffbot_fw@b6`: `missing: config/slam.yaml`, `differs: systems/diffbot_slam.graph.yaml (as data)`. Checked by diff against `answer.py export diffbot_fw@b6`:
- config/slam.yaml: written by B6.3's **Create or Open Config Overrides…** on `slam`'s config pin, which the tester did not do. Not a chapter/answer mismatch and not the mission's `config/stereo_rig.yaml` (that file is identical to the answer's). The values in it were not the chapter's: F7.
- systems/diffbot_slam.graph.yaml, one real difference: the answer's edges end with `config://slam.yaml -> slam.config` (the same B6.3 step). The rest is order and comments: the tester's file keeps diffbot.graph.yaml's header and comments; the box `slam` is last (after `io`, as New box adds it) where the answer has it after `drive`, with `blocks` before `workers`/`tap_record` and the blocks in drop order (`slam, rig, imu, cameras`); `config://stereo_rig.yaml -> rig.params` first in the edges, the six sensor edges and `slam.pose -> controller.pose` at their own places; the tap `slam.pose` last. The same boxes (`slam`: `workers: 6`, `tap_record: true`, the four blocks with the same bindings), edges (but the one above), taps and group.
- systems/diffbot_slam.graph.layout.json: the editor's own (mission).
- Everything else identical.

## Figures added to the tutorial

- fw/docs/img/b6-pkg-subgraph.png (shot 0641): linked in B6.2 step 2 of both chapters. The palette's group `orb_slam3_fw` with the `pkg://` sub-graph (searched), the instance `slam` in the new box `slam`, and the text with it and `workers: 6`: the chapter's new things (an installed package's sub-graph, a setting only the text has) on one screen.
- fw/docs/img/b6-imu-output.png (shot 0660): linked in B6.2 step 3. The prompt for the block's output name that the tester took for the block's name (F10).

Not added:
- The tap error (708) and the silent check (723): text, quoted in the chapter, and no longer met by a reader following it.
- The final `fw check` (735): the chapter gives its text.
- The finished `slam` box: every picture of the run has the whole graph zoomed out, the nodes unreadable.

Checked: the relative .md and .png links of both B6 chapters resolve (../../img and ../img; project.md#project-structure / #專案的結構); fw/tests/check_tutorial.py passes for B6's new listing `config/stereo_rig.yaml` in both chapters. Its one failure is older, as in 05-07 (diffbot_fw main vs b6: .devcontainer and .github files).
