// Sub-graphs: placed, extracted, edited in their own view, installed ones
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { parse as parseYaml } from "yaml";
import type { PortRole } from "../shared/protocol";
import { overridesTemplate } from "../src/config_overrides";
import type { EditResult } from "../src/graph_edits";
import {
  addBlock,
  addProbeEntries,
  addSubgraphPort,
  dropProbeEntries,
  dropSubgraphPortEnds,
  probesOf,
  removeProbe,
  rename,
  renameProbe,
  renameSubgraphPortEnds,
  subgraphPortSide,
} from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";
import { exampleHint } from "../src/input_hint";
import { readManifest } from "../src/manifest";
import { extractSubgraph } from "../src/subgraph_extract";
import {
  blockSubgraphs,
  graphSubgraphs,
  installedPackageOf,
  listSubgraphRefs,
  readSubgraphInfo,
  resolveSubgraphRef,
  subgraphInstanceName,
  subgraphPaletteItems,
} from "../src/subgraph_files";
import { graphToSubgraph, subgraphToGraph } from "../src/subgraph_view";
import { listInstalledTrees, treeBlockName, treePaletteItems } from "../src/tree_files";
import { toNodes } from "../webview/graph/layout";
import { MANIFEST } from "./support";

// ---- Placed sub-graphs on the canvas ----

test("a placed sub-graph is one folded node with the ports its file exposes, typed from the inner blocks", () => {
  const m = readManifest(MANIFEST);
  assert.ok(typeof m !== "string");
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-sub-"));
  try {
    const graphs = path.join(dir, "ws", "graphs");
    const prefix = path.join(dir, "opt");
    fs.mkdirSync(path.join(graphs, "subgraphs"), { recursive: true });
    fs.writeFileSync(
      path.join(graphs, "subgraphs", "planner.subgraph.yaml"),
      "version: 1\ndescription: plans\nblocks:\n  p: { algorithm: Plan }\n  n: { algorithm: fw/Not }\n" +
        "ports:\n  inputs: { goal: { to: [p.g] } }\n  outputs: { route: { from: p.o } }\n  resources: { map: { to: p.m } }\n" +
        "  calls: { ask: { from: p.c } }\n  serves: { answer: { to: p.s } }\n  sim: { joints: { bind: p.o } }\n",
    );
    // An installed one that places the project-style one inside it (nested), and one that places itself
    fs.mkdirSync(path.join(prefix, "share", "nav_pkg", "subgraphs"), { recursive: true });
    fs.copyFileSync(
      path.join(graphs, "subgraphs", "planner.subgraph.yaml"),
      path.join(prefix, "share", "nav_pkg", "subgraphs", "planner.subgraph.yaml"),
    );
    fs.writeFileSync(
      path.join(prefix, "share", "nav_pkg", "subgraphs", "outer.subgraph.yaml"),
      "version: 1\nblocks:\n  inner: { subgraph: planner.subgraph.yaml }\nports:\n  outputs: { out: { from: inner.route } }\n",
    );
    fs.writeFileSync(
      path.join(graphs, "loop.subgraph.yaml"),
      "version: 1\nblocks:\n  me: { subgraph: loop.subgraph.yaml }\n",
    );

    assert.deepEqual(resolveSubgraphRef("planner.subgraph.yaml", graphs, null, []), {
      file: path.join(graphs, "subgraphs", "planner.subgraph.yaml"),
      package: null,
    });
    assert.deepEqual(resolveSubgraphRef("pkg://nav_pkg/planner.subgraph.yaml", graphs, null, [prefix]), {
      file: path.join(prefix, "share", "nav_pkg", "subgraphs", "planner.subgraph.yaml"),
      package: "nav_pkg",
    });
    assert.equal(resolveSubgraphRef("pkg://nav_pkg/../x.subgraph.yaml", graphs, null, [prefix]), null);
    assert.equal(resolveSubgraphRef("pkg://other/planner.subgraph.yaml", graphs, null, [prefix]), null);
    assert.equal(resolveSubgraphRef("subgraphs/planner.yaml", graphs, null, []), null);

    const info = readSubgraphInfo("subgraphs/planner.subgraph.yaml", graphs, null, [], m);
    assert.equal(info.problem, null);
    assert.equal(info.description, "plans");
    assert.equal(info.blocks, 2);
    const typed = (ps: { name: string; type: string | null }[]) => ps.map((p) => `${p.name}:${p.type}`);
    assert.deepEqual(typed(info.inputs), ["goal:a/G"]);
    assert.deepEqual(typed(info.outputs), ["route:a/O"]);
    assert.equal(info.outputs[0]!.stream, 8);
    assert.deepEqual(typed(info.resources), ["map:a/M"]);
    assert.deepEqual(typed(info.calls), ["ask:a/Q -> a/R"]);
    assert.deepEqual(typed(info.serves), ["answer:a/Q -> a/R"]);
    assert.deepEqual(info.sim, ["joints"]);
    const outer = readSubgraphInfo("pkg://nav_pkg/outer.subgraph.yaml", graphs, null, [prefix], m);
    assert.equal(outer.package, "nav_pkg");
    assert.deepEqual(typed(outer.outputs), ["out:a/O"]); // through the nested one, found next to it
    assert.equal(outer.outputs[0]!.stream, 8);
    assert.match(readSubgraphInfo("loop.subgraph.yaml", graphs, null, [], m).problem ?? "", /^$/); // the file itself reads
    const loopInner = readSubgraphInfo(
      "loop.subgraph.yaml",
      graphs,
      null,
      [],
      m,
      new Set([path.join(graphs, "loop.subgraph.yaml")]),
    );
    assert.match(loopInner.problem ?? "", /places itself/);
    assert.match(readSubgraphInfo("subgraphs/none.subgraph.yaml", graphs, null, [], m).problem ?? "", /not found/);

    const text =
      "boxes:\n  main:\n    blocks:\n      left: { subgraph: subgraphs/planner.subgraph.yaml }\n" +
      "      right: { subgraph: subgraphs/planner.subgraph.yaml }\n      far: { subgraph: pkg://nav_pkg/outer.subgraph.yaml }\n" +
      "      gone: { subgraph: subgraphs/none.subgraph.yaml }\n      a: { algorithm: Plan }\n" +
      "edges:\n  - a.o -> left.goal\n  - left.route -> right.goal\n";
    assert.deepEqual(
      blockSubgraphs(text).map((s) => s.block),
      ["left", "right", "far", "gone"],
    );
    const infos = graphSubgraphs(text, graphs, [prefix], m);
    assert.equal(infos.length, 3); // one read per file
    const parsed = parseGraph(text, m, {}, [], null, [], [], infos);
    assert.ok(parsed.graph);
    const block = (id: string) => parsed.graph!.blocks.find((b) => b.id === id)!;
    assert.equal(block("left").kind, "subgraph");
    assert.equal(block("left").missing, false);
    // its built-in config pin first
    assert.deepEqual(
      block("left").inputs.map((p) => `${p.role} ${p.name}:${p.type}`),
      ["input config:null", "input goal:a/G", "serve answer:a/Q -> a/R", "resource map:a/M"],
    );
    assert.equal(block("left").inputs[0]!.config, true);
    assert.deepEqual(
      block("left").outputs.map((p) => `${p.role} ${p.name}`),
      ["output route", "call ask"],
    );
    assert.deepEqual(block("left").subgraph, { package: null, description: "plans", blocks: 2, problem: null });
    assert.equal(block("far").subgraph?.package, "nav_pkg");
    assert.equal(block("gone").missing, true);
    assert.deepEqual(
      block("gone").inputs.map((p) => p.name),
      ["config"],
    ); // its config pin only
    assert.equal(parsed.graph!.edges.filter((e) => e.target === "left" || e.target === "right").length, 2);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a nested instance in a sub-graph file has no config pin; an installed sub-graph file is its package's", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-subcfg-"));
  try {
    const graphs = path.join(dir, "ws", "graphs");
    fs.mkdirSync(path.join(graphs, "subgraphs"), { recursive: true });
    fs.writeFileSync(
      path.join(graphs, "subgraphs", "inner.subgraph.yaml"),
      "version: 1\nblocks: { a: { algorithm: A } }\n",
    );
    const text = "boxes:\n  main:\n    blocks:\n      d: { subgraph: subgraphs/inner.subgraph.yaml }\n";
    const infos = graphSubgraphs(text, graphs, [], null);
    const inFile = parseGraph(text, null, {}, [], null, [], [], infos, true);
    assert.deepEqual(
      inFile.graph!.blocks[0]!.inputs.map((p) => p.name),
      [],
    );
    const inGraph = parseGraph(text, null, {}, [], null, [], [], infos, false);
    assert.deepEqual(
      inGraph.graph!.blocks[0]!.inputs.map((p) => p.name),
      ["config"],
    );
    const share = path.join(dir, "opt", "share", "orb_pkg");
    fs.mkdirSync(path.join(share, "subgraphs", "x"), { recursive: true });
    fs.writeFileSync(path.join(share, "fw_manifest.json"), "{}");
    assert.equal(installedPackageOf(path.join(share, "subgraphs", "x", "slam.subgraph.yaml")), "orb_pkg");
    assert.equal(installedPackageOf(path.join(graphs, "subgraphs", "inner.subgraph.yaml")), null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("Create Config Overrides writes every file the instance reads, commented out", () => {
  const text = overridesTemplate("slam", "pkg://orb/slam.subgraph.yaml", [
    {
      key: "orb_extractor.yaml",
      defaultPath: "/opt/share/orb/config/orb_extractor.yaml",
      text: "# features\nnfeatures: 1200\n\nscale: 1.2\n",
    },
    { key: "d/drive.yaml", defaultPath: "/p/config/drive.yaml", text: null },
  ]);
  assert.equal(
    text,
    [
      "# Config overrides of sub-graph instance 'slam' (pkg://orb/slam.subgraph.yaml).",
      "# Each top-level key is a config file the sub-graph reads. Uncomment a key and the values under it to change them;",
      "# whatever is left out keeps its default. Maps are merged key by key; a list or a value is replaced whole.",
      "#",
      "# orb_extractor.yaml:   # defaults: /opt/share/orb/config/orb_extractor.yaml",
      "#   # features",
      "#   nfeatures: 1200",
      "#",
      "#   scale: 1.2",
      "#",
      "# d/drive.yaml:   # defaults: /p/config/drive.yaml",
      "#   (the defaults could not be read)",
      "",
    ].join("\n"),
  );
  // Uncommenting a key and a value ("# " taken away) gives a valid override
  const line = (l: string) => l.replace(/^# ?/, "");
  const lines = text.split("\n");
  assert.deepEqual(parseYaml([lines[4]!, lines[6]!].map(line).join("\n")), {
    "orb_extractor.yaml": { nfeatures: 1200 },
  });
});

test("the palette lists the project's sub-graphs and installed ones; drops name instances drive_loop, drive_loop_2", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-subpal-"));
  try {
    const graphs = path.join(dir, "ws", "graphs");
    const a = path.join(dir, "a");
    const b = path.join(dir, "b");
    fs.mkdirSync(path.join(graphs, "subgraphs", "nav"), { recursive: true });
    fs.writeFileSync(path.join(graphs, "subgraphs", "drive_loop.subgraph.yaml"), "version: 1\nblocks: {}\n");
    fs.writeFileSync(path.join(graphs, "subgraphs", "nav", "Plan-2.subgraph.yaml"), "version: 1\nblocks: {}\n");
    fs.writeFileSync(path.join(graphs, "main.graph.yaml"), "boxes: {}\n");
    const pkg = (prefix: string, name: string, files: string[], fwPackage = true) => {
      fs.mkdirSync(path.join(prefix, "share", name, "subgraphs"), { recursive: true });
      if (fwPackage) fs.writeFileSync(path.join(prefix, "share", name, "fw_manifest.json"), "{}");
      for (const f of files)
        fs.writeFileSync(path.join(prefix, "share", name, "subgraphs", f), "version: 1\nblocks: {}\n");
    };
    pkg(a, "arm_pkg", ["arm.subgraph.yaml"]);
    pkg(b, "arm_pkg", ["old.subgraph.yaml"]); // shadowed by a
    pkg(b, "ekf_nav", ["self.subgraph.yaml"]); // the project's own package, installed: left out
    pkg(b, "rclcpp_like", ["x.subgraph.yaml"], false); // not an fw package
    const refs = listSubgraphRefs(graphs, [a, b], "ekf_nav");
    assert.deepEqual(refs, [
      { ref: "subgraphs/drive_loop.subgraph.yaml", package: null },
      { ref: "subgraphs/nav/Plan-2.subgraph.yaml", package: null },
      { ref: "pkg://arm_pkg/arm.subgraph.yaml", package: "arm_pkg" },
    ]);
    assert.deepEqual(
      subgraphPaletteItems(refs).map((i) => `${i.group}|${i.section}|${i.key}|${i.name}`),
      [
        "sub-graphs|subgraph|subgraph|subgraphs/drive_loop.subgraph.yaml",
        "sub-graphs|subgraph|subgraph|subgraphs/nav/Plan-2.subgraph.yaml",
        "arm_pkg|subgraph|subgraph|pkg://arm_pkg/arm.subgraph.yaml",
      ],
    );
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
  assert.equal(subgraphInstanceName("subgraphs/drive_loop.subgraph.yaml", new Set()), "drive_loop");
  assert.equal(subgraphInstanceName("pkg://p/drive_loop.subgraph.yaml", new Set(["drive_loop"])), "drive_loop_2");
  assert.equal(
    subgraphInstanceName("drive_loop.subgraph.yaml", new Set(["drive_loop", "drive_loop_2"])),
    "drive_loop_3",
  );
  assert.equal(subgraphInstanceName("nav/Plan-2.subgraph.yaml", new Set()), "plan_2");
  assert.equal(subgraphInstanceName("2d.subgraph.yaml", new Set()), "sub_2d");
  const placed = addBlock(
    "boxes:\n  main:\n    blocks:\n      a: { algorithm: Plan }\n",
    "main",
    "drive_loop",
    "subgraph",
    "pkg://p/drive_loop.subgraph.yaml",
  );
  assert.ok(!("error" in placed));
  assert.match(placed.text, /drive_loop: \{ subgraph: pkg:\/\/p\/drive_loop\.subgraph\.yaml \}/);
});

test("Extract to Subgraph moves blocks of one box into a file and routes every crossing connection through a port", () => {
  const text = [
    "version: 1",
    "boxes:",
    "  main:",
    "    resources:",
    "      grid: { type: a/M }",
    "    blocks:",
    "      src: { driver: cam }",
    "      plan: { algorithm: Plan, threads: 2 }",
    "      act: { algorithm: fw/Not }",
    "      sink: { algorithm: fw/Not }",
    "      prov: { algorithm: Plan }",
    "      other: { algorithm: Plan, hardware: { max: m } }",
    "groups:",
    "  loop: { period: 2ms, blocks: [plan, act] }",
    "edges:",
    "  - src.out -> plan.g",
    "  - config://plan.yaml -> plan.params",
    "  - grid -> plan.m",
    "  - plan.o -> act.a",
    "  - act.out -> [sink.a, prov.g]",
    "  - plan.c -> prov.s",
    "  - prov.c -> plan.s",
    "",
  ].join("\n");
  const roles: Record<string, PortRole> = {
    "plan.m": "resource",
    "plan.c": "call",
    "plan.s": "serve",
    "prov.s": "serve",
    "prov.c": "call",
  };
  const roleOf = (b: string, p: string) => roles[`${b}.${p}`] ?? (["out", "o"].includes(p) ? "output" : "input");
  const r = extractSubgraph(
    text,
    ["plan", "act"],
    "planner",
    "subgraphs/planner.subgraph.yaml",
    roleOf,
    "plans and acts",
  );
  assert.ok(!("error" in r), "error" in r ? r.error : "");
  assert.deepEqual(r.ports, {
    inputs: { g: ["plan.g"], params: ["plan.params"] },
    outputs: { out: "act.out" },
    resources: { grid: ["plan.m"] },
    calls: { c: "plan.c" },
    serves: { s: "plan.s" },
  });
  // The file: the blocks as written, the edge among them, the group, the ports
  const sub = parseYaml(r.subgraph) as Record<string, unknown>;
  assert.deepEqual(sub, {
    version: 1,
    description: "plans and acts",
    blocks: { plan: { algorithm: "Plan", threads: 2 }, act: { algorithm: "fw/Not" } },
    groups: { loop: { period: "2ms", blocks: ["plan", "act"] } },
    edges: ["plan.o -> act.a"],
    ports: {
      inputs: { g: { to: "plan.g" }, params: { to: "plan.params" } },
      outputs: { out: { from: "act.out" } },
      resources: { grid: { to: "plan.m" } },
      calls: { c: { from: "plan.c" } },
      serves: { s: { to: "plan.s" } },
    },
  });
  assert.match(r.subgraph, /^ {2}plan: \{ algorithm: Plan, threads: 2 \}$/m);
  // The graph: the instance in their place, every crossing edge to its port; the rest as it was
  const g = parseYaml(r.graph) as {
    boxes: { main: { blocks: Record<string, unknown> } };
    edges: string[];
    groups?: unknown;
  };
  assert.deepEqual(Object.keys(g.boxes.main.blocks), ["src", "sink", "prov", "other", "planner"]);
  assert.deepEqual(g.boxes.main.blocks.planner, { subgraph: "subgraphs/planner.subgraph.yaml" });
  assert.equal(g.groups === undefined || Object.keys(g.groups as object).length === 0, true);
  assert.deepEqual([...g.edges].sort(), [
    "config://plan.yaml -> planner.params",
    "grid -> planner.grid",
    "planner.c -> prov.s",
    "planner.out -> prov.g",
    "planner.out -> sink.a",
    "prov.c -> planner.s",
    "src.out -> planner.g",
  ]);
  assert.match(r.graph, /^ {6}grid: \{ type: a\/M \}$/m); // the resource stays in the box
  // What it refuses
  const err = (names: string[], inst = "x") => {
    const e = extractSubgraph(text, names, inst, "s.subgraph.yaml", roleOf);
    return "error" in e ? e.error : "";
  };
  assert.match(err(["plan"]), /group 'loop' has blocks inside and outside/);
  assert.match(err(["other"]), /has hardware/);
  assert.match(err(["nope"]), /not a block/);
  assert.match(err(["grid"]), /not a block/);
  assert.match(err(["sink"], "Bad"), /cannot be an instance's name/);
  const ros =
    "boxes:\n  m:\n    blocks:\n      a: { algorithm: fw/Not }\n      out: { ros: nav_out, topics: { x: /x } }\nedges:\n  - a.y -> out.x\n";
  const e3 = extractSubgraph(ros, ["a", "out"], "s", "s.subgraph.yaml", roleOf);
  assert.match("error" in e3 ? e3.error : "", /'out' is a ROS boundary/);
  assert.match(err(["sink"], "src"), /already in this graph/);
  assert.match(err([]), /choose the blocks/);
  const twoBoxes =
    "boxes:\n  a:\n    blocks:\n      x: { algorithm: fw/Not }\n  b:\n    blocks:\n      y: { algorithm: fw/Not }\n";
  const e2 = extractSubgraph(twoBoxes, ["x", "y"], "s", "s.subgraph.yaml", roleOf);
  assert.match("error" in e2 ? e2.error : "", /different boxes/);
  // The same name for two crossing ports: block_port for the second
  const clash =
    "boxes:\n  m:\n    blocks:\n      a: { algorithm: fw/Not }\n      b: { algorithm: fw/Not }\n      s: { driver: cam }\n" +
    "edges:\n  - s.out -> a.x\n  - s.out -> b.x\n";
  const c = extractSubgraph(clash, ["a", "b"], "pair", "pair.subgraph.yaml", roleOf);
  assert.ok(!("error" in c));
  assert.deepEqual(c.ports.inputs, { x: ["a.x"], b_x: ["b.x"] });
});

// The graph's taps of the moved blocks were dropped without a word. They stay the graph's, naming the
// instance; the sub-graph file gets none (a sub-graph cannot have taps, and what the graph records is its own)
test("extractSubgraph keeps the graph's taps of the moved blocks, on the instance", () => {
  const text = [
    "boxes:",
    "  main:",
    "    tap_record: true",
    "    blocks:",
    "      go: { algorithm: GoToGoal }",
    "      k: { algorithm: Kin }",
    "      t: { tree: trees/t.tree.yaml }",
    "      j: { subgraph: subgraphs/inner.subgraph.yaml }",
    "edges:",
    "  - go.cmd -> k.cmd",
    "taps:",
    "  - { output: go.cmd, record: true }  # the command",
    "  - { output: go.debug, publish: true }",
    "  - { output: k.out, record: true }",
    "  - { trace: t, record: true }",
    "  - { key: t/goal, publish: true }",
    "  - { probe: j/tracking, record: true }",
    "  - { output: j/b.p, record: true }",
    "",
  ].join("\n");
  const roleOf = () => "output" as PortRole;
  const r = extractSubgraph(text, ["go", "t", "j"], "ctl", "subgraphs/ctl.subgraph.yaml", roleOf);
  assert.ok(!("error" in r), "error" in r ? r.error : "");
  const g = parseYaml(r.graph) as { taps: Record<string, unknown>[] };
  assert.deepEqual(g.taps, [
    { output: "ctl.cmd", record: true }, // an output that became the sub-graph's port: by that port
    { output: "ctl/go.debug", publish: true }, // one that did not: by the block inside
    { output: "k.out", record: true }, // not moved: as it was
    { trace: "ctl/t", record: true },
    { key: "ctl/t/goal", publish: true },
    { probe: "ctl/j/tracking", record: true },
    { output: "ctl/j/b.p", record: true },
  ]);
  assert.match(r.graph, /- \{ output: ctl\.cmd, record: true \} {2}# the command$/m);
  assert.equal((parseYaml(r.subgraph) as Record<string, unknown>).taps, undefined);
});

// Grey text read as a value. An example says it is one
test("exampleHint marks an example as one", () => {
  assert.equal(exampleHint("2ms"), "e.g. 2ms");
  assert.equal(exampleHint("e.g. 2ms"), "e.g. 2ms");
  assert.equal(exampleHint("empty: not written"), "empty: not written");
  assert.equal(exampleHint(""), "");
});

// A sub-graph on the canvas: its blocks and resources go under one box and come back, text and all
test("subgraphToGraph / graphToSubgraph move a sub-graph's blocks into one box and back, line for line", () => {
  const file = [
    "# drive loop",
    "version: 1",
    "description: a loop",
    "blocks:",
    "  # the controller",
    "  ctl: { algorithm: Pid, params: { kp: 1 } }",
    "  motor:",
    "    driver: Motor",
    "",
    "resources:",
    "  map: { type: Map }",
    "edges:",
    "  - ctl.cmd -> motor.cmd",
    "ports:",
    "  inputs:",
    "    goal: { to: ctl.goal }",
    "",
  ].join("\n");
  const view = subgraphToGraph(file);
  assert.equal(
    view,
    [
      "# drive loop",
      "version: 1",
      "description: a loop",
      "boxes:",
      "  subgraph:",
      "    blocks:",
      "      # the controller",
      "      ctl: { algorithm: Pid, params: { kp: 1 } }",
      "      motor:",
      "        driver: Motor",
      "",
      "    resources:",
      "      map: { type: Map }",
      "edges:",
      "  - ctl.cmd -> motor.cmd",
      "ports:",
      "  inputs:",
      "    goal: { to: ctl.goal }",
      "",
    ].join("\n"),
  );
  assert.equal(graphToSubgraph(view), file);
  // An edit on the canvas: a block added in the box comes back at the top
  const added = view.replace("        driver: Motor\n", "        driver: Motor\n      odom: { algorithm: Odom }\n");
  assert.equal(
    graphToSubgraph(added),
    file.replace("    driver: Motor\n", "    driver: Motor\n  odom: { algorithm: Odom }\n"),
  );
  // Things a sub-graph cannot have
  assert.ok(
    "error" in (graphToSubgraph(view.replace("  subgraph:\n", "  subgraph:\n    tap_record: true\n")) as object),
  );
  assert.ok("error" in (graphToSubgraph(view.replace("edges:", "  other:\n    blocks: {}\nedges:")) as object));
  // A new file has neither: an empty box at the end, which comes back as an empty blocks:
  assert.equal(subgraphToGraph("version: 1\n"), "version: 1\nboxes:\n  subgraph:\n    blocks: {}\n");
  assert.equal(graphToSubgraph(subgraphToGraph("version: 1\n")), "version: 1\nblocks: {}\n");
  // A graph is left as it is
  const graph = "version: 1\nboxes:\n  main:\n    blocks: {}\n";
  assert.equal(subgraphToGraph(graph), graph);
});

test("a sub-graph's ports: exposed, fed to one more block, renamed with their block, taken out, drawn as port:// nodes", () => {
  const file = [
    "version: 1",
    "blocks:",
    "  ctl: { algorithm: Pid }",
    "  motor: { driver: Motor }",
    "edges:",
    "  - ctl.cmd -> motor.cmd",
    "ports:",
    "  inputs:",
    "    goal: { to: ctl.goal }",
    "",
  ].join("\n");
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), "error" in r ? r.error : "");
    return (r as { text: string }).text;
  };
  // A new output goes under ports.outputs; a second end of an input makes its to: a list
  let t = ok(addSubgraphPort(file, "outputs", "torque", "motor.torque"));
  assert.ok(t.includes("    goal: { to: ctl.goal }\n  outputs:\n    torque: { from: motor.torque }\n"));
  t = ok(addSubgraphPort(t, "inputs", "goal", "motor.goal"));
  assert.ok(t.includes("    goal: { to: [ctl.goal, motor.goal] }\n"));
  assert.equal(subgraphPortSide(t, "torque"), "outputs");
  assert.equal(subgraphPortSide(t, "nope"), null);
  assert.ok("error" in addSubgraphPort(t, "outputs", "goal", "ctl.x")); // taken by an input
  assert.ok("error" in addSubgraphPort(t, "outputs", "torque", "ctl.x")); // an output names one end
  assert.ok("error" in addSubgraphPort(t, "inputs", "2bad", "ctl.x"));
  // The canvas draws them: port://goal feeds both, motor.torque feeds port://torque
  const view = parseGraph(
    t
      .replace("blocks:", "boxes:\n  subgraph:\n    blocks:")
      .replace("  ctl:", "      ctl:")
      .replace("  motor:", "      motor:"),
    null,
    {},
    [],
    null,
    [],
    [],
    [],
    true,
  ).graph!;
  assert.deepEqual(view.uris.map((u) => [u.id, u.incoming, u.outgoing]).sort(), [
    ["port://goal", false, true],
    ["port://torque", true, false],
  ]);
  assert.deepEqual(view.edges.map((e) => e.id).sort(), [
    "ctl.cmd -> motor.cmd",
    "motor.torque -> port://torque",
    "port://goal -> ctl.goal",
    "port://goal -> motor.goal",
  ]);
  // A sub-graph drives no robot: no robot node, and a robot:// in it is drawn as the URI it is (fw check refuses it)
  assert.equal(view.subgraph, true);
  assert.equal(
    toNodes(view, null).some((n) => n.type === "world"),
    false,
  );
  const withRobot = parseGraph(
    "robots:\n  r1: { kind: rover }\nboxes:\n  subgraph:\n    blocks:\n      ctl: { algorithm: c }\nedges:\n  - robot://r1/hardware -> ctl.hw\n",
    null,
    {},
    [],
    null,
    [],
    [],
    [],
    true,
  ).graph!;
  assert.deepEqual(
    withRobot.uris.map((u) => u.id),
    ["robot://r1/hardware"],
  );
  const graphView = parseGraph("boxes:\n  m:\n    blocks:\n      ctl: { algorithm: c }\n").graph!;
  assert.equal(graphView.subgraph, undefined);
  assert.equal(
    toNodes(graphView, null).some((n) => n.type === "world"),
    true,
  );
  // Renaming a block renames the ends that name it
  const renamed = ok(renameSubgraphPortEnds(t, "motor", "wheel"));
  assert.ok(
    renamed.includes("goal: { to: [ctl.goal, wheel.goal] }") && renamed.includes("torque: { from: wheel.torque }"),
  );
  // One end out of the list; the port whose last end goes, goes
  let d = ok(dropSubgraphPortEnds(t, (_s, n, e) => n === "goal" && e === "motor.goal"));
  assert.ok(d.includes("goal: { to: [ctl.goal] }"));
  d = ok(dropSubgraphPortEnds(t, (_s, _n, e) => e.startsWith("motor.")));
  assert.ok(d.includes("goal: { to: [ctl.goal] }") && d.includes("  outputs: {}") && !d.includes("torque"));
  assert.equal(ok(dropSubgraphPortEnds(file, () => false)), file);
  // A sim port binds one inner port: it is renamed with its block, and goes with it
  const sim =
    "ports:\n  inputs:\n    cmd: { to: drv.cmd }\n  sim:\n    wheel: { bind: drv.wheel }\n    arm:\n      bind: other.arm\n";
  assert.equal(
    ok(renameSubgraphPortEnds(sim, "drv", "motor")),
    "ports:\n  inputs:\n    cmd: { to: motor.cmd }\n  sim:\n    wheel: { bind: motor.wheel }\n    arm:\n      bind: other.arm\n",
  );
  assert.equal(
    ok(dropSubgraphPortEnds(sim, (_s, _n, e) => e.startsWith("drv."))),
    "ports:\n  inputs: {}\n  sim:\n    arm:\n      bind: other.arm\n",
  );
  assert.equal(
    ok(dropSubgraphPortEnds(sim, (_s, _n, e) => e.startsWith("drv.") || e.startsWith("other."))),
    "ports:\n  inputs: {}\n  sim: {}\n",
  );
});

test("a sub-graph's probes: added from its view, kept through the file, renamed and taken out with their blocks", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  const file = "version: 1\nblocks:\n  a: { algorithm: inc }\n  t: { tree: trees/t.tree.yaml }\nedges: []\n";
  // Added in the view: probes: and the probe come with the first; one it has stays once
  let v = ok(addProbeEntries(subgraphToGraph(file), "chain", ["a.y", "t"]));
  v = ok(addProbeEntries(v, "chain", ["a.y", "a.z"]));
  v = ok(addProbeEntries(v, "last", ["t"]));
  assert.deepEqual(probesOf(v), { chain: ["a.y", "t", "a.z"], last: ["t"] });
  const back = graphToSubgraph(v) as string;
  assert.match(back, /probes:\n  chain: \[a\.y, t, a\.z\]\n  last: \[t\]\n$/);
  assert.ok("error" in addProbeEntries(v, "a/b", ["a.y"]));
  // Renamed with their block (in the view, as the editor does), taken out with it; a probe left with none goes
  v = ok(renameSubgraphPortEnds(ok(rename(v, "t", "tracking")), "t", "tracking"));
  assert.deepEqual(probesOf(v), { chain: ["a.y", "tracking", "a.z"], last: ["tracking"] });
  const dropped = ok(dropProbeEntries(v, (e) => e.split(".")[0] === "tracking"));
  assert.deepEqual(probesOf(dropped), { chain: ["a.y", "a.z"] });
  assert.deepEqual(probesOf(ok(dropProbeEntries(v, (e) => e === "a.y", "last"))), probesOf(v), "only the probe named");
  // A probe renamed, or removed; every probe gone says {}
  assert.deepEqual(Object.keys(probesOf(ok(renameProbe(v, "chain", "all")))), ["all", "last"]);
  assert.ok("error" in renameProbe(v, "chain", "last"));
  assert.match(ok(removeProbe(ok(removeProbe(v, "chain")), "last")), /probes: \{\}\n$/);
});

test("listInstalledTrees offers installed packages' trees by pkg://, the first prefix winning, not the project's own", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "fw-trees-"));
  try {
    const pkgDir = (prefix: string, pkg: string, trees: string[]) => {
      const share = path.join(tmp, prefix, "share", pkg);
      fs.mkdirSync(share, { recursive: true });
      fs.writeFileSync(path.join(share, "fw_manifest.json"), "{}");
      for (const t of trees) {
        fs.mkdirSync(path.dirname(path.join(share, "trees", t)), { recursive: true });
        fs.writeFileSync(path.join(share, "trees", t), "version: 1\n");
      }
    };
    pkgDir("ws", "nav", ["patrol.tree.yaml", "sub/dock.tree.yaml"]);
    pkgDir("opt", "nav", ["old.tree.yaml"]); // shadowed by ws
    pkgDir("opt", "mine", ["x.tree.yaml"]); // the project's own
    fs.mkdirSync(path.join(tmp, "opt", "share", "plain"), { recursive: true }); // not an fw package
    const refs = listInstalledTrees([path.join(tmp, "ws"), path.join(tmp, "opt")], "mine");
    assert.deepEqual(refs, ["pkg://nav/patrol.tree.yaml", "pkg://nav/sub/dock.tree.yaml"]);
    assert.deepEqual(
      treePaletteItems(["local.tree.yaml", refs[0]!]).map((i) => [i.group, i.name]),
      [
        ["tree", "local.tree.yaml"],
        ["nav", "pkg://nav/patrol.tree.yaml"],
      ],
    );
    assert.equal(treeBlockName(refs[1]!, new Set()), "dock");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("extracting blocks takes their comments to the file: on their lines and the lines right above them", () => {
  const text = `version: 1
boxes:
  a:
    blocks:
      # the wheel loop, tuned on the bench
      pid:
        algorithm: Pid   # PI only
        params: config://pid.yaml
      y: { algorithm: Y }
`;
  const r = extractSubgraph(text, ["pid"], "loop", "loop.subgraph.yaml", () => "input");
  assert.ok(!("error" in r), "error" in r ? r.error : "");
  assert.match(r.subgraph, /# the wheel loop, tuned on the bench\n\s*pid:/);
  assert.match(r.subgraph, /# PI only\n/);
  assert.deepEqual((parseYaml(r.subgraph) as { blocks: unknown }).blocks, {
    pid: { algorithm: "Pid", params: "config://pid.yaml" },
  });
  assert.ok(!r.graph.includes("#"), r.graph);
});
