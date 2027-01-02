// Every edit of a graph file against the rules of yaml_spans.ts, on files full of comments written every way a graph
// file can be. For each edit and each file: the result reads; it means what the same edit means on the file without
// its comments, and works or fails as that one does; and a comment is gone only when what owns it is. Each comment
// says what owns it (#@<names>): an edit may lose it only if it takes out one of those names. A new edit of
// graph_edits.ts gets a line in CASES, and with it these checks.
import assert from "node:assert/strict";
import test from "node:test";
import { parse as parseYaml, parseDocument } from "yaml";
import type { EditResult } from "../src/graph_edits";
import {
  addBlock,
  addBox,
  addEdge,
  addGroup,
  addProbeEntries,
  addResource,
  addSimBlock,
  addSubgraphPort,
  dropProbeEntries,
  dropSubgraphPortEnds,
  moveToBox,
  remove,
  removeProbe,
  rename,
  renameBox,
  renameProbe,
  renameSubgraphPortEnds,
  replaceBlock,
  replaceRobot,
  retargetTaps,
  setBoxKey,
  setEdgeQos,
  setGroupBlocks,
  setGroupKey,
  setHardwareMap,
  setInstance,
  setOnError,
  setPlayedFiles,
  setQueue,
  setResourceKey,
  setRobot,
  setRosKey,
  setServiceOption,
  setSimBinding,
  setSimKey,
  setSimTime,
  setTap,
  setTargets,
  setTopicOptions,
} from "../src/graph_edits";
import { commentOffsets } from "../src/yaml_spans";

// Written as lines, with comments above (owned, and a header with a blank line under it that no item owns), inside
// and after
const LINES = `#@file
version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../rover }   #@rover
sim: { mode: lockstep }   #@sim
boxes:
  #@sense
  sense:   #@sense
    workers: 2   #@sense
    blocks:
      #@file a header, no item's

      #@cam
      cam:   { driver: Stereo }   #@cam
      gate:
        algorithm: fw/Gate   #@gate
        #@gate
        init: { when: true }
        queue:   #@gate,queue
          #@gate,queued-in
          in: 4   #@gate,queued-in
          d:   #@gate,queued-d
            depth: 8   #@gate,queued-d
            policy: drop_newest   #@gate,queued-d
      wheels: { device: WheelBus, sim: { speeds: joints } }   #@wheels
      goal: { ros: goal_in, topics: { goal: /goal } }   #@goal
      scans:
        ros: scans_in   #@scans
        topics:   #@scans
          #@scans
          front:   #@scans
            topic: /front   #@scans
            stamp: receive   #@scans,stamp
            #@scans,qos
            qos:   #@scans,qos
              reliability: best_effort   #@scans,qos,reliability
              depth: 5   #@scans,qos,depth
          back: /back   #@scans
      reset:
        ros: reset_in   #@reset
        service:   #@reset
          name: /reset   #@reset
          timeout: 2s   #@reset
          #@reset,inflight
          max_inflight: 4   #@reset,inflight
      tf:
        ros: tf_out   #@tf
        topics:   #@tf,static
          base:   #@tf,static
            static: true   #@tf,static
    resources:
      #@map
      map: { type: sample/Counts }   #@map
  act:
    blocks:
      motor:
        driver: Motor   #@motor
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } }   #@pid
  io:
    blocks: { out: { algorithm: fw/Not } }
groups:
  #@loop
  loop: { period: 2ms, blocks: [gate, cam] }   #@loop
edges:
  #@cam>gate
  - cam.left -> gate.in   #@cam>gate
  - gate.out -> [motor.x, pid.x]   #@gate>motor,pid
  - from: cam.right   #@cam>gate
    to:
      - gate.d   #@cam>gate
  - map -> gate.counts
taps:
  - { output: gate.out, record: true }   #@tap,gate
probes:
  chain: [gate.out, cam]   #@chain
ports:
  inputs:
    cmd: { to: motor.cmd }   #@cmd
  outputs:
    o: { from: gate.out }
`;

// The same in { } over lines, a comment inside them
const FLOW = `version: 1   #@file
ros_distro: humble
robots: { rover: { kind: rover, path: ../rover } }   #@rover
sim: { mode: lockstep }
boxes:
  sense: { workers: 2,   #@sense
    blocks: { cam: { driver: Stereo },   #@cam
      gate: { algorithm: fw/Gate,   #@gate
        init: { when: true },   #@gate
        queue: { in: 4,   #@gate,queued-in
          d: { depth: 8, policy: drop_newest } } },   #@gate
      wheels: { device: WheelBus, sim: { speeds: joints } },
      goal: { ros: goal_in, topics: { goal: /goal } },
      scans: { ros: scans_in, topics: { front: { topic: /front,   #@scans
          stamp: receive,   #@scans,stamp
          qos: { reliability: best_effort,   #@scans,qos,reliability
            depth: 5 } },   #@scans
        back: /back } },   #@scans
      reset: { ros: reset_in, service: { name: /reset, timeout: 2s,   #@reset
          max_inflight: 4 } },   #@reset
      tf: { ros: tf_out, topics: { base: { static: true } } } },
    resources: { map: { type: sample/Counts } } }   #@sense
  act:
    blocks: { motor: { driver: Motor },   #@motor
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } } }
  io: { blocks: { out: { algorithm: fw/Not } } }
groups: { loop: { period: 2ms, blocks: [gate, cam] } }   #@loop
edges: [ cam.left -> gate.in,   #@cam>gate
  "gate.out -> [motor.x, pid.x]",   #@gate>motor,pid
  map -> gate.counts ]
taps: [ { output: gate.out, record: true } ]   #@tap,gate
probes: { chain: [gate.out, cam] }   #@chain
ports: { inputs: { cmd: { to: motor.cmd } },   #@cmd
  outputs: { o: { from: gate.out } } }
`;

// One edit, then another on what it gives
const then = (r: EditResult, next: (text: string) => EditResult): EditResult => ("error" in r ? r : next(r.text));

// [what it does, the edit, the names it takes out]
const CASES: [string, (t: string) => EditResult, string[]][] = [
  ["addBlock among lines", (t) => addBlock(t, "sense", "lidar", "driver", "Lidar"), []],
  ["addBlock into { }", (t) => addBlock(t, "io", "x2", "algorithm", "fw/Not"), []],
  ["addBlock in a new box", (t) => addBlock(t, "fresh", "x3", "algorithm", "fw/Not", true), []],
  ["addBox", (t) => addBox(t, "extra"), []],
  ["renameBox", (t) => renameBox(t, "act", "drive"), []],
  ["remove a block written as lines", (t) => remove(t, { nodes: ["gate"], edges: [] }), ["gate"]],
  ["remove a block on one line", (t) => remove(t, { nodes: ["cam"], edges: [] }), ["cam"]],
  ["remove a block in { }", (t) => remove(t, { nodes: ["motor"], edges: [] }), ["motor"]],
  ["remove the last block of { }", (t) => remove(t, { nodes: ["pid"], edges: [] }), ["pid"]],
  ["remove a resource", (t) => remove(t, { nodes: ["map"], edges: [] }), ["map"]],
  ["remove an edge", (t) => remove(t, { nodes: [], edges: [{ from: "cam.left", to: "gate.in" }] }), ["cam>gate"]],
  ["remove one target of an edge", (t) => remove(t, { nodes: [], edges: [{ from: "gate.out", to: "pid.x" }] }), []],
  ["remove a box", (t) => remove(t, { nodes: [], edges: [], boxes: ["act"] }), ["motor", "pid"]],
  ["remove a group", (t) => remove(t, { nodes: [], edges: [], groups: ["loop"] }), ["loop"]],
  ["move lines into { }", (t) => moveToBox(t, ["gate"], "io"), []],
  ["move lines among lines", (t) => moveToBox(t, ["gate"], "act"), []],
  ["move out of { }", (t) => moveToBox(t, ["motor"], "sense"), []],
  ["move out of { } into { }", (t) => moveToBox(t, ["pid"], "io"), []],
  ["move one line into { }", (t) => moveToBox(t, ["cam"], "io"), []],
  ["move several", (t) => moveToBox(t, ["cam", "gate", "map"], "act"), []],
  ["rename a block", (t) => rename(t, "gate", "gate2"), []],
  ["rename a resource", (t) => rename(t, "map", "grid"), []],
  ["replaceBlock", (t) => replaceBlock(t, "gate", "driver", "X"), []],
  ["addEdge", (t) => addEdge(t, "cam.left", "motor.x"), []],
  [
    "setEdgeQos on an edge of one target",
    (t) => setEdgeQos(t, "cam.left", "gate.in", { reliability: "reliable", depth: 8 }),
    [],
  ],
  [
    "setEdgeQos on one of its targets",
    (t) => setEdgeQos(t, "gate.out", "pid.x", { reliability: "reliable", depth: null }),
    [],
  ],
  ["setEdgeQos on a { from, to }", (t) => setEdgeQos(t, "cam.right", "gate.d", { reliability: null, depth: 4 }), []],
  [
    "setEdgeQos, then taken out",
    (t) =>
      then(setEdgeQos(t, "cam.right", "gate.d", { reliability: "best_effort", depth: 4 }), (set) =>
        setEdgeQos(set, "cam.right", "gate.d", { reliability: null, depth: null }),
      ),
    [],
  ],
  ["setTap on", (t) => setTap(t, "output", "gate.out", "publish", true), []],
  ["setTap off", (t) => setTap(t, "output", "gate.out", "record", false), ["tap"]],
  ["setOnError", (t) => setOnError(t, "gate", "restart", "1s"), []],
  ["setOnError on one line", (t) => setOnError(t, "cam", "report"), []],
  ["setTargets", (t) => setTargets(t, "cam", ["real"]), []],
  ["setTargets back", (t) => setTargets(t, "wheels", null), []],
  ["addResource", (t) => addResource(t, "act", "r", "type: x/Y"), []],
  ["setResourceKey", (t) => setResourceKey(t, "map", "type", "x/Z"), []],
  ["addGroup", (t) => addGroup(t, "g2", ["motor"], { period: "1ms" }), []],
  ["setGroupBlocks", (t) => setGroupBlocks(t, "loop", ["gate"]), []],
  ["setGroupKey", (t) => setGroupKey(t, "loop", "period", "4ms"), []],
  ["setBoxKey", (t) => setBoxKey(t, "sense", "workers", "3"), []],
  ["setBoxKey off", (t) => setBoxKey(t, "sense", "workers", null), ["sense"]],
  ["setSimKey", (t) => setSimKey(t, "step_timeout", "1s"), []],
  ["setRosKey", (t) => setRosKey(t, "goal", "topics", "goal", "/g"), []],
  ["setTopicOptions on a name", (t) => setTopicOptions(t, "scans", "back", { stamp: "receive", depth: 2 }), []],
  ["setTopicOptions on a map", (t) => setTopicOptions(t, "scans", "front", { stamp: "header", depth: 2 }), []],
  ["setTopicOptions, one more", (t) => setTopicOptions(t, "scans", "front", { durability: "transient_local" }), []],
  ["setTopicOptions off", (t) => setTopicOptions(t, "scans", "front", { stamp: null }), ["stamp"]],
  ["setTopicOptions off, one of qos:", (t) => setTopicOptions(t, "scans", "front", { depth: null }), ["depth"]],
  [
    "setTopicOptions off, all of qos:",
    (t) => setTopicOptions(t, "scans", "front", { reliability: null, depth: null, durability: null }),
    ["qos", "reliability", "depth"],
  ],
  ["setTopicOptions off, a TF output's last", (t) => setTopicOptions(t, "tf", "base", { static: null }), ["static"]],
  ["setServiceOption", (t) => setServiceOption(t, "reset", "timeout", "1s"), []],
  ["setServiceOption off", (t) => setServiceOption(t, "reset", "max_inflight", null), ["inflight"]],
  ["setRobot", (t) => setRobot(t, "rover", "rover", "../r2", null), []],
  ["replaceRobot", (t) => replaceRobot(t, "crawler", "../crawler", null), []],
  ["setInstance", (t) => setInstance(t, "r1"), []],
  ["setSimBinding off", (t) => setSimBinding(t, "wheels", "speeds", null), []],
  ["setHardwareMap", (t) => setHardwareMap(t, "pid", "max_speed", "max_motor"), []],
  ["addSimBlock", (t) => addSimBlock(t, "sense", "truth", "pose", "truth/base_link"), []],
  ["setSimTime", (t) => setSimTime(t), []],
  ["setSimTime, then off", (t) => then(setSimTime(t), (on) => setSimTime(on, false)), []],
  ["setQueue on a block with none", (t) => setQueue(t, "pid", "x", { depth: 4, policy: "drop_newest" }), []],
  ["setQueue on another input", (t) => setQueue(t, "gate", "e", { depth: 4 }), []],
  ["setQueue on a depth", (t) => setQueue(t, "gate", "in", { depth: 2 }), []],
  ["setQueue on a depth, with a policy", (t) => setQueue(t, "gate", "in", { depth: 4, policy: "drop_newest" }), []],
  ["setQueue on a map", (t) => setQueue(t, "gate", "d", { depth: 2, policy: "drop_oldest" }), []],
  ["setQueue on a map, its policy out", (t) => setQueue(t, "gate", "d", { depth: 8, policy: null }), ["queued-d"]],
  ["setQueue off", (t) => setQueue(t, "gate", "d", null), ["queued-d"]],
  [
    "setQueue off, the last one",
    (t) => then(setQueue(t, "gate", "d", null), (one) => setQueue(one, "gate", "in", null)),
    ["queue", "queued-d", "queued-in"],
  ],
  ["setPlayedFiles", (t) => setPlayedFiles(t, "cam", ["a.mcap"]), []],
  ["retargetTaps", (t) => retargetTaps(t, (_, n) => (n === "gate.out" ? "gate.o2" : null)), []],
  ["addProbeEntries", (t) => addProbeEntries(t, "chain", ["pid"]), []],
  ["dropProbeEntries", (t) => dropProbeEntries(t, (e) => e === "cam"), []],
  ["removeProbe", (t) => removeProbe(t, "chain"), ["chain"]],
  ["renameProbe", (t) => renameProbe(t, "chain", "all"), []],
  ["addSubgraphPort", (t) => addSubgraphPort(t, "inputs", "goal2", "pid.goal"), []],
  ["dropSubgraphPortEnds", (t) => dropSubgraphPortEnds(t, (_, n) => n === "cmd"), ["cmd"]],
  ["renameSubgraphPortEnds", (t) => renameSubgraphPortEnds(t, "motor", "motor2"), []],
];

// The file without its comments: each from its # to its line's end, a line left empty with it
function withoutComments(text: string): string {
  const offsets = [...commentOffsets(text)].sort((a, b) => b - a);
  for (const at of offsets) {
    const end = text.indexOf("\n", at);
    const lineStart = text.lastIndexOf("\n", at - 1) + 1;
    const stop = end < 0 ? text.length : end;
    text =
      text.slice(lineStart, at).trim() === ""
        ? text.slice(0, lineStart) + text.slice(end < 0 ? text.length : end + 1)
        : text.slice(0, at).trimEnd() + text.slice(stop);
  }
  return text;
}

const tags = (text: string) => text.match(/#@\S+/g) ?? [];
// The tag names its owners: #@a, #@a,b, an edge #@a>b (taken out by name, or with a or b)
const owners = (tag: string) => [
  tag.slice(2),
  ...tag
    .slice(2)
    .split(/[,>]/)
    .map((n) => beforeDot(n)),
];
const beforeDot = (n: string) => (n.includes(".") ? n.slice(0, n.indexOf(".")) : n);

for (const [label, file] of [
  ["lines", LINES],
  ["{ } over lines", FLOW],
] as const) {
  test(`the corpus written as ${label} reads, and means the same without its comments`, () => {
    assert.equal(parseDocument(file).errors.length, 0);
    assert.deepEqual(parseYaml(withoutComments(file)), parseYaml(file));
  });
}

for (const [label, edit, takesOut] of CASES) {
  test(`comments: ${label}`, () => {
    let worked = 0;
    for (const file of [LINES, FLOW]) {
      const r = edit(file);
      const bare = edit(withoutComments(file));
      assert.equal("error" in r, "error" in bare, `${label}: works or fails as without comments\n${file}`);
      if ("error" in r || "error" in bare) continue;
      worked++;
      const doc = parseDocument(r.text);
      assert.equal(doc.errors.length, 0, `${label}: the result reads\n${r.text}`);
      assert.deepEqual(
        parseYaml(r.text),
        parseYaml(bare.text),
        `${label}: means what it means without comments\n${r.text}`,
      );
      // Counted: one of the same tag lost is a comment lost
      const left = new Map<string, number>();
      for (const tag of tags(r.text)) left.set(tag, (left.get(tag) ?? 0) + 1);
      for (const tag of tags(file)) {
        const n = left.get(tag) ?? 0;
        left.set(tag, n - 1);
        if (n > 0) continue;
        assert.ok(
          owners(tag).some((o) => takesOut.includes(o)),
          `${label}: ${tag} is gone, and nothing that owns it was taken out\n${r.text}`,
        );
      }
    }
    assert.ok(worked > 0, `${label}: it worked on none of the files, so nothing was checked`);
  });
}
