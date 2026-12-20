# UI exploration: Tutorial chapter B4 in this project
Date: 2026-12-20. fw commit: 43de941 (v0.2.1-rc.2; the tutorial's B3 doc changes of this session not committed). Mission: ui-lab/missions/06-tutorial-b4.md.
Trace: ~/fw-ui-lab/out/trace-2026-12-20T05-30-10-739Z.jsonl, lines 261-400 (B3's run is lines 1-260 of the same trace)

## Findings

### F1. B4.3 "Connect `motors.encoders` → `odom.angles`": the `wheel_loop` node has no `motors.encoders`, and the chapter does not say how to show it
- Kind: docs
- Where the tester was: B4.3 step 1; lines 297-309 (06:55:56-06:56:49)
- Seen / expected: after B3, `motors` is folded into the group node `wheel_loop`, which shows only the ports already used outside the group (B3.4 step 6 unticked `motors.encoders`' publish, and nothing outside reads it). The tester opened the group's tab (300), wired `motors.encoders` to the `+` on the outline's right side (305), and then the node had `motors.encoders` and the line to `odom.angles` could be drawn (306). The route is in concepts/control-loop.md "In the editor", which B4 does not link.
- Screens: ![303: the graph's tab (left): wheel_loop without motors.encoders; the group's tab (right)](06-tutorial-b4/0303-screenshot.jpg) ![306: motors.encoders pinned on the group's outline (right), wired to odom.angles (left)](06-tutorial-b4/0306-drag.jpg)
- Cause: fw/editor/webview/group_view.ts:23-40 (groupPins): a folded group shows a member's port only if it is wired outside the group, bound to the world, a FW_HARDWARE input, or chosen in the group's tab (kept in the graph's .layout.json). As designed and documented in concepts; the chapter skipped it. (ux side: the folded node gives no hint that more ports can be shown; its tooltip says only "double-click to open it".)
- Done: fw/docs/en/example/b4-odom-ros.md and fw/docs/example/b4-odom-ros.md, B4.3: a step of its own (now step 2): open the group's tab, wire `motors.encoders` to the `+` on the outline's right, then connect it from the node; links control-loop.md#in-the-editor; with the figure b4-group-port.png.
- To test it again: lines 297-309; a reader following the new step 2 wires it without leaving the canvas; an e2e test: drag a member's output to the group tab's right `+`, assert the folded node lists `motors.encoders`.

### F2. B4.3 step 1 does not say how to connect `config://odom.yaml`; the tester found no way on the canvas and wrote the line as text
- Kind: docs
- Where the tester was: B4.3 step 1; lines 310-324 (06:56:56-06:58:04)
- Seen / expected: the tester dragged `config/odom.yaml` from the Explorer onto the canvas (312: VS Code opened the file), then dragged on the canvas (316: it panned; the point was empty canvas, taken from an editor-area picture whose coordinates differ from the screen's), then added `- config://odom.yaml -> odom.params` in the text (320). The way is right-click `odom.params` → **Connect a URI...**, which lists `config://odom.yaml` as a project file not yet on the graph. B2 step 2 says so once; B3.4 step 3 and B4.3 step 1 only say "connect `config://...`".
- Screens: ![315: odom on the canvas, params unconnected; nothing on the port hints at its right-click menu](06-tutorial-b4/0315-screenshot.jpg)
- Cause: fw/editor/package.json "webview/context" fw.connectUri (webviewSection == 'port') is the only route to add a URI node; fw/editor/src/graph_editor.ts:568-587 (connectUri) offers the project's config files. A file dropped from the Explorer is not taken by the canvas. (ux side, open: nothing on a port tells about its context menu.)
- Done: both chapters, B4.3 step 1: "(right-click the port → **Connect a URI...**, as in B2)".
- To test it again: lines 310-324; a reader following the new step 1 connects it in the UI, no text edit.

### F3. B4.3 steps 2-3 give the prompts in the wrong order, and the grey `2s` / `sensing` look like filled-in values
- Kind: docs
- Where the tester was: B4.3 steps 2-3; lines 326-338 (06:58:08-06:59:02)
- Seen / expected: the chapter says "name it `reset`; answer `/reset_odom` ... `1s`" and "enter `io`, name it `ros`, and answer `/odom`". Dropping `odom_reset_in` asks the service (field holds `/odom_reset_in`, grey `/nav/reset`), then the timeout (empty field, grey `2s`), and only then the block's name on the canvas; `odom_out` on **New box…** asks the box's name (grey `sensing`), then the topic (`/odom` selected in the field, grey `/scan`), then the name. The tester read the grey `2s` as a default contradicting "this question has none" and pressed Ctrl+A before typing. The chapter is right that there is no default (an empty timeout is refused); the grey text is the example convention of 05-tutorial-b3 F2.
- Screens: ![328: the timeout prompt, grey "2s" in an empty field](06-tutorial-b4/0328-type.jpg) ![336: the topic prompt: "/odom" is the field's value](06-tutorial-b4/0336-type.jpg)
- Cause: fw/editor/src/graph_editor.ts:2114-2133 (askRosBinding: service, timeout, topics, placeholders `/nav/reset`, `2s`, `/scan`); :2085 the new box's prompt (placeholder `sensing`); the name is asked after the edit (renameNow, :2097). The ux side is 05-tutorial-b3 F2 (open).
- Done: both chapters, B4.3 steps 3-4: the prompts in their order, "the grey `2s` is only an example", "(`io`; the grey text is an example)", "(`/odom`, already in the field)", the name last.
- To test it again: lines 326-338.

### F4. B4.3 step 4 "In **Taps**": no such control (as 05-tutorial-b3 F3)
- Kind: docs
- Where the tester was: B4.3 step 4; lines 345-347: the tester typed `- { output: odom.pose, record: true }` in the text instead
- Seen / expected: B3's fix said where the switches are; B4 kept "In **Taps**". `odom` is not in a group, so its details on the graph's tab have **Startup taps (saved in graph file)**.
- Screens: none (the tester went to the text; 05-tutorial-b3 F3 shows the panel).
- Cause: fw/editor/webview/graph/details.tsx:70-92 (BlockFileTaps).
- Done: both chapters, B4.3 step 5: "Click `odom`; in its details, under **Startup taps (saved in graph file)**, tick **record** for `pose`." B5.2 step 4 (`go.cmd`) and B6.2 step 7 (`slam.pose`) still say "In **Taps**" in both languages: left for their runs (06 changes only B4).
- To test it again: a reader following step 5 ticks it in the UI.

### F5. B4.1 says `angles` "moves from `INPUTS` into an `ON(...)`", but `fw scaffold --class` already puts it in `ON(...)`; the `nav_msgs` it adds and `config/odom.yaml` are not said
- Kind: docs
- Where the tester was: B4.1; lines 265-268
- Seen / expected: the skeleton has `ON(("angles", ...trigger), &WheelOdom::on_angles, ...)` already; scaffold also added `find_package(nav_msgs REQUIRED)`, `${nav_msgs_TARGETS}` and `<depend>nav_msgs</depend>` (for `fw/Odometry`), which the chapter's dependency paragraph does not mention, so the reader wonders whether to add them too. `config/odom.yaml` is shown as a listing (the chapters' convention: a file to write), but scaffold makes no config file and the tester checked.
- Screens: none (terminal text).
- Cause: fw/tools/fw/scaffold.cpp:283 (a class's trigger input becomes an ON clause); fw/tools/fw/scaffold_build.cpp:133 and :146-185 (the ports' ROS packages into CMakeLists.txt and package.xml).
- Done: both chapters, B4.1: "Write `config/odom.yaml` yourself: `fw scaffold` writes no config file. With `--class`, the trigger input `angles` already has a handler of its own, `ON(...)`"; "`fw scaffold` already added the ROS packages of the ports' types ... (`nav_msgs`, for `fw/Odometry`). This file also uses `std_srvs` ...". The listings are unchanged.
- To test it again: run B4.1's two scaffold commands in diffbot_fw@b3; the text matches the skeleton and the diff of CMakeLists.txt/package.xml.

### F6. B4.2 "Press **Build**" does not say where; the palette's `fw: Build` then needs a graph in front
- Kind: docs
- Where the tester was: B4.2; lines 270-280 (06:51:49-06:52:24)
- Seen / expected: the tester was in the terminal with no editor open, ran `fw: Build` from the palette (272), got "fw: Build builds the project of the graph in front: open a graph (graphs/*.graph.yaml) first", opened the graph and pressed the canvas's **Build** (280). The message is clear; B1/B2 say where Build is; B4 can say it in five words.
- Screens: ![272: fw: Build with no graph open: "open a graph ... first"](06-tutorial-b4/0272-click.jpg)
- Cause: fw/editor/src/extension.ts:112.
- Done: both chapters, B4.2: "Open `graphs/drive.graph.yaml` and press **Build** on the canvas toolbar (`fw: Build` in the command palette needs the graph in front too)", plus where a good build shows (status bar, palette, Output › fw build) and that `-- GLOB mismatch!` is CMake noticing new files.
- To test it again: lines 270-280.

### F7. A build that went well says so only for 5 s in the status bar
- Kind: ux
- Where the tester was: B4.2; lines 280-293 (06:52:24-06:55:39)
- Seen / expected: the "Building diffbot_fw" notification (280) closed when the build ended and nothing else was seen: the tester waited 60 s and 90 s (281-282), then read Output › fw build to learn it had finished, where `-- GLOB mismatch!` (CMake's CONFIGURE_DEPENDS check seeing the new .cpp files) looked like a problem. The only signs of success were the status-bar message (gone by 281) and WheelOdom/odom_out appearing in the palette (281). Expected: a success that stays until looked at (e.g. on the canvas toolbar next to Build, "built 40 s ago"), or the notification ending on "built".
- Screens: ![280: Building diffbot_fw](06-tutorial-b4/0280-click.jpg) ![281: built; no message left, only the palette's new blocks show it](06-tutorial-b4/0281-wait.jpg)
- Cause: fw/editor/src/block_ui.ts:156-159 (`setStatusBarMessage(..., 5000)`, "without a message to close"); GLOB lines from fw/cmake/FwBlocks.cmake:63-75 (file(GLOB_RECURSE ... CONFIGURE_DEPENDS)).
- Done: fixed (2026-12-20): a good build shows a notification with Show Output that stays until closed (block_ui.ts).
- To test it again: press Build, wait 10 s, look for any sign the build ended.

### F8. B4.4 Run · sim needs the test world, which the chapter does not mention; without it both boxes stop after 10 s
- Kind: docs
- Where the tester was: B4.4; lines 378-394 (07:03:07-07:04:42)
- Seen / expected: this lab session started without a world (as a reader who stopped B1.3's `fw_sim_mock`), and Run · sim ended: `box 'drive' cannot start in the simulated world: no simulated world within 10 s (nothing on /fw_sim/world ...)`, `fw launch ended with exit code 1`. The tester found fw_sim_mock in concepts/sim.md and started it with B1.3's options; then Run · sim worked. B2 and B3 say "with the test world up" (B2 links B1.3); B4 says only "Run · sim".
- Screens: ![383: Run · sim without a world: both boxes exit](06-tutorial-b4/0383-scroll.jpg)
- Cause: none in the product: the message is clear and correct.
- Done: both chapters, B4.4: "Press **Run · real**, or **Run · sim** with the test world up ([B1.3](...); without it, both boxes stop with `no simulated world within 10 s`)".
- To test it again: lines 378-394.

### F9. B4.4's `ros2 run teleop_twist_keyboard teleop_twist_keyboard` cannot run: the package is not in the dev container's image
- Kind: docs
- Where the tester was: B4.4; line 366 (`ros2 pkg list` shows no teleop package)
- Seen / expected: the image is fw's base image, `FROM ros:humble-ros-base` plus fw's dependencies, so the chapter's own dev container has no teleop_twist_keyboard either (not a lab difference). The tester drove with `ros2 topic pub -r 10 /cmd_vel ...`.
- Screens: none (terminal text).
- Cause: fw/docker/Dockerfile.base:5 (base image) and its apt list; the project's .devcontainer/Dockerfile (fw new) adds nothing.
- Done: both chapters, B4.4: install it with `sudo apt-get update && sudo apt-get install -y ros-humble-teleop-twist-keyboard` (the image's user has sudo, Dockerfile.base:40-42), or add it to `.devcontainer/Dockerfile`, or `ros2 topic pub -r 10 /cmd_vel ...` as in B3. (Whether the base image or `fw new`'s Dockerfile should carry it is open.)
- To test it again: in a fresh dev container, `ros2 pkg list | grep teleop`.

### F10. B4.4's comparisons: no command for the true pose (the tester's `--field pose.position` failed), and "tf2_echo prints the same position as /odom" holds only standing still
- Kind: docs
- Where the tester was: B4.4 and Check; lines 371-377, 396-400
- Seen / expected: the truth tap is nav_msgs/Odometry, so the field is `pose.pose.position` (B1.4 gives it); the chapter only names the topic, and `--field pose.position` printed "'PoseWithCovariance' object has no attribute 'position'". tf2_echo and `/odom` sampled one after the other while driving cannot agree; the tester could not show the Check's "same position".
- Screens: ![398: truth x=1.17065 vs /odom, driving straight](06-tutorial-b4/0398-type.jpg)
- Cause: none in the product.
- Done: both chapters: "compare `/odom` with the true pose, `ros2 topic echo /fw/tap/drive/truth/pose --field pose.pose.position`"; Check: "With the robot standing still, `tf2_echo` ... prints the same position as `/odom`".
- To test it again: lines 396-400.

### Not findings
- `-- GLOB mismatch!` in the build's output: CMake re-globbing after new .cpp files (FwBlocks.cmake CONFIGURE_DEPENDS); not an error (the chapter now says so, F6).
- `graphs/drive.graph.layout.json` appearing: documented, as in 05-tutorial-b3.
- New blocks overlapping `truth`: a block lands where it is dropped (the tester dropped `odom` on `truth`'s spot, line 297); **Auto layout** tidies. Not a product fault.
- The SCHED_FIFO 80 warning at Run: the lab's container, 05-tutorial-b3 F6.
- Choosing "fw build" in Output's channel list by keyboard: VS Code's own control, not fw's.

### Compare with diffbot_fw@b4
`lab.sh compare diffbot_fw@b4`: `graphs/drive.graph.yaml (as data)` and `params/odom_params.hpp`. Checked by diff against `answer.py export diffbot_fw@b4`:
- drive.graph.yaml: the same blocks, edges, groups and taps. Differences: the answer's comments, and its fan-out `motors.encoders -> [estimator.angles, odom.angles]` where the tester's file has two lines, plus the order of the new edges. That is 05-tutorial-b3 F7 (compare by order); no step missing. The group pin for `motors.encoders` (F1) is in the .layout.json, not the graph file, as documented.
- params/odom_params.hpp: same field `rate`, same default `50.0`; only the comment and `RANGE(0.1, 1000)`. Not a finding (mission).
- Everything else (WheelOdom.cpp, diffbot_ros.cpp, config/odom.yaml, CMakeLists.txt, package.xml) is identical.

## Figures added to the tutorial

- fw/docs/img/b4-group-port.png (shot 0306): linked in B4.3 step 2 of both chapters. Both tabs side by side: the group's tab with `motors.encoders` pinned on the outline's right side, and the graph's tab with the `wheel_loop` node showing it, wired to `odom.angles`. The step where the tester was stuck (F1), and the screen the reader has to reach.

Not added:
- The graph's tab before the pin (0303): the figure above shows the same with the answer; one is enough.
- 0309, the drive tab after the wire: `odom` is still red (hw not yet connected); it would mislead.
- The timeout and topic prompts (0328, 0336): the fixed text gives the order and the grey examples; a prompt picture shows little (as in B3).
- The `io` box with `ros` and `tf` (0343/0344): zoomed out, unreadable.
- Run · sim without a world (0383) and the truth vs /odom numbers (0398): terminal text, quoted in the chapter.
- The palette's `fw: Build` message (0272): the text says where Build is.

Checked: the relative .md and .png links of both B4 chapters resolve (including `control-loop.md#in-the-editor` / `#在編輯器裡建立` and `b1-robot-sim.md#b13-...`); fw/tests/check_tutorial.py passes for B4's listings (config/odom.yaml, WheelOdom.cpp, diffbot_ros.cpp; unchanged). Its one failure is older and the same as in 05-tutorial-b3 (diffbot_fw main vs b6: .devcontainer and .github files).
