# The editor's rules and fw check's

The editor says why a group or a binding to the world would not stand before it writes anything, shows the queue each
input has, and offers the stamps each ROS topic can have and the options each resource can. It does this with its own copy
of fw's rules: `groupProblem` and `groupNameProblem` (editor/src/group_check.ts), `bindProblem`
(editor/webview/sim_bind.ts), `inputQueue` (editor/shared/queues.ts), `stampsOf` (editor/shared/ros_topics.ts) and
`optionOff` (editor/shared/resource_options.ts). The cases here keep the copy and fw check in agreement.

Each `*.yaml` holds a graph and its cases. A case is a change made to the graph, and what is decided about it:

- `group: [blocks]` is a new group with these blocks. Its name is `name:`, or `cycle` when no name is given.
- `group: [blocks]` with `own: <group>` gives that group these blocks instead.
- `bind: { block, sim }` sets the block's `sim:`. It lists every port the world serves, as fw check requires.
- `resource: { name, options }` writes the options in the resource.
- `expect: ok` or `expect: refused`. A refused case also gives `fw:`, a part of fw check's message, and `editor:`, a
  part of the editor's.
- `queue: { port: <block>.<port>, graph: <queue> }` writes the queue in the block's `queue:`, or nothing with no
  `graph:`. Instead of `expect:`, `depth:` is the depth the input then has.
- `stamps: { port: <block>.<port>, takes: [stamps] }` is about a port of a ROS boundary block. `takes` lists every
  `stamp:` that its topic can have, in the order of the editor's menu, which starts with the default.

Both sides run every case:

- `tests/check_rules.py` (the ctest `rules`) runs `fw check --json` as the editor runs it, under both targets. A case
  is refused when the graph with the change has an error that the graph alone does not have. A queue's depth is read off
  the input's connection, which has to come from another box. For a port's stamps, each that a graph may write is tried.
- `editor/test/unit_rules.ts` runs the editor's functions on the graph as the canvas has it.

The blocks are in `tests/rules_pkg`. The robot of the binding cases is `rover/robot.yaml`.

The editor's test reads what fw says of the blocks and graphs from `fw.json`: the blocks' manifest, with which of their
types have a header, and fw check's `sim` and `robots` of each graph. The ctest checks that `fw.json` is still what fw
says. After a change to the blocks, to a graph or to the robot, write it again. Run this from `fw/`, after
`docker/test_all.sh` has built the volume. It mounts the source read-write:

```
docker run --rm -v fw-test-<hash>:/cache -v "$PWD:/src" fw-dev:humble bash -c 'source /opt/ros/humble/setup.bash &&
  source /cache/ws/install/setup.bash && cd /cache/b && python3 /src/tests/check_rules.py --write /cache/b/fw /cache/b /tmp/rules /src'
```

`fw-test-<hash>` is the volume that `test_all.sh` names when it starts.
