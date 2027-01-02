// A graph file as the canvas has it: what is read of it, and where its nodes go when the layout does not say
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { literalValues } from "../shared/literal_values";
import type { SubgraphInfo } from "../shared/subgraph_info";
import { parseGraph } from "../src/graph_model";
import { readManifest } from "../src/manifest";
import { HEAD, parse } from "./support";

const names = (ports: { name: string }[]) => ports.map((p) => p.name);

test("an empty graph has the required project and box structure", () => {
  const graph = parse("version: 1\nros_distro: jazzy\nboxes:\n  main:\n    blocks: {}\nedges: []\n");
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

test("a literal that can only be one of a few: an enum's names from the manifest, true and false", () => {
  const types = [
    { name: "p/Side", wire: null, enum: ["ABOVE", "BELOW"] },
    { name: "p/Pose", wire: null, enum: null },
    { name: "p/Old", wire: null },
  ];
  const m = readManifest(
    JSON.stringify({ fw_manifest: 1, builtin: [], packages: [{ package: "p", blocks: [], types }] }),
  );
  assert.ok(typeof m !== "string");
  const enums = Object.fromEntries(m.enums!);
  assert.deepEqual(enums, { "p/Side": ["ABOVE", "BELOW"] });
  assert.deepEqual(literalValues("p/Side", enums), ["ABOVE", "BELOW"]);
  assert.deepEqual(literalValues("fw/bool", {}), ["true", "false"]);
  for (const t of ["fw/float64", "p/Pose", "constructor", null]) assert.equal(literalValues(t, enums), null);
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
              inputs: ["l", "r"].map((name) => ({ name, type: "fw/float64", trigger: "sync" })),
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
                ...[{ sync_slop_ns: 2e7 }, { sync_exact: true }, { sync_timeout_ns: 5e7 }].map((way, i) => ({
                  ...{
                    name: `h${i}`,
                    kind: "data",
                    triggers: ["l", "r"],
                    uses: [],
                    emits: [],
                    calls: [],
                    resources: [],
                  },
                  ...way,
                })),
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
  assert.deepEqual([g.blocks[0]!.declared, g.blocks[0]!.written], [{ threads: "3" }, {}]);
  assert.deepEqual(g.blocks[1]!.written, { threads: "5" }, "the graph's override");
  assert.equal(g.blocks[0]!.reentrant, true);
  assert.deepEqual(g.blocks[0]!.handlers[0]!.uses, [{ port: "b", optional: true }]);
  assert.deepEqual(
    g.blocks[0]!.handlers.map((h) => h.sync),
    [null, { exact: false, slopNs: 2e7 }, { exact: true, slopNs: null }, { timeoutNs: 5e7 }],
    "how each group of sync inputs pairs",
  );
});

// Inputs that wait in a queue and inputs that no block feeds, and what can feed them
const port = (name: string, type: string, more: object = {}) => ({ name, type, ...more });
const block = (name: string, kind: string, inputs: object[], outputs: object[] = [], more: object = {}) => ({
  ...{ name, kind, inputs, outputs, calls: [], serves: [], resources: [], handlers: [], ...more },
});
const INPUTS = readManifest(
  JSON.stringify({
    fw_manifest: 2,
    packages: [
      {
        package: "p",
        blocks: [
          block(
            "Slam",
            "algorithm",
            [
              port("scan", "a/Scan", { trigger: "trigger", queue: { depth: 4, policy: "drop_newest" } }),
              port("odom", "a/Odom", { trigger: "trigger", queue: null }),
              port("left", "a/Image", { trigger: "sync" }),
              port("map", "a/Map", { trigger: "latest" }),
              port("params", "p/SlamParams", { trigger: "latest", params: "p::SlamParams" }),
              port("robot", "p/Wheels", { trigger: "latest", params: "p::Wheels" }),
              port("tf", "fw/TfBuffer", { trigger: "latest" }),
            ],
            [port("pose", "a/Odom", { stream: 16 })],
          ),
          block("bag", "driver", [port("params", "fw/McapPlay", { params: "fw::ros::McapPlay", trigger: "latest" })]),
          block("maps", "fs_plugin", [], [port("map", "a/Map")], { prefix: "maps" }),
          block("odoms", "fs_plugin", [], [port("odom", "a/Odom", { stream: 32 })], { prefix: "odoms" }),
          block("odom_out", "ros_output", [port("odom", "a/Odom", { trigger: "trigger" })]),
        ],
        params: [
          { type: "p::SlamParams", fields: [] },
          { type: "p::Wheels", hardware: true, fields: [] },
        ],
      },
    ],
    builtin: [],
  }),
);
function inputsOf(blocks: string, edges = "", subgraphs: SubgraphInfo[] = [], inSubgraph = false) {
  assert.ok(typeof INPUTS !== "string", String(INPUTS));
  const r = parseGraph(`${HEAD}${blocks}edges: [${edges}]\n`, INPUTS, {}, [], null, [], [], subgraphs, inSubgraph);
  assert.ok(r.graph, r.error ?? "");
  const of = new Map(r.graph.blocks.map((b) => [b.id, new Map(b.inputs.map((p) => [p.name, p]))]));
  return (at: string) => of.get(at.split(".")[0]!)!.get(at.split(".")[1]!)!;
}

test("an input's queue, and what gives it: the graph, its block's QUEUE, the STREAM(n) that feeds it, or fw", () => {
  const SLAM = "      a: { algorithm: Slam }\n";
  const alone = inputsOf(SLAM);
  const own = { depth: 4, policy: "drop_newest", from: "block" };
  const usual = { depth: 1, policy: "drop_oldest", from: "default" };
  assert.deepEqual(alone("a.scan").queue, { ...own, without: own });
  assert.deepEqual(alone("a.odom").queue, { ...usual, without: usual });
  assert.equal(alone("a.left").queue?.depth, 10, "a sync input");
  for (const p of ["map", "params", "robot", "tf"]) assert.equal(alone(`a.${p}`).queue, undefined, `${p} is latest`);

  const fed = inputsOf(`${SLAM}      b: { algorithm: Slam }\n`, "b.pose -> a.odom, b.pose -> a.scan");
  const stream = { depth: 16, policy: "drop_oldest", from: "stream", of: "b.pose" };
  assert.deepEqual(fed("a.odom").queue, { ...stream, without: stream });
  assert.deepEqual(fed("a.scan").queue, { ...own, without: own }, "its QUEUE comes before the STREAM(n)");
  assert.equal(inputsOf(SLAM, "odoms://x.csv -> a.odom")("a.odom").queue?.depth, 32, "a plugin's STREAM(n)");

  const over = inputsOf("      a: { algorithm: Slam, queue: { scan: 9, odom: { depth: 3, policy: drop_newest } } }\n");
  assert.deepEqual(over("a.scan").queue, { depth: 9, policy: "drop_newest", from: "graph", without: own });
  assert.deepEqual(over("a.odom").queue, { depth: 3, policy: "drop_newest", from: "graph", without: usual });

  // Through a sub-graph: an instance's output has the STREAM(n) of the inner one; in the sub-graph's own file, what its
  // port is connected to is another file's
  const nav: SubgraphInfo = {
    ...{ ref: "nav.subgraph.yaml", file: null, package: null, description: "", blocks: 1, problem: null },
    ...{ inputs: [], calls: [], serves: [], resources: [], sim: [] },
    outputs: [{ name: "out", type: "a/Odom", inner: ["x.pose"], stream: 16 }],
  };
  const placed = inputsOf(`${SLAM}      n: { subgraph: nav.subgraph.yaml }\n`, "n.out -> a.odom", [nav])("a.odom");
  assert.deepEqual(placed.queue, { ...stream, of: "n.out", without: { ...stream, of: "n.out" } });
  const inner = inputsOf(`${SLAM}ports: { inputs: { in: { to: a.odom } } }\n`, "", [], true)("a.odom").queue!;
  assert.deepEqual([inner.depth, inner.without.from, inner.without.of], [1, "port", "port://in"]);
  const ros = inputsOf("      o: { ros: odom_out }\n");
  assert.equal(ros("o.odom").queue, undefined, "a ROS output has none that the graph can set");
});

test("an input that no block feeds says what does; a latest one whose type a file has says which files", () => {
  const SLAM = "      a: { algorithm: Slam }\n";
  const at = inputsOf(SLAM);
  const sources = ["params", "robot", "tf", "map", "scan"].map((p) => at(`a.${p}`).source?.tag);
  assert.deepEqual(sources, ["params", "hardware", "tf", undefined, undefined]);
  assert.equal(at("a.params").source?.from, "config://");
  assert.deepEqual(at("a.map").files, ["maps://"]);
  assert.equal(at("a.odom").files, undefined, "a trigger input waits for data, not for a file");
  assert.equal(inputsOf(SLAM, "maps://x.pgm -> a.map")("a.map").files, undefined, "connected: nothing to say");
});

test("a graph's use_sim_time, and the mcap driver that keeps it on; a sub-graph has none of its own", () => {
  assert.ok(typeof INPUTS !== "string");
  const time = (text: string, subgraph = false) =>
    parseGraph(text, INPUTS as Exclude<typeof INPUTS, string>, {}, [], null, [], [], [], subgraph).graph!.simTime;
  const SLAM = `${HEAD}      a: { algorithm: Slam }\n`;
  const BAG = `${HEAD}      play: { driver: bag }\n`;
  assert.deepEqual(time(SLAM), { on: false, fixed: null });
  assert.deepEqual(time(`use_sim_time: true\n${SLAM}`), { on: true, fixed: null });
  assert.match(time(`use_sim_time: true\n${BAG}`)!.fixed!, /^play plays a recording/);
  assert.equal(time(BAG)!.on, false, "not written yet: it can be turned on");
  assert.equal(time(SLAM, true), undefined);
});

test("a graph's mode, service when it says none; a sub-graph has none of its own", () => {
  const TEXT = `${HEAD}      a: { algorithm: x }\n`;
  const mode = (text: string, subgraph = false) =>
    parseGraph(text, null, {}, [], null, [], [], [], subgraph).graph!.mode;
  assert.equal(mode(TEXT), "service");
  assert.equal(mode(`mode: job\n${TEXT}`), "job");
  assert.equal(mode(`mode: jobs\n${TEXT}`), "jobs", "as it is written: the menu says that it is not known");
  assert.equal(mode(TEXT, true), undefined);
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
