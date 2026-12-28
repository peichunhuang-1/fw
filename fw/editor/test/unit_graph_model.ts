// A graph file as the canvas has it: what is read of it, and where its nodes go when the layout does not say
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { emptyGraphText } from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";
import { readManifest } from "../src/manifest";
import { HEAD, parse } from "./support";

const names = (ports: { name: string }[]) => ports.map((p) => p.name);

test("an empty graph has the required project and box structure", () => {
  const graph = parse(emptyGraphText("jazzy"));
  assert.deepEqual(graph.boxes, ["main"]);
  assert.deepEqual(graph.blocks, []);
  assert.deepEqual(graph.edges, []);
});

test("all three ways of writing an edge", () => {
  const g = parse(
    HEAD +
      `      a: { driver: cam }
      b: { algorithm: fw/Not }
      c: { algorithm: fw/Not }
edges:
  - a.out -> b.x
  - a.out -> [b.y, c.x]
  - { from: b.out, to: c.y, qos: { depth: 1 } }
  - { from: b.out, to: [c.z] }
`,
  );
  assert.deepEqual(
    g.edges.map((e) => e.id),
    ["a.out -> b.x", "a.out -> b.y", "a.out -> c.x", "b.out -> c.y", "b.out -> c.z"],
  );
  const b = g.blocks.find((x) => x.id === "b")!;
  assert.deepEqual([b.kind, b.type, b.box], ["algorithm", "fw/Not", "main"]);
  assert.deepEqual([names(b.inputs), names(b.outputs)], [["x", "y"], ["out"]]);
});

test("a URI is one node with no port, and its text stays whole", () => {
  const g = parse(
    HEAD +
      `      a: { algorithm: fw/Not }
edges:
  - config://cam.yaml#/left.x -> a.params
  - a.out -> out://logs/a.mcap
`,
  );
  assert.deepEqual(
    g.uris.map((u) => u.id),
    ["config://cam.yaml#/left.x", "out://logs/a.mcap"],
  );
  assert.equal(g.edges[0]!.source, "config://cam.yaml#/left.x");
  assert.equal(g.edges[0]!.sourcePort, null);
  assert.equal(g.edges[0]!.targetPort, "params");
});

test("an edge to something not in the file is left to fw check", () => {
  const g = parse(
    HEAD + "      a: { algorithm: fw/Not }\nedges:\n  - a.out -> ghost.in\n  - no arrow\n  - { from: 1 }\n",
  );
  assert.deepEqual(g.edges, []);
  assert.deepEqual(g.blocks[0]!.outputs, []);
});

test("text that is valid YAML but not yet a graph shows what there is", () => {
  assert.deepEqual(parse("").blocks, []);
  assert.deepEqual(parse("just text").blocks, []);
  assert.deepEqual(parse("boxes: 3\nedges: {}\n").edges, []);
  assert.equal(parse("boxes: { m: { blocks: { a: 1 } } }\n").blocks[0]!.kind, "");
});

test("a YAML error is an error, not an empty graph", () => {
  const r = parseGraph("a: [\n");
  assert.equal(r.graph, null);
  assert.ok(r.error);
});

test("columns follow the flow, and a cycle still ends", () => {
  const g = parse(
    HEAD +
      `      a: { algorithm: x }
      b: { algorithm: x }
      c: { algorithm: x }
      d: { algorithm: x }
edges:
  - a.o -> b.i
  - b.o -> c.i
  - a.o -> c.j
  - c.o -> b.j
`,
  );
  const x = (id: string) => g.blocks.find((b) => b.id === id)!.x;
  assert.equal(x("a"), 0);
  assert.equal(x("d"), 0);
  assert.ok(x("b") > x("a") && x("c") > x("b"));
  const firstColumn = g.blocks.filter((b) => b.x === 0);
  assert.notEqual(firstColumn[0]!.y, firstColumn[1]!.y);
});

test("a column changes order when that crosses fewer edges", () => {
  const g = parse(
    HEAD +
      `      a: { algorithm: x }
      b: { algorithm: x }
      y: { algorithm: x }
      z: { algorithm: x }
edges:
  - a.o -> z.i
  - b.o -> y.i
`,
  );
  const y = (id: string) => g.blocks.find((b) => b.id === id)!.y;
  assert.ok(y("a") < y("b"), "the first column stays in file order");
  assert.ok(y("z") < y("y"), "z goes up to a");
});

test("a column keeps file order when nothing crosses, even if another order would look as good", () => {
  const g = parse(
    HEAD +
      `      a: { algorithm: x }
      y: { algorithm: x }
      z: { algorithm: x }
edges:
  - a.o -> y.i
  - a.o -> z.i
`,
  );
  const y = (id: string) => g.blocks.find((b) => b.id === id)!.y;
  assert.ok(y("y") < y("z"));
});

test("a port's height counts when ordering, not only the node's", () => {
  const g = parse(
    HEAD +
      `      a: { algorithm: x }
      b: { algorithm: x }
      y: { algorithm: x }
      z: { algorithm: x }
edges:
  - a.o -> z.i
  - b.o -> y.i
  - a.p -> z.j
`,
  );
  const y = (id: string) => g.blocks.find((b) => b.id === id)!.y;
  assert.ok(y("z") < y("y"));
});

test("ordering leaves alone what the layout places, and a cycle does not stop it", () => {
  const text =
    HEAD +
    `      a: { algorithm: x }
      b: { algorithm: x }
      y: { algorithm: x }
      z: { algorithm: x }
edges:
  - a.o -> z.i
  - b.o -> y.i
  - z.o -> a.j
`;
  const placed = parseGraph(text, null, { y: { x: 300, y: 0 }, z: { x: 300, y: 200 } }).graph!;
  const at = (id: string) => placed.blocks.find((b) => b.id === id)!;
  assert.deepEqual([at("y").y, at("z").y], [0, 200], "as the layout says, crossing or not");
  const free = parse(text);
  assert.equal(new Set(free.blocks.map((b) => `${b.x},${b.y}`)).size, 4, "every node gets a place of its own");
});

// A new block of a band with nodes in place went on a node of another band beside it (controller over tf)
test("a new node goes clear of the nodes of other bands in its column", () => {
  const text = `boxes:
  control:
    blocks:
      goal: { algorithm: x }
      controller: { algorithm: x }
  io:
    blocks:
      tf: { algorithm: x }
edges:
  - goal.o -> controller.i
`;
  const placed = parseGraph(text, null, { goal: { x: 0, y: 100 }, tf: { x: 300, y: 100 } }).graph!;
  const at = (id: string) => placed.blocks.find((b) => b.id === id)!;
  assert.equal(at("controller").x, 300);
  assert.ok(at("controller").y > at("tf").y + 56, `controller at y ${at("controller").y}, tf at ${at("tf").y}`);
});

test("only the columns inside a band change: bands stay in file order", () => {
  const g = parse(`boxes:
  p:
    blocks:
      a: { driver: d }
      b: { driver: d }
  q:
    blocks:
      y: { algorithm: e }
      z: { algorithm: e }
edges:
  - a.o -> z.i
  - b.o -> y.i
`);
  const y = (id: string) => g.blocks.find((b) => b.id === id)!.y;
  assert.ok(y("z") < y("y"), "ordered");
  assert.ok(Math.max(y("a"), y("b")) < Math.min(y("y"), y("z")), "still below the first band");
});

test("a graph of only a cycle gets places too", () => {
  const g = parse(
    HEAD + "      a: { algorithm: x }\n      b: { algorithm: x }\nedges:\n  - a.o -> b.i\n  - b.o -> a.i\n",
  );
  assert.notEqual(g.blocks[0]!.x, g.blocks[1]!.x);
});

test("each box gets a band: frames do not overlap, the columns still follow the flow", () => {
  const g = parse(`boxes:
  p:
    blocks:
      a: { driver: d }
      b: { algorithm: e }
  q:
    blocks:
      c: { algorithm: f }
      d: { algorithm: g }
edges:
  - a.o -> b.i
  - b.o -> c.i
  - c.o -> d.i
  - config://x.yaml -> a.params
`);
  const at = (id: string) => [...g.blocks, ...g.uris].find((n) => n.id === id)!;
  assert.ok(at("a").x < at("b").x && at("b").x < at("c").x && at("c").x < at("d").x, "columns");
  assert.ok(at("config://x.yaml").y < at("a").y, "URIs on top");
  assert.ok(at("c").y >= at("a").y + 100, "a band of its own");
  assert.equal(at("c").y, at("d").y);
  assert.deepEqual(
    g.edges.map((e) => e.crossesBoxes),
    [false, true, false, false],
  );
});

test("a new node stays in its box's band when the others are placed", () => {
  const text =
    "boxes:\n  p:\n    blocks:\n      a: { driver: d }\n      n: { driver: e }\n  q:\n    blocks:\n      b: { driver: f }\n";
  const r = parseGraph(text, null, { a: { x: 0, y: 0 }, b: { x: 0, y: 500 } });
  const n = r.graph!.blocks.find((x) => x.id === "n")!;
  assert.ok(n.y > 0 && n.y < 500, `below a, above b: ${n.y}`);
});

test("only blocks in two boxes count as crossing; a block's handlers come from the manifest", () => {
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "x",
              kind: "algorithm",
              inputs: [],
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
              handlers: [
                {
                  name: "on_a",
                  kind: "data",
                  triggers: ["a"],
                  uses: [{ port: "b", optional: true }],
                  emits: ["o"],
                  calls: [],
                  resources: [],
                },
              ],
              options: { reentrant: true, threads: 3 },
            },
          ],
        },
      ],
    }),
  );
  assert.ok(typeof m !== "string");
  const g = parseGraph(
    "boxes:\n  p:\n    blocks:\n      a: { algorithm: x }\n      b: { algorithm: x, threads: 5 }\nedges:\n  - config://c.yaml -> a.i\n",
    m,
  ).graph!;
  assert.equal(g.edges[0]!.crossesBoxes, false);
  assert.equal(g.blocks[0]!.threads, 3);
  assert.equal(g.blocks[1]!.threads, 5, "the graph's override");
  assert.equal(g.blocks[0]!.reentrant, true);
  assert.deepEqual(g.blocks[0]!.handlers[0]!.uses, [{ port: "b", optional: true }]);
});

test("resources are nodes, whichever box or none, and only what fits one is an edge to it", () => {
  const g = parse(`boxes:
  m:
    resources:
      r: { type: a/B }
      f: { plugin: data://x.db }
    blocks:
      a: { algorithm: x }
resources:
  q: { type: a/C }
edges:
  - r -> a.p
  - r.version -> a.v
  - f -> a.f
  - f.version -> a.nope
  - r.other -> a.nope
  - a.o -> r
  - a -> a.nope
`);
  assert.deepEqual(
    g.resources.map((r) => [r.id, r.box, r.type, r.version]),
    [
      ["r", "m", "a/B", true],
      ["f", "m", "fw/File", false],
      ["q", null, "a/C", true],
    ],
  );
  assert.deepEqual(
    g.edges.map((e) => e.id),
    ["r -> a.p", "r.version -> a.v", "f -> a.f"],
  );
  assert.equal(g.edges[0]!.sourcePort, null);
  assert.equal(g.edges[1]!.sourcePort, "version");
  assert.deepEqual(g.boxes, ["m"]);
});

test("the layout places what it names, and the rest goes below it", () => {
  const r = parseGraph(
    HEAD + "      a: { algorithm: x }\n      b: { algorithm: x }\n      c: { algorithm: x }\n",
    null,
    { a: { x: 0, y: 500 }, zzz: { x: 9, y: 9 } },
  );
  const pos = new Map(r.graph!.blocks.map((b) => [b.id, [b.x, b.y]]));
  assert.deepEqual(pos.get("a"), [0, 500]);
  assert.equal(pos.get("b")![0], 0);
  assert.ok(pos.get("b")![1]! > 500);
  assert.ok(pos.get("c")![1]! > pos.get("b")![1]!);
});

// The fixture ekf_nav (once the tutorial's example) as it is: robot://<robot>/hardware lines from the robot node, which the layout places on its own
test("every ekf_nav graph parses and is placed, with no layout file", () => {
  const graphs = path.resolve(__dirname, "../../../tests/fixtures/ekf_nav/graphs");
  for (const f of fs.readdirSync(graphs).filter((n) => n.endsWith(".graph.yaml"))) {
    const parsed = parseGraph(fs.readFileSync(path.join(graphs, f), "utf8"));
    assert.equal(parsed.error, null, f);
    assert.ok(parsed.graph, f);
    if (f === "nav_live.graph.yaml") {
      assert.equal(parsed.graph.world?.robotName, "rover");
      assert.ok(
        parsed.graph.edges.some((e) => e.sourcePort === "@hardware" && e.target === "speed"),
        "its robot:// line",
      );
    }
  }
});
