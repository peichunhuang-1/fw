// Sub-graphs: placed, extracted, edited in their own view, installed ones
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { parse as parseYaml } from "yaml";
import { overridesTemplate } from "../src/config_overrides";
import { parseGraph } from "../src/graph_model";
import { probesOf, subgraphPortSide } from "../src/graph_reads";
import { exampleHint } from "../src/input_hint";
import { readManifest } from "../src/manifest";
import {
  blockSubgraphs,
  graphSubgraphs,
  installedPackageOf,
  listSubgraphRefs,
  placesNaming,
  readSubgraphInfo,
  resolveSubgraphRef,
  subgraphInstanceName,
  subgraphPaletteItems,
} from "../src/subgraph_files";
import { subgraphToGraph } from "../src/subgraph_view";
import { listInstalledTrees, treeBlockName, treePaletteItems } from "../src/tree_files";
import { toNodes } from "../webview/graph/layout";
import { manifestBlock } from "./suite/package";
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
});

test("exampleHint marks an example as one", () => {
  assert.equal(exampleHint("2ms"), "e.g. 2ms");
  assert.equal(exampleHint("e.g. 2ms"), "e.g. 2ms");
  assert.equal(exampleHint("empty: not written"), "empty: not written");
  assert.equal(exampleHint(""), "");
});

// A sub-graph on the canvas: its blocks and resources go under one box and come back, text and all
test("subgraphToGraph moves a sub-graph's blocks into one box, line for line", () => {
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
  assert.equal(
    subgraphToGraph(file),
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
  // A new file has neither: an empty box at the end
  assert.equal(subgraphToGraph("version: 1\n"), "version: 1\nboxes:\n  subgraph:\n    blocks: {}\n");
  // A graph is left as it is
  const graph = "version: 1\nboxes:\n  main:\n    blocks: {}\n";
  assert.equal(subgraphToGraph(graph), graph);
});

test("a sub-graph's ports: the side each is on, and drawn as port:// nodes", () => {
  const t = [
    "version: 1",
    "blocks:",
    "  ctl: { algorithm: Pid }",
    "  motor: { driver: Motor }",
    "edges:",
    "  - ctl.cmd -> motor.cmd",
    "ports:",
    "  inputs:",
    "    goal: { to: [ctl.goal, motor.goal] }",
    "  outputs:",
    "    torque: { from: motor.torque }",
    "  sim:",
    "    wheel: { bind: motor.torque }",
    "    push: { bind: motor.cmd }",
    "",
  ].join("\n");
  assert.equal(subgraphPortSide(t, "torque"), "outputs");
  assert.equal(subgraphPortSide(t, "wheel"), "sim");
  assert.equal(subgraphPortSide(t, "nope"), null);
  // The canvas draws them: port://goal feeds both, motor.torque feeds port://torque. What a sim port binds is an input or
  // an output of the device, which the manifest says
  const port = (name: string) => ({ name, type: "fw/float64" });
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      packages: [
        {
          package: "p",
          blocks: [
            manifestBlock("Motor", "driver", { inputs: [port("cmd"), port("goal")], outputs: [port("torque")] }),
          ],
        },
      ],
      builtin: [],
    }),
  );
  assert.ok(typeof m !== "string");
  const view = parseGraph(
    t
      .replace("blocks:", "boxes:\n  subgraph:\n    blocks:")
      .replace("  ctl:", "      ctl:")
      .replace("  motor:", "      motor:"),
    m,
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
    ["port://push", false, true],
    ["port://torque", true, false],
    ["port://wheel", true, false],
  ]);
  assert.deepEqual(view.edges.map((e) => e.id).sort(), [
    "ctl.cmd -> motor.cmd",
    "motor.torque -> port://torque",
    "motor.torque -> port://wheel",
    "port://goal -> ctl.goal",
    "port://goal -> motor.goal",
    "port://push -> motor.cmd",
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
});

test("a port of a sub-graph file is named by the graphs that place it, where they connect, tap or bind it", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-sub-"));
  try {
    const graphs = path.join(dir, "graphs");
    const write = (rel: string, text: string) => {
      fs.mkdirSync(path.dirname(path.join(graphs, rel)), { recursive: true });
      fs.writeFileSync(path.join(graphs, rel), text);
    };
    const place = (more: string, ref = "subgraphs/drive.subgraph.yaml", at = "") =>
      `boxes:\n  m:\n    blocks:\n      left: { subgraph: ${ref}${at} }\n${more}`;
    write("subgraphs/drive.subgraph.yaml", "blocks: {}\n");
    write("subgraphs/other.subgraph.yaml", "blocks: {}\n");
    write("edge.graph.yaml", place("edges:\n  - a.x -> [left.goal, b.y]\n"));
    write("tap.graph.yaml", place("taps:\n  - { output: left.goal, publish: true }\n"));
    write("sim.graph.yaml", place("", undefined, ", sim: { goal: wheels }"));
    write(
      "nested.subgraph.yaml",
      "blocks:\n  left: { subgraph: subgraphs/drive.subgraph.yaml }\nedges: [left.goal -> c.z]\n",
    );
    write("none.graph.yaml", place("edges:\n  - a.x -> left.goals\n  - left.go -> b.goal\n  - not_left.goal -> b.y\n"));
    write("another.graph.yaml", place("edges:\n  - a.x -> left.goal\n", "subgraphs/other.subgraph.yaml"));
    write("broken.graph.yaml", "boxes: {\n");
    assert.deepEqual(placesNaming(path.join(graphs, "subgraphs", "drive.subgraph.yaml"), "goal", graphs, []), [
      "edge.graph.yaml",
      "nested.subgraph.yaml",
      "sim.graph.yaml",
      "tap.graph.yaml",
    ]);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a sub-graph's probes, as the file writes them", () => {
  const text = "version: 1\nblocks: {}\nprobes:\n  chain: [a.y, t]\n  last:\n    - t\n  none: []\n";
  assert.deepEqual(probesOf(text), { chain: ["a.y", "t"], last: ["t"], none: [] });
  assert.deepEqual(probesOf("version: 1\n"), {});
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
