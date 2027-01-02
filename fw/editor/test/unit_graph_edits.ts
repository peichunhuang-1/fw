// Changes of a graph file: only the lines they mean, comments and the way things are written kept
import assert from "node:assert/strict";
import test from "node:test";
import { parse as parseYaml } from "yaml";
import type { TopicChange } from "../shared/ros_topics";
import type { EditResult } from "../src/graph_edits";
import {
  addBlock,
  addBox,
  addEdge,
  addResource,
  boxNames,
  freshName,
  minimalChange,
  moveToBox,
  remove,
  rename,
  renameBox,
  replaceBlock,
  rosBoundOf,
  setBoxKey,
  setEdgeQos,
  setOnError,
  setPlayedFiles,
  setQueue,
  setResourceKey,
  setRosKey,
  setServiceOption,
  setSimTime,
  setTap,
  setTopicOptions,
  tapsOf,
} from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";
import { HEAD, ok, parse } from "./support";

// Aligned, commented, in every form an edge can take
const HAND = `version: 1 # keep
ros_distro: humble
boxes:
  main:
    workers: 2
    blocks:
      cam:   { driver: x }   # aligned
      gate:  { algorithm: fw/Gate,
               init: { when: true } }
    # the end of the box
edges:
  - cam.a -> gate.in   # one
  - gate.out -> [n.a, n.b, cam.q]
  - from: cam.x
    to:
      - n.c
      - gate.d
    qos: { depth: 1 }
  - { from: cam.y, to: [n.z, gate.y] }
# after edges
taps:
  - { output: gate.out, record: true }
  - { output: cam.a, record: true }
`;

// Everything else stays byte for byte: only these lines are gone, and only these are new
function assertLines(before: string, after: string, gone: string[], added: string[]) {
  const a = before.split("\n"),
    b = after.split("\n");
  assert.deepEqual(
    a.filter((l) => !b.includes(l)),
    gone,
  );
  assert.deepEqual(
    b.filter((l) => !a.includes(l)),
    added,
  );
  assert.deepEqual(
    a.filter((l) => b.includes(l)),
    b.filter((l) => a.includes(l)),
    "the order stays",
  );
}

test("adding touches one line, under what is there", () => {
  assertLines(HAND, ok(addBlock(HAND, null, "n", "algorithm", "fw/Not")), [], ["      n: { algorithm: fw/Not }"]);
  const block = ok(addBlock(HAND, "main", "n", "driver", "x"));
  assert.ok(block.includes("init: { when: true } }\n      n: { driver: x }\n    # the end of the box\n"));
  const edge = ok(addEdge(HAND, "n.out", "gate.when"));
  assert.ok(edge.includes("to: [n.z, gate.y] }\n  - n.out -> gate.when\n# after edges\n"));
  assertLines(HAND, ok(addResource(HAND, "main", "r", "type: a/B")), [], ["    resources:", "      r: { type: a/B }"]);
  assert.equal(ok(addEdge(HAND, "cam.a", "gate.in")), HAND, "already there");
  assert.equal(ok(addEdge(HAND, "gate.out", "n.b")), HAND, "already there, in a list");
});

test("adding to what is empty, missing or on one line", () => {
  assert.equal(ok(addBlock("", null, "n", "driver", "x")), "boxes:\n  main:\n    blocks:\n      n: { driver: x }\n");
  assert.equal(ok(addEdge("version: 1", "a.b", "c.d")), "version: 1\nedges:\n  - a.b -> c.d\n");
  assert.equal(ok(addEdge("edges: []\n", "a.b", "c.d")), "edges:\n  - a.b -> c.d\n");
  assert.equal(ok(addEdge("edges: # none\nx: 1\n", "a.b", "c.d")), "edges: # none\n  - a.b -> c.d\nx: 1\n");
  assert.equal(ok(addEdge("edges:\n- a.b -> c.d\n", "e.f", "g.h")), "edges:\n- a.b -> c.d\n- e.f -> g.h\n");
  assert.equal(ok(addEdge("edges: [a.b -> c.d]\n", "e.f", "g.h")), "edges: [a.b -> c.d, e.f -> g.h]\n");
  assert.equal(
    ok(addEdge("edges: [a.b -> c.d]\n", "config://x,y", "g.h")),
    'edges: [a.b -> c.d, "config://x,y -> g.h"]\n',
  );
  assert.equal(
    ok(addBlock("boxes: { m: { blocks: { a: { driver: x } } } }\n", null, "n", "driver", "y")),
    "boxes: { m: { blocks: { a: { driver: x }, n: { driver: y } } } }\n",
  );
  assert.equal(
    ok(addBlock("boxes: { m: { workers: 1 } }\n", null, "n", "driver", "y")),
    "boxes: { m: { workers: 1, blocks: { n: { driver: y } } } }\n",
  );
  assert.equal(
    ok(addBlock("boxes:\n  m:\n    blocks: {}  # none\n", "m", "n", "driver", "y")),
    "boxes:\n  m:\n    blocks:\n      n: { driver: y }  # none\n",
  );
  assert.equal(
    ok(addEdge("edges:\r\n  - a.b -> c.d\r\n", "e.f", "g.h")),
    "edges:\r\n  - a.b -> c.d\r\n  - e.f -> g.h\r\n",
  );
});

test("what cannot be added says why", () => {
  assert.match((addBlock(HAND, null, "cam", "driver", "x") as { error: string }).error, /already/);
  assert.match((addBlock(HAND, "nope", "n", "driver", "x") as { error: string }).error, /no box 'nope'/);
  assert.match((addBlock("a: [\n", null, "n", "driver", "x") as { error: string }).error, /not valid YAML/);
  assert.match((addEdge("just text\n", "a.b", "c.d") as { error: string }).error, /top of a graph/);
  assert.match((addEdge("edges: 3\n", "a.b", "c.d") as { error: string }).error, /'edges'/);
});

test("removing a block takes its edges and taps, and nothing else", () => {
  const after = ok(remove(HAND, { nodes: ["gate"], edges: [] }));
  assertLines(
    HAND,
    after,
    [
      "      gate:  { algorithm: fw/Gate,",
      "               init: { when: true } }",
      "  - cam.a -> gate.in   # one",
      "  - gate.out -> [n.a, n.b, cam.q]",
      "      - gate.d",
      "  - { from: cam.y, to: [n.z, gate.y] }",
      "  - { output: gate.out, record: true }",
    ],
    ["  - { from: cam.y, to: [n.z] }"],
  );
});

test("removing an edge written with others leaves the others", () => {
  const after = ok(
    remove(HAND, {
      nodes: [],
      edges: [
        { from: "gate.out", to: "n.b" },
        { from: "cam.x", to: "n.c" },
        { from: "cam.y", to: "n.z" },
      ],
    }),
  );
  assertLines(
    HAND,
    after,
    ["  - gate.out -> [n.a, n.b, cam.q]", "      - n.c", "  - { from: cam.y, to: [n.z, gate.y] }"],
    ["  - gate.out -> [n.a, cam.q]", "  - { from: cam.y, to: [gate.y] }"],
  );
  assert.equal(
    ok(remove("edges:\n  - a.b -> c.d\n  - e.f -> g.h # x\n", { nodes: [], edges: [{ from: "e.f", to: "g.h" }] })),
    "edges:\n  - a.b -> c.d\n",
  );
  assert.equal(
    ok(
      remove("edges:\n  - from: a.b\n    to: [c.d]\n    qos: { depth: 1 }\nx: 1\n", {
        nodes: [],
        edges: [{ from: "a.b", to: "c.d" }],
      }),
    ),
    "edges: []\nx: 1\n",
  );
  assert.equal(
    ok(remove("edges: [a.b -> c.d, e.f -> g.h]\n", { nodes: [], edges: [{ from: "a.b", to: "c.d" }] })),
    "edges: [e.f -> g.h]\n",
  );
});

test("a block's trace and key taps go with it", () => {
  const g =
    "boxes:\n  m:\n    blocks:\n      a: { block: t }\n      b: { block: t }\ntaps:\n  - { trace: a, record: true }\n  - { key: a/goal }\n  - { trace: b }\n  - { key: b/goal }\n";
  assert.equal(
    ok(remove(g, { nodes: ["a"], edges: [] })),
    "boxes:\n  m:\n    blocks:\n      b: { block: t }\ntaps:\n  - { trace: b }\n  - { key: b/goal }\n",
  );
});

test("what is left empty is still the right kind for fw check", () => {
  assert.equal(
    ok(
      remove(
        "boxes:\n  m:\n    blocks:\n      a: { driver: x }\nedges:\n  - a.b -> c.d\ntaps:\n  - { output: a.b }\n",
        { nodes: ["a"], edges: [] },
      ),
    ),
    "boxes:\n  m:\n    blocks: {}\nedges: []\ntaps: []\n",
  );
  assert.equal(
    ok(remove("boxes: { m: { blocks: { a: { driver: x }, b: { driver: x } } } }\n", { nodes: ["a"], edges: [] })),
    "boxes: { m: { blocks: { b: { driver: x } } } }\n",
  );
});

test("removing a URI or a resource", () => {
  const text =
    "boxes:\n  m:\n    resources:\n      r: { type: a/B }\n    blocks: {}\nresources:\n  q: { type: a/B }\nedges:\n  - config://a.yaml#/x -> b.p\n  - r -> b.q\n  - r.version -> b.v\n  - q -> b.w\ntaps:\n  - { resource: r, period: 1s }\n";
  assert.ok(!ok(remove(text, { nodes: ["config://a.yaml#/x"], edges: [] })).includes("config://"));
  const r = ok(remove(text, { nodes: ["r"], edges: [] }));
  assert.equal(
    r,
    "boxes:\n  m:\n    resources: {}\n    blocks: {}\nresources:\n  q: { type: a/B }\nedges:\n  - config://a.yaml#/x -> b.p\n  - q -> b.w\ntaps: []\n",
  );
  assert.ok(ok(remove(text, { nodes: ["q"], edges: [] })).includes("resources: {}\nedges"));
});

test("renaming finds the name as a whole, wherever it is an endpoint", () => {
  const text =
    "boxes:\n  m:\n    blocks:\n      a: { driver: x } # c\n      a_2: { driver: x }\n      b: { driver: x }\nedges:\n  - a.o -> [b.a, a_2.a]\n  - config://a.yaml#/a.x -> a.p\n  - { from: b.a, to: [a.q, x.a] }\n  - from: a.r\n    to: b.a\ntaps:\n  - { output: a.o }\n";
  assert.equal(
    ok(rename(text, "a", "z")),
    "boxes:\n  m:\n    blocks:\n      z: { driver: x } # c\n      a_2: { driver: x }\n      b: { driver: x }\nedges:\n  - z.o -> [b.a, a_2.a]\n  - config://a.yaml#/a.x -> z.p\n  - { from: b.a, to: [z.q, x.a] }\n  - from: z.r\n    to: b.a\ntaps:\n  - { output: z.o }\n",
  );
  assert.equal(ok(rename(text, "a", "a")), text);
  assert.match((rename(text, "a", "b") as { error: string }).error, /already/);
  assert.match((rename(text, "a", "1b") as { error: string }).error, /cannot be a name/);
  assert.match((rename(text, "a", "b c") as { error: string }).error, /cannot be a name/);
  assert.match((rename(text, "nope", "c") as { error: string }).error, /no 'nope'/);
  const resource =
    "resources:\n  r: { type: a/B }\nedges:\n  - r -> b.q\n  - r.version -> b.r\ntaps:\n  - { resource: r, period: 1s }\n";
  assert.equal(
    ok(rename(resource, "r", "s")),
    "resources:\n  s: { type: a/B }\nedges:\n  - s -> b.q\n  - s.version -> b.r\ntaps:\n  - { resource: s, period: 1s }\n",
  );
  // A tree's trace and key taps name the behavior block: block, block/key; another block's that begins alike stays
  const tree =
    'taps:\n  - { trace: bt, record: true }\n  - { key: bt/goal, publish: true }\n  - { key: "bt/x" }\n  - { trace: bt2 }\n  - { key: bt2/goal }\n';
  assert.equal(
    ok(
      rename(
        "boxes:\n  m:\n    blocks:\n      bt: { tree: t.xml }\n      bt2: { tree: u.xml }\n" + tree,
        "bt",
        "mission",
      ),
    ),
    "boxes:\n  m:\n    blocks:\n      mission: { tree: t.xml }\n      bt2: { tree: u.xml }\n" +
      'taps:\n  - { trace: mission, record: true }\n  - { key: mission/goal, publish: true }\n  - { key: "mission/x" }\n  - { trace: bt2 }\n  - { key: bt2/goal }\n',
  );
});

test("a name for a new block", () => {
  assert.equal(freshName("fw/Not", new Set()), "not_1");
  assert.equal(freshName("fw/Not", new Set(["not_1", "not_3"])), "not_2");
  assert.equal(freshName("ImagePub", new Set()), "image_pub_1");
  assert.equal(freshName("3d-map", new Set()), "b_3d_map_1");
});

test("the smallest change between two texts", () => {
  assert.equal(minimalChange("abc", "abc"), null);
  assert.deepEqual(minimalChange("abXc", "abYZc"), { start: 2, end: 3, text: "YZ" });
  assert.deepEqual(minimalChange("aaa", "aaaa"), { start: 3, end: 3, text: "a" });
  assert.deepEqual(minimalChange("aaaa", "aaa"), { start: 3, end: 4, text: "" });
});

const BOXES = `version: 1
boxes:
  sense:   # the sensors
    workers: 2
    blocks:
      cam:   { driver: stereo }   # left and right
      gate:
        algorithm: fw/Gate
        # stays with it
        init: { when: true }
    resources:
      map: { type: sample/Counts }
  act:
    blocks:
      motor: { driver: motor }
edges:
  - cam.left -> gate.in
  - gate.out -> motor.x
  - map -> gate.counts
taps:
  - { output: gate.out, publish: true }
`;

test("a new box has its own lines, and says what it cannot be", () => {
  assert.equal(ok(addBox(BOXES, "plan")), BOXES.replace("edges:", "  plan:\n    blocks: {}\nedges:"));
  assert.equal(ok(addBox("version: 1\n", "main")), "version: 1\nboxes:\n  main:\n    blocks: {}\n");
  assert.match((addBox(BOXES, "act") as { error: string }).error, /already/);
  assert.match((addBox(BOXES, "2x") as { error: string }).error, /cannot be a box's name/);
  assert.match((addBox(BOXES, "_x") as { error: string }).error, /cannot be a box's name/);
  const one = addBlock(ok(addBox(BOXES, "plan")), "plan", "p", "algorithm", "fw/Not");
  assert.ok(ok(one).includes("  plan:\n    blocks:\n      p: { algorithm: fw/Not }\n"));
});

test("a block from the palette may come with a new box, which must be new", () => {
  assert.ok(
    ok(addBlock(BOXES, "plan", "p", "algorithm", "fw/Not", true)).includes(
      "  plan:\n    blocks:\n      p: { algorithm: fw/Not }\n",
    ),
  );
  assert.match((addBlock(BOXES, "act", "p", "algorithm", "fw/Not", true) as { error: string }).error, /already/);
  assert.ok(
    ok(addResource(BOXES, "plan", "r", "type: x/Y", true)).includes(
      "  plan:\n    resources:\n      r: { type: x/Y }\n",
    ),
  );
});

test("renaming a box changes its key only", () => {
  assert.equal(ok(renameBox(BOXES, "act", "drive")), BOXES.replace("  act:", "  drive:"));
  assert.match((renameBox(BOXES, "act", "sense") as { error: string }).error, /already/);
  assert.match((renameBox(BOXES, "nope", "x") as { error: string }).error, /no box/);
  assert.equal(ok(renameBox(BOXES, "act", "act")), BOXES);
});

test("removing a box takes what is in it, with their edges and taps", () => {
  const after = ok(remove(BOXES, { nodes: [], edges: [], boxes: ["sense"] }));
  assert.equal(
    after,
    `version: 1
boxes:
  act:
    blocks:
      motor: { driver: motor }
edges: []
taps: []
`,
  );
  const last = ok(remove(after, { nodes: [], edges: [], boxes: ["act"] }));
  assert.ok(last.includes("boxes: {}"));
  assert.deepEqual(boxNames(last), []);
});

test("a move takes the entry's lines along, comments included, and nothing else changes", () => {
  const a = ok(moveToBox(BOXES, ["cam"], "act"));
  assert.ok(a.includes("      motor: { driver: motor }\n      cam:   { driver: stereo }   # left and right\n"));
  assert.ok(!a.split("act:")[0]!.includes("cam:"));
  const b = ok(moveToBox(BOXES, ["gate"], "act"));
  assert.ok(
    b.includes(
      "      motor: { driver: motor }\n      gate:\n        algorithm: fw/Gate\n        # stays with it\n        init: { when: true }\n",
    ),
  );
  assert.equal(
    ok(moveToBox(b, ["gate"], "sense")).split("\n").length,
    BOXES.split("\n").length,
    "and back: no lines lost",
  );
  // A resource goes to the box's resources, which may not exist yet
  const c = ok(moveToBox(BOXES, ["map"], "act"));
  assert.ok(c.includes("      motor: { driver: motor }\n    resources:\n      map: { type: sample/Counts }\n"));
  assert.ok(c.includes("    resources: {}\n"), c);
  // The last one out leaves the section the right kind, and the box stays
  const d = ok(moveToBox(BOXES, ["motor"], "sense"));
  assert.ok(d.includes("  act:\n    blocks: {}\n"), d);
  assert.deepEqual(boxNames(d), ["sense", "act"]);
  assert.equal(parse(d).boxes.length, 2);
  // Already there, or nowhere to go
  assert.equal(ok(moveToBox(BOXES, ["cam"], "sense")), BOXES);
  assert.match((moveToBox(BOXES, ["cam"], "nope") as { error: string }).error, /no box/);
  assert.match((moveToBox(BOXES, ["nope"], "act") as { error: string }).error, /no 'nope'/);
  // Several at once are one change
  const e = parse(ok(moveToBox(BOXES, ["cam", "gate", "map"], "act")));
  assert.deepEqual(
    e.blocks.map((x) => x.box),
    ["act", "act", "act"],
  );
  assert.equal(e.resources[0]!.box, "act");
});

test("a move between boxes written on one line", () => {
  const flow =
    "version: 1\nboxes: { a: { blocks: { x: { driver: d }, y: { driver: e } } }, b: { blocks: { z: { driver: f } } } }\n";
  const g = parse(ok(moveToBox(flow, ["x"], "b")));
  assert.deepEqual(
    g.blocks.map((b) => [b.id, b.box]),
    [
      ["y", "a"],
      ["z", "b"],
      ["x", "b"],
    ],
  );
  // Lines into a { } become one line
  const mixed = "boxes:\n  a:\n    blocks:\n      x:\n        driver: d\n  b:\n    blocks: { z: { driver: f } }\n";
  const m = ok(moveToBox(mixed, ["x"], "b"));
  assert.ok(m.includes("blocks: { z: { driver: f }, x: { driver: d } }"), m);
  // One line into lines keeps to one line
  const other =
    "boxes:\n  a:\n    blocks: { x: { driver: d }, y: { driver: e } }\n  b:\n    blocks:\n      z: { driver: f }\n";
  assert.ok(ok(moveToBox(other, ["x"], "b")).includes("      z: { driver: f }\n      x: { driver: d }\n"));
  // Boxes next to each other, the entry just above the new place
  const near =
    "boxes:\n  a:\n    blocks:\n      x: { driver: d }\n      y: { driver: e }\n  b:\n    blocks:\n      z: { driver: f }\n";
  assert.deepEqual(
    parse(ok(moveToBox(near, ["y"], "b"))).blocks.map((b) => [b.id, b.box]),
    [
      ["x", "a"],
      ["z", "b"],
      ["y", "b"],
    ],
  );
  const near2 = "boxes:\n  a:\n    blocks:\n      x: { driver: d }\n  b:\n    blocks:\n      z: { driver: f }\n";
  assert.deepEqual(
    parse(ok(moveToBox(near2, ["z"], "a"))).blocks.map((b) => [b.id, b.box]),
    [
      ["x", "a"],
      ["z", "a"],
    ],
  );
});

test("replacing changes the kind and the type, and nothing else on the line", () => {
  const text =
    HEAD +
    "      a: { driver: cam_live, threads: 2 }  # the camera\n      b:\n        algorithm: sink   # by hand\n        init: { x: 1 }\nedges:\n  - a.image -> b.image\n";
  const one = replaceBlock(text, "a", "ros", "cam_replay") as { text: string };
  assert.ok(one.text.includes("      a: { ros: cam_replay, threads: 2 }  # the camera\n"));
  const two = replaceBlock(text, "b", "driver", "cam_replay") as { text: string };
  assert.ok(two.text.includes("        driver: cam_replay   # by hand\n"));
  assert.ok(two.text.includes("        init: { x: 1 }\n"));
  assert.match((replaceBlock(text, "ghost", "driver", "x") as { error: string }).error, /no block 'ghost'/);
  assert.match(
    (replaceBlock(HEAD + "      a: {}\n", "a", "driver", "x") as { error: string }).error,
    /does not say what kind/,
  );
  assert.match((replaceBlock("a: [", "a", "driver", "x") as { error: string }).error, /not valid YAML/);
});

test("a dropped tree is written with its file, quoted only where YAML needs it", () => {
  assert.match(
    ok(addBlock(HEAD, "main", "nav", "tree", "trees/nav.tree.yaml")),
    /nav: \{ tree: trees\/nav\.tree\.yaml \}/,
  );
  assert.match(ok(addBlock(HEAD, "main", "odd", "tree", "a, b.tree.yaml")), /odd: \{ tree: "a, b\.tree\.yaml" \}/);
});

test("the details' ROS names and a resource's options: read from the file, an option set, changed and taken out", () => {
  const port = (name: string) => ({ name, type: "fw/Imu" }) as never;
  const block = (name: string, kind: string, more: object = {}) => ({
    name,
    kind,
    inputs: [],
    outputs: [],
    calls: [],
    serves: [],
    resources: [],
    ...more,
  });
  const manifest = {
    blocks: new Map<string, unknown>([
      ["nav_ros_out", block("nav_ros_out", "ros_output", { inputs: [port("pose"), port("map")] })],
      ["nav_reset_in", block("nav_reset_in", "ros_service_in")],
    ]),
    palette: [],
    btBuiltins: [],
    btBlocks: [],
    params: new Map(),
  } as never;
  const text = `version: 1
boxes:
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose } }
      reset: { ros: nav_reset_in, service: { name: /nav/reset } }
    resources:
      grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph:
        type: ekf_nav/PoseGraph
resources:
  db: { plugin: "data://db/run.txt", keep: 2 }
`;
  const g = parseGraph(text, manifest).graph!;
  assert.deepEqual(
    g.blocks.find((b) => b.id === "ros")!.ros!.map(({ map, key, value }) => [map, key, value]),
    [
      ["topics", "pose", "/nav/pose"],
      ["topics", "map", null],
    ],
  );
  assert.deepEqual(g.blocks.find((b) => b.id === "reset")!.ros, [
    { map: "service", key: "name", value: "/nav/reset" },
    { map: "service", key: "timeout", value: null },
    { map: "service", key: "max_inflight", value: null },
  ]);
  assert.deepEqual(
    parseGraph(text, null).graph!.blocks.find((b) => b.id === "ros")!.ros,
    [],
    "no manifest: what it needs is not known",
  );
  assert.deepEqual(g.resources.find((r) => r.id === "grid")!.options, {
    policy: "versioned",
    max_retained_tiles: "100000",
  });
  assert.deepEqual(g.resources.find((r) => r.id === "graph")!.options, {});
  assert.deepEqual(
    g.resources.find((r) => r.id === "db")!.options,
    { keep: "2" },
    "plugin: is the file, not an option",
  );

  const set = (t: string, ...a: [string, string, string | null]) => (setResourceKey(t, ...a) as { text: string }).text;
  let t = set(text, "graph", "store", "data://graph/graph.txt");
  assert.ok(t.includes('      graph:\n        type: ekf_nav/PoseGraph\n        store: "data://graph/graph.txt"\n'), t);
  t = set(t, "grid", "max_retained_tiles", "500");
  assert.ok(t.includes("grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 500 }"), t);
  t = set(set(t, "grid", "policy", null), "grid", "max_retained_tiles", null);
  assert.ok(t.includes("grid: { type: ekf_nav/Grid }"), t);
  t = set(t, "grid", "create_if_missing", "true");
  assert.ok(t.includes("grid: { type: ekf_nav/Grid, create_if_missing: true }"), t);
  t = set(t, "db", "backup_on_open", "true");
  assert.ok(t.includes('db: { plugin: "data://db/run.txt", keep: 2, backup_on_open: true }'), t);
  assert.equal(set(t, "grid", "keep", null), t, "taking out what is not written changes nothing");
  assert.match((setResourceKey(t, "nope", "keep", "1") as { error: string }).error, /no resource 'nope'/);
});

test("a ROS block's bindings are read, added to and changed in place, in either way of writing it", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  const HEAD = "version: 1\nboxes:\n  main:\n    blocks:\n";
  // Written on one line: a new map, then a key in it, then a change
  let text = HEAD + "      n: { ros: scan_in, topics: { scan: /scan } }  # kept\n";
  assert.deepEqual([...rosBoundOf(text, "n")!.topics], [["scan", "/scan"]]);
  text = ok(setRosKey(text, "n", "topics", "imu", "/imu,raw"));
  assert.equal(text, HEAD + '      n: { ros: scan_in, topics: { scan: /scan, imu: "/imu,raw" } }  # kept\n');
  text = ok(setRosKey(text, "n", "topics", "scan", "/front/scan"));
  assert.equal(text, HEAD + '      n: { ros: scan_in, topics: { scan: /front/scan, imu: "/imu,raw" } }  # kept\n');
  text = ok(setRosKey(text, "n", "service", "name", "/reset"));
  assert.equal(
    text,
    HEAD +
      '      n: { ros: scan_in, topics: { scan: /front/scan, imu: "/imu,raw" }, service: { name: /reset } }  # kept\n',
  );
  assert.deepEqual(rosBoundOf(text, "n")!.service, { name: "/reset", timeout: null });
  // Written on lines of its own
  text = HEAD + "      n:\n        ros: scan_in\n      m: { ros: x }\n";
  text = ok(setRosKey(text, "n", "topics", "scan", "/scan"));
  assert.equal(
    text,
    HEAD + "      n:\n        ros: scan_in\n        topics:\n          scan: /scan\n      m: { ros: x }\n",
  );
  text = ok(setRosKey(text, "n", "topics", "imu", "/imu"));
  assert.equal(
    text,
    HEAD +
      "      n:\n        ros: scan_in\n        topics:\n          scan: /scan\n          imu: /imu\n      m: { ros: x }\n",
  );
  assert.equal(rosBoundOf(text, "nothing"), null);
  assert.ok("error" in setRosKey(text, "nothing", "topics", "a", "/a"));
  // A topic written in full: bound to its topic, which changes in place; its stamp stays (diffbot's goal)
  text = HEAD + "      goal: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }\n";
  assert.deepEqual([...rosBoundOf(text, "goal")!.topics], [["goal", "/goal_pose"]]);
  text = ok(setRosKey(text, "goal", "topics", "goal", "/nav/goal"));
  assert.equal(
    text,
    HEAD + "      goal: { ros: goal_in, topics: { goal: { topic: /nav/goal, stamp: header_or_receive } } }\n",
  );
  text = HEAD + "      goal:\n        ros: goal_in\n        topics:\n          goal:\n            stamp: receive\n";
  assert.equal(rosBoundOf(text, "goal")!.topics.size, 0, "no topic in it: unset");
  text = ok(setRosKey(text, "goal", "topics", "goal", "/g"));
  assert.equal(
    text,
    HEAD +
      "      goal:\n        ros: goal_in\n        topics:\n          goal:\n            stamp: receive\n            topic: /g\n",
  );
  assert.deepEqual([...rosBoundOf(text, "goal")!.topics], [["goal", "/g"]]);
});

test("a ROS topic's options: each as the file writes it, with what applies where it says nothing", () => {
  const ros = (name: string, kind: string, ports: object, more: object = {}) =>
    [name, { name, kind, inputs: [], outputs: [], calls: [], serves: [], resources: [], ...ports, ros: more }] as const;
  const port = (name: string, type: string) => ({ name, type });
  const manifest = {
    blocks: new Map([
      ros("scan_in", "ros_input", { outputs: [port("scan", "sensor/Scan"), port("go", "std/Bool")] }),
      ros("pose_out", "ros_output", { inputs: [port("pose", "geo/PoseStamped"), port("cmd", "geo/Twist")] }),
      ros("tf_out", "ros_output", { inputs: [port("base", "geo/Tf")] }, { tf_output: true }),
      ros(
        "tf_in",
        "ros_input",
        { outputs: [port("tf_static", "tf/TF")] },
        { defaults: { tf_static: { topic: "/tf_static", qos: { depth: 100, durability: "transient_local" } } } },
      ),
    ]),
    stamped: new Map([
      ["sensor/Scan", true],
      ["std/Bool", false],
      ["geo/PoseStamped", true],
      ["geo/Twist", false],
    ]),
  } as never;
  const text = `${HEAD}      scan:
        ros: scan_in
        topics:
          scan: { topic: /scan, stamp: header_or_receive, qos: { reliability: best_effort, depth: 5 } }
          go: /go
      pose: { ros: pose_out, topics: { pose: /pose, cmd: { topic: /cmd, stamp: odd, qos: { depth: many } } } }
      tf: { ros: tf_out, topics: { base: { static: true } } }
      heard: { ros: tf_in }
`;
  const shown = (id: string, from = manifest) => parseGraph(text, from).graph!.blocks.find((b) => b.id === id)!.ros!;
  const nothing = { stamp: null, reliability: null, depth: null, durability: null };
  const without = { topic: null, reliability: "reliable", depth: 10, durability: "volatile" };
  assert.deepEqual(shown("scan"), [
    {
      map: "topics",
      key: "scan",
      value: "/scan",
      topic: {
        dir: "in",
        stamps: ["header", "header_or_receive", "receive"],
        written: { ...nothing, stamp: "header_or_receive", reliability: "best_effort", depth: 5 },
        without,
      },
    },
    { map: "topics", key: "go", value: "/go", topic: { dir: "in", stamps: ["receive"], written: nothing, without } },
  ]);
  assert.deepEqual(
    shown("pose").map((n) => [n.topic!.stamps, n.topic!.written.stamp, n.topic!.written.depth]),
    [
      [["envelope", "message"], null, null],
      [["message"], "odd", null],
    ],
    "a value that fw does not know is shown as it is",
  );
  assert.deepEqual(shown("tf"), [{ map: "topics", key: "base", value: null, tf: { static: true } }]);
  assert.deepEqual(shown("heard"), [
    {
      map: "topics",
      key: "tf_static",
      value: null,
      topic: {
        dir: "in",
        stamps: [], // its type is in no package's manifest: nothing is said of its header
        written: nothing,
        without: { topic: "/tf_static", reliability: "reliable", depth: 100, durability: "transient_local" },
      },
    },
  ]);
});

test("a ROS topic's options are set and taken out in place, and what says nothing more goes with the last one", () => {
  const lines = (...l: string[]) => HEAD + l.map((x) => `      ${x}\n`).join("");
  const set = (text: string, port: string, change: TopicChange) => ok(setTopicOptions(text, "n", port, change));
  // Written as its name alone: it becomes a map, and is one from then on
  const named = lines("n: { ros: scan_in, topics: { scan: /scan, go: /go } }  # kept");
  let text = set(named, "scan", { stamp: "receive" });
  assert.equal(text, lines("n: { ros: scan_in, topics: { scan: { topic: /scan, stamp: receive }, go: /go } }  # kept"));
  text = set(text, "scan", { reliability: "best_effort", depth: 5 });
  assert.equal(
    text,
    lines(
      "n: { ros: scan_in, topics: { scan: { topic: /scan, stamp: receive, qos: { reliability: best_effort, depth: 5 } }, go: /go } }  # kept",
    ),
  );
  text = set(text, "scan", { stamp: "header_or_receive", depth: null });
  assert.equal(
    text,
    lines(
      "n: { ros: scan_in, topics: { scan: { topic: /scan, stamp: header_or_receive, qos: { reliability: best_effort } }, go: /go } }  # kept",
    ),
  );
  text = set(text, "scan", { stamp: null, reliability: null, depth: null, durability: null });
  assert.equal(text, lines("n: { ros: scan_in, topics: { scan: { topic: /scan }, go: /go } }  # kept"));
  assert.equal(set(named, "scan", { reliability: null }), named, "nothing written to take out");
  // On lines of its own
  const block = ["n:", "  ros: scan_in", "  topics:", "    scan:", "      topic: /scan   # the front one"];
  text = set(lines(...block), "scan", { durability: "transient_local", depth: 1 });
  assert.equal(text, lines(...block, "      qos:", "        depth: 1", "        durability: transient_local"));
  assert.equal(set(text, "scan", { durability: null, depth: null }), lines(...block));
  // A TF output's port names no topic: it is written for static: alone
  const tf = lines("n: { ros: tf_out }", "m: { algorithm: X }");
  text = set(tf, "base", { static: true });
  assert.equal(text, lines("n: { ros: tf_out, topics: { base: { static: true } } }", "m: { algorithm: X }"));
  assert.equal(set(text, "base", { static: null }), tf);
  text = set(text, "arm", { static: true });
  assert.equal(
    set(text, "base", { static: null }),
    lines("n: { ros: tf_out, topics: { arm: { static: true } } }", "m: { algorithm: X }"),
  );
  assert.match((setTopicOptions(named, "n", "scan", { depth: 0 }) as { error: string }).error, /1 or more/);
  assert.match((setTopicOptions(named, "x", "scan", { depth: 2 }) as { error: string }).error, /no block 'x'/);

  // A service's: in its map, and service: goes with its last one
  const service = lines("n: { ros: reset_in, service: { name: /reset } }");
  const option = (t: string, key: "timeout" | "max_inflight", value: string | null) =>
    ok(setServiceOption(t, "n", key, value));
  text = option(option(service, "timeout", "2s"), "max_inflight", "4");
  assert.equal(text, lines("n: { ros: reset_in, service: { name: /reset, timeout: 2s, max_inflight: 4 } }"));
  text = option(text, "timeout", "500ms");
  assert.equal(
    option(text, "max_inflight", null),
    lines("n: { ros: reset_in, service: { name: /reset, timeout: 500ms } }"),
  );
});

test("what an mcap driver plays is read and changed in place: one recording or several, however it is written", () => {
  const HEAD = "version: 1\nboxes:\n  main:\n    blocks:\n";
  const play = (text: string, ...files: string[]) => ok(setPlayedFiles(text, "bag", files));
  const a = "bags://a.mcap";
  const b = "bags://b.mcap";
  let text = HEAD + "      bag: { driver: sense_bag }  # kept\n      m: { algorithm: X }\n";
  assert.deepEqual(rosBoundOf(text, "bag")!.files, []);
  text = play(text, a);
  assert.equal(
    text,
    HEAD + "      bag: { driver: sense_bag, file: bags://a.mcap }  # kept\n      m: { algorithm: X }\n",
  );
  assert.deepEqual(rosBoundOf(text, "bag")!.files, [a]);
  text = play(text, a, b);
  assert.ok(text.includes("      bag: { driver: sense_bag, file: [bags://a.mcap, bags://b.mcap] }  # kept\n"), text);
  assert.deepEqual(rosBoundOf(text, "bag")!.files, [a, b]);
  assert.ok(play(text, b).includes("      bag: { driver: sense_bag, file: bags://b.mcap }  # kept\n"), text);

  const block = (file: string) =>
    HEAD + `      bag:\n        driver: sense_bag\n${file}        topics: { imu: /imu }\n      m: { algorithm: X }\n`;
  const now = block("        file: bags://b.mcap\n");
  assert.equal(play(block("        file: bags://a.mcap\n"), b), now);
  assert.equal(play(block("        file:\n          - bags://a.mcap\n          - bags://c.mcap\n"), b), now);
  assert.equal(play(block("        file: []\n"), b), now);
  assert.equal(play(block("        file:\n"), b), now, "a key with no value yet");
  assert.equal(play(block("        file: ~\n"), b), now);
  const noted = play(block("        file: bags://a.mcap   # the first drive\n"), b);
  assert.ok(noted.includes("        file: bags://b.mcap   # the first drive\n"), noted);
  const listed = HEAD + "      bag:\n        driver: sense_bag\n      m: { algorithm: X }\n";
  assert.equal(
    play(listed, a, b),
    HEAD +
      "      bag:\n        driver: sense_bag\n        file: [bags://a.mcap, bags://b.mcap]\n      m: { algorithm: X }\n",
  );
  assert.ok("error" in setPlayedFiles(listed, "nothing", [a]));

  const manifest = {
    blocks: new Map([
      [
        "sense_bag",
        {
          name: "sense_bag",
          kind: "driver",
          inputs: [{ name: "params", type: "fw::ros::McapPlay", params: "fw::ros::McapPlay" }],
          outputs: [
            { name: "imu", type: "sensor_msgs/msg/Imu" },
            { name: "fix", type: "sensor_msgs/msg/NavSatFix" },
          ],
          calls: [],
          serves: [],
          resources: [],
        },
      ],
    ]),
    palette: [],
    btBuiltins: [],
    btBlocks: [],
    params: new Map(),
  } as never;
  const shown = (file: string) => parseGraph(block(file), manifest).graph!.blocks.find((x) => x.id === "bag")!.ros;
  assert.deepEqual(shown("        file: [bags://a.mcap, bags://b.mcap]\n"), [
    { map: "file", key: "file", value: "bags://a.mcap, bags://b.mcap" },
    { map: "topics", key: "imu", value: "/imu" },
    { map: "topics", key: "fix", value: null },
  ]);
  assert.equal(shown("")![0]!.value, null, "no recording yet: shown as not set");
});

test("the sim time an mcap driver needs goes near the top once, and a false one is turned round", () => {
  const timed = (text: string) => ok(setSimTime(text));
  const rest = "boxes:\n  main:\n    blocks: {}\n";
  const done = `version: 1\nros_distro: humble  # here\nuse_sim_time: true\n${rest}`;
  assert.equal(timed(`version: 1\nros_distro: humble  # here\n${rest}`), done);
  assert.equal(timed(done), done);
  assert.equal(timed(done.replace("use_sim_time: true", "use_sim_time: false")), done);
  assert.equal(timed(`version: 1\n${rest}`), `version: 1\nuse_sim_time: true\n${rest}`);
  assert.equal(timed(rest), `${rest}use_sim_time: true\n`);
  assert.ok("error" in setSimTime(`use_sim_time: [true]\n${rest}`));
});

test("use_sim_time turned off is taken out: off is the default", () => {
  const off = (text: string) => ok(setSimTime(text, false));
  const head = "version: 1\nros_distro: humble  # here\n";
  const rest = "boxes:\n  main:\n    blocks: {}\n";
  assert.equal(off(`${head}use_sim_time: true\n${rest}`), head + rest);
  assert.equal(off(`${head}use_sim_time: false\n${rest}`), head + rest);
  assert.equal(off(head + rest), head + rest, "nothing written: nothing to take out");
  assert.equal(off(ok(setSimTime(head + rest))), head + rest, "on, then off");
});

test("on_error is set from the panel: report is taken out, and the restart keys go with anything but restart", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  const HEAD = "version: 1\nboxes:\n  main:\n    blocks:\n";
  let text = HEAD + "      imu: { algorithm: Imu }  # kept\n";
  text = ok(setOnError(text, "imu", "stop_box"));
  assert.equal(text, HEAD + "      imu: { algorithm: Imu, on_error: stop_box }  # kept\n");
  text = ok(setOnError(text, "imu", "restart", "2s"));
  assert.equal(text, HEAD + "      imu: { algorithm: Imu, on_error: restart, restart_backoff: 2s }  # kept\n");
  text = ok(setOnError(text, "imu", "restart", "500ms"));
  assert.equal(text, HEAD + "      imu: { algorithm: Imu, on_error: restart, restart_backoff: 500ms }  # kept\n");
  text = ok(setOnError(text, "imu", "report"));
  assert.equal(text, HEAD + "      imu: { algorithm: Imu }  # kept\n");
  assert.ok("error" in setOnError(text, "imu", "restart"));
  assert.ok("error" in setOnError(text, "nothing", "stop_box"));
  // Written on lines of its own: max_restarts stays with restart, and goes with stop_box
  text =
    HEAD +
    "      imu:\n        driver: imu\n        on_error: restart\n        restart_backoff: 2s\n        max_restarts: 3\n      m: { algorithm: x }\n";
  text = ok(setOnError(text, "imu", "restart", "1s"));
  assert.equal(
    text,
    HEAD +
      "      imu:\n        driver: imu\n        on_error: restart\n        restart_backoff: 1s\n        max_restarts: 3\n      m: { algorithm: x }\n",
  );
  text = ok(setOnError(text, "imu", "stop_box"));
  assert.equal(text, HEAD + "      imu:\n        driver: imu\n        on_error: stop_box\n      m: { algorithm: x }\n");
  // The graph shows it
  const g = parseGraph(
    HEAD + "      imu: { algorithm: Imu, on_error: restart, restart_backoff: 2s }\n      r: { ros: scan_in }\n",
  ).graph!;
  const imu = g.blocks.find((b) => b.id === "imu")!;
  assert.deepEqual([imu.onError, imu.restartBackoff, imu.canRestart], ["restart", "2s", true]);
  const r = g.blocks.find((b) => b.id === "r")!;
  assert.deepEqual([r.onError, r.canRestart], [null, false]);
});

test("a tap's switches are written in taps:, and recording sets the box's tap_record", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  const HEAD =
    "version: 1\nboxes:\n  main:\n    blocks:\n      imu: { driver: x }\n      bt: { tree: m.xml }\n    resources:\n      grid: { type: g/G }\nedges: []\n";
  // No taps: yet; recording adds tap_record to the box, then the list at the end
  let text = ok(setTap(HEAD, "output", "imu.imu", "record", true));
  assert.equal(
    text,
    HEAD.replace("      grid: { type: g/G }\n", "      grid: { type: g/G }\n    tap_record: true\n") +
      "taps:\n  - { output: imu.imu, record: true }\n",
  );
  assert.deepEqual(tapsOf(text), {
    taps: [{ kind: "output", ref: "imu.imu", record: true, publish: false, period: null }],
    recording: ["main"],
  });
  // The other switch goes in the same item; turning one off takes its key out, both off takes the item out
  text = ok(setTap(text, "output", "imu.imu", "publish", true));
  assert.match(text, /- \{ output: imu\.imu, record: true, publish: true \}\n$/);
  text = ok(setTap(text, "output", "imu.imu", "record", false));
  assert.match(text, /- \{ output: imu\.imu, publish: true \}\n$/);
  // A resource tap gets the period asked for; a trace tap goes on its block
  text = ok(setTap(text, "resource", "grid", "publish", true, "5s"));
  text = ok(setTap(text, "trace", "bt", "record", true));
  assert.match(
    text,
    /  - \{ output: imu\.imu, publish: true \}\n  - \{ resource: grid, period: 5s, publish: true \}\n  - \{ trace: bt, record: true \}\n$/,
  );
  text = ok(setTap(text, "output", "imu.imu", "publish", false));
  text = ok(setTap(text, "resource", "grid", "publish", false));
  text = ok(setTap(text, "trace", "bt", "record", false));
  assert.match(text, /taps: \[\]\n$/);
  assert.equal((text.match(/tap_record: true/g) ?? []).length, 1); // set once, and left: other taps may need it
  // Written between [ ]: it stays so
  text = ok(
    setTap(
      "version: 1\nboxes:\n  main: { tap_record: false, blocks: { imu: { driver: x } } }\ntaps: [{ output: imu.a, publish: true }]\n",
      "output",
      "imu.b",
      "record",
      true,
    ),
  );
  assert.equal(
    text,
    "version: 1\nboxes:\n  main: { tap_record: true, blocks: { imu: { driver: x } } }\ntaps: [{ output: imu.a, publish: true }, { output: imu.b, record: true }]\n",
  );
  assert.ok("error" in setTap(HEAD, "output", "nothing.x", "record", true));
});

test("a tap inside a sub-graph instance (<instance>/<block>...): written on the instance's box, renamed and removed with it", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  const HEAD =
    "version: 1\nboxes:\n  vision:\n    blocks:\n      slam: { subgraph: pkg://orb/slam.subgraph.yaml }\nedges: []\n";
  let text = ok(setTap(HEAD, "output", "slam/tracking.pose", "record", true));
  assert.equal(
    text,
    HEAD.replace("edges: []\n", "    tap_record: true\nedges: []\n") +
      "taps:\n  - { output: slam/tracking.pose, record: true }\n",
  );
  text = ok(setTap(text, "trace", "slam/tracking", "record", true));
  assert.deepEqual(
    tapsOf(text).taps.map((t) => [t.kind, t.ref]),
    [
      ["output", "slam/tracking.pose"],
      ["trace", "slam/tracking"],
    ],
  );
  const renamed = ok(rename(text, "slam", "vo"));
  assert.match(
    renamed,
    /- \{ output: vo\/tracking\.pose, record: true \}\n  - \{ trace: vo\/tracking, record: true \}\n$/,
  );
  assert.match(ok(remove(text, { nodes: ["slam"], edges: [] })), /taps: \[\]\n$/);
  // A probe: the instance's set of taps by name, written as one item
  text = ok(setTap(HEAD, "probe", "slam/tracking", "record", true));
  assert.match(text, /taps:\n  - \{ probe: slam\/tracking, record: true \}\n$/);
  assert.deepEqual(tapsOf(text).taps, [
    { kind: "probe", ref: "slam/tracking", record: true, publish: false, period: null },
  ]);
  assert.match(ok(rename(text, "slam", "vo")), /- \{ probe: vo\/tracking, record: true \}\n$/);
  assert.match(ok(remove(text, { nodes: ["slam"], edges: [] })), /taps: \[\]\n$/);
  // A key of an inner behavior block, from its tree's view: <instance>/<block>/<key>
  text = ok(setTap(HEAD, "key", "slam/tracking/state", "publish", true));
  assert.deepEqual(tapsOf(text).taps, [
    { kind: "key", ref: "slam/tracking/state", record: false, publish: true, period: null },
  ]);
  assert.match(ok(rename(text, "slam", "vo")), /- \{ key: vo\/tracking\/state, publish: true \}\n$/);
  assert.match(ok(remove(text, { nodes: ["slam"], edges: [] })), /taps: \[\]\n$/);
});

// A box's workers from the canvas
test("setBoxKey writes, changes and takes out a box's workers", () => {
  const text =
    "boxes:\n  slam:\n    blocks:\n      a: { algorithm: x }\n  io:\n    workers: 1  # one\n    blocks: {}\n";
  const added = setBoxKey(text, "slam", "workers", "6");
  assert.ok(!("error" in added));
  assert.equal((parseYaml(added.text) as { boxes: { slam: { workers: number } } }).boxes.slam.workers, 6);
  const changed = setBoxKey(text, "io", "workers", "3");
  assert.ok(
    !("error" in changed) && changed.text.includes("    workers: 3  # one\n"),
    "error" in changed ? changed.error : changed.text,
  );
  const gone = setBoxKey(text, "io", "workers", null);
  assert.ok(!("error" in gone) && !gone.text.includes("workers"), "error" in gone ? gone.error : gone.text);
  assert.match((setBoxKey(text, "nope", "workers", "2") as { error: string }).error, /no box 'nope'/);
});

// A comment in a { } runs to the end of its line: lines joined around it lose what follows, and the file no longer reads
test("a move keeps the comments of what it moves, and never joins a line that has one", () => {
  const head = "version: 1\nboxes:\n  a:\n    blocks:\n";
  const flowB = "  b:\n    blocks: { x: { algorithm: X } }\n";
  const blockB = "  b:\n    blocks:\n      x: { algorithm: X }\n";
  const moved = (text: string) => {
    const t = ok(moveToBox(text, ["pid"], "b"));
    const g = parseYaml(t) as { boxes: Record<string, { blocks: Record<string, unknown> }> };
    assert.deepEqual(g.boxes.b!.blocks.pid, { algorithm: "Pid", params: "config://pid.yaml" }, t);
    assert.ok(!("pid" in g.boxes.a!.blocks), t);
    return t;
  };
  const pidLines = "      pid:\n        algorithm: Pid   # the wheel loop\n        params: config://pid.yaml\n";
  const pidFlow = "      pid: { algorithm: Pid,   # the wheel loop\n             params: config://pid.yaml }\n";
  // Into a box written on one line: written as lines, from lines or from a { } over lines
  for (const pid of [pidLines, pidFlow])
    assert.match(moved(head + pid + "      y: { algorithm: Y }\n" + flowB), /# the wheel loop\n/);
  // Out of a box written on one line, over lines
  const fromFlow =
    "version: 1\nboxes:\n  a:\n    blocks: { pid: { algorithm: Pid,  # loop\n      params: config://pid.yaml }, y: { algorithm: Y } }\n" +
    blockB;
  assert.match(moved(fromFlow), /# loop\n/);
  // What follows it on its line, and the comment lines right above it
  const after = moved(
    head +
      "      pid: { algorithm: Pid, params: config://pid.yaml }   # the wheel loop\n      y: { algorithm: Y }\n" +
      flowB,
  );
  assert.match(after, /# the wheel loop\n/);
  for (const b of [flowB, blockB]) {
    const t = moved(
      head +
        "      y: { algorithm: Y }\n      # the wheel loop\n      # PI only\n      pid: { algorithm: Pid, params: config://pid.yaml }\n" +
        b,
    );
    assert.match(t.split("  b:")[1]!, /# the wheel loop\n\s*# PI only\n\s*pid:/, t);
    assert.ok(!t.split("  b:")[0]!.includes("#"), t);
  }
  // A comment with a blank line under it is about more than the block: it stays
  const header = moved(
    head +
      "      # sensors\n\n      pid: { algorithm: Pid, params: config://pid.yaml }\n      y: { algorithm: Y }\n" +
      blockB,
  );
  assert.ok(header.split("  b:")[0]!.includes("# sensors"), header);
});

test("taking items out of a { } written over lines keeps the comments of the ones that stay", () => {
  const g = (b: string) => `version: 1\nboxes:\n  a:\n    blocks: ${b}\n`;
  const blocks = (t: string) => (parseYaml(t) as { boxes: { a: { blocks: Record<string, unknown> } } }).boxes.a.blocks;
  const three = g(
    "{ x: { algorithm: X },  # the camera\n      pid: { algorithm: Pid },  # the loop\n      y: { algorithm: Y } }",
  );
  const a = ok(remove(three, { nodes: ["pid"], edges: [] }));
  assert.deepEqual(Object.keys(blocks(a)), ["x", "y"], a);
  assert.match(a, /# the camera\n/);
  assert.ok(!a.includes("# the loop"), a);
  const b = ok(remove(three, { nodes: ["pid", "y"], edges: [] }));
  assert.deepEqual(Object.keys(blocks(b)), ["x"], b);
  assert.match(b, /# the camera\n/);
  assert.equal(ok(remove(three, { nodes: ["x", "pid", "y"], edges: [] })), g("{}"));
});

test("an input's queue: written in the block's queue:, its depth and its policy apart, and taken out", () => {
  const B = "boxes:\n  main:\n    blocks:\n";
  const a = (rest: string) => `${B}      a: { algorithm: x${rest} }   # mine\n`;
  const set = (text: string, queue: Parameters<typeof setQueue>[3], port = "i") => ok(setQueue(text, "a", port, queue));
  assert.equal(set(a(""), { depth: 4 }), a(", queue: { i: 4 }"));
  assert.equal(set(a(""), { depth: 4, policy: null }), a(", queue: { i: 4 }"), "its block's policy is not written");
  assert.equal(set(a(""), { depth: 4, policy: "drop_newest" }), a(", queue: { i: { depth: 4, policy: drop_newest } }"));
  // What is left out stays as written
  const both = a(", queue: { i: { depth: 4, policy: drop_newest }, j: 2 }");
  assert.equal(set(both, { depth: 9 }), a(", queue: { i: { depth: 9, policy: drop_newest }, j: 2 }"));
  assert.equal(set(both, { depth: 4, policy: null }), a(", queue: { i: { depth: 4 }, j: 2 }"));
  assert.equal(
    set(both, { depth: 4, policy: "drop_oldest" }),
    a(", queue: { i: { depth: 4, policy: drop_oldest }, j: 2 }"),
  );
  // A depth alone, as the short form has it
  const short = a(", queue: { i: 4 }");
  assert.equal(set(short, { depth: 2 }), a(", queue: { i: 2 }"));
  assert.equal(set(short, { depth: 4, policy: "drop_newest" }), a(", queue: { i: { depth: 4, policy: drop_newest } }"));
  assert.equal(set(short, { depth: 2 }, "j"), a(", queue: { i: 4, j: 2 }"));
  // Taken out, and queue: with its last input
  assert.equal(set(both, null), a(", queue: { j: 2 }"));
  assert.equal(set(short, null), a(""));
  assert.equal(set(a(""), null), a(""));
  const lines = `${B}      a:\n        algorithm: x\n        queue:\n          # why\n          i:\n            depth: 4   # items\n`;
  assert.equal(
    set(lines, { depth: 8, policy: "drop_newest" }),
    lines.replace("4   # items", "8   # items\n            policy: drop_newest"),
  );
  for (const depth of [0, -1, 1.5, Number.NaN])
    assert.ok("error" in setQueue(a(""), "a", "i", { depth }), String(depth));
  assert.ok("error" in setQueue(a(""), "nope", "i", { depth: 1 }), "no such block");
  assert.ok("error" in setQueue(a(", queue: 3"), "a", "i", { depth: 1 }), "queue: is not a map");
});

test("a connection's QoS: in place, out of a list of targets, and taken out", () => {
  const ok = (r: EditResult) => {
    if ("error" in r) throw new Error(r.error);
    return r.text;
  };
  const rel = { reliability: "reliable" as const, depth: 8 };
  const none = { reliability: null, depth: null };
  assert.equal(
    ok(setEdgeQos("edges:\n  - a.o -> b.i   # mine\n", "a.o", "b.i", rel)),
    "edges:\n  - { from: a.o, to: b.i, qos: { reliability: reliable, depth: 8 } }   # mine\n",
  );
  assert.equal(
    ok(
      setEdgeQos("edges:\n  - from: a.o\n    to: b.i\n    link: ros\n", "a.o", "b.i", { reliability: null, depth: 4 }),
    ),
    "edges:\n  - from: a.o\n    to: b.i\n    link: ros\n    qos: { depth: 4 }\n",
  );
  const set = "edges:\n  - { from: a.o, to: b.i, qos: { depth: 4 } }\n";
  assert.equal(
    ok(setEdgeQos(set, "a.o", "b.i", rel)),
    "edges:\n  - { from: a.o, to: b.i, qos: { reliability: reliable, depth: 8 } }\n",
  );
  assert.equal(ok(setEdgeQos(set, "a.o", "b.i", none)), "edges:\n  - { from: a.o, to: b.i }\n");
  // A field left out stays as written; null takes that one out
  assert.equal(
    ok(setEdgeQos(set, "a.o", "b.i", { reliability: "best_effort" })),
    "edges:\n  - { from: a.o, to: b.i, qos: { reliability: best_effort, depth: 4 } }\n",
  );
  const both = "edges:\n  - { from: a.o, to: b.i, qos: { reliability: reliable, depth: 4 } }\n";
  assert.equal(
    ok(setEdgeQos(both, "a.o", "b.i", { depth: null })),
    "edges:\n  - { from: a.o, to: b.i, qos: { reliability: reliable } }\n",
  );
  assert.equal(ok(setEdgeQos("edges:\n  - a.o -> b.i\n", "a.o", "b.i", none)), "edges:\n  - a.o -> b.i\n");
  // One of several: its own edge; the others as they were
  const list = ok(setEdgeQos("edges:\n  - a.o -> [b.i, c.i]\n", "a.o", "c.i", rel));
  assert.deepEqual(parseYaml(list), {
    edges: ["a.o -> [b.i]", { from: "a.o", to: "c.i", qos: { reliability: "reliable", depth: 8 } }],
  });
  const linked = ok(
    setEdgeQos("edges:\n  - { from: a.o, to: [b.i, c.i], link: shm, qos: { depth: 2 } }\n", "a.o", "b.i", none),
  );
  assert.deepEqual(parseYaml(linked), {
    edges: [
      { from: "a.o", to: ["c.i"], link: "shm", qos: { depth: 2 } },
      { from: "a.o", to: "b.i", link: "shm" },
    ],
  });
  assert.equal(
    ok(setEdgeQos("edges: [a.o -> b.i]\n", "a.o", "b.i", rel)),
    "edges: [{ from: a.o, to: b.i, qos: { reliability: reliable, depth: 8 } }]\n",
  );
  assert.ok("error" in setEdgeQos("edges:\n  - a.o -> b.i\n", "a.o", "x.i", rel), "no such edge");
  assert.ok(
    "error" in setEdgeQos("edges:\n  - a.o -> b.i\n", "a.o", "b.i", { reliability: null, depth: 0 }),
    "depth 1 or more",
  );
});
