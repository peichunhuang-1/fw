// The parts that need no VS Code
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as net from "node:net";
import * as os from "node:os";
import * as path from "node:path";
import test from "node:test";
import { forTarget, readCheckOutput, runCheck, runningPorts } from "../src/check";
import { replaceCandidates, scaffoldSpec, wiredPorts } from "../src/block_ports";
import { setBoxKey } from "../src/graph_edits";
import {
  addBlock,
  addBox,
  addEdge,
  addResource,
  boxNames,
  emptyGraphText,
  freshName,
  minimalChange,
  moveToBox,
  remove,
  rename,
  renameBox,
  replaceBlock,
  rosBoundOf,
  setOnError,
  setRosKey,
  setTap,
  tapsOf,
  recordersOf,
} from "../src/graph_edits";
import {
  addSimBlock,
  replaceRobot,
  setHardwareMap,
  setInstance,
  setResourceKey,
  setRobot,
  setSimBinding,
  setSimKey,
  setTargets,
} from "../src/graph_edits";
import { addSubgraphPort, dropSubgraphPortEnds, renameSubgraphPortEnds, subgraphPortSide } from "../src/graph_edits";
import { addProbeEntries, dropProbeEntries, probesOf, removeProbe, renameProbe } from "../src/graph_edits";
import { readWorldProbe, worldResources } from "../src/sim_world";
import {
  bindProblem,
  hardwareFix,
  hardwareProblem,
  missingAdapter,
  modeNote,
  unmappedFields,
} from "../webview/sim_bind";
import type { SimInfo } from "../src/check";
import type { EditResult } from "../src/graph_edits";
import { parseGraph, treePortsOf } from "../src/graph_model";
import { extractSubgraph } from "../src/subgraph_extract";
import { exampleHint } from "../src/input_hint";
import { graphToSubgraph, subgraphToGraph } from "../src/subgraph_view";
import { parse as parseYaml } from "yaml";
import type { PortRole } from "../shared/protocol";
import { overridesTemplate } from "../src/config_overrides";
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
import type { TreeInfo } from "../shared/tree_info";
import { graphsFolders, readBtReport, reportLines } from "../src/bt_report";
import { listInstalledTrees, listTreeFiles, treeBlockName, treePaletteItems } from "../src/tree_files";
import { treeRootLive } from "../shared/tree_live";
import { manifestStamp } from "../src/manifest";
import { AgentClient } from "../src/agent_client";
import { agentSocketPath } from "../../shared/agent_socket";
import { buildProgress } from "../src/fw_process";
import { HOST_ASSETS_REL, readRobotsRoot, resolveRobotsRootDir, ROBOTS_ROOT } from "../src/robots_root";
import type { BoxInfo } from "../src/agent_client";
import type { CrashRecord, GraphView, SimPort } from "../shared/protocol";
import { edgesInFocus, focusOf } from "../webview/edge_focus";
import type { EdgeFocus } from "../webview/edge_focus";
import {
  addSample,
  blockLive,
  dropsOf,
  edgeLive,
  edgeNote,
  edgeText,
  healthOf,
  instanceSample,
  NO_LIVE,
  pinEdgeLive,
  pinEdgeNote,
  removeBox,
  settleAsked,
  simEdgeLive,
  tapOf,
} from "../shared/live_stats";
import type { BoxStatsJson, Live, LiveSample } from "../shared/live_stats";
import { baseImage, createProject, dockerNewArgs, packageNameProblem } from "../src/project_create";
import { LaunchLog, rotateLogs } from "../src/launch_log";
import { graphSha, isFwLaunch, runView } from "../src/run_state";
import { configFilesOf, pendingGroups, unitKey } from "../shared/pending_view";
import type { PendingLine } from "../shared/pending_view";
import { layoutPath, readLayoutExposed, readLayoutRoutes, readLayoutText, writeLayoutText } from "../src/layout";
import { keptRoute, orthoRoute, routeAll, STUB } from "../webview/ortho_route";
import type { Point, Rect } from "../webview/ortho_route";
import { autoLayout } from "../webview/elk_layout";
import { foldGroups, groupOnly, groupPins, placePins, unfoldIds, unfoldMoves } from "../webview/group_view";
import { heldOf, toNodes, wireProblem } from "../webview/graph/layout";
import {
  bezel,
  clampScale,
  flatness,
  jellyAtRest,
  jellyMatrix,
  jellyStep,
  jellyTarget,
  JELLY_MAX,
  lensOffset,
  lensShown,
  lensZoom,
  READ_ZOOM,
  SCALE_MAX,
  SCALE_MIN,
  shownZoom,
  SHOWN_BELOW,
} from "../webview/lens_math";
import type { InternalNode } from "@xyflow/react";
import { readManifest, rosNeeds } from "../src/manifest";
import { HARDWARE_HANDLE, WORLD_ID } from "../shared/protocol";
import { ProjectEnv } from "../src/project_env";
import {
  buildNeeds,
  packageName,
  periodProblem,
  readTypes,
  scaffoldAdded,
  typeIdProblem,
  typeLabel,
  UNITS,
} from "../src/new_block";
import type { Asker } from "../src/new_block";
import { FW_UNITS } from "../shared/spec_model";

const HEAD = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n";
const names = (ports: { name: string }[]) => ports.map((p) => p.name);

test("an empty graph has the required project and box structure", () => {
  const graph = parse(emptyGraphText("jazzy"));
  assert.deepEqual(graph.boxes, ["main"]);
  assert.deepEqual(graph.blocks, []);
  assert.deepEqual(graph.edges, []);
});

function parse(text: string) {
  const r = parseGraph(text);
  assert.ok(r.graph, "should parse");
  return r.graph!;
}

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
  assert.equal(g.edges[0].source, "config://cam.yaml#/left.x");
  assert.equal(g.edges[0].sourcePort, null);
  assert.equal(g.edges[0].targetPort, "params");
});

test("an edge to something not in the file is left to fw check", () => {
  const g = parse(
    HEAD + "      a: { algorithm: fw/Not }\nedges:\n  - a.out -> ghost.in\n  - no arrow\n  - { from: 1 }\n",
  );
  assert.deepEqual(g.edges, []);
  assert.deepEqual(g.blocks[0].outputs, []);
});

test("text that is valid YAML but not yet a graph shows what there is", () => {
  assert.deepEqual(parse("").blocks, []);
  assert.deepEqual(parse("just text").blocks, []);
  assert.deepEqual(parse("boxes: 3\nedges: {}\n").edges, []);
  assert.equal(parse("boxes: { m: { blocks: { a: 1 } } }\n").blocks[0].kind, "");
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
  assert.notEqual(firstColumn[0].y, firstColumn[1].y);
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

test("focus: a node, a port, an edge, and several at once", () => {
  const edges = [
    {
      id: "a.o -> b.i",
      from: "a.o",
      to: "b.i",
      source: "a",
      sourcePort: "o",
      target: "b",
      targetPort: "i",
      crossesBoxes: false,
    },
    {
      id: "a.p -> c.i",
      from: "a.p",
      to: "c.i",
      source: "a",
      sourcePort: "p",
      target: "c",
      targetPort: "i",
      crossesBoxes: false,
    },
    {
      id: "b.o -> c.j",
      from: "b.o",
      to: "c.j",
      source: "b",
      sourcePort: "o",
      target: "c",
      targetPort: "j",
      crossesBoxes: false,
    },
  ];
  const ids = (focus: EdgeFocus[]) => [...edgesInFocus(edges, focus)].sort();
  assert.deepEqual(ids([{ kind: "node", id: "a" }]), ["a.o -> b.i", "a.p -> c.i"], "out of it");
  assert.deepEqual(ids([{ kind: "node", id: "b" }]), ["a.o -> b.i", "b.o -> c.j"], "in and out");
  assert.deepEqual(ids([{ kind: "port", node: "a", port: "p", side: "out" }]), ["a.p -> c.i"]);
  assert.deepEqual(ids([{ kind: "port", node: "c", port: "j", side: "in" }]), ["b.o -> c.j"]);
  assert.deepEqual(
    ids([{ kind: "port", node: "b", port: "i", side: "out" }]),
    [],
    "the same name on the other side is another port",
  );
  assert.deepEqual(ids([{ kind: "edge", id: "a.p -> c.i" }]), ["a.p -> c.i"]);
  assert.deepEqual(
    ids([
      { kind: "edge", id: "a.p -> c.i" },
      { kind: "node", id: "b" },
    ]).length,
    3,
  );
  assert.deepEqual(ids([]), []);
  assert.deepEqual(ids([{ kind: "node", id: "gone" }]), [], "what is no longer there lights nothing");
});

test("focus: a clicked line stays lit while the mouse is on other things; a selected node gives way", () => {
  const edge = (id: string): EdgeFocus => ({ kind: "edge", id });
  const node = (id: string): EdgeFocus => ({ kind: "node", id });
  assert.deepEqual(focusOf(null, [], ["e1"]), [edge("e1")]);
  assert.deepEqual(
    focusOf(edge("e2"), [], ["e1"]),
    [edge("e1"), edge("e2")],
    "another line under the mouse lights as well",
  );
  assert.deepEqual(focusOf(node("b"), [], ["e1"]), [edge("e1"), node("b")], "a node under the mouse lights as well");
  assert.deepEqual(focusOf(null, ["a"], []), [node("a")]);
  assert.deepEqual(focusOf(node("b"), ["a"], []), [node("b")], "a selected node is replaced by what the mouse is on");
  assert.deepEqual(focusOf(null, ["a"], ["e1"]), [edge("e1"), node("a")]);
  assert.deepEqual(
    focusOf(null, [], []),
    [],
    "nothing selected: nothing lit, the clicked line is gone with its selection",
  );
});

test("what a build leaves is noticed, merged or not, and nothing else counts", () => {
  const install = fs.mkdtempSync(path.join(os.tmpdir(), "fw-stamp-"));
  const write = (rel: string, text = "{}") => {
    fs.mkdirSync(path.dirname(path.join(install, rel)), { recursive: true });
    fs.writeFileSync(path.join(install, rel), text);
  };
  try {
    const empty = manifestStamp(install);
    assert.equal(empty, "");
    assert.equal(manifestStamp(path.join(install, "not_there")), "", "no install yet");
    write("share/ament_index/resource_index/x");
    write("setup.bash");
    write("share/other/package.xml");
    assert.equal(manifestStamp(install), "", "not a manifest");
    write("share/merged/fw_manifest.json");
    const merged = manifestStamp(install);
    assert.ok(merged.includes("share/merged/fw_manifest.json"));
    write("pkg/share/pkg/fw_manifest.json");
    const both = manifestStamp(install);
    assert.ok(both.includes("pkg/share/pkg/fw_manifest.json") && both.includes("share/merged"));
    write("pkg/share/pkg/fw_manifest.json", "{ longer }");
    assert.notEqual(manifestStamp(install), both, "rebuilt");
    fs.rmSync(path.join(install, "pkg"), { recursive: true });
    assert.equal(manifestStamp(install), merged, "removed");
  } finally {
    fs.rmSync(install, { recursive: true, force: true });
  }
});

test("Run and Stop: what the agent says and what we started", () => {
  const box = (launch_pid: number | null, sha256 = "s"): BoxInfo => ({
    box: "b",
    pid: 1,
    graph: "/g",
    sha256,
    launch_pid,
  });
  const view = (over: Partial<Parameters<typeof runView>[0]>) =>
    runView({
      childAlive: false,
      stopping: false,
      boxes: [],
      textSha: "s",
      exit: null,
      failure: null,
      agentFailure: null,
      crashes: [],
      ...over,
    });
  assert.deepEqual([view({}).state, view({}).canRun, view({}).canStop], ["idle", true, false]);
  const starting = view({ childAlive: true });
  assert.deepEqual(
    [starting.state, starting.canRun, starting.canStop],
    ["starting", false, true],
    "before its boxes appear it can still be stopped",
  );
  const running = view({ childAlive: true, boxes: [box(5)] });
  assert.deepEqual([running.state, running.canStop, running.stale], ["running", true, false]);
  assert.equal(view({ boxes: [box(5)] }).canStop, true, "after a reload, by the number it reported");
  const outside = view({ boxes: [box(null)] });
  assert.deepEqual([outside.state, outside.canRun, outside.canStop, outside.external], ["running", false, false, true]);
  const stopping = view({ stopping: true, boxes: [box(5)] });
  assert.deepEqual([stopping.state, stopping.canStop, stopping.canRun], ["stopping", false, false], "one signal only");
  assert.equal(view({ stopping: true, childAlive: true }).state, "stopping", "its boxes are gone, it is not");
  assert.equal(view({ stopping: true }).state, "idle");
  assert.equal(view({ boxes: [box(5, "other")] }).stale, true);
  // The box's sha256 (fw's GraphFile::sha256): the text's own; with sub-graphs, the text then each file and its sha256
  assert.equal(graphSha("version: 1\n", []), "09bfcc6a14b83e2192b8673677725c84883ee9cd0c70e45c9ec09daa8f2b2847");
  const sub = graphSha("version: 1\n", [{ file: "/p/graphs/subgraphs/c.subgraph.yaml", sha256: "abc" }]);
  assert.equal(sub, "3a6eec8697d95337bf736570f02ef3bcbbac69bd351b395cc071d0f371f5f95d");
  assert.equal(
    view({ boxes: [box(5, sub)], textSha: sub }).stale,
    false,
    "a graph with a sub-graph runs as it is written",
  );
  assert.equal(view({ exit: "e", childAlive: true }).exit, null, "only once it is over");
  assert.equal(view({ exit: "e" }).exit, "e");
  // Where it records: the session folder a box told, while it runs
  assert.equal(
    view({ boxes: [box(5), { ...box(5), session: "/p/out/runs/20260101-000000_g" }] }).recording,
    "/p/out/runs/20260101-000000_g",
  );
  assert.equal(view({ boxes: [box(5)] }).recording, null, "a box from before it said");
  assert.equal(view({}).recording, null);
  // Red only when a running box writes into it (tap_record: true, or a {session} path); else gray
  assert.equal(view({ boxes: [box(5)], recorders: [] }).records, false);
  assert.equal(view({ boxes: [box(5)], recorders: ["b"] }).records, true);
  assert.equal(view({ boxes: [box(5)] }).records, true, "not told: as before");
  assert.equal(view({ recorders: ["b"] }).records, false, "nothing runs");
  assert.deepEqual(
    recordersOf(
      "version: 1\nboxes:\n  a: { tap_record: true, blocks: {} }\n  b: { blocks: { l: { algorithm: L, path: 'out/{session}/x' } } }\n  c: { tap_record: false }\n",
    ),
    ["a", "b"],
  );
  assert.deepEqual(recordersOf("not: [yaml"), []);
});

test("only a fw launch gets the signal", () => {
  assert.ok(isFwLaunch("/opt/fw/bin/fw launch /p/g.graph.yaml"));
  assert.ok(isFwLaunch("fw launch g.yaml"));
  assert.ok(isFwLaunch("node fake.js fw launch /g"));
  assert.ok(!isFwLaunch(""));
  assert.ok(!isFwLaunch("sleep 30"));
  assert.ok(!isFwLaunch("/usr/bin/python3 ros2 launch g.launch.py"));
  assert.ok(!isFwLaunch("/x/myfw launch g"));
});

test("the agent's socket: where fw_agent puts it", () => {
  assert.equal(agentSocketPath({ XDG_RUNTIME_DIR: "/run/user/7" }, 7), "/run/user/7/fw/agent.sock");
  assert.equal(agentSocketPath({}, 7), "/tmp/fw-7/agent.sock");
  assert.equal(agentSocketPath({ XDG_RUNTIME_DIR: "" }, 7), "/tmp/fw-7/agent.sock");
});

// The viewer leaves the uid to the default. It once came from os.userInfo(), which throws for a uid with no
// /etc/passwd entry (a container started with -u <uid>): the viewer did not activate at all.
test("the agent's socket: the default uid is the process's, with no user lookup", () => {
  const nodeOs = require("node:os") as { userInfo: unknown }; // the module itself: an import cannot be assigned to
  const lookup = nodeOs.userInfo;
  nodeOs.userInfo = () => {
    throw new Error("uv_os_get_passwd returned ENOENT");
  };
  try {
    assert.equal(agentSocketPath({}), `/tmp/fw-${process.getuid!()}/agent.sock`);
  } finally {
    nodeOs.userInfo = lookup;
  }
});

test("the fixed robots root: fw robots root --json, and the same constants as fw's sim_protocol.hpp", () => {
  const json = (status: string, devcontainer = "fixed") =>
    JSON.stringify({
      fw_robots_root: 1,
      fixed: true,
      host: "~/.local/share/fw/assets/robots",
      target: "/robots",
      dir: "/robots",
      status,
      available: status !== "unmounted",
      in_container: true,
      devcontainer,
    });
  const parsed = readRobotsRoot(json("mounted_ro"));
  assert.ok(parsed);
  assert.equal(parsed.host, "~/.local/share/fw/assets/robots");
  assert.equal(parsed.target, "/robots");
  assert.equal(parsed.status, "mounted_ro");
  assert.equal(parsed.available, true);
  assert.equal(parsed.devcontainer, "fixed");
  assert.equal(readRobotsRoot(JSON.stringify({ fw_robots_root: 2, host: "/x", target: "/robots" })), null); // unknown version
  assert.equal(readRobotsRoot("robots root: /robots"), null);
  assert.equal(
    resolveRobotsRootDir({ FW_ASSETS_DIR: "/tmp/custom_assets" }),
    path.join("/tmp/custom_assets", "robots"),
  );
  const header = fs.readFileSync(path.join(path.resolve(__dirname, "../.."), "../include/fw/sim_protocol.hpp"), "utf8");
  assert.equal(header.match(/robots_root = "([^"]+)";/)?.[1], ROBOTS_ROOT);
  assert.equal(header.match(/host_assets_rel = "([^"]+)";/)?.[1], HOST_ASSETS_REL);
});

// The editor's folders: src/ runs in the extension host, webview/ in the pages, shared/ in both. Neither side imports
// the other, and shared/ imports only itself and yaml: no vscode, no node: module
test("the folders: src and webview do not import each other; shared imports only itself and yaml", () => {
  const root = path.resolve(__dirname, "../..");
  const imports = (dir: string) =>
    fs
      .readdirSync(path.join(root, dir), { recursive: true, encoding: "utf8" })
      .filter((f) => /\.tsx?$/.test(f))
      .flatMap((f) =>
        [...fs.readFileSync(path.join(root, dir, f), "utf8").matchAll(/(?:from |import\(|import )"([^"]+)"/g)].map(
          (m) => `${dir}/${f}: ${m[1]}`,
        ),
      );
  assert.ok(
    imports("shared").length > 0 &&
      imports("webview").some((i) => i.endsWith("graph/canvas.tsx: ../../shared/protocol")),
  );
  assert.deepEqual(
    imports("src").filter((i) => i.includes("../webview/")),
    [],
  );
  assert.deepEqual(
    imports("webview").filter((i) => i.includes("../src/")),
    [],
  );
  assert.deepEqual(
    imports("shared").filter((i) => !/: (\.\/\w+|yaml)$/.test(i)),
    [],
  );
});

test("the agent's connection: replies in order, pushes apart, and it comes back", async () => {
  const dir = fs.mkdtempSync("/tmp/fw-ac-");
  const file = path.join(dir, "fw", "agent.sock");
  fs.mkdirSync(path.dirname(file));
  const seen: string[] = [];
  const sockets: net.Socket[] = [];
  let boxesNow = [{ box: "a", pid: 1, graph: "/g", sha256: "s", launch_pid: null }];
  const listen = () =>
    net
      .createServer((s) => {
        sockets.push(s);
        s.setEncoding("utf8");
        let buffer = "";
        s.on("error", () => {});
        s.on("data", (d: string) => {
          buffer += d;
          for (let end = buffer.indexOf("\n"); end >= 0; end = buffer.indexOf("\n")) {
            const m = JSON.parse(buffer.slice(0, end));
            buffer = buffer.slice(end + 1);
            seen.push(m.op);
            // A push in the middle must not be taken for the reply; lines may come apart too
            if (m.op === "subscribe")
              s.write(
                JSON.stringify({ ok: true, boxes: boxesNow, crashes: [{ box: "old", pid: 7, graph: "/g", time: 1 }] }) +
                  "\n",
              );
            else {
              s.write('{"op":"stats","box":"a"}\n{"ok"');
              s.write(`:true,"said":${JSON.stringify(m.op)}}\n`);
            }
          }
        });
      })
      .listen(file);
  let server = listen();
  await new Promise((r) => server.once("listening", r));
  const pushes: unknown[] = [];
  const client = new AgentClient(
    async () => ({ XDG_RUNTIME_DIR: dir }),
    () => {},
    (m) => pushes.push(m.op),
  );
  const until = async (ok: () => boolean) => {
    for (const end = Date.now() + 5000; !ok();) {
      assert.ok(Date.now() < end, "in time");
      await new Promise((r) => setTimeout(r, 10));
    }
  };
  try {
    client.open();
    await until(() => client.boxes.length === 1);
    assert.deepEqual(
      await Promise.all([client.request({ op: "one" }), client.request({ op: "two" })]).then((r) =>
        r.map((x) => x.said),
      ),
      ["one", "two"],
    );
    assert.deepEqual(pushes, ["stats", "stats"]);
    sockets[0].write(
      JSON.stringify({ op: "box_up", info: { box: "b", pid: 2, graph: "/g", sha256: "s", launch_pid: 9 } }) + "\n",
    );
    await until(() => client.boxes.length === 2);
    assert.deepEqual(
      client.crashes.map((c) => c.box),
      ["old"],
      "from the reply",
    );
    sockets[0].write(
      JSON.stringify({
        op: "box_down",
        box: "a",
        pid: 1,
        crashed: true,
        crash: { box: "a", pid: 1, graph: "/g", time: 2 },
      }) + "\n",
    );
    await until(() => client.boxes.length === 1);
    assert.deepEqual(
      client.crashes.map((c) => c.box),
      ["old", "a"],
      "known before anyone is told that the boxes changed",
    );
    for (let pid = 10; pid < 60; ++pid)
      sockets[0].write(
        JSON.stringify({
          op: "box_down",
          box: "c",
          pid,
          crashed: true,
          crash: { box: "c", pid, graph: "/g", time: 3 },
        }) + "\n",
      );
    await until(() => client.crashes.at(-1)?.pid === 59);
    assert.deepEqual([client.crashes.length, client.crashes[0].pid], [50, 10], "as many as the agent keeps");
    sockets[0].write(
      JSON.stringify({
        op: "box_down",
        box: "d",
        pid: 60,
        crashed: true,
        crash: { box: "d", pid: 60, graph: "/other", time: 4 },
      }) + "\n",
    );
    await until(() => client.crashes.at(-1)?.pid === 60);
    sockets[0].write(JSON.stringify({ op: "crashes_cleared", graph: "/g" }) + "\n");
    await until(() => client.crashes.length === 1);
    assert.equal(client.crashes[0].graph, "/other", "only that graph's");

    // Gone: what is known stays until it is told otherwise, and a question fails at once
    const waiting = client.request({ op: "lost" });
    sockets[0].destroy();
    server.close();
    await waiting.catch(() => {});
    await until(() => !client.connected);
    assert.equal(client.boxes.length, 1);
    await assert.rejects(client.request({ op: "x" }), /not connected/);

    fs.rmSync(file, { force: true });
    boxesNow = [];
    server = listen();
    await until(() => client.connected && client.boxes.length === 0);
  } finally {
    client.close();
    server.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a graph of only a cycle gets places too", () => {
  const g = parse(
    HEAD + "      a: { algorithm: x }\n      b: { algorithm: x }\nedges:\n  - a.o -> b.i\n  - b.o -> a.i\n",
  );
  assert.notEqual(g.blocks[0].x, g.blocks[1].x);
});

function ok(r: EditResult): string {
  assert.ok("text" in r, "error" in r ? r.error : "");
  return r.text;
}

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
  assert.ok(!a.split("act:")[0].includes("cam:"));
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
  assert.equal(e.resources[0].box, "act");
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
  assert.equal(g.edges[0].crossesBoxes, false);
  assert.equal(g.blocks[0].threads, 3);
  assert.equal(g.blocks[1].threads, 5, "the graph's override");
  assert.equal(g.blocks[0].reentrant, true);
  assert.deepEqual(g.blocks[0].handlers[0].uses, [{ port: "b", optional: true }]);
});

const MANIFEST = JSON.stringify({
  fw_manifest: 1,
  packages: [
    {
      package: "p",
      blocks: [
        {
          name: "Plan",
          kind: "algorithm",
          source: { file: "src/plan.cpp", line: 42 },
          inputs: [{ name: "g", type: "a/G", trigger: "latest" }],
          outputs: [
            { name: "o", type: "a/O" },
            { name: "t", type: "T", generic: true },
          ],
          calls: [{ name: "c", request: "a/Q", response: "a/R" }],
          serves: [{ name: "s", request: "a/Q", response: "a/R" }],
          resources: [
            { name: "m", type: "a/M" },
            { name: "f", type: "fw/File" },
          ],
        },
        { name: "cam", kind: "driver", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "bus", kind: "device", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "in", kind: "ros_input", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
        { name: "cfg", kind: "fs_plugin", inputs: [], outputs: [], calls: [], serves: [], resources: [] },
      ],
    },
  ],
  builtin: [{ name: "fw/Not", kind: "algorithm", inputs: [], outputs: [], calls: [], serves: [], resources: [] }],
});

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
  assert.equal(p.inputs[0].trigger, "latest");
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
  assert.equal(blocks.get("x")!.inputs[0].unknown, false);
  assert.equal(blocks.get("tr")!.missing, false, "transports are not in manifests");
  assert.equal(blocks.get("tr")!.inputs[0].unknown, false);
  assert.equal(parse(HEAD + "      x: { algorithm: nope }\n").blocks[0].missing, false, "no manifest, nothing to say");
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
  assert.equal(g.edges[0].sourcePort, null);
  assert.equal(g.edges[1].sourcePort, "version");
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
  assert.ok(pos.get("b")![1] > 500);
  assert.ok(pos.get("c")![1] > pos.get("b")![1]);
});

test("the layout file: sorted whole numbers; anything else reads as nothing", () => {
  assert.equal(layoutPath("/g/foo.graph.yaml"), "/g/foo.graph.layout.json");
  const text = writeLayoutText({ b: { x: 1.4, y: 2.6 }, a: { x: -3, y: 0 } });
  assert.equal(
    text,
    '{\n  "version": 1,\n  "nodes": {\n    "a": {\n      "x": -3,\n      "y": 0\n    },\n    "b": {\n      "x": 1,\n      "y": 3\n    }\n  }\n}\n',
  );
  assert.deepEqual(readLayoutText(text), { a: { x: -3, y: 0 }, b: { x: 1, y: 3 } });
  for (const bad of [
    "",
    "nope",
    "null",
    "[]",
    '{"version":2,"nodes":{"a":{"x":1,"y":1}}}',
    '{"version":1}',
    '{"version":1,"nodes":3}',
  ])
    assert.deepEqual(readLayoutText(bad), {}, bad);
  assert.deepEqual(readLayoutText('{"version":1,"nodes":{"a":{"x":"1","y":1},"b":null,"c":{"x":1,"y":2}}}'), {
    c: { x: 1, y: 2 },
  });
});

test("the layout file keeps the edges' lines, each on a line of its own", () => {
  const text = writeLayoutText(
    { a: { x: 0, y: 0 } },
    {
      "b->a": [
        [0.4, 1],
        [10, 1],
        [10, 20.6],
      ],
      "a->b": [
        [1, 2],
        [3, 2],
      ],
    },
  );
  assert.equal(
    text,
    '{\n  "version": 1,\n  "nodes": {\n    "a": {\n      "x": 0,\n      "y": 0\n    }\n  },\n  "edges": {\n    "a->b": [[1,2],[3,2]],\n    "b->a": [[0,1],[10,1],[10,21]]\n  }\n}\n',
  );
  assert.deepEqual(readLayoutText(text), { a: { x: 0, y: 0 } });
  assert.deepEqual(readLayoutRoutes(text), {
    "a->b": [
      [1, 2],
      [3, 2],
    ],
    "b->a": [
      [0, 1],
      [10, 1],
      [10, 21],
    ],
  });
  assert.equal(writeLayoutText({}, {}), writeLayoutText({}));
  // A group's chosen ports, sorted, beside the places; none chosen: nothing written
  const withPins = writeLayoutText({ a: { x: 0, y: 0 } }, {}, { loop: ["e.spare", "a.joint"], empty: [] });
  assert.deepEqual(readLayoutExposed(withPins), { loop: ["a.joint", "e.spare"] });
  assert.deepEqual(readLayoutText(withPins), { a: { x: 0, y: 0 } });
  assert.equal(writeLayoutText({}, {}, { empty: [] }), writeLayoutText({}));
  assert.deepEqual(
    readLayoutRoutes('{"version":1,"nodes":{},"edges":{"x":[[1,2]],"y":[[1,"2"],[3,4]],"z":3,"w":[[1,2],[3,4]]}}'),
    {
      w: [
        [1, 2],
        [3, 4],
      ],
    },
  );
  assert.deepEqual(readLayoutRoutes(writeLayoutText({ a: { x: 0, y: 0 } })), {});
});

// Whether a line in right angles stays out of a node, its two ends aside
function clearOf(points: Point[], r: Rect): boolean {
  for (let i = 1; i < points.length; i++) {
    const [a, b] = [points[i - 1], points[i]];
    if (a.x !== b.x && a.y !== b.y) return false;
    const [x0, x1, y0, y1] = [Math.min(a.x, b.x), Math.max(a.x, b.x), Math.min(a.y, b.y), Math.max(a.y, b.y)];
    if (x1 > r.x + 1 && x0 < r.x + r.width - 1 && y1 > r.y + 1 && y0 < r.y + r.height - 1) return false;
  }
  return true;
}

test("an edge's line: once halfway forward, round its own node or back to one before it", () => {
  assert.deepEqual(orthoRoute({ x: 0, y: 10 }, { x: 100, y: 10 }, null, null), [
    { x: 0, y: 10 },
    { x: 100, y: 10 },
  ]);
  assert.deepEqual(
    orthoRoute({ x: 0, y: 10 }, { x: 100, y: 50 }, null, null).map((p) => p.x),
    [0, 50, 50, 100],
  );
  // Back to itself: out right, round below (the ends are nearer the bottom), in from the left, clear of the node
  const node = { x: 0, y: 0, width: 180, height: 100 };
  const self = orthoRoute({ x: 180, y: 80 }, { x: 0, y: 70 }, node, node);
  assert.ok(clearOf(self, node));
  assert.equal(self[2].y, 100 + STUB);
  assert.ok(self[1].x > 180 && self[3].x < 0);
  // Nearer the top, round above
  assert.equal(orthoRoute({ x: 180, y: 20 }, { x: 0, y: 30 }, node, node)[2].y, -STUB);
  // A second line of the same node goes round further out
  const second = orthoRoute({ x: 180, y: 80 }, { x: 0, y: 70 }, node, node, 1);
  assert.ok(second[2].y > self[2].y && second[1].x > self[1].x);
  // Back to a node just below: through the gap between them, clear of both
  const lower = { x: 0, y: 160, width: 180, height: 100 };
  const back = orthoRoute({ x: 180, y: 50 }, { x: 0, y: 210 }, node, lower);
  assert.equal(back[2].y, 130);
  assert.ok(clearOf(back, node) && clearOf(back, lower));
  // Back to one beside it at the same height: round both
  const left = { x: -300, y: 20, width: 180, height: 60 };
  const beside = orthoRoute({ x: 180, y: 50 }, { x: -300, y: 50 }, node, left);
  assert.ok(clearOf(beside, node) && clearOf(beside, left));
});

test("the layout's line stands while its ends are where they were", () => {
  const route: [number, number][] = [
    [180, 50],
    [200, 50],
    [200, 130],
    [-20, 130],
    [-20, 210],
    [0, 210],
  ];
  const kept = keptRoute(route, { x: 180.6, y: 50.4 }, { x: 0, y: 209 })!;
  assert.deepEqual(kept[0], { x: 180.6, y: 50.4 });
  assert.equal(kept[1].y, 50.4); // still level with its end
  assert.equal(kept[4].y, 209);
  assert.equal(keptRoute(route, { x: 180, y: 80 }, { x: 0, y: 210 }), null); // a node moved
  assert.equal(keptRoute(undefined, { x: 0, y: 0 }, { x: 1, y: 1 }), null);
});

test("auto layout: no node on another, boxes round what is in them, loops in right angles clear of the nodes", async () => {
  const text = [
    "boxes:",
    "  p:",
    "    blocks:",
    "      a: {algorithm: x/A}",
    "      b: {algorithm: x/B}",
    "  q:",
    "    blocks:",
    "      c: {algorithm: x/C}",
    "edges:",
    "  - a.out -> b.in",
    "  - b.out -> a.in",
    "  - b.out -> b.in",
    "  - b.out -> c.in",
    "",
  ].join("\n");
  const parsed = parseGraph(text);
  assert.ok(parsed.graph, String(parsed.error));
  const graph = parsed.graph;
  // What the canvas would have measured: a card 180 wide, an input at the left 40 down, an output at the right
  const internal = (id: string) =>
    ({
      measured: { width: 180, height: 80 },
      internals: {
        positionAbsolute: { x: 0, y: 0 },
        handleBounds: {
          target: [{ id: "in", x: -4, y: 36, width: 8, height: 8, position: "left", type: "target", nodeId: id }],
          source: [{ id: "out", x: 176, y: 36, width: 8, height: 8, position: "right", type: "source", nodeId: id }],
        },
      },
    }) as unknown as InternalNode;
  const laid = await autoLayout(graph, internal, { margin: 18, title: 30 });
  assert.deepEqual(laid.nodes.map((n) => n.id).sort(), ["@world", "a", "b", "c"]); // the robot's node, no robot yet, with the rest
  assert.equal(Math.min(...laid.nodes.map((n) => n.x)), 0, "from the origin, as before");
  assert.equal(Math.min(...laid.nodes.map((n) => n.y)), 0);
  const rect = new Map(laid.nodes.map((n) => [n.id, { x: n.x, y: n.y, width: 180, height: 80 }]));
  const ids = [...rect.keys()];
  for (const i of ids)
    for (const j of ids) {
      if (i >= j) continue;
      const [r, s] = [rect.get(i)!, rect.get(j)!];
      assert.ok(
        r.x + r.width <= s.x || s.x + s.width <= r.x || r.y + r.height <= s.y || s.y + s.height <= r.y,
        `${i} on ${j}`,
      );
    }
  // c is in another box: its frame (18 round, a title of 30) clear of p's
  const frame = (ns: string[]) => {
    const rs = ns.map((n) => rect.get(n)!);
    const x = Math.min(...rs.map((r) => r.x)) - 18,
      y = Math.min(...rs.map((r) => r.y)) - 48;
    return {
      x,
      y,
      width: Math.max(...rs.map((r) => r.x + r.width)) + 18 - x,
      height: Math.max(...rs.map((r) => r.y + r.height)) + 18 - y,
    };
  };
  const [p, q] = [frame(["a", "b"]), frame(["c"])];
  assert.ok(p.x + p.width <= q.x || q.x + q.width <= p.x || p.y + p.height <= q.y || q.y + q.height <= p.y);
  assert.equal(Object.keys(laid.routes).length, 4);
  for (const e of graph.edges) {
    const line = laid.routes[e.id].map(([x, y]) => ({ x, y }));
    const [s, t] = [rect.get(e.source)!, rect.get(e.target)!];
    // Each end where React Flow puts it
    assert.deepEqual(line[0], { x: s.x + 184, y: s.y + 40 }, e.id);
    assert.deepEqual(line[line.length - 1], { x: t.x - 4, y: t.y + 40 }, e.id);
    for (const r of rect.values()) assert.ok(clearOf(line.slice(1, -1), r), `${e.id} through a node`);
  }
});

test("routeAll: every line round the nodes, none on another, short ones straight", () => {
  const a = { x: 0, y: 0, width: 100, height: 60 },
    m = { x: 150, y: -20, width: 100, height: 100 },
    b = { x: 300, y: 0, width: 100, height: 60 };
  const nodes = [a, m, b];
  const lines = routeAll(
    [
      { id: "over", s: { x: 100, y: 30 }, t: { x: 300, y: 30 }, kept: null },
      { id: "beside", s: { x: 100, y: 40 }, t: { x: 300, y: 40 }, kept: null },
      { id: "back", s: { x: 400, y: 30 }, t: { x: 0, y: 30 }, kept: null },
    ],
    nodes,
  );
  for (const [id, line] of Object.entries(lines)) {
    for (const r of nodes) assert.ok(clearOf(line.slice(1, -1), r), `${id} through a node`);
    // in right angles, out to the right of s and into t from the left
    line.slice(1).forEach((q, i) => assert.ok(q.x === line[i].x || q.y === line[i].y, `${id} not square`));
    assert.ok(line[1].x > line[0].x && line[line.length - 2].x < line[line.length - 1].x, id);
  }
  // No two lie on each other: the segments between turns of different lines do not overlap on one axis
  const segs = Object.entries(lines).flatMap(([id, ps]) => ps.slice(2, -1).map((q, i) => ({ id, a: ps[i + 1], b: q })));
  for (const p of segs)
    for (const q of segs) {
      if (p.id >= q.id) continue;
      const vertical = (x: typeof p) => x.a.x === x.b.x;
      if (vertical(p) !== vertical(q)) continue;
      const [k1, k2] = vertical(p) ? [p.a.x, q.a.x] : [p.a.y, q.a.y];
      const [l1, h1] = vertical(p)
        ? [Math.min(p.a.y, p.b.y), Math.max(p.a.y, p.b.y)]
        : [Math.min(p.a.x, p.b.x), Math.max(p.a.x, p.b.x)];
      const [l2, h2] = vertical(q)
        ? [Math.min(q.a.y, q.b.y), Math.max(q.a.y, q.b.y)]
        : [Math.min(q.a.x, q.b.x), Math.max(q.a.x, q.b.x)];
      assert.ok(Math.abs(k1 - k2) >= 4 || Math.min(h1, h2) - Math.max(l1, l2) <= 1, `${p.id} on ${q.id}`);
    }
  // Two nodes closer than two stubs: straight across
  assert.deepEqual(
    routeAll(
      [{ id: "s", s: { x: 100, y: 30 }, t: { x: 125, y: 30 }, kept: null }],
      [a, { x: 125, y: 0, width: 50, height: 60 }],
    ).s,
    [
      { x: 100, y: 30 },
      { x: 125, y: 30 },
    ],
  );
  // A node closer to a port than a line's room: the line still goes round it, not through
  const speed = { x: 1003, y: 600, width: 212, height: 152 },
    motors = { x: 1240, y: 572, width: 230, height: 130 };
  const hw = routeAll([{ id: "hw", s: { x: 700, y: 636 }, t: { x: 1240, y: 636 }, kept: null }], [speed, motors]).hw;
  assert.ok(clearOf(hw.slice(1, -1), speed), JSON.stringify(hw));
  // A kept line stays as it is; one that goes far round is routed again
  const kept = [
    { x: 100, y: 30 },
    { x: 120, y: 30 },
    { x: 120, y: -40 },
    { x: 280, y: -40 },
    { x: 280, y: 30 },
    { x: 300, y: 30 },
  ];
  assert.deepEqual(routeAll([{ id: "k", s: kept[0], t: kept[5], kept }], nodes).k, kept);
  const far = [
    { x: 100, y: 30 },
    { x: 120, y: 30 },
    { x: 120, y: 3000 },
    { x: 280, y: 3000 },
    { x: 280, y: 30 },
    { x: 300, y: 30 },
  ];
  assert.ok(Math.max(...routeAll([{ id: "f", s: far[0], t: far[5], kept: far }], nodes).f.map((p) => p.y)) < 200);
});

test("auto layout: the robot's node with the rest, and room between the blocks of a box", async () => {
  const text = [
    "robots:",
    "  rover: { kind: rover }",
    "boxes:",
    "  p:",
    "    blocks:",
    "      a: {algorithm: x/A}",
    "      b: {algorithm: x/B}",
    "edges:",
    "  - a.out -> b.in",
    "  - robot://rover/hardware -> a.in",
    "",
  ].join("\n");
  const parsed = parseGraph(text);
  assert.ok(parsed.graph?.world, String(parsed.error));
  const internal = (id: string) =>
    ({
      measured: { width: 180, height: 80 },
      internals: {
        positionAbsolute: { x: 0, y: 0 },
        handleBounds: {
          target:
            id === "@world"
              ? []
              : [{ id: "in", x: -4, y: 36, width: 8, height: 8, position: "left", type: "target", nodeId: id }],
          source: [
            {
              id: id === "@world" ? "hardware" : "out",
              x: 176,
              y: 36,
              width: 8,
              height: 8,
              position: "right",
              type: "source",
              nodeId: id,
            },
          ],
        },
      },
    }) as unknown as InternalNode;
  const laid = await autoLayout(parsed.graph, internal, { margin: 18, title: 30 });
  const at = new Map(laid.nodes.map((n) => [n.id, n]));
  assert.ok(at.has("@world"), "the robot's node is placed too");
  assert.ok(at.get("@world")!.x + 180 < at.get("a")!.x, "left of what it feeds");
  assert.ok(
    at.get("b")!.x - (at.get("a")!.x + 180) >= 80,
    `the layers of a box as far apart as the graph's: ${JSON.stringify(laid.nodes)}`,
  );
  assert.equal(Object.keys(laid.routes).length, 2, "the line from the robot too, across the box's side");
});

test("reading fw check's output", () => {
  assert.deepEqual(readCheckOutput('{"fw_check":1,"diagnostics":[]}'), {
    diagnostics: [],
    budget: null,
    trees: [],
    sim: null,
    robots: [],
    hardware: [],
    subgraphs: [],
    subFiles: [],
    instancePorts: [],
    targetsChecked: [],
    graphRead: true,
  });
  const budget = { cores: 4, cores_declared: true, total: 2, boxes: [{ name: "p", workers: 2, threads: 2 }] };
  assert.deepEqual(readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], budget })), {
    diagnostics: [],
    budget,
    trees: [],
    sim: null,
    robots: [],
    hardware: [],
    subgraphs: [],
    subFiles: [],
    instancePorts: [],
    targetsChecked: [],
    graphRead: true,
  });
  // The graph file did not read (an error in it): no sha256, and what fw says of the world is not the graph's
  assert.equal(
    (readCheckOutput('{"fw_check":1,"sha256":"","diagnostics":[],"sim":null}') as { graphRead: boolean }).graphRead,
    false,
  );
  const subFiles = [{ file: "/p/graphs/subgraphs/c.subgraph.yaml", sha256: "abc" }];
  assert.deepEqual(
    (readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], sub_files: subFiles })) as { subFiles: unknown })
      .subFiles,
    subFiles,
  );
  assert.equal(
    (readCheckOutput('{"fw_check":1,"sha256":"ab12","diagnostics":[]}') as { graphRead: boolean }).graphRead,
    true,
  );
  // A top-level instance's config pin; a nested one has none (config: null)
  const files = [
    {
      key: "g.yaml",
      uri: "config://g.yaml",
      default_path: "/p/config/g.yaml",
      read_only: false,
      overridden_keys: ["/k"],
    },
  ];
  const read = readCheckOutput(
    JSON.stringify({
      fw_check: 1,
      diagnostics: [],
      subgraphs: [
        { name: "left", config: { overrides: "config://over.yaml#/left", files } },
        { name: "left__d", config: null },
      ],
    }),
  );
  assert.deepEqual(typeof read === "string" ? read : read.subgraphs, [
    { name: "left", overrides: "config://over.yaml#/left", files },
  ]);
  assert.match(readCheckOutput("nonsense") as string, /no result/);
  assert.match(readCheckOutput('{"fw_check":2,"diagnostics":[]}') as string, /format 1, fw gave 2/);
  const both = readCheckOutput(JSON.stringify({ fw_check: 1, diagnostics: [], targets_checked: ["real", "sim"] }));
  assert.deepEqual(typeof both === "string" ? both : both.targetsChecked, ["real", "sim"]);
});

// Problems and the canvas show the current target's; the other's only as a count on the switch
test("diagnostics under a target: what it found or both did; the other target's counted", () => {
  const d = (message: string, targets: string[] | undefined, severity: "error" | "warning" = "error") => ({
    severity,
    code: "",
    message,
    line: 1,
    column: 1,
    blocks: [],
    ports: [],
    edges: [],
    boxes: [],
    resources: [],
    targets,
  });
  const all = [
    d("both", ["real", "sim"]),
    d("real 1", ["real"]),
    d("real 2", ["real"], "warning"),
    d("sim", ["sim"]),
    d("old fw", undefined),
    d("parse", []),
  ];
  const sim = forTarget(all, ["real", "sim"], "sim");
  assert.deepEqual(
    sim.shown.map((x) => x.message),
    ["both", "sim", "old fw", "parse"],
  );
  assert.deepEqual(sim.elsewhere, { target: "real", errors: 1, warnings: 1 });
  const real = forTarget(all, ["real", "sim"], "real");
  assert.deepEqual(
    real.shown.map((x) => x.message),
    ["both", "real 1", "real 2", "old fw", "parse"],
  );
  assert.deepEqual(real.elsewhere, { target: "sim", errors: 1, warnings: 0 });
  assert.equal(
    forTarget([d("both", ["real", "sim"])], ["real", "sim"], "sim").elsewhere,
    null,
    "nothing only the other finds",
  );
  // Sim with no world yet: fw checked only real, and there is nothing to compare
  assert.deepEqual(forTarget(all, ["real"], "sim"), { shown: all, elsewhere: null });
});

const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "fw-editor-unit-"));
process.on("exit", () => fs.rmSync(scratch, { recursive: true, force: true }));

function fakeFw(script: string): NodeJS.ProcessEnv {
  const bin = fs.mkdtempSync(path.join(scratch, "bin-"));
  fs.writeFileSync(path.join(bin, "fw"), "#!/bin/sh\n" + script + "\n", { mode: 0o755 });
  return { PATH: `${bin}:${process.env.PATH}` };
}

const check = (env: NodeJS.ProcessEnv, signal = new AbortController().signal, timeoutMs = 10_000) =>
  runCheck(path.join(scratch, "a.graph.yaml"), "text", env, signal, timeoutMs);

test("the check gets the unsaved text and the file's path", async () => {
  const env = fakeFw(`read -r line; printf '{"fw_check":1,"diagnostics":[{"message":"%s %s"}]}' "$line" "$4"; exit 1`);
  const r = await runCheck(path.join(scratch, "a.graph.yaml"), "unsaved\n", env, new AbortController().signal);
  assert.equal(r.diagnostics?.[0].message, `unsaved ${path.join(scratch, "a.graph.yaml")}`);
});

test("a check that hangs ends at its time limit, holding its pipes or not", async () => {
  const start = Date.now();
  const r = await check(fakeFw("sleep 30 & wait"), undefined, 100);
  assert.match(r.failure!, /did not finish within 0.1 s/);
  assert.ok(Date.now() - start < 5000);
});

test("a check that is not fw says what it printed", async () => {
  const r = await check(fakeFw("echo nope >&2; exit 3"));
  assert.match(r.failure!, /exit code 3\): nope/);
});

test("no fw is a clear failure", async () => {
  const r = await check({ PATH: scratch });
  assert.match(r.failure!, /not on the PATH/);
});

test("a stale check can be stopped", async () => {
  const abort = new AbortController();
  const pending = check(fakeFw("exec sleep 30"), abort.signal);
  abort.abort();
  await pending;
});

test("the setup script's variables, without what it prints, read again when it changes", async () => {
  const script = path.join(scratch, "setup.bash");
  const env = new ProjectEnv();
  fs.writeFileSync(script, 'echo FW_NOISE=printed\nexport FW_A="one\ntwo"\n');
  const first = await env.get(script);
  assert.equal(first.env?.FW_A, "one\ntwo");
  assert.equal(first.env?.FW_NOISE, undefined);
  assert.equal(await env.get(script), await env.get(script), "cached");
  fs.writeFileSync(script, "export FW_A=three\n");
  fs.utimesSync(script, new Date(), new Date(Date.now() + 5000));
  assert.equal((await env.get(script)).env?.FW_A, "three");
});

test("a setup script that fails, or is not there, says so", async () => {
  const script = path.join(scratch, "bad.bash");
  fs.writeFileSync(script, "echo broken >&2\nfalse\n");
  const bad = await new ProjectEnv().get(script);
  assert.match(bad.failure!, /failed \(exit code 1\): broken/);
  const none = await new ProjectEnv().get(path.join(scratch, "none.bash"));
  assert.match(none.failure!, /does not exist: build the project first \(Build on the canvas, or fw: Build\)/);
});

// ---- What runs ----

const noLatency = { count: 0, mean_ns: 0, p95_ns: 0, max_ns: 0 };
const port = (block: string, name: string, received: number, dropped = 0) => ({
  block,
  port: name,
  received,
  dropped,
  coalesced: 0,
  discarded: 0,
  sync_unmatched: 0,
});
const sample = (box: string, pid: number, at: number, over: Partial<BoxStatsJson>) => ({
  box,
  pid,
  state: "active",
  at,
  stats: boxStats(over),
});

const LIVE_GRAPH = parse(`version: 1
boxes:
  one:
    blocks:
      a: { algorithm: fw/Not }
      b: { algorithm: fw/Not }
    resources:
      r: { type: fw/int }
  two:
    blocks:
      c: { algorithm: fw/Not }
edges:
  - a.out -> b.a
  - a.out -> c.a
  - r -> b.b
  - b.out -> out://x.mcap
  - c.out -> out://x.mcap:save
  - config://p.yaml#/k -> c.b
`);
const liveEdge = (from: string, to: string) => LIVE_GRAPH.edges.find((e) => e.from === from && e.to === to)!;

test("a rate takes two samples of one process, and a counter going back is not a rate", () => {
  const edge = liveEdge("a.out", "b.a");
  let live: Live = addSample(NO_LIVE, sample("one", 1, 1000, { ports: [port("b", "a", 10)] }));
  assert.equal(edgeLive(LIVE_GRAPH, edge, live)!.rate, null);
  live = addSample(live, sample("one", 1, 3000, { ports: [port("b", "a", 30)] }));
  assert.equal(edgeLive(LIVE_GRAPH, edge, live)!.rate, 10);
  assert.equal(
    edgeLive(LIVE_GRAPH, edge, addSample(live, sample("one", 1, 4000, { ports: [port("b", "a", 5)] })))!.rate,
    null,
    "configured again",
  );
  assert.equal(
    edgeLive(LIVE_GRAPH, edge, addSample(live, sample("one", 2, 4000, { ports: [port("b", "a", 50)] })))!.rate,
    null,
    "a new process",
  );
  assert.equal(removeBox(live, 2), live, "not there: the same");
  assert.equal(removeBox(live, 1).size, 0);
});

test("an edge's drops are the receiving port's, and between boxes also what its subscription lost", () => {
  const live = addSample(
    addSample(NO_LIVE, sample("one", 1, 1000, { ports: [port("b", "a", 1), port("b", "b", 1, 9)] })),
    sample("two", 2, 1000, {
      ports: [port("c", "a", 4, 2)],
      remote_in: [
        { topic: "/fw/one/a/out", received: 4, lost: 5 },
        { topic: "/fw/one/other/out", received: 4, lost: 100 },
      ],
    }),
  );
  const within = edgeLive(LIVE_GRAPH, liveEdge("a.out", "b.a"), live)!;
  assert.equal(dropsOf(within), 0, "another port's do not count");
  const across = edgeLive(LIVE_GRAPH, liveEdge("a.out", "c.a"), live)!;
  assert.deepEqual([across.dropped, across.lost], [2, 5]);
  assert.equal(edgeText(across), "– /s · dropped 2 (queue full) · lost 5 (between boxes)");
  assert.equal(
    edgeLive(LIVE_GRAPH, liveEdge("a.out", "c.a"), addSample(NO_LIVE, sample("one", 1, 1000, {}))),
    null,
    "its box does not run",
  );
  assert.equal(
    edgeLive(LIVE_GRAPH, liveEdge("r", "b.b"), addSample(NO_LIVE, sample("one", 1, 1000, {}))),
    null,
    "a resource has no queue",
  );
});

test("an edge into a URI finds the plugin's instance, with the box in its name when several boxes use it", () => {
  const plain = addSample(
    NO_LIVE,
    sample("one", 1, 1000, { ports: [port("out://x.mcap", "in", 3, 1), port("out://x.mcap", "save", 0)] }),
  );
  assert.equal(edgeLive(LIVE_GRAPH, liveEdge("b.out", "out://x.mcap"), plain)!.dropped, 1);
  const joined = addSample(
    NO_LIVE,
    sample("two", 2, 1000, { ports: [port("out://x.mcap@two", "in", 3, 4), port("out://x.mcap@two", "save", 1, 6)] }),
  );
  assert.equal(edgeLive(LIVE_GRAPH, liveEdge("c.out", "out://x.mcap:save"), joined)!.dropped, 6, "the port it names");
  const reading = addSample(NO_LIVE, sample("two", 2, 1000, { ports: [port("c", "b", 1, 8)] }));
  assert.equal(
    edgeLive(LIVE_GRAPH, liveEdge("config://p.yaml#/k", "c.b"), reading)!.dropped,
    8,
    "out of a URI: the block's port",
  );
});

test("health is the node's, and of a URI's instances the worst", () => {
  const h = (block: string, health: string, message = "") => ({ block, health, message, sources: [], restarts: 0 });
  const live = addSample(
    addSample(NO_LIVE, sample("one", 1, 0, { health: [h("a", "ok"), h("out://x.mcap@one", "degraded", "dropped 3")] })),
    sample("two", 2, 0, { health: [h("out://x.mcap@two", "ok")] }),
  );
  assert.equal(healthOf(live, "a")!.health, "ok");
  assert.equal(healthOf(live, "c"), null);
  assert.deepEqual(healthOf(live, "out://x.mcap"), { health: "degraded", message: "dropped 3" });
  assert.equal(healthOf(live, "out://x.mcap:save")!.health, "degraded", "the same instance");
});

test("the details: numbers of that block only", () => {
  const live = addSample(
    addSample(NO_LIVE, sample("one", 1, 0, { outputs: [{ block: "a", port: "out", sent: 0, age: noLatency }] })),
    sample("one", 1, 1000, {
      outputs: [
        { block: "a", port: "out", sent: 8, age: { ...noLatency, count: 1, p95_ns: 2_000_000 } },
        { block: "z", port: "out", sent: 1, age: noLatency },
      ],
      remote_out: [{ block: "a", port: "out", sent: 8, failed: 2 }],
      handlers: [{ block: "a", handler: "on_a", calls: 4, exceptions: 1, exec_total_ns: 4000, exec_max_ns: 9 }],
    }),
  );
  const d = blockLive(live, "a", "one")!;
  assert.deepEqual(d.outputs, [{ port: "out", rate: 8, count: 8, note: "age p95 2.0 ms, failed to send 2" }]);
  assert.equal(d.handlers[0].meanNs, 1000);
  assert.equal(blockLive(live, "a", "two"), null);
  const paired = blockLive(
    addSample(NO_LIVE, sample("one", 1, 1000, { ports: [{ ...port("a", "left", 9), sync_unmatched: 4 }] })),
    "a",
    "one",
  )!;
  assert.equal(paired.inputs[0].note, "unpaired 4");
});

test("a sub-graph instance's ports are its inner ports in what runs: an edge's rate, its health, its details and taps", () => {
  // b placed as an instance: its input a feeds b__p.x and b__q.x, its output out is b__q.y
  const g: GraphView = structuredClone(LIVE_GRAPH);
  const ports = { inputs: { a: ["b__p.x", "b__q.x"] }, outputs: { out: "b__q.y" } };
  g.blocks.find((b) => b.id === "b")!.subgraph = { package: null, description: "", blocks: 2, problem: null, ports };
  const into = g.edges.find((e) => e.from === "a.out" && e.to === "b.a")!;
  let live: Live = addSample(
    NO_LIVE,
    sample("one", 1, 1000, { ports: [port("b__p", "x", 10), port("b__q", "x", 10, 1), port("b", "a", 99)] }),
  );
  live = addSample(
    live,
    sample("one", 1, 2000, {
      ports: [port("b__p", "x", 14), port("b__q", "x", 14, 3), port("b", "a", 999)],
      outputs: [{ block: "b__q", port: "y", sent: 7, age: noLatency }],
      health: [
        { block: "b__p", health: "ok", message: "", sources: [], restarts: 0 },
        { block: "b__q", health: "degraded", message: "late", sources: [], restarts: 1 },
      ],
    }),
  );
  const e = edgeLive(g, into, live)!;
  assert.deepEqual([e.rate, e.dropped], [8, 3], "both inner ports it feeds, not a block named like the instance");
  assert.deepEqual(healthOf(live, "b", true), { health: "degraded", message: "late" });
  assert.equal(healthOf(live, "b")!, null, "a block's own name only, unless it is an instance");
  const d = blockLive(live, "b", "one", ports)!;
  assert.deepEqual(d.inputs, [{ port: "a", rate: 8, count: 28, note: "dropped 3" }]);
  assert.deepEqual(
    d.outputs,
    [{ port: "out", rate: null, count: 7, note: "", tap: "b__q.y" }],
    "a tap asks for the inner output",
  );
  assert.deepEqual([d.health?.health, d.health?.message, d.health?.restarts], ["degraded", "q: late", 1]);
  // Out of an instance into another box: the subscription is the inner output's
  const across = structuredClone(g);
  across.blocks.find((b) => b.id === "c")!.box = "two";
  across.edges.push({
    ...into,
    id: "b.out -> c.a",
    from: "b.out",
    to: "c.a",
    source: "b",
    sourcePort: "out",
    target: "c",
    targetPort: "a",
  });
  const remote = addSample(
    NO_LIVE,
    sample("two", 2, 0, { ports: [port("c", "a", 1)], remote_in: [{ topic: "/fw/one/b__q/y", received: 1, lost: 4 }] }),
  );
  assert.equal(edgeLive(across, across.edges.at(-1)!, remote)!.lost, 4);
});

test("in a sub-graph's view, an edge into its output port shows the inner output's rate as it sends", () => {
  const g: GraphView = structuredClone(LIVE_GRAPH);
  g.edges.push({
    ...g.edges[0],
    id: "a.out -> port://pose",
    from: "a.out",
    to: "port://pose",
    source: "a",
    sourcePort: "out",
    target: "port://pose",
    targetPort: null,
  });
  const edge = g.edges.at(-1)!;
  let live: Live = addSample(
    NO_LIVE,
    sample("one", 1, 1000, { outputs: [{ block: "a", port: "out", sent: 10, age: noLatency }] }),
  );
  assert.deepEqual(edgeLive(g, edge, live), { rate: null, dropped: 0, discarded: 0, lost: 0 });
  live = addSample(live, sample("one", 1, 3000, { outputs: [{ block: "a", port: "out", sent: 50, age: noLatency }] }));
  assert.equal(edgeLive(g, edge, live)!.rate, 20);
  assert.equal(edgeLive(g, edge, addSample(NO_LIVE, sample("one", 1, 0, {}))), null, "not sent yet");
  // A call port into port:// (ports.calls)
  g.edges.push({
    ...g.edges[0],
    id: "a.req -> port://req",
    from: "a.req",
    to: "port://req",
    source: "a",
    sourcePort: "req",
    target: "port://req",
    targetPort: null,
  });
  const callPortEdge = g.edges.at(-1)!;
  let callLive: Live = addSample(
    NO_LIVE,
    sample("one", 1, 1000, {
      calls: [{ block: "a", port: "req", sent: 4, ok: 4, failed: 0, timeouts: 0, unavailable: 0 }],
    }),
  );
  callLive = addSample(
    callLive,
    sample("one", 1, 3000, {
      calls: [{ block: "a", port: "req", sent: 14, ok: 14, failed: 0, timeouts: 0, unavailable: 0 }],
    }),
  );
  assert.equal(edgeLive(g, callPortEdge, callLive)!.rate, 5);
});

test("edges into/out of a folded control-loop group, pin edges, ROS outputs, service calls, and sim bindings show live rates", () => {
  const full = parse(`version: 1
boxes:
  one:
    blocks:
      src: { algorithm: fw/Not }
      ctrl: { algorithm: fw/Not }
      drv: { device: fw/Not }
      ros_out: { ros: odom_out }
      svc_in: { ros: reset_in }
      svc_out: { ros: reset_out }
  two:
    blocks:
      sink: { algorithm: fw/Not }
groups:
  loop1: { period: 10ms, blocks: [ctrl, drv] }
edges:
  - src.out -> ctrl.cmd
  - ctrl.out -> drv.cmd
  - drv.state -> sink.in
  - src.out -> ros_out.odom
  - src.call_a -> ctrl.srv
  - svc_in.call -> svc_out.serve
`);
  const folded = foldGroups(full);
  const intoGroup = folded.edges.find((e) => e.from === "src.out" && e.to === "ctrl.cmd")!;
  assert.equal(intoGroup.target, "loop:loop1");
  const outGroup = folded.edges.find((e) => e.from === "drv.state" && e.to === "sink.in")!;
  assert.equal(outGroup.source, "loop:loop1");
  const intoRosOut = folded.edges.find((e) => e.from === "src.out" && e.to === "ros_out.odom")!;
  const callToServe = folded.edges.find((e) => e.from === "src.call_a" && e.to === "ctrl.srv")!;
  const callToRosSvc = folded.edges.find((e) => e.from === "svc_in.call" && e.to === "svc_out.serve")!;

  let live: Live = addSample(
    NO_LIVE,
    sample("one", 1, 1000, {
      ports: [port("ctrl", "cmd", 10), port("ctrl", "srv (requests)", 2, 1), port("drv", "cmd", 20)],
      outputs: [{ block: "drv", port: "state", sent: 100, age: noLatency }],
      calls: [
        { block: "src", port: "call_a", sent: 2, ok: 2, failed: 0, timeouts: 0, unavailable: 0 },
        { block: "svc_in", port: "call", sent: 5, ok: 5, failed: 0, timeouts: 0, unavailable: 0 },
      ],
      ros_in: [
        {
          block: "drv",
          port: "state",
          topic: "/sim/state",
          received: 100,
          zero_stamp: 0,
          not_active: 0,
          malformed: 0,
          qos_incompatible: 0,
          dropped: 1,
          old_epoch: 0,
        },
      ],
      ros_out: [
        { block: "ros_out", port: "odom", topic: "/odom", sent: 30, failed: 0, qos_incompatible: 0 },
        { block: "drv", port: "cmd", topic: "/sim/cmd", sent: 20, failed: 0, qos_incompatible: 0 },
      ],
      ros_services: [{ block: "svc_out", service: "/reset", requests: 5, unanswered: 0, unavailable: 1 }],
    }),
  );
  live = addSample(
    live,
    sample("one", 1, 3000, {
      ports: [port("ctrl", "cmd", 50, 2), port("ctrl", "srv (requests)", 8, 1), port("drv", "cmd", 60)],
      outputs: [{ block: "drv", port: "state", sent: 300, age: noLatency }],
      calls: [
        { block: "src", port: "call_a", sent: 8, ok: 8, failed: 0, timeouts: 0, unavailable: 0 },
        { block: "svc_in", port: "call", sent: 15, ok: 15, failed: 0, timeouts: 0, unavailable: 0 },
      ],
      ros_in: [
        {
          block: "drv",
          port: "state",
          topic: "/sim/state",
          received: 300,
          zero_stamp: 0,
          not_active: 0,
          malformed: 0,
          qos_incompatible: 0,
          dropped: 2,
          old_epoch: 0,
        },
      ],
      ros_out: [
        { block: "ros_out", port: "odom", topic: "/odom", sent: 90, failed: 3, qos_incompatible: 0 },
        { block: "drv", port: "cmd", topic: "/sim/cmd", sent: 60, failed: 0, qos_incompatible: 0 },
      ],
      ros_services: [{ block: "svc_out", service: "/reset", requests: 15, unanswered: 0, unavailable: 1 }],
    }),
  );
  live = addSample(
    live,
    sample("two", 2, 1000, {
      ports: [port("sink", "in", 100)],
      remote_in: [{ topic: "/fw/one/drv/state", received: 100, lost: 4 }],
    }),
  );
  live = addSample(
    live,
    sample("two", 2, 3000, {
      ports: [port("sink", "in", 300)],
      remote_in: [{ topic: "/fw/one/drv/state", received: 300, lost: 4 }],
    }),
  );

  // Folded group in & out (including cross-box lost resolution from loop: node)
  const gIn = edgeLive(folded, intoGroup, live)!;
  assert.deepEqual([gIn.rate, gIn.dropped], [20, 2], "folded group input resolves to inner block.port");
  const gOut = edgeLive(folded, outGroup, live)!;
  assert.deepEqual([gOut.rate, gOut.lost], [100, 4], "folded group output across boxes resolves remote_in topic");

  // ROS output edge & blockLive details
  const rOut = edgeLive(folded, intoRosOut, live)!;
  assert.deepEqual([rOut.rate, rOut.failed], [30, 3]);
  assert.equal(edgeText(rOut), "30 /s · failed 3");
  assert.equal(dropsOf(rOut), 3);
  const rosDetails = blockLive(live, "ros_out", "one")!;
  assert.deepEqual(rosDetails.inputs, [{ port: "odom", rate: 30, count: 90, note: "failed to send 3" }]);
  const svcOutDetails = blockLive(live, "svc_out", "one")!;
  assert.deepEqual(svcOutDetails.inputs, [{ port: "serve", rate: 5, count: 15, note: "unavailable 1" }]);

  // Service call edges (normal SERVES with "(requests)" suffix, and ros_service_out)
  const cServe = edgeLive(folded, callToServe, live)!;
  assert.deepEqual([cServe.rate, cServe.dropped], [3, 1]);
  const cRosSvc = edgeLive(folded, callToRosSvc, live)!;
  assert.equal(cRosSvc.rate, 5);

  // port:// -> serve (subgraph serve port with no caller in view)
  const subG: GraphView = structuredClone(full);
  subG.edges.push({
    id: "port://srv -> ctrl.srv",
    from: "port://srv",
    to: "ctrl.srv",
    source: "port://srv",
    sourcePort: null,
    target: "ctrl",
    targetPort: "srv",
    crossesBoxes: false,
  });
  assert.equal(edgeLive(subG, subG.edges.at(-1)!, live)!.rate, 3);

  // Group tab pin edges (in and out)
  assert.deepEqual(pinEdgeLive(full, "ctrl", "cmd", "in", live)!.rate, 20);
  assert.deepEqual(pinEdgeLive(full, "drv", "state", "out", live)!.rate, 100);

  // Sim binding edges (sensor out via ros_in, actuator in via ros_out)
  const simSensor = simEdgeLive(full, "drv", "state", "out", live)!;
  assert.deepEqual([simSensor.rate, simSensor.dropped], [100, 2]);
  const simAct = simEdgeLive(full, "drv", "cmd", "in", live)!;
  assert.equal(simAct.rate, 20);

  // instanceSample preserves and strips prefix on ros_in / ros_out / ros_services
  const prefixed = sample("one", 1, 1000, {
    ros_in: [
      {
        block: "sub__drv",
        port: "state",
        topic: "/s",
        received: 1,
        zero_stamp: 0,
        not_active: 0,
        malformed: 0,
        qos_incompatible: 0,
        dropped: 0,
        old_epoch: 0,
      },
    ],
    ros_out: [{ block: "sub__drv", port: "cmd", topic: "/c", sent: 2, failed: 0, qos_incompatible: 0 }],
    ros_services: [{ block: "sub__svc", service: "/r", requests: 3, unanswered: 0, unavailable: 0 }],
  });
  const sliced = instanceSample(prefixed, "sub", "subgraph");
  assert.equal(sliced.stats.ros_in?.[0].block, "drv");
  assert.equal(sliced.stats.ros_out?.[0].block, "drv");
  assert.equal(sliced.stats.ros_services?.[0].block, "svc");
});

test("live: edgeNote and pinEdgeNote explain sim-retired bridge inputs, target-excluded edges, and subgraph config overrides", () => {
  const port = (name: string, extra: Partial<GraphView["blocks"][number]["inputs"][number]> = {}) => ({
    name,
    role: "input" as const,
    type: "T",
    trigger: "latest" as const,
    generic: false,
    unknown: false,
    ...extra,
  });
  const block = (
    id: string,
    kind: string,
    inputs: GraphView["blocks"][number]["inputs"],
    extra: Partial<GraphView["blocks"][number]> = {},
  ) => ({
    id,
    label: id,
    box: "drive",
    kind,
    type: id,
    source: null,
    missing: false,
    inputs,
    outputs: [],
    handlers: [],
    threads: null,
    reentrant: false,
    onError: null,
    restartBackoff: null,
    canRestart: true,
    actuator: false,
    watchdogs: [],
    actuate: null,
    sim: {},
    targets: null,
    simPorts: null,
    x: 0,
    y: 0,
    ...extra,
  });
  const g: GraphView = {
    boxes: ["drive"],
    blocks: [
      block(
        "motors",
        "device",
        [
          port("params"),
          port("hw", { hardware: [{ key: "wheel_radius", unit: "m" }] }),
          port("torque", { trigger: "trigger" }),
        ],
        { sim: { encoders: "encoders", torque: "motors" } },
      ),
      block("estimator", "algorithm", [port("params")]),
      block("lidar", "driver", [port("params")], { sim: { scan: "lidar" } }),
      block("real_only", "algorithm", [port("x")], { targets: ["real"] }),
      block("slam", "subgraph", [port("config", { type: null, trigger: null, config: true })]),
    ],
    resources: [],
    uris: [],
    edges: [
      {
        id: "config://bench.yaml -> motors.params",
        from: "config://bench.yaml",
        to: "motors.params",
        source: "config://bench.yaml",
        sourcePort: null,
        target: "motors",
        targetPort: "params",
        crossesBoxes: false,
      },
      {
        id: "robot://diffbot/hardware -> motors.hw",
        from: "robot://diffbot/hardware",
        to: "motors.hw",
        source: "@world",
        sourcePort: "@hardware",
        target: "motors",
        targetPort: "hw",
        crossesBoxes: false,
      },
      {
        id: "pid.torque -> motors.torque",
        from: "pid.torque",
        to: "motors.torque",
        source: "pid",
        sourcePort: "torque",
        target: "motors",
        targetPort: "torque",
        crossesBoxes: false,
      },
      {
        id: "config://estimator.yaml -> estimator.params",
        from: "config://estimator.yaml",
        to: "estimator.params",
        source: "config://estimator.yaml",
        sourcePort: null,
        target: "estimator",
        targetPort: "params",
        crossesBoxes: false,
      },
      {
        id: "config://lidar.yaml -> lidar.params",
        from: "config://lidar.yaml",
        to: "lidar.params",
        source: "config://lidar.yaml",
        sourcePort: null,
        target: "lidar",
        targetPort: "params",
        crossesBoxes: false,
      },
      {
        id: "a.y -> real_only.x",
        from: "a.y",
        to: "real_only.x",
        source: "a",
        sourcePort: "y",
        target: "real_only",
        targetPort: "x",
        crossesBoxes: false,
      },
      {
        id: "config://slam.yaml -> slam.config",
        from: "config://slam.yaml",
        to: "slam.config",
        source: "config://slam.yaml",
        sourcePort: null,
        target: "slam",
        targetPort: "config",
        crossesBoxes: false,
      },
    ],
    groups: [
      { id: "wheel_loop", period: "2ms", blocks: ["motors", "estimator"], jitterWarn: null, rtPriority: 80, cpu: null },
    ],
    world: {
      id: "@world",
      robot: "",
      name: null,
      robotName: "diffbot",
      inRobots: true,
      mode: "lockstep",
      stepTimeout: null,
      instance: null,
      resources: null,
      hardware: null,
      unmounted: null,
      none: false,
      x: 0,
      y: 0,
    },
  };
  const byId = (id: string) => g.edges.find((e) => e.id === id)!;

  // Under sim: sim-bound device's non-trigger inputs (params, hw) and bridged driver's inputs are retired
  assert.equal(
    edgeNote(g, byId("config://bench.yaml -> motors.params"), "sim"),
    "Not used under sim (replaced by sim bridge)",
  );
  assert.equal(
    edgeNote(g, byId("robot://diffbot/hardware -> motors.hw"), "sim"),
    "Not used under sim (replaced by sim bridge)",
  );
  assert.equal(edgeNote(g, byId("pid.torque -> motors.torque"), "sim"), null);
  assert.equal(edgeNote(g, byId("config://estimator.yaml -> estimator.params"), "sim"), null);
  assert.equal(
    edgeNote(g, byId("config://lidar.yaml -> lidar.params"), "sim"),
    "Not used under sim (replaced by sim bridge)",
  );

  // Under real: device/driver inputs are active, so no retired note
  assert.equal(edgeNote(g, byId("config://bench.yaml -> motors.params"), "real"), null);
  assert.equal(edgeNote(g, byId("robot://diffbot/hardware -> motors.hw"), "real"), null);
  assert.equal(edgeNote(g, byId("config://lidar.yaml -> lidar.params"), "real"), null);

  // Target-excluded block and subgraph config overrides pin
  assert.equal(edgeNote(g, byId("a.y -> real_only.x"), "sim"), "Not active under sim");
  assert.equal(edgeNote(g, byId("a.y -> real_only.x"), "real"), null);
  assert.equal(edgeNote(g, byId("config://slam.yaml -> slam.config"), "sim"), "Config overrides (applied at load)");
  assert.equal(edgeNote(g, byId("config://slam.yaml -> slam.config"), "real"), "Config overrides (applied at load)");

  // Also works when given a folded group edge (loop:wheel_loop / motors.params) and group-tab pin edges
  const foldedEdge = {
    ...byId("config://bench.yaml -> motors.params"),
    target: "loop:wheel_loop",
    targetPort: "motors.params",
  };
  assert.equal(edgeNote(g, foldedEdge, "sim"), "Not used under sim (replaced by sim bridge)");
  assert.equal(pinEdgeNote(g, "motors", "params", "in", "sim"), "Not used under sim (replaced by sim bridge)");
  assert.equal(pinEdgeNote(g, "motors", "hw", "in", "sim"), "Not used under sim (replaced by sim bridge)");
  assert.equal(pinEdgeNote(g, "motors", "params", "in", "real"), null);
  assert.equal(pinEdgeNote(g, "estimator", "params", "in", "sim"), null);
});

test("an instance's ports through the instances it places, down to the blocks that run", () => {
  const instances = [
    {
      name: "slam",
      inputs: { img: ["slam__front.img", "slam__track.img"] },
      outputs: { pose: "slam__track.pose" },
      probes: {},
    },
    {
      name: "slam__track",
      inputs: { img: ["slam__track__orb.img"] },
      outputs: { pose: "slam__track__ba.pose" },
      probes: {},
    },
  ];
  assert.deepEqual(runningPorts(instances, "slam"), {
    inputs: { img: ["slam__front.img", "slam__track__orb.img"] },
    outputs: { pose: "slam__track__ba.pose" },
  });
  assert.equal(runningPorts(instances, "nope"), null);
  const read = readCheckOutput(
    JSON.stringify({
      fw_check: 1,
      diagnostics: [],
      subgraphs: [
        {
          name: "slam",
          inputs: { img: ["slam__a.img"] },
          outputs: { pose: "slam__a.pose" },
          probes: { t: ["slam__a.pose"] },
          trees: { slam__tracking: "pkg://orb/t.tree.yaml" },
          config: null,
        },
      ],
    }),
  );
  assert.deepEqual((read as { instancePorts: unknown }).instancePorts, [
    {
      name: "slam",
      inputs: { img: ["slam__a.img"] },
      outputs: { pose: "slam__a.pose" },
      probes: { t: ["slam__a.pose"] },
      trees: { slam__tracking: "pkg://orb/t.tree.yaml" },
    },
  ]);
  // From an fw before it listed them: none
  const old = readCheckOutput(
    JSON.stringify({ fw_check: 1, diagnostics: [], subgraphs: [{ name: "slam", config: null }] }),
  );
  assert.deepEqual((old as { instancePorts: { trees?: unknown }[] }).instancePorts[0].trees, {});
});

test("a tap shows what was asked for until the statistics say so", () => {
  const off = addSample(NO_LIVE, sample("one", 1, 0, {}));
  assert.deepEqual(tapOf(off, "a.out"), { record: false, publish: false });
  const on = addSample(
    NO_LIVE,
    sample("one", 1, 0, {
      taps: [
        { block: "a", port: "out", record: false, publish: true },
        { block: "r", port: "", record: true, publish: false },
      ],
    }),
  );
  assert.deepEqual(tapOf(on, "a.out"), { record: false, publish: true });
  assert.deepEqual(tapOf(on, "r"), { record: true, publish: false });
  const asked = new Map([["a.out", { record: false, publish: true }]]);
  assert.equal(settleAsked(asked, off), asked, "not yet");
  assert.equal(settleAsked(asked, on).size, 0);
  assert.equal(settleAsked(asked, NO_LIVE).size, 0, "nothing runs");
});

test("the files a graph reads are named by its config URIs, without fragment or port", () => {
  assert.deepEqual(
    [
      ...configFilesOf([
        "config://a.yaml",
        "config://sub/b.yaml#/left",
        "config://c.yaml:out",
        "maps://site/",
        "calib://a.yaml",
      ]),
    ].sort(),
    ["a.yaml", "c.yaml", "sub/b.yaml"],
  );
});

test("pending lines become groups: this graph's first, marks per group and per line", () => {
  const line = (over: Partial<PendingLine>): PendingLine => ({
    file: "a.yaml",
    key: "/k",
    value: "2",
    now: "1",
    scope: "",
    group: "",
    persist: true,
    applied: true,
    conflict: false,
    ...over,
  });
  const groups = pendingGroups(
    [
      line({ file: "z.yaml", key: "/z" }),
      line({ file: "other.yaml", key: "/o" }),
      line({ key: "/b", group: "gains" }),
      line({ key: "/a" }),
      line({ key: "/c", group: "gains", conflict: true, applied: false, now: null }),
      line({ key: "/d", scope: "/left" }),
      line({ key: "/n", group: "debug", persist: false }),
    ],
    new Set(["a.yaml", "z.yaml"]),
  );
  assert.deepEqual(
    groups.map((g) => [g.file, g.scope, g.group, g.elsewhere]),
    [
      ["a.yaml", "", "", false],
      ["a.yaml", "", "debug", false],
      ["a.yaml", "", "gains", false],
      ["a.yaml", "/left", "", false],
      ["z.yaml", "", "", false],
      ["other.yaml", "", "", true],
    ],
  );
  const gains = groups[2];
  assert.equal(gains.conflict, true, "one line in conflict: the group is, as it is committed whole");
  assert.deepEqual(
    gains.lines.map((l) => [l.key, l.now, l.conflict, l.proposal]),
    [
      ["/b", "1", false, false],
      ["/c", null, true, true],
    ],
  );
  assert.equal(groups[1].persist, false);
  assert.equal(
    new Set(groups.map(unitKey)).size,
    groups.length,
    "the default group and the file's root are groups of their own",
  );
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

test("a project's name is a ROS package name, as fw new wants it", () => {
  for (const good of ["a", "demo_2"]) assert.equal(packageNameProblem(good), null);
  for (const bad of ["", "2a", "A", "a-b", "_a", "a b"]) assert.notEqual(packageNameProblem(bad), null);
});

test("the base image follows the extension's version unless a setting names one", () => {
  assert.equal(baseImage("", "1.2.3"), "ghcr.io/peichunhuang-1/fw-humble:1.2.3");
  assert.equal(baseImage("  ", "1.2.3"), "ghcr.io/peichunhuang-1/fw-humble:1.2.3");
  assert.equal(baseImage("reg/x:1", "1.2.3"), "reg/x:1");
});

test("the extension and fw have one version, which names the image", () => {
  const root = path.resolve(__dirname, "../..");
  const cmake = fs.readFileSync(path.join(root, "../CMakeLists.txt"), "utf8").match(/^project\(fw VERSION ([0-9.]+)/m);
  assert.equal(JSON.parse(fs.readFileSync(path.join(root, "package.json"), "utf8")).version, cmake?.[1]);
});

test("docker creates a project as this user, in the chosen folder", () => {
  assert.deepEqual(dockerNewArgs("p", "/a b", "img", { uid: 5, gid: 6 }), [
    "run",
    "--rm",
    "--user",
    "5:6",
    "--volume",
    "/a b:/w",
    "--workdir",
    "/w",
    "img",
    "fw",
    "new",
    "p",
  ]);
  assert.deepEqual(dockerNewArgs("p", "/a", "img", null).slice(0, 3), ["run", "--rm", "--volume"]);
});

test("createProject uses fw if it is here, else docker, and says why not", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-new-"));
  const bin = path.join(dir, "bin");
  fs.mkdirSync(bin);
  const parent = path.join(dir, "parent");
  fs.mkdirSync(parent);
  const tool = (name: string, body: string) =>
    fs.writeFileSync(path.join(bin, name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  const saved = process.env.PATH;
  // Only what is in bin counts: a fw or docker of this machine must not answer. The tools are sh scripts, with absolute paths for the rest.
  process.env.PATH = bin;
  try {
    assert.deepEqual(await createProject("p", parent, "img"), { error: "neither fw nor docker was found on the PATH" });

    tool("docker", 'echo "$@" > "${0%/*}/docker_args"; echo "Unable to find image" >&2; exit 125');
    assert.deepEqual(await createProject("p", parent, "img"), { error: "docker run img: Unable to find image" });
    assert.match(fs.readFileSync(path.join(bin, "docker_args"), "utf8").trim(), /^run --rm .*img fw new p$/);

    tool("docker", "exit 0");
    assert.deepEqual(await createProject("p", parent, "img"), { folder: path.join(parent, "p") });

    tool("fw", 'echo "fw new: p exists" >&2; exit 1');
    assert.deepEqual(await createProject("p", parent, "img"), { error: "fw new: p exists" });

    tool("fw", 'echo "$@" > "${0%/*}/fw_args"');
    assert.deepEqual(await createProject("p", parent, "img"), { folder: path.join(parent, "p") });
    assert.equal(fs.readFileSync(path.join(bin, "fw_args"), "utf8").trim(), `new p --path ${parent}`);
  } finally {
    process.env.PATH = saved;
    fs.rmSync(dir, { recursive: true, force: true });
  }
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
      .inputs[0].trigger,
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

test("a dropped tree is written with its file, quoted only where YAML needs it", () => {
  assert.match(
    ok(addBlock(HEAD, "main", "nav", "tree", "trees/nav.tree.yaml")),
    /nav: \{ tree: trees\/nav\.tree\.yaml \}/,
  );
  assert.match(ok(addBlock(HEAD, "main", "odd", "tree", "a, b.tree.yaml")), /odd: \{ tree: "a, b\.tree\.yaml" \}/);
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
  assert.match(w["trees/nav.tree.yaml"][1]!, /no output 'image'/);
  assert.match(w["trees/broken.tree.yaml"][1]!, /could not read it: .*root: missing/);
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

test("a behavior block's root on the graph: its status, and while it runs for how long on the box's clock", () => {
  const node = { path: "Sequence", kind: "Sequence", status: 0, last_result: 2, last_tick: 3 };
  const tree = (root: number, nodes: unknown[] = [node]) => ({
    block: "nav",
    tree: "nav.tree.yaml",
    sha256: "",
    tick_seq: 3,
    root,
    root_running_ns: 3_240_000_000,
    snapshot_tick: 3,
    nodes,
    keys: [],
  });
  const live = (root: number, nodes?: unknown[]): Live =>
    addSample(NO_LIVE, {
      box: "main",
      pid: 7,
      state: "active",
      at: 0,
      stats: { trees: [tree(root, nodes)] } as unknown as BoxStatsJson,
    });
  assert.deepEqual(treeRootLive(live(1), "nav", "main"), {
    status: "running",
    last: "success",
    running: "RUNNING 3.2 s",
  });
  assert.deepEqual(
    treeRootLive(live(0), "nav", "main"),
    { status: "idle", last: "success", running: null },
    "a round over: IDLE, and what it returned",
  );
  assert.deepEqual(treeRootLive(live(0, [{ ...node, last_tick: 0 }]), "nav", "main")?.last, null, "not ticked yet");
  assert.equal(treeRootLive(live(1), "nav", "other"), null);
  assert.equal(treeRootLive(live(1), "planner", "main"), null);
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

// Answers in the order the questions come; what was asked is kept to compare
function scripted(
  answers: (string | undefined)[],
): Asker & { asked: string[]; problems: ((v: string) => string | null)[] } {
  const queue = [...answers];
  const asked: string[] = [];
  const problems: ((v: string) => string | null)[] = [];
  const next = (q: string) => {
    asked.push(q);
    assert.ok(queue.length > 0, `no answer for: ${q}`);
    return queue.shift();
  };
  return {
    asked,
    problems,
    pick: async (title, choices) => {
      const a = next(`pick ${title}: ${choices.map((c) => c.value).join("|")}`);
      assert.ok(a === undefined || choices.some((c) => c.value === a), `${a} is not a choice of ${title}`);
      return a as never;
    },
    ask: async (prompt, _hint, problem) => {
      problems.push(problem);
      return next(`ask ${prompt}`);
    },
    pickType: async (title) => next(`type ${title}`),
  };
}

test("periods, the fw types rows, and what a written file still needs", () => {
  assert.equal(periodProblem("100ms"), null);
  assert.equal(periodProblem(" 2s "), null);
  for (const bad of ["", "100", "0ms", "1.5s", "10 ms", "5m"]) assert.notEqual(periodProblem(bad), null, bad);
  const rows = readTypes(
    JSON.stringify({
      fw_types: 1,
      types: [
        { id: "fw/bool", source: "fw", group: "fw", wire: null, cpp: "bool", header: null, enum: null },
        {
          id: "fw/Imu",
          source: "fw_messages",
          group: "fw sensor",
          wire: "sensor_msgs/msg/Imu",
          cpp: "fw::Imu",
          header: "fw/ros/msgs/sensor.hpp",
          enum: null,
        },
        {
          id: "std_msgs/msg/Bool",
          source: "ros",
          group: "std_msgs",
          wire: "std_msgs/msg/Bool",
          cpp: "std_msgs::msg::Bool",
          header: "std_msgs/msg/bool.hpp",
          enum: null,
        },
      ],
      errors: [],
    }),
  );
  assert.ok(Array.isArray(rows));
  assert.deepEqual(rows.map(typeLabel), [
    { label: "fw/bool", description: "bool · in this box only" },
    { label: "fw/Imu", description: "fw::Imu · sensor_msgs/msg/Imu" },
    { label: "std_msgs/msg/Bool", description: "std_msgs::msg::Bool" },
  ]);
  // Typed by hand: parameters are named as in C++, and a lone ':' would be read as a port's role
  for (const ok of ["my_pkg/Grid", "nav::SimParams", "a::b::C"]) assert.equal(typeIdProblem(ok), null, ok);
  for (const bad of ["", "my pkg/Grid", "nav:SimParams", "nav/Grid:latest", "a:::b"])
    assert.match(typeIdProblem(bad) ?? "", /only as '::'/, bad);
  assert.match(readTypes(JSON.stringify({ fw_types: 2, types: [] })) as string, /format than 1/);
  assert.equal(readTypes("nope"), "fw types gave no result");
  assert.deepEqual(buildNeeds("// x: written by fw scaffold.\nvoid x() {}\n"), { todo: false, cmake: null });
  assert.deepEqual(
    buildNeeds("// x: written by fw scaffold. Each TODO_ name stops the build\nTODO_type y;\n").todo,
    true,
  );
  assert.deepEqual(
    buildNeeds(
      "// CMakeLists.txt needs find_package() of std_msgs and fw_add_blocks(LIBRARIES fw::ros ${std_msgs_TARGETS});\n// package.xml needs its <depend>.\n",
    ),
    {
      todo: false,
      cmake:
        "CMakeLists.txt needs find_package() of std_msgs and fw_add_blocks(LIBRARIES fw::ros ${std_msgs_TARGETS});",
    },
  );
  assert.equal(packageName('<package format="3">\n  <name> demo </name>\n</package>'), "demo");
  assert.equal(packageName("<package/>"), null);
  // What fw scaffold added to the build's files; what it left is not one of them
  assert.deepEqual(
    scaffoldAdded(
      "fw scaffold: wrote /p/algorithms/x/x.cpp\nfw scaffold: CMakeLists.txt: added find_package(std_msgs REQUIRED)\n" +
        "fw scaffold: package.xml: added <depend>std_msgs</depend>\nfw scaffold: CMakeLists.txt was not changed: it has no fw_add_blocks() call\n",
    ),
    ["CMakeLists.txt: added find_package(std_msgs REQUIRED)", "package.xml: added <depend>std_msgs</depend>"],
  );
  assert.deepEqual(scaffoldAdded("fw scaffold: wrote /p/x.cpp\n"), []);
});

import { askPortFields, askSync, durationProblem, keyKinds } from "../src/tree_header";

test("a tree input's or output's questions (C1): type, mode, a queue for trigger and wake, init for latest", async () => {
  let a = scripted(["geometry_msgs/PoseStamped", "trigger", "4", "drop_oldest"]);
  assert.deepEqual(await askPortFields("inputs", "goal", null, a), {
    fields: "{ type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }",
    mode: "trigger",
  });
  assert.match(a.problems[0]("0")!, /1 or more/, "a depth is 1 or more");
  assert.ok(a.problems[0]("x"));
  assert.equal(a.problems[0]("12"), null);
  a = scripted(["wake", "1", "drop_newest"]);
  assert.equal(
    (await askPortFields("inputs", "done", "fw/bool", a))?.fields,
    "{ type: fw/bool, mode: wake, queue: { depth: 1, policy: drop_newest } }",
  );
  assert.ok(!a.asked.some((q) => q.startsWith("type")), "a type known is not asked");
  a = scripted(["latest", "0.5"]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a))?.fields,
    "{ type: fw/float64, mode: latest, init: 0.5 }",
  );
  a = scripted(["latest", ""]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a))?.fields,
    "{ type: fw/float64, mode: latest }",
    "empty: no init",
  );
  a = scripted(["latest"]);
  assert.equal(
    (await askPortFields("inputs", "gain", "fw/float64", a, "3"))?.fields,
    "{ type: fw/float64, mode: latest, init: 3 }",
    "a key's own init is kept, not asked",
  );
  a = scripted(["sync"]);
  assert.deepEqual(await askPortFields("inputs", "scan", "fw/float64", a), {
    fields: "{ type: fw/float64, mode: sync }",
    mode: "sync",
  });
  a = scripted(["none"]);
  assert.deepEqual(
    await askPortFields("inputs", "pose", "fw/float64", a),
    { fields: "{ type: fw/float64 }", mode: null },
    "a SubTree's input: no mode, which would have no effect there",
  );
  a = scripted(["fw/int32"]);
  assert.deepEqual(await askPortFields("outputs", "n", null, a), { fields: "{ type: fw/int32 }", mode: null });
  assert.equal(a.asked.length, 1, "an output has a type only");
  for (const n of [1, 2, 3]) {
    const answers: (string | undefined)[] = ["fw/int32", "trigger", "4", "drop_oldest"];
    answers.length = n;
    answers.push(undefined);
    assert.equal(
      await askPortFields("inputs", "x", null, scripted(answers)),
      undefined,
      `a cancel at question ${n + 1} writes nothing`,
    );
  }
  a = scripted(["slop", "10ms"]);
  assert.deepEqual(await askSync(a), ["slop", "10ms"]);
  assert.deepEqual(await askSync(scripted(["exact"])), ["exact", "true"]);
  assert.equal(await askSync(scripted(["slop", undefined])), undefined);
  assert.equal(durationProblem("100ms"), null);
  assert.equal(durationProblem("1.5s"), null);
  assert.match(durationProblem("100")!, /unit/);
  assert.match(durationProblem("0ms")!, /greater than 0/);
  // A key for a port let go over empty space
  assert.deepEqual(
    keyKinds("in").map((c) => c.value),
    ["implicit", "blackboard", "inputs"],
  );
  assert.deepEqual(
    keyKinds("out").map((c) => c.value),
    ["implicit", "blackboard", "outputs"],
  );
  assert.deepEqual(
    keyKinds("inout").map((c) => c.value),
    ["implicit", "blackboard", "inputs", "outputs"],
  );
});

import { configTarget, paramsFileText } from "../src/params_template";
import type { ParamsSchema } from "../src/params_template";

test("a parameter file's first text: each field with its default, what it is in a comment, under the URI's scope", () => {
  const field = (
    key: string,
    type: string,
    def: string | null,
    min: number | null = null,
    max: number | null = null,
    desc = "",
  ) => ({ key, group: "", type, default: def, min, max, desc });
  const schemas = new Map<string, ParamsSchema>([
    [
      "nav::Ekf",
      {
        type: "nav::Ekf",
        fields: [
          field("q_pos", "float64", null, 0, 10),
          field("gain", "float64", "0.2", 0, 1, "how much of a correction is taken"),
          field("frame", "string", '"map"'),
          field("noise", "nav::Noise", null, null, null, "per sensor"),
        ],
      },
    ],
    ["nav::Noise", { type: "nav::Noise", fields: [field("gps", "float64", "1", 0.0001, null)] }],
    ["nav::Other", { type: "nav::Other", fields: [field("gain", "int32", "3"), field("extra", "bool", "false")] }],
  ]);
  assert.equal(
    paramsFileText([{ scope: "", type: "nav::Ekf" }], schemas),
    "# nav::Ekf: its fields and their defaults\n" +
      "q_pos:  # required: float64, 0 .. 10\n" +
      "gain: 0.2  # float64, 0 .. 1: how much of a correction is taken\n" +
      'frame: "map"  # string\n' +
      "noise:  # per sensor\n" +
      "  gps: 1  # float64, from 0.0001\n",
  );
  // A scope is the keys above it; two structures at one scope share its keys, the first to name one saying what it is
  assert.equal(
    paramsFileText(
      [
        { scope: "left/cam", type: "nav::Noise" },
        { scope: "", type: "nav::Noise" },
        { scope: "", type: "nav::Other" },
        { scope: "", type: "nav::Noise" },
        { scope: "", type: "not::Known" },
      ],
      schemas,
    ),
    "# nav::Noise, nav::Other: its fields and their defaults\n" +
      "gps: 1  # float64, from 0.0001\n" +
      "gain: 3  # int32\n" +
      "extra: false  # bool\n" +
      "left:\n  cam:\n" +
      "    # nav::Noise: its fields and their defaults\n" +
      "    gps: 1  # float64, from 0.0001\n",
  );
  assert.equal(paramsFileText([{ scope: "", type: "not::Known" }], schemas), null);
  assert.equal(paramsFileText([], schemas), null);
  assert.deepEqual(configTarget("config://sensors/imu.yaml"), { file: "sensors/imu.yaml", scope: "" });
  assert.deepEqual(configTarget("config://a.yaml#/left/cam:tuning"), { file: "a.yaml", scope: "left/cam" });
  assert.equal(configTarget("out://a.mcap"), null);
  assert.equal(configTarget("config://"), null);
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        { package: "nav", blocks: [], params: [schemas.get("nav::Noise")] },
        { package: "old", blocks: [] },
      ],
    }),
  );
  assert.ok(typeof m !== "string" && m.params.get("nav::Noise")?.fields[0].key === "gps");
});

test("the units of FW_HARDWARE are fw's: src/units.cpp's table", () => {
  const table = fs.readFileSync(path.join(path.resolve(__dirname, "../.."), "../src/units.cpp"), "utf8");
  const cpp = [...table.matchAll(/\{"([^"]+)", "([^"]+)", [^}]+\}/g)].map((m) => ({ name: m[1], dimension: m[2] }));
  assert.ok(cpp.length > 10, "the table was read");
  assert.deepEqual(UNITS, cpp);
  assert.deepEqual(FW_UNITS, cpp);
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
  assert.deepEqual(g.blocks.find((b) => b.id === "ros")!.ros, [
    { map: "topics", key: "pose", value: "/nav/pose" },
    { map: "topics", key: "map", value: null },
  ]);
  assert.deepEqual(g.blocks.find((b) => b.id === "reset")!.ros, [
    { map: "service", key: "name", value: "/nav/reset" },
    { map: "service", key: "timeout", value: null },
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

// What fw_agent and a box really send (fw/tests/fixtures/agent_messages.json, written by fw/tests/test_agent.cpp)
// against the types written here by hand. Record<keyof T, ...> makes each list below the type's own fields: a field
// added to a type must be added here (npm run typecheck says so), and then be in what C++ sends.
type Shape = string | Shape[] | { [key: string]: Shape };
const agentMessages = JSON.parse(
  fs.readFileSync(path.resolve(__dirname, "../../../tests/fixtures/agent_messages.json"), "utf8"),
) as Record<string, Shape>;
const kindOf = (s: Shape | undefined) =>
  s === undefined ? "missing" : typeof s === "string" ? s : Array.isArray(s) ? "array" : "object";
function at(where: string): Shape {
  let s: Shape | undefined = agentMessages;
  for (const step of where.split("/"))
    s = step === "[]" ? (s as Shape[] | undefined)?.[0] : (s as { [key: string]: Shape } | undefined)?.[step];
  assert.ok(
    s !== undefined,
    `${where}: not in agent_messages.json (an empty list there has no item to compare: fw/tests/test_agent.cpp makes the messages)`,
  );
  return s;
}
function sentAs(type: string, declared: Record<string, string>, where: string) {
  const sent = at(where) as { [key: string]: Shape };
  for (const [field, kind] of Object.entries(declared))
    assert.equal(
      kindOf(sent[field]),
      kind,
      `${type}.${field} is ${kind} here, but ${where} of what fw_agent sends has it as ${kindOf(sent[field])}: ` +
        "one of the two changed (C++: fw/tools/fw_agent.cpp, fw/src/agent.cpp, fw/src/stats_json.cpp)",
    );
}

test("the agent's messages are what the editor's types say", () => {
  const boxInfo: Record<keyof BoxInfo, string> = {
    box: "string",
    pid: "number",
    graph: "string",
    sha256: "string",
    launch_pid: "number",
    session: "string",
  };
  sentAs("BoxInfo", boxInfo, "box_up/info");
  sentAs("BoxInfo", boxInfo, "subscribe (reply)/boxes/[]");
  const crash: Record<keyof CrashRecord, string> = { box: "string", pid: "number", graph: "string", time: "number" };
  sentAs("CrashRecord", crash, "box_down/crash");
  sentAs("CrashRecord", crash, "subscribe (reply)/crashes/[]");
  const line: Record<keyof PendingLine, string> = {
    file: "string",
    key: "string",
    value: "string",
    now: "string",
    scope: "string",
    group: "string",
    persist: "boolean",
    applied: "boolean",
    conflict: "boolean",
  };
  sentAs("PendingLine", line, "diff (reply)/lines/[]");
  sentAs("PendingLine", line, "discard (reply)/lines/[]");

  const sample: Record<Exclude<keyof LiveSample, "at">, string> = {
    box: "string",
    pid: "number",
    state: "string",
    stats: "object",
  };
  sentAs("LiveSample", sample, "stats");
  const stats: Record<keyof BoxStatsJson, string> = {
    ports: "array",
    remote_in: "array",
    remote_out: "array",
    outputs: "array",
    handlers: "array",
    calls: "array",
    health: "array",
    taps: "array",
    resources: "array",
    trees: "array",
    actuators: "array",
    devices: "array",
    groups: "array",
    ros_in: "array",
    ros_out: "array",
    ros_services: "array",
  };
  sentAs("BoxStatsJson", stats, "stats/stats");
  // The lists with an item in the fixture's graph; remote_in, remote_out, calls, taps, resources, trees, actuators,
  // devices and groups have none
  const port: Record<keyof BoxStatsJson["ports"][number], string> = {
    block: "string",
    port: "string",
    received: "number",
    dropped: "number",
    coalesced: "number",
    discarded: "number",
    sync_unmatched: "number",
  };
  sentAs("BoxStatsJson.ports", port, "stats/stats/ports/[]");
  const output: Record<keyof BoxStatsJson["outputs"][number], string> = {
    block: "string",
    port: "string",
    sent: "number",
    age: "object",
  };
  sentAs("BoxStatsJson.outputs", output, "stats/stats/outputs/[]");
  const latency: Record<keyof BoxStatsJson["outputs"][number]["age"], string> = {
    count: "number",
    mean_ns: "number",
    p95_ns: "number",
    max_ns: "number",
  };
  sentAs("Latency", latency, "stats/stats/outputs/[]/age");
  const handler: Record<keyof BoxStatsJson["handlers"][number], string> = {
    block: "string",
    handler: "string",
    calls: "number",
    exceptions: "number",
    exec_total_ns: "number",
    exec_max_ns: "number",
  };
  sentAs("BoxStatsJson.handlers", handler, "stats/stats/handlers/[]");
  const health: Record<keyof BoxStatsJson["health"][number], string> = {
    block: "string",
    health: "string",
    message: "string",
    sources: "array",
    restarts: "number",
  };
  sentAs("BoxStatsJson.health", health, "stats/stats/health/[]");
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

test("what runs as a sub-graph instance's own view shows it: its blocks by their names in the sub-graph", () => {
  const h = (block: string) => ({ block, health: "ok", message: "", sources: [], restarts: 0 });
  const s = sample("vision", 7, 1000, {
    ports: [port("slam__tracking", "frame", 3), port("rig", "left_info", 1), port("slam__other", "x", 1)],
    outputs: [{ block: "slam__tracking", port: "pose", sent: 2, age: noLatency }],
    health: [h("slam__tracking"), h("rig"), h("slamx__a")],
    taps: [{ block: "slam__tracking", port: "pose", record: true, publish: false }],
    resources: [
      { name: "slam__atlas", reads: 1, writes: 2, version: 3, wait: noLatency, hold: noLatency },
      { name: "grid", reads: 0, writes: 0, version: 0, wait: noLatency, hold: noLatency },
    ],
  });
  const v = instanceSample(s, "slam", "subgraph");
  assert.deepEqual([v.box, v.pid], ["subgraph", 7]);
  assert.deepEqual(
    v.stats.ports.map((p) => `${p.block}.${p.port}`),
    ["tracking.frame", "other.x"],
  );
  assert.deepEqual(
    v.stats.health.map((x) => x.block),
    ["tracking"],
    "not another box's block, nor a name that only begins alike",
  );
  assert.deepEqual(
    v.stats.taps.map((t) => t.block),
    ["tracking"],
  );
  assert.deepEqual(
    v.stats.resources.map((r) => r.name),
    ["atlas"],
  );
  assert.deepEqual(tapOf(addSample(NO_LIVE, v), "tracking.pose"), { record: true, publish: false });
});

test("the magnifier draws at a zoom where text reads, and comes up only where it does not already", () => {
  assert.ok(lensShown(0.15));
  assert.ok(!lensShown(SHOWN_BELOW));
  // Zoomed far out the lens is at the reading zoom; the wheel scales it, within bounds
  assert.equal(lensZoom(0.15, 1), READ_ZOOM);
  assert.equal(lensZoom(0.15, 2), 2 * READ_ZOOM);
  assert.equal(clampScale(100), SCALE_MAX);
  assert.equal(clampScale(0), SCALE_MIN);
  // Never less than a little larger than the canvas around it
  assert.ok(lensZoom(0.7, SCALE_MIN) > 0.7);
  // The flow point under the pointer lies at the lens's centre
  const at = { x: 400, y: -120 };
  const o = lensOffset(at, 1.5, 320, 168);
  assert.deepEqual({ x: at.x * 1.5 + o.x, y: at.y * 1.5 + o.y }, { x: 160, y: 84 });
});

test("a fast move flattens the magnifier, and at rest it is at full", () => {
  assert.equal(flatness(0), 0);
  assert.equal(flatness(10), 1);
  assert.equal(shownZoom(0.2, 1, 0), 1);
  const flat = shownZoom(0.2, 1, 1);
  assert.ok(flat < 1 && flat > 0.2);
});

test("the glass bends only at its rim, and inward", () => {
  const [w, h, r, b] = [320, 168, 34, 18];
  assert.deepEqual(bezel(160, 84, w, h, r, b), { x: 0, y: 0 }); // the middle is clear
  assert.deepEqual(bezel(160, 84 - 30, w, h, r, b), { x: 0, y: 0 });
  const left = bezel(1, 84, w, h, r, b);
  assert.ok(left.x > 0.8 && left.y === 0); // at the left edge it takes from the right
  const bottom = bezel(160, h - 1, w, h, r, b);
  assert.ok(bottom.y < -0.8 && bottom.x === 0);
  const corner = bezel(12, 12, w, h, r, b); // in the round corner, down and to the right
  assert.ok(corner.x > 0 && corner.y > 0);
  assert.deepEqual(bezel(1, 1, w, h, r, b), { x: 0, y: 0 }); // outside the round corner
  for (let x = 0; x < w; x += 7)
    for (let y = 0; y < h; y += 7) {
      const v = bezel(x, y, w, h, r, b);
      assert.ok(Math.abs(v.x) <= 1 && Math.abs(v.y) <= 1);
    }
});

test("the magnifier's jelly stretches along the move, keeps its area, and wobbles back to round", () => {
  const t = jellyTarget(5, 0); // fast to the right: the most it stretches, sideways
  assert.ok(Math.abs(t.x - JELLY_MAX) < 1e-9 && t.y === 0);
  const [a, b, c, d] = jellyMatrix({ x: 0.1, y: 0 });
  assert.ok(Math.abs(a - 1.1) < 1e-9 && Math.abs(d - 1 / 1.1) < 1e-9 && b === 0 && c === 0);
  const m = jellyMatrix({ x: 0.06, y: -0.05 });
  assert.ok(Math.abs(m[0] * m[3] - m[1] * m[2] - 1) < 1e-9); // the same area, whichever way
  assert.deepEqual(jellyMatrix({ x: 0, y: 0 }), [1, 0, 0, 1]);
  // Let go from a stretch: it passes round (the bounce) and comes to rest within a second
  let j = { x: 0.1, y: 0, vx: 0, vy: 0 };
  let crossed = false;
  for (let i = 0; i < 60; i++) {
    j = jellyStep(j, { x: 0, y: 0 }, 16);
    if (j.x < 0) crossed = true;
  }
  assert.ok(crossed);
  for (let i = 0; i < 60; i++) j = jellyStep(j, { x: 0, y: 0 }, 16);
  assert.ok(jellyAtRest(j));
  // A stalled frame does not fling it
  const k = jellyStep({ x: 0.1, y: 0, vx: 0, vy: 0 }, { x: 0, y: 0 }, 5000);
  assert.ok(Math.abs(k.x) < 0.2);
});

// ---- Control-loop groups ----
import { addGroup, groupNames, setGroupBlocks, setGroupKey } from "../src/graph_edits";
import { groupNameProblem, groupProblem, intProblem, jitterProblem } from "../src/group_check";

const GROUP_MANIFEST = (() => {
  const port = (name: string, trigger: string | null = null) => ({
    name,
    type: "fw/int32",
    trigger: trigger ?? "trigger",
  });
  const out = (name: string) => ({ name, type: "fw/int32" });
  const h = (name: string, kind: string, triggers: string[] = []) => ({
    name,
    kind,
    triggers,
    uses: [],
    emits: [],
    calls: [],
    resources: [],
  });
  const block = (name: string, kind: string, inputs: unknown[], outputs: unknown[], handlers: unknown[]) => ({
    name,
    kind,
    inputs,
    outputs,
    calls: [],
    serves: [],
    resources: [],
    handlers,
  });
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      packages: [
        {
          package: "p",
          blocks: [
            block("enc", "device", [port("cmd")], [out("y")], [h("read", "period"), h("write", "data", ["cmd"])]),
            {
              ...block("pid", "algorithm", [port("x"), port("gain", "latest")], [out("y")], [h("pid", "data", ["x"])]),
              resources: [{ name: "bus", type: "p/Bus" }],
            },
            block(
              "Motor",
              "algorithm",
              [port("cmd"), port("estop")],
              [out("out")],
              [
                h("on_cmd", "data", ["cmd"]),
                { ...h("on_estop", "data", ["estop"]), emergency: true },
                h("safe_stop", "safe_stop"),
              ],
            ),
            block("cam", "driver", [], [out("y")], []),
            block("timer", "algorithm", [], [out("y")], [h("timer", "period")]),
            block(
              "pair",
              "algorithm",
              [port("a", "sync"), port("b", "sync")],
              [out("y")],
              [h("pair", "data", ["a", "b"])],
            ),
          ],
        },
      ],
      builtin: [],
    }),
  );
  assert.ok(typeof m !== "string");
  return m;
})();

const GROUP_GRAPH =
  HEAD +
  "      e: { device: enc }\n      p: { algorithm: pid }\n      m: { algorithm: Motor }\n" +
  "      c: { driver: cam }\n      t: { algorithm: timer }\n      s: { algorithm: pair }\n" +
  "  other:\n    blocks:\n      e2: { device: enc }\n" +
  "edges:\n  - e.y -> p.x\n  - p.y -> m.cmd\n  - c.y -> p.gain\n";

test("the graph's groups: their settings and the blocks of the file, each in one group", () => {
  const text =
    GROUP_GRAPH +
    "groups:\n  loop: { period: 2ms, blocks: [e, p, m, ghost], jitter_warn: 20%, rt_priority: 80, cpu: 3 }\n" +
    "  second: { period: 5ms, blocks: [m, t] }\n";
  const g = parseGraph(text, GROUP_MANIFEST).graph!;
  assert.deepEqual(g.groups, [
    { id: "loop", period: "2ms", blocks: ["e", "p", "m"], jitterWarn: "20%", rtPriority: 80, cpu: 3 },
    { id: "second", period: "5ms", blocks: ["t"], jitterWarn: null, rtPriority: null, cpu: null },
  ]);
  assert.deepEqual(parseGraph(GROUP_GRAPH, GROUP_MANIFEST).graph!.groups, []);
});

test("a group's blocks are checked as fw check would, while they are chosen", () => {
  const g = parseGraph(GROUP_GRAPH + "groups:\n  loop: { period: 2ms, blocks: [e, p] }\n", GROUP_MANIFEST).graph!;
  assert.equal(groupProblem(g, ["e", "p", "m"], "loop"), null, "a latest input may come from outside (c -> p.gain)");
  assert.match(groupProblem(g, ["e", "p", "m"])!, /'e' is in group 'loop'/);
  assert.match(groupProblem(g, [])!, /needs blocks/);
  assert.match(groupProblem(g, ["e", "e2"], "loop")!, /in 'main' and 'other'.*one box/);
  assert.match(groupProblem(g, ["e", "c"], "loop")!, /'c' is a driver.*belongs in a device/);
  assert.equal(groupProblem(g, ["e", "t"], "loop"), null, "a PERIOD handler is called once a cycle");
  assert.equal(groupProblem(g, ["t"]), null, "an open loop: PERIOD alone starts its cycles");
  assert.match(groupProblem(g, ["e", "s"], "loop")!, /'s' has ON_SYNC/);
  assert.match(groupProblem(g, ["p", "m"], "loop")!, /nothing here runs every cycle/);
  assert.equal(groupProblem(g, ["e2"]), null, "a lone device of another box is a group");
  assert.match(groupProblem(g, ["m", "e2"])!, /one box/);
  // A trigger input fed from outside the group: the whole chain goes in, or the input is latest
  const g2 = parseGraph(GROUP_GRAPH, GROUP_MANIFEST).graph!;
  assert.match(groupProblem(g2, ["e", "m"])!, /'m.cmd' is triggered by 'p.y', outside the group: put 'p' in it too/);
  assert.match(groupProblem(g2, ["x"])!, /'x' is not a block/);
  // A device in a group is written by its group only (its write is a trigger input)
  const g5 = parseGraph(GROUP_GRAPH + "  - m.out -> e.cmd\n", GROUP_MANIFEST).graph!;
  assert.match(groupProblem(g5, ["e", "p"])!, /'e.cmd' is triggered by 'm.out', outside the group/);
  assert.equal(groupProblem(g5, ["e", "p", "m"]), null);
  assert.ok(
    g5.blocks.find((b) => b.id === "m")!.actuator && !g5.blocks.find((b) => b.id === "p")!.actuator,
    "an actuator: SAFE_STOP",
  );
  // An actuator's emergency input may come from outside: it is handled when it comes, not in a cycle
  const g3 = parseGraph(GROUP_GRAPH + "  - c.y -> m.estop\n", GROUP_MANIFEST).graph!;
  assert.equal(groupProblem(g3, ["e", "p", "m"]), null);
  // A resource or a URI is no data that triggers: fw check's edges are a block's output into an input
  const g4 = parseGraph(
    GROUP_GRAPH.replace("  other:\n", "    resources:\n      bus: { type: p/Bus }\n  other:\n") +
      "  - bus -> p.bus\n  - config://a.yaml -> p.x\n",
    GROUP_MANIFEST,
  ).graph!;
  assert.ok(
    g4.edges.some((e) => e.source === "bus" && e.target === "p"),
    "the resource's edge is in the view",
  );
  assert.equal(groupProblem(g4, ["e", "p", "m"]), null);
  assert.equal(groupNameProblem("loop", ["loop"]), "there is a group 'loop' already");
  assert.match(groupNameProblem("1x", [])!, /starting with a letter/);
  assert.equal(jitterProblem("10%"), null);
  assert.equal(jitterProblem("5"), null);
  assert.match(jitterProblem("0%")!, /more than 0%/);
  assert.match(jitterProblem("101%")!, /at most 100%/);
  assert.equal(intProblem("80", 1, 99), null);
  assert.match(intProblem("100", 1, 99)!, /from 1 to 99/);
  assert.match(intProblem("x", 0, null)!, /whole number/);
});

test("groups are written in the file's own lines: added, their blocks and settings changed, taken out with their blocks", () => {
  const ok = (r: EditResult) => {
    assert.ok(!("error" in r), JSON.stringify(r));
    return (r as { text: string }).text;
  };
  // A new group, at the end of the file
  let text = ok(
    addGroup(GROUP_GRAPH, "loop", ["e", "p", "m"], { period: "2ms", jitterWarn: "20%", rtPriority: 80, cpu: null }),
  );
  assert.ok(
    text.endsWith("groups:\n  loop: { period: 2ms, blocks: [e, p, m], jitter_warn: 20%, rt_priority: 80 }\n"),
    text,
  );
  assert.deepEqual(groupNames(text), ["loop"]);
  assert.match((addGroup(text, "loop", ["t"], { period: "1ms" }) as { error: string }).error, /already/);
  assert.match((addGroup(text, "1x", ["t"], { period: "1ms" }) as { error: string }).error, /group's name/);
  // A second one goes under it
  text = ok(addGroup(text, "slow", ["t"], { period: "1s" }));
  assert.ok(
    text.endsWith(
      "  loop: { period: 2ms, blocks: [e, p, m], jitter_warn: 20%, rt_priority: 80 }\n  slow: { period: 1s, blocks: [t] }\n",
    ),
    text,
  );
  // Its blocks and settings, in place
  text = ok(setGroupBlocks(text, "loop", ["e", "p"]));
  assert.ok(text.includes("  loop: { period: 2ms, blocks: [e, p], jitter_warn: 20%, rt_priority: 80 }\n"), text);
  text = ok(setGroupKey(text, "loop", "period", "1ms"));
  text = ok(setGroupKey(text, "loop", "cpu", "3"));
  text = ok(setGroupKey(text, "loop", "jitter_warn", null));
  assert.ok(text.includes("  loop: { period: 1ms, blocks: [e, p], rt_priority: 80, cpu: 3 }\n"), text);
  // Written as a block map by hand: the same, in its lines
  const hand =
    GROUP_GRAPH + "groups:\n  loop:\n    period: 2ms  # the motor's rate\n    blocks:\n      - e\n      - p\n";
  const handed = ok(setGroupBlocks(ok(setGroupKey(hand, "loop", "period", "4ms")), "loop", ["e", "p", "m"]));
  assert.ok(handed.endsWith("groups:\n  loop:\n    period: 4ms  # the motor's rate\n    blocks: [e, p, m]\n"), handed);
  // A block that is renamed keeps its group; one that goes leaves it; a group whose last block goes goes too
  text = ok(rename(text, "p", "pid2"));
  assert.ok(text.includes("blocks: [e, pid2]"), text);
  text = ok(remove(text, { nodes: ["pid2"], edges: [] }));
  assert.ok(text.includes("  loop: { period: 1ms, blocks: [e], rt_priority: 80, cpu: 3 }\n"), text);
  text = ok(remove(text, { nodes: ["t"], edges: [] }));
  assert.deepEqual(groupNames(text), ["loop"]);
  // A group taken out keeps its blocks; no blocks left: no group
  const kept = ok(remove(text, { nodes: [], edges: [], groups: ["loop"] }));
  assert.deepEqual(groupNames(kept), []);
  assert.ok(kept.includes("      e: { device: enc }"), kept);
  assert.deepEqual(groupNames(ok(setGroupBlocks(text, "loop", []))), []);
});

test("an actuator's watchdogs as they apply: the registered ones, overridden or added by the graph; a device's actuate", () => {
  const h = (name: string, kind: string) => ({
    name,
    kind,
    triggers: [],
    uses: [],
    emits: [],
    calls: [],
    resources: [],
  });
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "W",
              kind: "algorithm",
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
              inputs: [
                { name: "cmd", type: "fw/int32", trigger: "trigger", watchdog_ns: 200_000_000 },
                { name: "trim", type: "fw/int32", trigger: "trigger", watchdog_ns: null },
              ],
              handlers: [h("on_cmd", "data"), h("safe_stop", "safe_stop")],
            },
            {
              name: "D",
              kind: "device",
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
              inputs: [],
              handlers: [h("write", "data")],
            },
            {
              name: "A",
              kind: "algorithm",
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
              inputs: [],
              handlers: [h("run", "data")],
            },
          ],
        },
      ],
      builtin: [],
    }),
  );
  assert.ok(typeof m !== "string");
  const block = (line: string) => parseGraph(HEAD + line + "edges: []\n", m).graph!.blocks[0];
  assert.deepEqual(block("      w: { algorithm: W }\n").watchdogs, [{ port: "cmd", time: "200ms" }]);
  assert.ok(block("      w: { algorithm: W }\n").actuator);
  const b = block("      w: { algorithm: W, watchdog: { cmd: 0, trim: 50ms } }\n");
  assert.deepEqual(b.watchdogs, [
    { port: "cmd", time: "0" },
    { port: "trim", time: "50ms" },
  ]);
  const a = block("      a: { algorithm: A }\n");
  assert.ok(!a.actuator && a.watchdogs.length === 0, "an algorithm without SAFE_STOP is no actuator");
  assert.equal(block("      d: { device: D }\n").actuate, null);
  const d = block("      d: { device: D, actuate: true }\n");
  assert.equal(d.actuate, true);
  assert.ok(d.kind === "device" && d.canRestart);
});

test("a group folds into one node with the ports chosen for it and those joined outside; its tab has its blocks; its moves are theirs", () => {
  const port = (name: string, role: "input" | "output") => ({
    name,
    role,
    type: "T",
    trigger: null,
    generic: false,
    unknown: false,
  });
  const block = (id: string, x: number, y: number, inputs: string[], outputs: string[]) => ({
    id,
    label: id,
    box: "b",
    kind: "algorithm",
    type: id,
    missing: false,
    handlers: [],
    threads: 1,
    reentrant: false,
    onError: null,
    restartBackoff: null,
    canRestart: true,
    actuator: false,
    watchdogs: [],
    actuate: null,
    sim: {},
    targets: null,
    simPorts: null,
    x,
    y,
    inputs: inputs.map((p) => port(p, "input")),
    outputs: outputs.map((p) => port(p, "output")),
  });
  const edge = (source: string, sourcePort: string, target: string, targetPort: string) => ({
    id: `${source}.${sourcePort} -> ${target}.${targetPort}`,
    from: `${source}.${sourcePort}`,
    to: `${target}.${targetPort}`,
    source,
    sourcePort,
    target,
    targetPort,
    crossesBoxes: false,
  });
  const graph = {
    boxes: ["b"],
    resources: [],
    uris: [],
    blocks: [
      block("e", 100, 50, [], ["angle", "spare"]),
      block("a", 300, 40, ["joint", "stop"], []),
      block("x", -400, 0, ["in"], ["out"]),
    ],
    edges: [edge("e", "angle", "a", "joint"), edge("x", "out", "a", "stop"), edge("e", "angle", "x", "in")],
    groups: [{ id: "loop", period: "2ms", blocks: ["e", "a"], jitterWarn: null, rtPriority: null, cpu: null }],
    world: {
      id: WORLD_ID,
      robot: "",
      name: null,
      instance: null,
      mode: "realtime",
      stepTimeout: null,
      resources: null,
      robotName: null,
      inRobots: false,
      none: true,
      hardware: null,
      x: 0,
      y: 0,
    },
  };
  const folded = foldGroups(graph);
  assert.deepEqual(
    folded.blocks.map((b) => b.id),
    ["x", "loop:loop"],
  );
  const loop = folded.blocks[1];
  assert.deepEqual([loop.x, loop.y, loop.box, loop.kind], [100, 40, "b", "loop"]);
  // a.joint is fed only from inside, e.spare is not chosen: neither is on it; a.stop and e.angle are joined to outside
  assert.deepEqual(
    loop.inputs.map((p) => p.name),
    ["a.stop"],
  );
  assert.deepEqual(
    loop.outputs.map((p) => p.name),
    ["e.angle"],
  );
  const chosen = foldGroups(graph, { loop: ["e.spare", "a.joint"] }).blocks[1];
  assert.deepEqual(
    chosen.inputs.map((p) => p.name),
    ["a.joint", "a.stop"],
  );
  assert.deepEqual(
    chosen.outputs.map((p) => p.name),
    ["e.angle", "e.spare"],
  );
  const pins = groupPins(graph, "loop", { loop: ["e.spare"] });
  assert.deepEqual(
    pins.outputs.map((p) => [p.port.name, p.locked]),
    [
      ["e.angle", true],
      ["e.spare", false],
    ],
    "a pin joined to outside cannot be hidden",
  );
  assert.deepEqual(
    folded.edges.map((e) => [e.source, e.sourcePort, e.target, e.targetPort, e.from, e.to]),
    [
      ["x", "out", "loop:loop", "a.stop", "x.out", "a.stop"],
      ["loop:loop", "e.angle", "x", "in", "e.angle", "x.in"],
    ],
  );
  const own = groupOnly(graph, "loop")!;
  assert.deepEqual(
    own.blocks.map((b) => b.id),
    ["e", "a"],
  );
  assert.deepEqual(
    own.edges.map((e) => e.id),
    ["e.angle -> a.joint"],
  );
  assert.equal(groupOnly(graph, "nope"), null);
  assert.deepEqual(
    unfoldMoves(graph, folded, [
      { id: "loop:loop", x: 110, y: 60 },
      { id: "x", x: 5, y: 5 },
    ]),
    [
      { id: "e", x: 110, y: 70 },
      { id: "a", x: 310, y: 60 },
      { id: "x", x: 5, y: 5 },
    ],
  );
  assert.deepEqual(unfoldIds(graph, ["loop:loop", "x"]), ["e", "a", "x"]);
  const plain = { ...graph, groups: [] };
  assert.equal(foldGroups(plain), plain, "no group: the graph as it is");
  // A block not in the group at the corner of the group's blocks (kinematics, under wheel_loop): the
  // node goes where one of its own blocks is, clear of it
  const k = block("k", 100, 40, ["cmd"], []);
  const hidden = {
    ...graph,
    blocks: [
      block("e", 100, 300, [], ["angle", "spare"]),
      block("a", 400, 40, ["joint", "stop"], []),
      graph.blocks[2],
      k,
    ],
  };
  const moved = foldGroups(hidden).blocks.find((b) => b.id === "loop:loop")!;
  assert.deepEqual([moved.x, moved.y], [400, 40]);
});

test("a group's pins sit at their ports' heights, in their order, never closer than a step, the unmeasured last", () => {
  assert.deepEqual(placePins([200, 100], 40, 22), [200, 100], "each at its port: the order follows the ports");
  assert.deepEqual(placePins([100, 110, 105], 40, 22), [100, 144, 122], "too close: pushed down in the ports' order");
  assert.deepEqual(placePins([10], 40, 22), [40], "none above the title");
  assert.deepEqual(placePins([null, 100], 40, 22), [122, 100], "not measured yet: after the others");
  assert.deepEqual(placePins([], 40, 22), []);
});

// ---- The simulated world ----

const SIM: SimInfo = {
  robot: "/r/rover/robot.yaml",
  name: "rover",
  instance: "",
  mode: "realtime",
  resources: [
    { name: "imu", kind: "imu", type: "sensor_msgs/msg/Imu", actuator: false },
    { name: "joints", kind: "joint_state", type: "sensor_msgs/msg/JointState", actuator: false },
    { name: "truth/base_link", kind: "truth", type: "geometry_msgs/msg/PoseStamped", actuator: false },
    { name: "wheels", kind: "joint_velocity", type: "sensor_msgs/msg/JointState", actuator: true },
  ],
  ports: {
    wheels: [
      {
        port: "speeds",
        dir: "output",
        type: "sensor_msgs/msg/JointState",
        wire: "sensor_msgs/msg/JointState",
        cpp: "",
      },
      {
        port: "cmd",
        dir: "input",
        type: "drive/MotorCommand",
        wire: "drive_msgs/msg/MotorCommand",
        cpp: "drive::MotorCommand",
      },
      { port: "raw", dir: "input", type: "drive/Raw", wire: "", cpp: "drive::Raw" },
    ],
  },
};
const SIM_GRAPH = `version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: ../rover }
sim: { mode: lockstep }
boxes:
  main:
    blocks:
      wheels: { device: WheelBus, sim: { speeds: joints } }
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
      lidar: { driver: Lidar, targets: [real] }
      plan: { algorithm: fw/Not }
edges: []
`;

test("sim: the world node, the blocks' bindings and targets, and a block only in the world", () => {
  const g = parseGraph(SIM_GRAPH, null, { "@world": { x: 900, y: 10 } }, [], SIM).graph!;
  assert.deepEqual(
    { ...g.world!, resources: g.world!.resources!.length },
    {
      id: "@world",
      robot: "../rover",
      name: "rover",
      instance: null,
      mode: "lockstep",
      stepTimeout: null,
      resources: 4,
      robotName: "rover",
      inRobots: true,
      none: false,
      hardware: null,
      x: 900,
      y: 10,
    },
  );
  const b = (id: string) => g.blocks.find((x) => x.id === id)!;
  assert.deepEqual(b("wheels").sim, { speeds: "joints" });
  assert.equal(b("wheels").simPorts!.length, 3);
  assert.equal(b("wheels").targets, null);
  assert.deepEqual(b("lidar").targets, ["real"]);
  assert.deepEqual(
    [b("truth").kind, b("truth").targets, b("truth").outputs.map((p) => [p.name, p.type])],
    ["", ["sim"], [["pose", "geometry_msgs/msg/PoseStamped"]]],
  );
  // Before fw check read the robot: the world is there, what it offers is not known yet
  const before = parseGraph(SIM_GRAPH).graph!;
  assert.equal(before.world!.resources, null);
  assert.equal(before.blocks.find((x) => x.id === "truth")!.outputs[0].type, null);
  // Not placed: right of everything
  const auto = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.ok(auto.world!.x > Math.max(...auto.blocks.map((x) => x.x)));
  // A graph with no robot has one not chosen yet, for both targets
  const bare = parseGraph(HEAD + "      a: { algorithm: fw/Not }\n").graph!.world;
  assert.equal(bare.none, true);
  assert.equal(bare.robotName, null);
  assert.equal(auto.world.none, false);
});

// A block only in the world (diffbot_slam's cameras): its message fits an input whose type decodes from it, as fw
// check's sim target gives the port the type of the inputs it feeds; a type that does not is still refused
test("sim: a block only in the world wires to an input whose type decodes from its message", () => {
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "Fuse",
              kind: "algorithm",
              inputs: [
                { name: "imu", type: "fw/Imu" },
                { name: "pose", type: "fw/PoseStamped" },
              ],
              outputs: [],
              calls: [],
              serves: [],
              resources: [],
            },
          ],
          types: [
            { name: "fw/Imu", wire: "sensor_msgs/msg/Imu" },
            { name: "fw/PoseStamped", wire: "geometry_msgs/msg/PoseStamped" },
            { name: "p/Inner", wire: null },
          ],
        },
      ],
    }),
  );
  assert.ok(typeof m !== "string");
  assert.deepEqual(
    [...m.wires!],
    [
      ["fw/Imu", "sensor_msgs/msg/Imu"],
      ["fw/PoseStamped", "geometry_msgs/msg/PoseStamped"],
    ],
  );
  const text = SIM_GRAPH.replace(
    "      plan: { algorithm: fw/Not }\n",
    "      plan: { algorithm: fw/Not }\n      sensor: { sim: { imu: imu }, targets: [sim] }\n      fuse: { algorithm: Fuse }\n",
  );
  const g = parseGraph(text, m, {}, [], SIM).graph!;
  const out = g.blocks.find((x) => x.id === "sensor")!.outputs[0];
  assert.deepEqual([out.type, out.decodes], ["sensor_msgs/msg/Imu", ["fw/Imu"]]);
  assert.equal(wireProblem(g, g, { source: "sensor", sourceHandle: "imu", target: "fuse", targetHandle: "imu" }), null);
  assert.equal(
    wireProblem(g, g, { source: "sensor", sourceHandle: "imu", target: "fuse", targetHandle: "pose" }),
    "sensor.imu is sensor_msgs/msg/Imu, fuse.pose is fw/PoseStamped",
  );
});

// The canvas's wire rule against fw check's: what fw check accepts, the canvas draws. A sub-graph pin on
// a generic inner port takes the instance's T; a folded group's pin is its block's port, of its block's type; a block
// only in the world binds any of the world's sensors; Replace with… takes the type a world-only port decodes into
test("the canvas's wire rules follow fw check: generic sub-graph pins, folded group pins, world-only blocks", () => {
  const m = readManifest(
    JSON.stringify({
      fw_manifest: 1,
      builtin: [],
      packages: [
        {
          package: "p",
          blocks: [
            {
              name: "Mix",
              kind: "algorithm",
              inputs: [{ name: "in", type: "T", generic: true }],
              outputs: [{ name: "out", type: "T", generic: true }],
              calls: [],
              serves: [],
              resources: [],
            },
            {
              name: "Fuse",
              kind: "algorithm",
              inputs: [{ name: "imu", type: "fw/Imu" }],
              outputs: [{ name: "pose", type: "fw/PoseStamped" }],
              calls: [],
              serves: [],
              resources: [],
            },
          ],
          types: [{ name: "fw/Imu", wire: "sensor_msgs/msg/Imu" }],
        },
      ],
    }),
  );
  assert.ok(typeof m !== "string");
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-wire-"));
  try {
    fs.writeFileSync(
      path.join(dir, "mix.subgraph.yaml"),
      "version: 1\nblocks:\n  x: { algorithm: Mix }\nports:\n  inputs: { in: { to: x.in } }\n  outputs: { out: { from: x.out } }\n",
    );
    const info = readSubgraphInfo("mix.subgraph.yaml", dir, null, [], m);
    assert.deepEqual(
      info.inputs.map((p) => [p.name, p.type, p.generic]),
      [["in", "T", true]],
    );
    const text =
      SIM_GRAPH.replace(
        "      plan: { algorithm: fw/Not }\n",
        "      plan: { algorithm: fw/Not }\n      mix: { subgraph: mix.subgraph.yaml }\n      fuse: { algorithm: Fuse }\n" +
          "      sensor: { sim: { imu: imu }, targets: [sim] }\n      gone: { algorithm: Missing }\n",
      ) + "groups:\n  loop: { period: 10ms, blocks: [fuse] }\n";
    const g = parseGraph(
      text.replace("edges: []", "edges:\n  - sensor.imu -> gone.in"),
      m,
      {},
      [],
      SIM,
      [],
      [],
      [info],
    ).graph!;
    // fw check settles the instance's T: any type goes in
    assert.equal(wireProblem(g, g, { source: "fuse", sourceHandle: "pose", target: "mix", targetHandle: "in" }), null);
    // The folded group's pin is fuse.imu, an fw/Imu: an fw/PoseStamped is refused, as fw check would; the world's IMU fits
    const shown = foldGroups(g, {}, "sim");
    assert.equal(
      wireProblem(g, shown, { source: "mix", sourceHandle: "out", target: "loop:loop", targetHandle: "fuse.imu" }),
      null,
    );
    assert.equal(
      wireProblem(g, shown, {
        source: "loop:loop",
        sourceHandle: "fuse.pose",
        target: "loop:loop",
        targetHandle: "fuse.imu",
      }),
      "fuse.pose is fw/PoseStamped, fuse.imu is fw/Imu",
    );
    assert.equal(
      wireProblem(g, shown, { source: "sensor", sourceHandle: "imu", target: "loop:loop", targetHandle: "fuse.imu" }),
      null,
    );
    // A block only in the world binds another sensor, not an actuator
    assert.equal(bindProblem(g, "sensor", "imu", "joints"), null);
    assert.match(
      bindProblem(g, "sensor", "imu", "wheels") ?? "",
      /wheels is an actuator.*a block only in the world has outputs only/,
    );
    // A block missing from the manifest, fed by the world's IMU: one whose input is fw/Imu replaces it
    assert.equal(replaceCandidates(g, m, "gone").find((c) => c.name === "Fuse")?.why, "it has no input 'in'");
    const fed = parseGraph(
      text.replace("edges: []", "edges:\n  - sensor.imu -> gone.imu"),
      m,
      {},
      [],
      SIM,
      [],
      [],
      [info],
    ).graph!;
    assert.equal(replaceCandidates(fed, m, "gone").find((c) => c.name === "Fuse")?.why, null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("sim: what a binding may name, and why not", () => {
  const g = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.equal(bindProblem(g, "wheels", "speeds", "joints"), null);
  assert.match(bindProblem(g, "wheels", "speeds", "wheels")!, /wheels is an actuator.*written input binds it/);
  assert.match(bindProblem(g, "wheels", "cmd", "imu")!, /imu is a sensor.*an output binds it/);
  // A native type through its .msg form: the TypeAdapter it would need
  assert.equal(
    bindProblem(g, "wheels", "cmd", "wheels"),
    "wheels.cmd is drive_msgs/msg/MotorCommand, and wheels is sensor_msgs/msg/JointState; to bind it, register drive::MotorCommand with sensor_msgs/msg/JointState and a TypeAdapter",
  );
  assert.match(bindProblem(g, "wheels", "raw", "wheels")!, /drive\/Raw, which has no .msg form.*register drive::Raw/);
  assert.match(bindProblem(g, "wheels", "nope", "imu")!, /not a port the world serves/);
  assert.match(bindProblem(g, "plan", "out", "imu")!, /only devices and drivers/);
});

// The robot's hardware: the robot node's one port, into FW_HARDWARE inputs
const HW_MANIFEST = JSON.stringify({
  fw_manifest: 1,
  builtin: [],
  packages: [
    {
      package: "p",
      blocks: [
        {
          name: "Pid",
          kind: "algorithm",
          inputs: [
            { name: "hw", type: "p::Geom", trigger: "latest", params: "p::Geom" },
            { name: "gains", type: "p::Gains", trigger: "latest", params: "p::Gains" },
            { name: "x", type: "fw/float64", trigger: "trigger" },
          ],
          outputs: [{ name: "y", type: "fw/float64" }],
          calls: [],
          serves: [],
          resources: [],
        },
      ],
      params: [
        {
          type: "p::Geom",
          hardware: true,
          groups: [],
          fields: [
            {
              key: "wheel_radius",
              group: "",
              type: "float64",
              default: null,
              min: null,
              max: null,
              desc: "",
              unit: "m",
            },
            {
              key: "max_speed",
              group: "",
              type: "float64",
              default: null,
              min: null,
              max: null,
              desc: "",
              unit: "rad/s",
            },
          ],
        },
        {
          type: "p::Gains",
          hardware: false,
          groups: [],
          fields: [{ key: "kp", group: "", type: "float64", default: "1", min: null, max: null, desc: "", unit: "" }],
        },
      ],
    },
  ],
});
const HW_ROBOTS = [
  {
    name: "rover",
    kind: "rover",
    file: "/robots/rover/robot.yaml",
    instance: "",
    hardware: [
      { name: "wheel_radius", value: "60", unit: "mm", doc: "to the tread" },
      { name: "max_wheel", value: "30", unit: "rad/s", doc: "" },
    ],
  },
];
const HW_GRAPH = `version: 1
ros_distro: humble
robots:
  rover: { kind: rover, path: /robots/rover }
boxes:
  main:
    blocks:
      pid: { algorithm: Pid, hardware: { max_speed: max_wheel } }
      other: { algorithm: Pid }
edges:
  - robot://rover/hardware -> pid.hw
`;

test("hardware: the robot node in both targets, its port, and a line from it to a FW_HARDWARE input", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(HW_GRAPH, m, {}, [], null, HW_ROBOTS).graph!;
  assert.deepEqual(
    [g.world!.robotName, g.world!.name, g.world!.robot, g.world!.inRobots],
    ["rover", "rover", "/robots/rover", true],
  );
  assert.deepEqual(
    g.world!.hardware!.map((h) => `${h.name} ${h.value} ${h.unit}`),
    ["wheel_radius 60 mm", "max_wheel 30 rad/s"],
  );
  // robot://rover/hardware is the robot node's port, not a URI node
  assert.deepEqual(g.uris, []);
  assert.deepEqual(
    g.edges.map((e) => [e.source, e.sourcePort, e.target, e.targetPort]),
    [[WORLD_ID, HARDWARE_HANDLE, "pid", "hw"]],
  );
  const pid = g.blocks.find((b) => b.id === "pid")!;
  assert.deepEqual(pid.inputs.find((p) => p.name === "hw")!.hardware, [
    { key: "wheel_radius", unit: "m" },
    { key: "max_speed", unit: "rad/s" },
  ]);
  assert.equal(pid.inputs.find((p) => p.name === "gains")!.hardware, undefined);
  assert.deepEqual(pid.hardware, { max_speed: "max_wheel" });
  // What a line may do: from the hardware port to a FW_HARDWARE input only, and that input only from it
  assert.equal(hardwareProblem(g, "other", "hw", true), null);
  assert.match(
    hardwareProblem(g, "other", "gains", true)!,
    /other\.gains is p::Gains, not hardware: the robot's hardware feeds a FW_HARDWARE input only/,
  );
  assert.match(hardwareProblem(g, "other", "x", true)!, /not hardware/);
  assert.match(
    hardwareProblem(g, "other", "hw", false)!,
    /other\.hw is hardware \(FW_HARDWARE p::Geom\): it takes only the robot's hardware/,
  );
  assert.equal(hardwareProblem(g, "other", "gains", false), null);
  // Same names need nothing; another is named in the block's hardware:, or it shows as missing
  assert.deepEqual(unmappedFields(g, "pid", "hw"), []);
  assert.deepEqual(unmappedFields(g, "other", "hw"), ["max_speed"]);
  // sim: alone names no robot
  const none = parseGraph("version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n").graph!;
  assert.deepEqual(
    [
      none.world!.inRobots,
      none.world!.robotName,
      none.world!.hardware,
      none.world!.none,
      none.world!.robot,
      none.world!.instance,
    ],
    [false, null, null, true, "", null],
  );
  assert.match(hardwareProblem({ ...g, world: { ...g.world!, robotName: null } }, "other", "hw", true)!, /Add robot/);
});

// The mapping on the canvas: fw check's word on each field, on its port; the problem a click
// fixes; hardware: written from the details
const HW_FILLED = [
  {
    block: "other",
    port: "hw",
    type: "p::Geom",
    robot: "rover",
    fields: [
      {
        field: "wheel_radius",
        unit: "m",
        entry: "wheel_radius",
        mapped: false,
        value: "0.06",
        problem: "",
        closest: "",
        fits: [{ entry: "wheel_radius", value: "0.06" }],
      },
      {
        field: "max_speed",
        unit: "rad/s",
        entry: "max_speed",
        mapped: false,
        value: "",
        problem: "the robot has no 'max_speed'",
        closest: "max_wheel",
        fits: [{ entry: "max_wheel", value: "30" }],
      },
    ],
  },
];

test("hardware: each field as fw check read it, the problem a click fixes, and hardware: written from the details", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(HW_GRAPH, m, {}, [], null, HW_ROBOTS, HW_FILLED).graph!;
  const fields = g.blocks.find((b) => b.id === "other")!.inputs.find((p) => p.name === "hw")!.hardware!;
  assert.deepEqual(
    fields.map((f) => [f.key, f.unit, f.filled?.entry, f.filled?.value, f.filled?.closest]),
    [
      ["wheel_radius", "m", "wheel_radius", "0.06", ""],
      ["max_speed", "rad/s", "max_speed", "", "max_wheel"],
    ],
  );
  assert.deepEqual(fields[1].filled!.fits, [{ entry: "max_wheel", value: "30" }]);
  // a block fw check said nothing of: its fields only
  assert.deepEqual(g.blocks.find((b) => b.id === "pid")!.inputs.find((p) => p.name === "hw")!.hardware, [
    { key: "wheel_radius", unit: "m" },
    { key: "max_speed", unit: "rad/s" },
  ]);

  // The problem fw check gave, fixed by the entry near the name, in the block's hardware:
  const problem = {
    message:
      "other.hw: p::Geom.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }",
    ports: ["other.hw"],
  };
  assert.deepEqual(hardwareFix(g, problem), { node: "other", field: "max_speed", entry: "max_wheel" });
  assert.equal(hardwareFix(g, { ...problem, ports: [] }), null);
  assert.equal(
    hardwareFix(g, {
      message: "other.hw: p::Geom.wheel_radius: robot 'rover' has 'wheel_radius' in kg; the field is in m",
      ports: ["other.hw"],
    }),
    null,
  );
  // the file maps it otherwise now: fw check's word on the field is old until it runs again, so no fix
  const remapped = HW_GRAPH.replace(
    "other: { algorithm: Pid }",
    "other: { algorithm: Pid, hardware: { max_speed: max_whel } }",
  );
  assert.equal(hardwareFix(parseGraph(remapped, m, {}, [], null, HW_ROBOTS, HW_FILLED).graph!, problem), null);
  // a mapping to a name the robot has not: the same fix, from its own message
  const misnamed = [
    {
      ...HW_FILLED[0],
      fields: [
        HW_FILLED[0].fields[0],
        { ...HW_FILLED[0].fields[1], entry: "max_whel", mapped: true, problem: "the robot has no 'max_whel'" },
      ],
    },
  ];
  assert.deepEqual(
    hardwareFix(parseGraph(remapped, m, {}, [], null, HW_ROBOTS, misnamed).graph!, {
      message: "other.hw: hardware: max_speed: robot 'rover' has no 'max_whel' (closest: max_wheel)",
      ports: ["other.hw"],
    }),
    { node: "other", field: "max_speed", entry: "max_wheel" },
  );

  // hardware: added as the block is written, changed in place, a field taken out, and hardware: with the last
  let text = ok(setHardwareMap(HW_GRAPH, "other", "max_speed", "max_wheel"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: max_wheel \} \}/);
  text = ok(setHardwareMap(text, "other", "max_speed", "top_speed"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: top_speed \} \}/);
  text = ok(setHardwareMap(text, "other", "wheel_radius", "radius"));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ max_speed: top_speed, wheel_radius: radius \} \}/);
  text = ok(setHardwareMap(text, "other", "max_speed", null));
  assert.match(text, /other: \{ algorithm: Pid, hardware: \{ wheel_radius: radius \} \}/);
  text = ok(setHardwareMap(text, "other", "wheel_radius", null));
  assert.match(text, /other: \{ algorithm: Pid \}/);
  assert.equal(ok(setHardwareMap(text, "other", "wheel_radius", null)), text); // nothing to take out
  // a block written over lines
  const lines = HW_GRAPH.replace("      other: { algorithm: Pid }\n", "      other:\n        algorithm: Pid\n");
  const mapped = ok(setHardwareMap(lines, "other", "max_speed", "max_wheel"));
  assert.equal(
    mapped,
    lines.replace(
      "        algorithm: Pid\n",
      "        algorithm: Pid\n        hardware:\n          max_speed: max_wheel\n",
    ),
  );
  assert.equal(ok(setHardwareMap(mapped, "other", "max_speed", null)), lines);
});

// A FW_HARDWARE input in a group: only the robot's hardware feeds it and the robot is outside every group
// (a group's tab has no robot node), so it is on the group's node in both targets, and its line drawn to it there
test("hardware: a group's FW_HARDWARE input is on the group's node in both targets, a line to it from the robot's hardware", () => {
  const m = readManifest(HW_MANIFEST);
  assert.ok(typeof m !== "string");
  const g = parseGraph(
    HW_GRAPH + "groups:\n  loop: { period: 10ms, blocks: [other] }\n",
    m,
    {},
    [],
    null,
    HW_ROBOTS,
  ).graph!;
  for (const target of ["real", "sim"] as const)
    assert.deepEqual(
      groupPins(g, "loop", {}, target).inputs.map((p) => [p.port.name, p.locked, p.hardware]),
      [["other.hw", true, true]],
      target,
    );
  const shown = foldGroups(g, {}, "real");
  assert.deepEqual(
    shown.blocks.find((b) => b.id === "loop:loop")!.inputs.map((p) => p.name),
    ["other.hw"],
  );
  // From the robot's hardware to the pin: it stands; from another block's output: refused, naming the group's block
  assert.equal(
    wireProblem(g, shown, {
      source: WORLD_ID,
      sourceHandle: HARDWARE_HANDLE,
      target: "loop:loop",
      targetHandle: "other.hw",
    }),
    null,
  );
  assert.match(
    wireProblem(g, shown, { source: "pid", sourceHandle: "y", target: "loop:loop", targetHandle: "other.hw" }) ?? "",
    /^other\.hw is hardware \(FW_HARDWARE p::Geom\): it takes only the robot's hardware/,
  );
  // In the group's tab, to the outline's side: no line, so no line's rule
  assert.equal(
    wireProblem(g, groupOnly(g, "loop")!, {
      source: "group:loop",
      sourceHandle: null,
      target: "other",
      targetHandle: "hw",
    }),
    null,
  );
});

test("hardware: robots: written by Add robot or from the world; one robot only", () => {
  const head = "version: 1\nros_distro: humble\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\n";
  let text = ok(setRobot(head, "rover", "rover", "/robots/rover", null));
  assert.match(text, /^robots:\n  rover: \{ kind: rover, path: \/robots\/rover \}$/m);
  assert.ok(
    text.startsWith("version: 1\nros_distro: humble\nrobots:\n  rover:"),
    "after ros_distro:, as the guide writes it (03-tutorial-b1 F3)",
  );
  assert.ok(
    ok(setRobot("version: 1\nboxes: {}\n", "rover", "rover", null, null)).startsWith("version: 1\nrobots:\n  rover:"),
    "or version:",
  );
  assert.ok(
    ok(setRobot("{ version: 1 }\n", "rover", "rover", null, null)).includes("robots"),
    "a flow root: as before",
  );
  assert.ok(emptyGraphText("humble").startsWith("version: 1\nros_distro: humble\n"), "unquoted when it can be");
  assert.equal(ok(setRobot(text, "rover", "rover", "/robots/rover", null)), text); // there already
  assert.match(
    String((setRobot(text, "r2", "rover", null, null) as { error: string }).error),
    /the graph has the robot rover already: multi-robot is not supported yet/,
  );
  text = ok(setRobot(head, "r1", "rover", null, "r1", "lockstep"));
  assert.match(text, /r1: \{ kind: rover, instance: r1 \}/);
  assert.ok(
    text.startsWith(
      "version: 1\nros_distro: humble\nrobots:\n  r1: { kind: rover, instance: r1 }\nsim: { mode: lockstep }\nboxes:",
    ),
    text,
  );
  const g = parseGraph(text).graph!;
  assert.deepEqual(
    [g.world!.robotName, g.world!.name, g.world!.instance, g.world!.mode],
    ["r1", "rover", "r1", "lockstep"],
  );
});

test("the world's instance goes in the robots: entry", () => {
  const head =
    "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nrobots:\n  rover: { kind: rover, path: /robots/rover }\nboxes: {}\n";
  const text = ok(setInstance(head, "r2"));
  assert.match(text, /^  rover: \{ kind: rover, path: \/robots\/rover, instance: r2 \}$/m);
  assert.match(text, /^sim: \{ mode: lockstep \}$/m);
  assert.equal(parseGraph(text).graph!.world.instance, "r2");
  const again = ok(setInstance(text, "r3"));
  assert.match(again, /instance: r3 \}/);
  assert.doesNotMatch(ok(setInstance(again, null)), /instance/);
  const none = "version: 1\nros_distro: humble\nsim: {}\nboxes: {}\n";
  assert.match(String((setInstance(none, "r1") as { error: string }).error), /no robot yet: Add robot… first/);
});

test("sim: mode and step_timeout from the robot node: written after robots:, set in place, and taken out", () => {
  const head =
    "version: 1\nros_distro: humble\nrobots:\n  rover: { kind: rover, path: /robots/rover }\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\nedges: []\n";
  // lockstep: a new sim: after robots:, as the guide writes it
  const lock = ok(setSimKey(head, "mode", "lockstep"));
  assert.equal(lock, head.replace("/robots/rover }\n", "/robots/rover }\nsim: { mode: lockstep }\n"));
  assert.deepEqual([parseGraph(lock).graph!.world.mode, parseGraph(lock).graph!.world.stepTimeout], ["lockstep", null]);
  // its step timeout goes in beside it, and is changed in place
  const timed = ok(setSimKey(lock, "step_timeout", "500ms"));
  assert.match(timed, /^sim: \{ mode: lockstep, step_timeout: 500ms \}$/m);
  assert.equal(parseGraph(timed).graph!.world.stepTimeout, "500ms");
  assert.match(ok(setSimKey(timed, "step_timeout", "3s")), /^sim: \{ mode: lockstep, step_timeout: 3s \}$/m);
  // realtime takes mode out; the step timeout stays for lockstep again
  const real = ok(setSimKey(timed, "mode", null));
  assert.match(real, /^sim: \{ step_timeout: 500ms \}$/m);
  assert.deepEqual(
    [parseGraph(real).graph!.world.mode, parseGraph(real).graph!.world.stepTimeout],
    ["realtime", "500ms"],
  );
  assert.equal(ok(setSimKey(real, "mode", null)), real); // realtime already
  // a sim: left with nothing stays as sim: {}, the graph's sim target, while no block is bound to the world
  assert.equal(ok(setSimKey(lock, "mode", null)), head.replace("/robots/rover }\n", "/robots/rover }\nsim: {}\n"));
  // with one bound, sim: goes, and only its line
  const bound = head.replace("a: { algorithm: fw/Not }", "a: { driver: Imu, sim: { imu: imu } }");
  assert.equal(ok(setSimKey(ok(setSimKey(bound, "mode", "lockstep")), "mode", null)), bound);
  // a block sim: is set in place, its other lines and comments kept
  const block = head.replace("boxes:", "sim:\n  mode: realtime  # the world's pace\n  step_timeout: 1.5s\nboxes:");
  const set = ok(setSimKey(block, "mode", "lockstep"));
  assert.equal(set, block.replace("mode: realtime", "mode: lockstep"));
  assert.equal(ok(setSimKey(set, "step_timeout", null)), set.replace("  step_timeout: 1.5s\n", ""));
  assert.equal(ok(setSimKey(set, "mode", null)), set.replace("  mode: lockstep  # the world's pace\n", ""));
  // no robots: yet: at the end; a sim: that is not a map is the text's to change
  assert.match(
    ok(setSimKey("version: 1\nboxes: {}\n", "mode", "lockstep")),
    /^boxes: \{\}\nsim: \{ mode: lockstep \}\n$/m,
  );
  assert.match(
    String((setSimKey("version: 1\nsim: lockstep\n", "mode", "lockstep") as { error: string }).error),
    /sim: is not a map/,
  );
});

test("sim: what Run does to a running world of the other mode", () => {
  assert.equal(modeNote("lockstep", "lockstep"), null);
  assert.equal(modeNote("lockstep", null), null); // no world known
  assert.match(
    String(modeNote("lockstep", "realtime")),
    /^the world runs realtime: Run switches it to lockstep, and it starts over from step 0/,
  );
  assert.match(
    String(modeNote("realtime", "lockstep")),
    /^the world runs lockstep: Run switches it to realtime, and it goes on from where it is/,
  );
});

test("hardware: Change robot keeps the robot's name in the graph; a graph with sim: only gets robots:", () => {
  const head =
    "version: 1\nros_distro: humble\nrobots:\n  rover: { kind: rover, path: /robots/rover, instance: r1 }\nboxes:\n  main:\n    blocks:\n      a: { algorithm: fw/Not }\n" +
    "edges:\n  - robot://rover/hardware -> a.hw\n";
  const text = ok(replaceRobot(head, "crawler", "../robots/crawler", null));
  assert.match(text, /^  rover: \{ kind: crawler, path: \.\.\/robots\/crawler \}$/m); // robot://rover/ lines still name it
  assert.match(text, /robot:\/\/rover\/hardware -> a\.hw/);
  const simOnly = "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n";
  const added = ok(replaceRobot(simOnly, "crawler", "/robots/crawler", null));
  assert.match(added, /^robots:\n  crawler: \{ kind: crawler, path: \/robots\/crawler \}$/m);
  assert.match(added, /mode: lockstep/);
  const w = parseGraph(added).graph!.world;
  assert.deepEqual([w.inRobots, w.robotName, w.none], [true, "crawler", false]);
});

test("sim: a binding refused for a missing TypeAdapter offers to write it, and only that one", () => {
  const g = parseGraph(SIM_GRAPH, null, {}, [], SIM).graph!;
  assert.deepEqual(missingAdapter(g, "wheels", "raw", "wheels"), {
    portType: "drive/Raw",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.equal(missingAdapter(g, "wheels", "cmd", "wheels"), null); // it crosses as another .msg: a type has one
  assert.equal(missingAdapter(g, "wheels", "speeds", "joints"), null); // it binds
  assert.equal(missingAdapter(g, "wheels", "speeds", "wheels"), null); // the direction is wrong
  assert.equal(missingAdapter(g, "plan", "out", "imu"), null);
});

test("sim: a group's device shows on the group's node what the world binds, so that it is bound, and drawn, there", () => {
  const port = (name: string, role: "input" | "output", type: string) => ({
    name,
    role,
    type,
    trigger: null,
    generic: false,
    unknown: false,
  });
  const bindable = (p: string, dir: "output" | "input", type: string): SimPort => ({
    port: p,
    dir,
    type,
    wire: "",
    cpp: type.replace("/", "::"),
  });
  const block = (
    id: string,
    kind: string,
    inputs: [string, string][],
    outputs: [string, string][],
    simPorts: SimPort[] | null,
    y: number,
  ) => ({
    id,
    label: id,
    box: "drive",
    kind,
    type: id,
    missing: false,
    handlers: [],
    threads: 1,
    reentrant: false,
    onError: null,
    restartBackoff: null,
    canRestart: true,
    actuator: false,
    watchdogs: [],
    actuate: null,
    sim: {},
    targets: null,
    simPorts,
    x: 0,
    y,
    inputs: inputs.map(([n, t]) => port(n, "input", t)),
    outputs: outputs.map(([n, t]) => port(n, "output", t)),
  });
  const graph: GraphView = {
    boxes: ["drive"],
    resources: [],
    uris: [],
    blocks: [
      block(
        "wheels",
        "device",
        [["cmd", "ekf_nav/MotorCommand"]],
        [["speeds", "ekf_nav/WheelSpeeds"]],
        [bindable("speeds", "output", "ekf_nav/WheelSpeeds"), bindable("cmd", "input", "ekf_nav/MotorCommand")],
        0,
      ),
      block("speed", "algorithm", [["speeds", "ekf_nav/WheelSpeeds"]], [["cmd", "ekf_nav/WheelSpeeds"]], null, 100),
    ],
    edges: [
      {
        id: "wheels.speeds -> speed.speeds",
        from: "wheels.speeds",
        to: "speed.speeds",
        source: "wheels",
        sourcePort: "speeds",
        target: "speed",
        targetPort: "speeds",
        crossesBoxes: false,
      },
    ],
    groups: [
      { id: "drive_loop", period: "10ms", blocks: ["wheels", "speed"], jitterWarn: null, rtPriority: null, cpu: null },
    ],
    world: {
      id: WORLD_ID,
      robot: "/r/rover/robot.yaml",
      name: "rover",
      instance: null,
      mode: "realtime",
      stepTimeout: null,
      resources: SIM.resources,
      robotName: "rover",
      inRobots: true,
      none: false,
      hardware: null,
      x: 0,
      y: 0,
    },
  };
  const loop = (g: GraphView) => g.blocks.find((b) => b.id === "loop:drive_loop")!;
  // Under real, what only joins its blocks stays in its tab
  assert.deepEqual([loop(foldGroups(graph)).inputs, loop(foldGroups(graph)).outputs], [[], []]);
  // Under sim, each port of its device that the world binds is on its node, and cannot be hidden
  const sim = loop(foldGroups(graph, {}, "sim"));
  assert.deepEqual(
    [sim.inputs.map((p) => p.name), sim.outputs.map((p) => p.name)],
    [["wheels.cmd"], ["wheels.speeds"]],
  );
  const pins = groupPins(graph, "drive_loop", {}, "sim");
  assert.deepEqual(
    [...pins.inputs, ...pins.outputs].map((p) => [p.port.name, p.locked, p.world]),
    [
      ["wheels.cmd", true, true],
      ["wheels.speeds", true, true],
    ],
  );
  // One joined to outside the group too is locked for that line: its hint says so
  const joined = {
    ...graph,
    edges: [
      ...graph.edges,
      {
        id: "wheels.speeds -> x.in",
        from: "wheels.speeds",
        to: "x.in",
        source: "wheels",
        sourcePort: "speeds",
        target: "x",
        targetPort: "in",
        crossesBoxes: false,
      },
    ],
  };
  assert.deepEqual(
    groupPins(joined, "drive_loop", {}, "sim").outputs.map((p) => [p.port.name, p.locked, p.world]),
    [["wheels.speeds", true, undefined]],
  );
  // From that pin to the world: a type with no .msg form yet is refused, and its TypeAdapter offered
  assert.match(
    bindProblem(graph, "loop:drive_loop", "wheels.speeds", "joints") ?? "",
    /^wheels\.speeds is ekf_nav\/WheelSpeeds, which has no \.msg form/,
  );
  assert.deepEqual(missingAdapter(graph, "loop:drive_loop", "wheels.speeds", "joints"), {
    portType: "ekf_nav/WheelSpeeds",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.deepEqual(missingAdapter(graph, "loop:drive_loop", "wheels.cmd", "wheels"), {
    portType: "ekf_nav/MotorCommand",
    msg: "sensor_msgs/msg/JointState",
  });
  // as the canvas asks, which shows the group as its node, not its blocks: refused there too, with the same why and offer
  const shown = foldGroups(graph, {}, "sim");
  const fromPin = {
    source: "loop:drive_loop",
    sourceHandle: "wheels.speeds",
    target: WORLD_ID,
    targetHandle: "joints",
  };
  assert.match(
    wireProblem(graph, shown, fromPin) ?? "",
    /^wheels\.speeds is ekf_nav\/WheelSpeeds, which has no \.msg form/,
  );
  assert.deepEqual(heldOf(graph, shown, fromPin)?.adapter, {
    portType: "ekf_nav/WheelSpeeds",
    msg: "sensor_msgs/msg/JointState",
  });
  assert.deepEqual(
    heldOf(graph, shown, {
      source: WORLD_ID,
      sourceHandle: "wheels",
      target: "loop:drive_loop",
      targetHandle: "wheels.cmd",
    })?.adapter,
    { portType: "ekf_nav/MotorCommand", msg: "sensor_msgs/msg/JointState" },
  );
});

test("sim: a block's targets, from the toggle on the block: real only, sim only, both again", () => {
  let text = SIM_GRAPH;
  text = ok(setTargets(text, "wheels", ["real"]));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \}, targets: \[real\] \}/);
  text = ok(setTargets(text, "wheels", ["sim"]));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \}, targets: \[sim\] \}/);
  text = ok(setTargets(text, "wheels", null));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \} \}/);
  assert.equal(ok(setTargets(text, "wheels", null)), text); // nothing to take out
  text = ok(setTargets(text, "lidar", ["sim"])); // one that had them: changed in place
  assert.match(text, /lidar: \{ driver: Lidar, targets: \[sim\] \}/);
  const g = parseGraph(text, null, {}, [], SIM).graph!;
  assert.deepEqual(g.blocks.find((x) => x.id === "lidar")!.targets, ["sim"]);
  assert.match(String((setTargets(text, "lidar", []) as { error: string }).error), /in no target/);
  assert.match(String((setTargets(text, "nope", ["real"]) as { error: string }).error), /no block 'nope'/);
  // Written over lines: its own line
  const long = HEAD + "      a:\n        algorithm: fw/Not\nedges: []\n";
  assert.match(
    ok(setTargets(long, "a", ["real"])),
    /      a:\n        algorithm: fw\/Not\n        targets: \[real\]\n/,
  );
});

test("sim: binding a port writes the block's sim:, unbinding takes it out, and sim: with the last", () => {
  let text = SIM_GRAPH;
  text = ok(setSimBinding(text, "wheels", "cmd", "wheels"));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ speeds: joints, cmd: wheels \} \}/);
  text = ok(setSimBinding(text, "wheels", "speeds", "imu"));
  assert.match(text, /sim: \{ speeds: imu, cmd: wheels \}/);
  text = ok(setSimBinding(text, "wheels", "speeds", null));
  assert.match(text, /wheels: \{ device: WheelBus, sim: \{ cmd: wheels \} \}/);
  text = ok(setSimBinding(text, "wheels", "cmd", null));
  assert.match(text, /wheels: \{ device: WheelBus \}/);
  assert.equal(ok(setSimBinding(text, "wheels", "cmd", null)), text); // nothing to take out
  // A block written over lines
  const block = HEAD + "      imu:\n        driver: ImuSerial\n";
  const bound = ok(setSimBinding(block, "imu", "imu", "imu"));
  assert.equal(bound, HEAD + "      imu:\n        driver: ImuSerial\n        sim:\n          imu: imu\n");
  assert.equal(ok(setSimBinding(bound, "imu", "imu", null)), block);
  // A block only in the world is its bindings: with its last one it goes, its tap too; with more, the one goes
  const world = SIM_GRAPH.replace("edges: []\n", "edges: []\ntaps:\n  - { output: truth.pose, publish: true }\n");
  const gone = ok(setSimBinding(world, "truth", "pose", null));
  assert.ok(!gone.includes("truth"), gone);
  assert.match(gone, /wheels: \{ device: WheelBus, sim: \{ speeds: joints \} \}/);
  const two = world.replace(
    "truth: { sim: { pose: truth/base_link }",
    "truth: { sim: { pose: truth/base_link, imu: imu }",
  );
  assert.match(
    ok(setSimBinding(two, "truth", "imu", null)),
    /truth: \{ sim: \{ pose: truth\/base_link \}, targets: \[sim\] \}/,
  );
});

test("sim: a block only in the world, and the robot the graph drives", () => {
  const text = ok(addSimBlock(SIM_GRAPH, "main", "base", "base_link", "truth/base_link"));
  assert.match(text, /base: \{ sim: \{ base_link: truth\/base_link \}, targets: \[sim\] \}/);
  assert.ok("error" in addSimBlock(SIM_GRAPH, "main", "truth", "x", "imu"));
  // Add robot… to a graph that has sim: already: the world's settings stay as they are
  const added = ok(
    setRobot(
      "version: 1\nros_distro: humble\nsim: { mode: lockstep }\nboxes: {}\n",
      "rover",
      "rover",
      "/robots/rover",
      "r2",
    ),
  );
  assert.match(added, /^robots:\n  rover: \{ kind: rover, path: \/robots\/rover, instance: r2 \}$/m);
  assert.match(added, /^sim: \{ mode: lockstep \}$/m);
});

test("sim: which of the world's robots, written and taken out", () => {
  const text = ok(setInstance(SIM_GRAPH, "r2"));
  assert.match(text, /rover: \{ kind: rover, path: \.\.\/rover, instance: r2 \}/);
  assert.match(ok(setInstance(text, "r1")), /instance: r1 \}/);
  assert.equal(ok(setInstance(text, null)), SIM_GRAPH);
  assert.equal(ok(setInstance(SIM_GRAPH, null)), SIM_GRAPH);
});

test("sim: the running world as fw sim world says it", () => {
  const live = readWorldProbe(
    JSON.stringify({
      fw_sim_world: 1,
      where: "ROS_DOMAIN_ID 77, RMW the default",
      world: {
        op: "world",
        name: "isaac",
        mode: "realtime",
        instances: [
          { ns: "r1", robot: "rover" },
          { ns: "r2", robot: "rover" },
        ],
      },
      problem: "the world has several rover: r1, r2; name one",
      instance: "",
      clock: { count: 980, rate: 490, rtf: 0.98 },
      topics: [],
      ok: false,
    }),
  );
  assert.ok(typeof live !== "string");
  assert.deepEqual(
    [live.found, live.name, live.instances.map((i) => i.ns), live.rate, live.ok],
    [true, "isaac", ["r1", "r2"], 490, false],
  );
  assert.deepEqual(live.instances[0].resources, []);
  const none = readWorldProbe(
    '{"fw_sim_world":1,"where":"ROS_DOMAIN_ID 0 (not set), RMW the default","world":null,"problem":"","instance":"","clock":{"count":0,"rate":0.0,"rtf":0.000},"topics":[],"ok":false}',
  );
  assert.ok(typeof none !== "string" && !none.found && none.where.startsWith("ROS_DOMAIN_ID 0"));
  assert.match(readWorldProbe('{"fw_sim_world":2}') as string, /format 1/);
  assert.equal(readWorldProbe("nope"), "fw sim world gave no result");
});

test("sim: what the world built of a robot, as resources", () => {
  const r = worldResources({
    ns: "r1",
    robot: "rover",
    sensors: {
      imu: { kind: "imu", type: "sensor_msgs/msg/Imu" },
      front: { kind: "camera", type: "sensor_msgs/msg/Image" },
    },
    actuators: { wheels: { kind: "joint_velocity", type: "sensor_msgs/msg/JointState" } },
    truth: { base_link: "/r1/truth/base_link" },
  });
  assert.deepEqual(
    r.map((x) => [x.name, x.type, x.actuator]),
    [
      ["front", "sensor_msgs/msg/Image", false],
      ["front/camera_info", "sensor_msgs/msg/CameraInfo", false],
      ["imu", "sensor_msgs/msg/Imu", false],
      ["truth/base_link", "nav_msgs/msg/Odometry", false],
      ["wheels", "sensor_msgs/msg/JointState", true],
    ],
  );
  assert.deepEqual(worldResources({ ns: "r1", robot: "rover" }), []); // nothing built yet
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
    assert.deepEqual(typed(info.resources), ["map:a/M"]);
    assert.deepEqual(typed(info.calls), ["ask:a/Q -> a/R"]);
    assert.deepEqual(typed(info.serves), ["answer:a/Q -> a/R"]);
    assert.deepEqual(info.sim, ["joints"]);
    const outer = readSubgraphInfo("pkg://nav_pkg/outer.subgraph.yaml", graphs, null, [prefix], m);
    assert.equal(outer.package, "nav_pkg");
    assert.deepEqual(typed(outer.outputs), ["out:a/O"]); // through the nested one, found next to it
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
    assert.equal(block("left").inputs[0].config, true);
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
      inFile.graph!.blocks[0].inputs.map((p) => p.name),
      [],
    );
    const inGraph = parseGraph(text, null, {}, [], null, [], [], infos, false);
    assert.deepEqual(
      inGraph.graph!.blocks[0].inputs.map((p) => p.name),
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
  assert.deepEqual(parseYaml([lines[4], lines[6]].map(line).join("\n")), { "orb_extractor.yaml": { nfeatures: 1200 } });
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
      treePaletteItems(["local.tree.yaml", refs[0]]).map((i) => [i.group, i.name]),
      [
        ["tree", "local.tree.yaml"],
        ["nav", "pkg://nav/patrol.tree.yaml"],
      ],
    );
    assert.equal(treeBlockName(refs[1], new Set()), "dock");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

// The toolbar's Build shows the build's last step while colcon says nothing
test("a build's progress: the last step of make's or ninja's output", () => {
  assert.equal(buildProgress("-- Configuring done\n-- Generating done\n"), null);
  assert.deepEqual(
    buildProgress(
      [
        "[ 25%] Building CXX object CMakeFiles/demo_fw_blocks.dir/drivers/example_count/example_count.cpp.o",
        "[ 50%] Building CXX object CMakeFiles/demo_fw_blocks.dir/drivers/example_pulse/example_pulse.cpp.o",
        "",
      ].join("\n"),
    ),
    { line: "Compiling example_pulse.cpp", percent: 50 },
  );
  assert.deepEqual(
    buildProgress("[100%] Linking CXX shared module libdemo_fw_blocks.so\n-- Installing: /x/package.xml\n"),
    { line: "Linking libdemo_fw_blocks.so", percent: 100 },
  );
  assert.deepEqual(buildProgress("[3/12] Building CXX object CMakeFiles/b.dir/algorithms/a.cpp.o\n"), {
    line: "Compiling a.cpp",
    percent: 25,
  });
});

import { NEW_NODE, freeSpot } from "../webview/free_spot";
import { boxStats } from "./samples";
test("a dropped node: centered on the pointer, or at the nearest place clear of the others", () => {
  const size = NEW_NODE;
  assert.deepEqual(freeSpot({ x: 100, y: 100 }, size, []), { x: 10, y: 60 });
  const robot = { x: 150, y: 0, width: 220, height: 300 }; // dropped at the robot node's left edge
  const at = freeSpot({ x: 160, y: 150 }, size, [robot]);
  const clear = (a: { x: number; y: number }, b: typeof robot) =>
    a.x + size.width <= b.x || b.x + b.width <= a.x || a.y + size.height <= b.y || b.y + b.height <= a.y;
  assert.ok(clear(at, robot), JSON.stringify(at));
  assert.ok(at.x + size.width <= robot.x, "to the left, the near side");
  assert.ok(Math.abs(at.y - 110) <= 20, "at the pointer's height");
  // Between two nodes, the gap that fits
  const two = [
    { x: 0, y: 0, width: 180, height: 80 },
    { x: 0, y: 200, width: 180, height: 80 },
  ];
  const mid = freeSpot({ x: 90, y: 40 }, size, two);
  assert.ok(
    two.every((b) => clear(mid, b)),
    JSON.stringify(mid),
  );
});

test("fw launch's output: a box that did not start and why, one that ended later, and what is no failure", () => {
  // From a real run whose world has another wheel radius than the project's robot.yaml
  const why =
    "robot 'diffbot': the world's hardware is not /w/robots/diffbot/robot.yaml's: 'wheel_radius' is 50 mm in the file, 60 mm in the world";
  const out = [
    "[INFO] [fw_container_control-1]: process started with pid [8237]",
    `[fw_container_drive-2] [ERROR] [1797941172.116511396] [r1.drive]: plugin 'robot://diffbot/hardware#pid/hw' (robot:diffbot_fw::DriveHardware): configure: ${why}`,
    `[fw_container_drive-2] [ERROR] [1797941172.116580395] [r1.drive]: block 'robot://diffbot/hardware#pid/hw' reports error (lifecycle): configure: ${why}`,
    "[fw_container_drive-2] error: box 'drive' did not start (see the log above)",
    "[ERROR] [fw_container_drive-2]: process has died [pid 8239, exit code 1, cmd '/opt/fw/bin/fw_container --box drive'].",
    "[fw_container_control-1] [fw:control] lockstep: not connected yet: drive (/fw/control/flow)",
    "[INFO] [fw_container_control-1]: process has finished cleanly [pid 8237]",
    "",
  ].join("\n");
  const drive = { box: "drive", started: false, code: 1, reason: why };
  const whole = new LaunchLog();
  assert.equal(whole.feed(out), true);
  assert.deepEqual(whole.failures, [drive]);
  const parts = new LaunchLog(); // as a file being written is read
  let told = 0;
  for (let i = 0; i < out.length; i += 7) told += parts.feed(out.slice(i, i + 7)) ? 1 : 0;
  assert.deepEqual([parts.failures, told], [[drive], 1]);

  const later = new LaunchLog();
  later.feed(
    "[fw_container_my-box-12] [ERROR] [1.5] [ns.my]: block 'a': first\n[fw_container_my-box-12] [ERROR] [2.5] [ns.my]: the last one\n",
  );
  assert.deepEqual(later.failures, [], "an error in the log alone is no failure of the box");
  later.feed("[ERROR] [fw_container_my-box-12]: process has died [pid 1, exit code 2, cmd 'x'].\n");
  later.feed("[ERROR] [fw_container_io-3]: process has died [pid 2, exit code -11, cmd 'x'].\n");
  assert.deepEqual(
    later.failures,
    [{ box: "my-box", started: true, code: 2, reason: "the last one" }],
    "a signal is a crash, shown as one",
  );
});

test("the output of the last runs is kept, the newest under the name the docs give", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "fw-logs-"));
  const log = path.join(dir, "a.graph.yaml-1234.log");
  for (let run = 1; run <= 5; run++) {
    rotateLogs(log, 2);
    fs.writeFileSync(log, `run ${run}`);
  }
  assert.deepEqual(fs.readdirSync(dir).sort(), [
    "a.graph.yaml-1234.1.log",
    "a.graph.yaml-1234.2.log",
    "a.graph.yaml-1234.log",
  ]);
  assert.deepEqual(
    ["", ".1", ".2"].map((n) => fs.readFileSync(log.replace(/\.log$/, `${n}.log`), "utf8")),
    ["run 5", "run 4", "run 3"],
  );
  fs.rmSync(dir, { recursive: true });
});
