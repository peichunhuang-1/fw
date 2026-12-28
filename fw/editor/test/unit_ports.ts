// What the manifest and the tree files say of a block: its ports, the palette, and what can replace it
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import type { TreeInfo } from "../shared/tree_info";
import { replaceCandidates, scaffoldSpec, wiredPorts } from "../src/block_ports";
import { graphsFolders, readBtReport, reportLines } from "../src/bt_report";
import { addBlock, replaceBlock } from "../src/graph_edits";
import { parseGraph, treePortsOf } from "../src/graph_model";
import { readManifest, rosNeeds } from "../src/manifest";
import { listTreeFiles, treeBlockName, treePaletteItems } from "../src/tree_files";
import { HEAD, MANIFEST, ok, parse } from "./support";

test("the manifest gives the palette: blocks by the key they are written with, and the resource types in use", () => {
  const m = readManifest(MANIFEST);
  assert.ok(typeof m !== "string");
  const line = (i: { group: string; section: string; key: string; name: string }) =>
    `${i.group} ${i.section} ${i.key} ${i.name}`;
  assert.deepEqual(m.palette.map(line), [
    "p algorithm algorithm Plan",
    "p driver driver cam",
    "p device device bus",
    "p ros ros in",
    "built-in algorithm algorithm fw/Not",
    "p resource resource a/M",
    "p resource resource fw/File",
  ]);
  assert.match(readManifest("nope") as string, /no result/);
  assert.match(readManifest('{"fw_manifest":3,"packages":[],"builtin":[]}') as string, /format 1 or 2, fw gave 3/);
  assert.equal(typeof readManifest('{"fw_manifest":2,"packages":[],"builtin":[]}'), "object"); // manifest v2
});

test("ports: the manifest's first, then what edges use; types and what is not known", () => {
  const m = readManifest(MANIFEST);
  assert.ok(typeof m !== "string");
  const r = parseGraph(
    HEAD +
      `      p: { algorithm: Plan }
      x: { algorithm: nope }
      tr: { transport: dds }
edges:
  - p.o -> x.a
  - p.ghost -> tr.b
`,
    m,
  );
  const blocks = new Map(r.graph!.blocks.map((b) => [b.id, b]));
  const p = blocks.get("p")!;
  assert.deepEqual(
    p.inputs.map((i) => [i.name, i.role, i.type]),
    [
      ["g", "input", "a/G"],
      ["s", "serve", "a/Q -> a/R"],
      ["m", "resource", "a/M"],
      ["f", "resource", "fw/File"],
    ],
  );
  assert.equal(p.inputs[0]!.trigger, "latest");
  assert.deepEqual(blocks.get("p")!.source, { file: "src/plan.cpp", line: 42, package: "p" });
  assert.deepEqual(
    p.outputs.map((o) => [o.name, o.role, o.generic, o.unknown]),
    [
      ["o", "output", false, false],
      ["t", "output", true, false],
      ["c", "call", false, false],
      ["ghost", "output", false, true],
    ],
  );
  assert.equal(blocks.get("x")!.missing, true);
  assert.equal(blocks.get("x")!.inputs[0]!.unknown, false);
  assert.equal(blocks.get("tr")!.missing, false, "transports are not in manifests");
  assert.equal(blocks.get("tr")!.inputs[0]!.unknown, false);
  assert.equal(parse(HEAD + "      x: { algorithm: nope }\n").blocks[0]!.missing, false, "no manifest, nothing to say");
});

// ---- Replacing and scaffolding a block ----

const portsBlock = (
  name: string,
  kind: string,
  inputs: [string, string, boolean?][],
  outputs: [string, string, boolean?][],
  extra: Record<string, unknown> = {},
) => ({
  name,
  kind,
  inputs: inputs.map(([n, type, generic]) => ({ name: n, type, generic })),
  outputs: outputs.map(([n, type, generic]) => ({ name: n, type, generic })),
  calls: [],
  serves: [],
  resources: [],
  ...extra,
});
const REPLACE_MANIFEST = readManifest(
  JSON.stringify({
    fw_manifest: 1,
    builtin: [portsBlock("fw/Gate", "algorithm", [["in", "T", true]], [["out", "T", true]])],
    packages: [
      {
        package: "p",
        blocks: [
          portsBlock(
            "cam_live",
            "driver",
            [],
            [
              ["image", "x/Image"],
              ["info", "x/Info"],
            ],
          ),
          portsBlock("cam_replay", "driver", [], [["image", "x/Image"]]),
          portsBlock("cam_gray", "driver", [], [["image", "x/Gray"]]),
          portsBlock("cam_other", "driver", [], [["frame", "x/Image"]]),
          portsBlock("sink", "algorithm", [["image", "x/Image"]], []),
          portsBlock("fuse", "algorithm", [["a", "x/Image"]], [], { resources: [{ name: "store", type: "x/Store" }] }),
          portsBlock("fuse2", "algorithm", [["a", "x/Image"]], [], { resources: [{ name: "store", type: "x/Other" }] }),
          portsBlock("ask", "algorithm", [], [], { calls: [{ name: "plan", request: "x/R", response: "x/S" }] }),
          portsBlock("serve", "algorithm", [], [], { serves: [{ name: "plan", request: "x/R", response: "x/S" }] }),
        ],
      },
    ],
  }),
);

function replaceGraph(text: string) {
  const r = parseGraph(text, REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>);
  assert.ok(r.graph);
  return r.graph!;
}
const whys = (graph: ReturnType<typeof replaceGraph>, id: string) =>
  Object.fromEntries(
    replaceCandidates(graph, REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>, id).map((c) => [
      c.name,
      c.why,
    ]),
  );

test("what can replace a block: every wired port there, of the same type or generic", () => {
  const g = replaceGraph(
    HEAD + "      c: { driver: cam_live }\n      s: { algorithm: sink }\nedges:\n  - c.image -> s.image\n",
  );
  const w = whys(g, "c");
  assert.equal(w.cam_live, undefined, "not itself");
  assert.equal(w.cam_replay, null, "a port with no edge does not count");
  assert.match(w.cam_gray!, /'image' is x\/Gray on it, and carries x\/Image here/);
  assert.match(w.cam_other!, /no output 'image'/);
  assert.equal(w["fw/Gate"], "it has no output 'image'");
  const names = replaceCandidates(g, REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>, "c");
  assert.deepEqual(
    names.map((c) => c.why === null),
    [...names].sort((a, b) => Number(b.why === null) - Number(a.why === null)).map((c) => c.why === null),
    "what fits comes first",
  );
});

test("a generic port takes anything, and a generic block's connections say what it carries", () => {
  const g = replaceGraph(
    HEAD +
      "      c: { driver: cam_live }\n      g: { algorithm: fw/Gate }\n      s: { algorithm: sink }\nedges:\n  - c.image -> g.in\n  - g.out -> s.image\n",
  );
  assert.deepEqual(wiredPorts(g, "g"), [
    { name: "in", side: "in", types: ["x/Image"], resource: false, device: false },
    { name: "out", side: "out", types: ["x/Image"], resource: false, device: false },
  ]);
  const gate = replaceGraph(
    HEAD + "      c: { driver: cam_live }\n      s: { algorithm: fw/Gate }\nedges:\n  - c.image -> s.in\n",
  );
  assert.equal(whys(gate, "c").cam_replay, null);
  const to = replaceGraph(
    HEAD + "      c: { algorithm: fw/Gate }\n      s: { algorithm: sink }\nedges:\n  - c.out -> s.image\n",
  );
  assert.match(whys(to, "s")["fw/Gate"]!, /no input 'image'/);
});

test("calls, serves and resources count by their kind of port", () => {
  const g = replaceGraph(
    HEAD +
      "      a: { algorithm: ask }\n      b: { algorithm: serve }\n      f: { algorithm: fuse }\n    resources:\n      r: { type: x/Store }\nedges:\n  - a.plan -> b.plan\n  - r -> f.store\n",
  );
  assert.deepEqual(wiredPorts(g, "f"), [
    { name: "store", side: "in", types: ["x/Store"], resource: true, device: false },
  ]);
  assert.equal(whys(g, "f").fuse2, "'store' is x/Other on it, and carries x/Store here");
  assert.match(whys(g, "a").serve!, /no output 'plan'/);
  assert.match(whys(g, "b").ask!, /no input 'plan'/);
});

test("a block not in the manifest is judged by what its edges carry, and a URI says nothing", () => {
  const g = replaceGraph(
    HEAD +
      "      c: { driver: cam_live }\n      m: { algorithm: gone }\nedges:\n  - c.image -> m.image\n  - config://a.yaml -> m.k\n",
  );
  assert.deepEqual(wiredPorts(g, "m"), [
    { name: "image", side: "in", types: ["x/Image"], resource: false, device: false },
    { name: "k", side: "in", types: [], resource: false, device: false },
  ]);
  assert.match(whys(g, "m").sink!, /no input 'k'/);
});

test("the arguments for a missing block's file come from its connections, and only what is sure has a type", () => {
  const g = replaceGraph(
    HEAD +
      `      c: { driver: cam_live }
      m: { algorithm: gone }
      g: { algorithm: fw/Gate }
      s: { algorithm: sink }
      f: { algorithm: fuse2 }
      n: { algorithm: fuse }
    resources:
      r: { type: x/Store }
edges:
  - c.image -> m.image
  - config://a.yaml -> m.k
  - r -> m.store
  - m.o -> s.image
  - m.free -> g.in
  - m.two -> [f.a, n.a]
`,
  );
  const m = g.blocks.find((b) => b.id === "m")!;
  assert.deepEqual(scaffoldSpec(g, m), {
    fw_spec: "1.3",
    kind: "algorithm",
    name: "gone",
    inputs: [{ name: "image", type: { id: "x/Image" } }, { name: "k" }],
    outputs: [{ name: "o", type: { id: "x/Image" } }, { name: "free" }, { name: "two", type: { id: "x/Image" } }],
    resources: [{ name: "store", type: { id: "x/Store" }, access: "read" }],
  });
  const call = replaceGraph(
    HEAD + "      a: { algorithm: ask }\n      m: { algorithm: gone }\nedges:\n  - a.plan -> m.plan\n",
  );
  assert.deepEqual(
    scaffoldSpec(
      call,
      call.blocks.find((b) => b.id === "m")!,
    ),
    {
      fw_spec: "1.3",
      kind: "algorithm",
      name: "gone",
      inputs: [{ name: "plan" }],
    },
  );
  const clash = replaceGraph(
    HEAD +
      "      m: { algorithm: gone }\n      a: { algorithm: sink }\n      b: { algorithm: fuse }\n      c: { driver: cam_gray }\nedges:\n  - m.x -> a.image\n  - c.image -> m.y\n",
  );
  assert.deepEqual(
    wiredPorts(clash, "m").map((w) => w.types),
    [["x/Image"], ["x/Gray"]],
  );
  // An algorithm's output wired to a device is what the device writes: its file has SAFE_STOP
  const dev = replaceGraph(
    HEAD +
      "      m: { algorithm: gone }\n      w: { device: bus }\n      s: { algorithm: sink }\nedges:\n  - m.out -> w.cmd\n  - m.o -> s.image\n",
  );
  assert.deepEqual(
    scaffoldSpec(
      dev,
      dev.blocks.find((b) => b.id === "m")!,
    ),
    {
      fw_spec: "1.3",
      kind: "algorithm",
      name: "gone",
      outputs: [
        { name: "out", device: true },
        { name: "o", type: { id: "x/Image" } },
      ],
    },
  );
  // A driver's wired `params` input maps to top-level `params` rather than `inputs` (fw_spec 1.3 driver schema)
  const drv = replaceGraph(
    HEAD +
      "      p: { driver: cam_live }\n      d: { driver: my_drv }\n      s: { algorithm: sink }\nedges:\n  - p.image -> d.params\n  - d.out -> s.image\n",
  );
  assert.deepEqual(
    scaffoldSpec(
      drv,
      drv.blocks.find((b) => b.id === "d")!,
    ),
    {
      fw_spec: "1.3",
      kind: "driver",
      name: "my_drv",
      params: { id: "x/Image" },
      outputs: [{ name: "out", type: { id: "x/Image" } }],
    },
  );
});

// ---- Behavior blocks on the graph ----

const treeInfo = (p: string, over: Partial<TreeInfo> = {}): TreeInfo => ({
  path: p,
  sha256: "",
  blackboard: [],
  nodes: [],
  keys: null,
  inputs: [
    { name: "goal", type: "geometry_msgs/msg/PoseStamped", mode: "trigger", line: 2, column: 9 },
    { name: "speed", type: "", mode: "latest", line: 3, column: 10 },
  ],
  outputs: [{ name: "cmd", type: "x/Image", line: 4, column: 8 }],
  resources: [{ name: "map", type: "x/Store", line: 5, column: 8 }],
  ...over,
});
const TREE_GRAPH =
  HEAD +
  "      nav: { tree: trees/nav.tree.yaml }\n      s: { algorithm: sink }\nedges:\n  - nav.cmd -> s.image\n  - nav.extra -> s.image\n";

test("a behavior block's ports come from what fw check read of its tree file, status last", () => {
  const manifest = REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>;
  const g = parseGraph(TREE_GRAPH, manifest, {}, [treeInfo("trees/nav.tree.yaml")]).graph!;
  const nav = g.blocks.find((b) => b.id === "nav")!;
  assert.equal(nav.kind, "tree");
  assert.equal(nav.type, "trees/nav.tree.yaml");
  assert.equal(nav.missing, false, "a tree is no block of the manifest");
  assert.deepEqual(
    nav.inputs.map((p) => [p.name, p.role, p.type, p.trigger]),
    [
      ["goal", "input", "geometry_msgs/msg/PoseStamped", "trigger"],
      ["speed", "input", null, "latest"],
      ["map", "resource", "x/Store", null],
    ],
  );
  assert.deepEqual(
    nav.outputs.map((p) => [p.name, p.type, p.unknown]),
    [
      ["cmd", "x/Image", false],
      ["status", "fw/BtStatus", false],
      ["extra", null, true],
    ],
    "an edge to a port the interface does not have",
  );
  assert.deepEqual(
    treePortsOf(treeInfo("t", { inputs: [{ name: "w", type: "fw/int32", mode: "wake", line: 1, column: 1 }] }))
      .inputs[0]!.trigger,
    "wake",
  );
});

test("a behavior block whose tree file fw check did not read has no ports, and is not missing", () => {
  const manifest = REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>;
  for (const trees of [[], [treeInfo("trees/other.tree.yaml")]]) {
    const nav = parseGraph(TREE_GRAPH, manifest, {}, trees).graph!.blocks.find((b) => b.id === "nav")!;
    assert.equal(nav.missing, false);
    assert.deepEqual(nav.inputs, []);
    assert.deepEqual(
      nav.outputs.map((p) => [p.name, p.unknown]),
      [
        ["cmd", false],
        ["extra", false],
      ],
      "only what edges use, nothing to say against them",
    );
  }
});

test("the palette's tree files: every one under graphs/, a SubTree's too, and the block's name from the file's", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-trees-"));
  try {
    for (const f of [
      "nav.tree.yaml",
      "trees/approach.tree.yaml",
      "trees/deep/x-y.tree.yaml",
      ".hidden/no.tree.yaml",
      "a.graph.yaml",
      "trees/notes.yaml",
    ]) {
      fs.mkdirSync(path.dirname(path.join(dir, f)), { recursive: true });
      fs.writeFileSync(path.join(dir, f), "");
    }
    const files = listTreeFiles(dir);
    assert.deepEqual(files, ["nav.tree.yaml", "trees/approach.tree.yaml", "trees/deep/x-y.tree.yaml"]);
    assert.deepEqual(treePaletteItems(files)[1], {
      group: "tree",
      section: "tree",
      key: "tree",
      name: "trees/approach.tree.yaml",
    });
    assert.deepEqual(graphsFolders(dir), ["graphs", "graphs/trees", "graphs/trees/deep"]);
    assert.equal(treeBlockName("trees/approach.tree.yaml", new Set()), "approach");
    assert.equal(treeBlockName("trees/approach.tree.yaml", new Set(["approach"])), null, "taken: freshName decides");
    assert.equal(treeBlockName("trees/deep/x-y.tree.yaml", new Set()), null, "not a name");
    assert.deepEqual(listTreeFiles(path.join(dir, "none")), []);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Replace: tree files are candidates by their interface, and a tree can be replaced", () => {
  const manifest = REPLACE_MANIFEST as Exclude<typeof REPLACE_MANIFEST, string>;
  const trees = [
    { path: "trees/nav.tree.yaml", info: treeInfo("trees/nav.tree.yaml"), failure: null },
    {
      path: "trees/gray.tree.yaml",
      info: treeInfo("trees/gray.tree.yaml", { outputs: [{ name: "cmd", type: "x/Gray", line: 1, column: 1 }] }),
      failure: null,
    },
    {
      path: "trees/open.tree.yaml",
      info: treeInfo("trees/open.tree.yaml", { outputs: [{ name: "image", type: "", line: 1, column: 1 }] }),
      failure: null,
    },
    { path: "trees/broken.tree.yaml", info: null, failure: "trees/broken.tree.yaml:3: root: missing" },
  ];
  const g = parseGraph(
    HEAD + "      c: { driver: cam_live }\n      s: { algorithm: sink }\nedges:\n  - c.image -> s.image\n",
    manifest,
  ).graph!;
  const w = Object.fromEntries(replaceCandidates(g, manifest, "c", trees).map((c) => [c.name, [c.key, c.why]]));
  assert.deepEqual(w["trees/open.tree.yaml"], ["tree", null], "a type fw check could not tell takes anything");
  assert.match(w["trees/nav.tree.yaml"]![1]!, /no output 'image'/);
  assert.match(w["trees/broken.tree.yaml"]![1]!, /could not read it: .*root: missing/);
  assert.deepEqual(w.cam_replay, ["driver", null]);

  const tg = parseGraph(TREE_GRAPH.replace("  - nav.extra -> s.image\n", ""), manifest, {}, [
    treeInfo("trees/nav.tree.yaml"),
  ]).graph!;
  const t = Object.fromEntries(replaceCandidates(tg, manifest, "nav", trees).map((c) => [c.name, c.why]));
  assert.equal(t["trees/nav.tree.yaml"], undefined, "not itself");
  assert.match(t["trees/gray.tree.yaml"]!, /'cmd' is x\/Gray on it, and carries x\/Image here/);
  assert.equal(t.cam_replay, "it has no output 'cmd'", "a tree can become a block, and is compared the same way");
  assert.equal(
    ok(replaceBlock(TREE_GRAPH, "nav", "algorithm", "planner")).includes("nav: { algorithm: planner }"),
    true,
  );
  assert.equal(
    ok(replaceBlock(HEAD + "      c: { driver: cam_live }\n", "c", "tree", "trees/cam.tree.yaml")).includes(
      "c: { tree: trees/cam.tree.yaml }",
    ),
    true,
  );
});

test("fw bt --json: what it says, the files in the way, and the lines for the Output channel", () => {
  const r = readBtReport(
    JSON.stringify({
      fw_bt: 1,
      ok: false,
      errors: [{ file: "", line: 0, message: "these tree files exist: a; nothing was written" }],
      warnings: [{ file: "x.xml", line: 4, message: "w" }],
      dropped: [{ file: "x.xml", line: 0, message: "d" }],
      written: [],
      scaffold: ["fw scaffold Go --kind bt_action"],
      candidates: [{ tree: "t.tree.yaml", keys: ["goal"] }],
      exist: ["a"],
    }),
  );
  assert.ok(typeof r !== "string");
  assert.deepEqual(r.exist, ["a"]);
  assert.deepEqual(reportLines(r), [
    "error: these tree files exist: a; nothing was written",
    "warning: x.xml:4: w",
    "not carried over: x.xml: d",
    "no block of this name is built; to write one: fw scaffold Go --kind bt_action",
    "t.tree.yaml: read and never written, candidates for its inputs: goal",
  ]);
  const old = readBtReport(JSON.stringify({ fw_bt: 1, ok: true, errors: [], written: ["t.tree.yaml"] }));
  assert.ok(typeof old !== "string" && old.exist.length === 0, "an fw before S6e has no exist");
  assert.match(readBtReport(JSON.stringify({ fw_bt: 2, errors: [] })) as string, /format 1/);
  assert.equal(readBtReport("x"), "fw bt gave no result");
});

test("a ROS boundary block's needs: a topic for each port its type gives none, or its service", () => {
  const port = (name: string) => ({ name, type: "fw/Imu" }) as never;
  const block = (kind: string, more: object = {}) => ({
    name: "b",
    kind,
    inputs: [],
    outputs: [],
    calls: [],
    serves: [],
    resources: [],
    ...more,
  });
  assert.deepEqual(rosNeeds(block("ros_input", { outputs: [port("scan"), port("imu")] })), {
    topics: ["scan", "imu"],
    service: null,
  });
  assert.deepEqual(
    rosNeeds(
      block("ros_output", {
        inputs: [port("pose"), port("map")],
        ros: { defaults: { map: { topic: "/map" }, pose: { topic: "" } } },
      }),
    ),
    { topics: ["pose"], service: null },
  );
  assert.deepEqual(rosNeeds(block("ros_output", { inputs: [port("tf")], ros: { defaults: {}, tf_output: true } })), {
    topics: [],
    service: null,
  });
  assert.deepEqual(rosNeeds(block("ros_service_in")), { topics: [], service: "in" });
  assert.deepEqual(rosNeeds(block("ros_service_out")), { topics: [], service: "out" });
  assert.deepEqual(rosNeeds(block("algorithm", { inputs: [port("a")] })), { topics: [], service: null });
  assert.deepEqual(rosNeeds(undefined), { topics: [], service: null });
  // An mcap driver, told from another driver by its play settings: a recording, and a topic for each output
  const play = { name: "params", type: "fw::ros::McapPlay", params: "fw::ros::McapPlay" };
  assert.deepEqual(rosNeeds(block("driver", { inputs: [play], outputs: [port("scan"), port("imu")] })), {
    topics: ["scan", "imu"],
    service: null,
    file: true,
  });
  const other = { name: "params", type: "p::Cam", params: "p::Cam" };
  assert.deepEqual(rosNeeds(block("driver", { inputs: [other], outputs: [port("image")] })), {
    topics: [],
    service: null,
  });

  const HEAD = "boxes:\n  main:\n    blocks:\n";
  const added = (bind: Parameters<typeof addBlock>[6]) =>
    (addBlock("", null, "n", "ros", "scan_in", false, bind) as { text: string }).text;
  assert.equal(
    added({
      topics: [
        ["scan", "/scan"],
        ["imu", "/imu,raw"],
      ],
      service: null,
    }),
    HEAD + '      n: { ros: scan_in, topics: { scan: /scan, imu: "/imu,raw" } }\n',
  );
  assert.equal(
    added({ topics: [], service: { name: "/nav/reset", timeout: "2s" } }),
    HEAD + "      n: { ros: scan_in, service: { name: /nav/reset, timeout: 2s } }\n",
  );
  assert.equal(
    added({ topics: [], service: { name: "/nav/go", timeout: null } }),
    HEAD + "      n: { ros: scan_in, service: { name: /nav/go } }\n",
  );
  assert.equal(added({ topics: [], service: null }), HEAD + "      n: { ros: scan_in }\n");
  assert.equal(
    added({ files: ["bags://a.mcap"], topics: [["scan", "/scan"]], service: null }),
    HEAD + "      n: { ros: scan_in, file: bags://a.mcap, topics: { scan: /scan } }\n",
  );
  assert.equal(
    added({ files: ["bags://a.mcap", "bags://b, c.mcap"], topics: [], service: null }),
    HEAD + '      n: { ros: scan_in, file: [bags://a.mcap, "bags://b, c.mcap"] }\n',
  );
  assert.equal(added({ files: [], topics: [], service: null }), HEAD + "      n: { ros: scan_in }\n");
});
