// Tree files: the parts that need no VS Code
import assert from "node:assert/strict";
import test from "node:test";
import type { InternalNode } from "@xyflow/react";
import type { YAMLMap } from "yaml";
import { parse as parseYaml, parseDocument } from "yaml";
import type { LiveSample } from "../shared/live_stats";
import {
  connectProblem,
  declarable,
  declaredNameProblem,
  freeKeyName,
  layoutData,
  newKeyFor,
  newNameProblem,
  readHeader,
  renameProblem,
} from "../shared/tree_data";
import type { TreeInfo } from "../shared/tree_info";
import type { TreeStatsJson } from "../shared/tree_live";
import { blockTrees, installedTree, isInstalledTree, tapRequest, treeInstances, treeLive } from "../shared/tree_live";
import type { TreeNodeView } from "../shared/tree_protocol";
import type { Manifest } from "../src/manifest";
import type { EditResult, KeyParams } from "../src/tree_edits";
import {
  addEntry,
  chain,
  connectPort,
  dropStaleSync,
  flowValueProblem,
  freeName,
  insertNode,
  moveEntry,
  moveNode,
  newNodeText,
  removeKey,
  removeNodes,
  removeResource,
  renameKey,
  setEntryField,
  setEntryText,
  setNodeKey,
  setTreeSetting,
  valueText,
} from "../src/tree_edits";
import { parseTree, takenNames, treePalette } from "../src/tree_model";
import type { ReplayTreeState } from "../src/tree_replay";
import { keySlot, keyTopic, messageText, nodeIndex, replayLive } from "../src/tree_replay";
import { elkLayout } from "../webview/elk_layout";
import { cardHeight, cardLines, layoutTree, nearestSlot } from "../webview/tree_layout";
import { boxStats } from "./samples";

const CLASSES = new Map([
  ["Sequence", "control"],
  ["Fallback", "control"],
  ["Inverter", "decorator"],
  ["SkipUnlessUpdated", "decorator"],
  ["AlwaysSuccess", "leaf"],
  ["SubTree", "subtree"],
]);
const ok = (r: EditResult) => {
  assert.ok("text" in r, "error" in r ? r.error : "");
  return r.text;
};
const err = (r: EditResult) => {
  assert.ok("error" in r, "should be refused");
  return r.error;
};

const BLOCK = `version: 1
inputs:
  goal: { type: fw/bool, mode: trigger, queue: { depth: 1 } }   # aligned
root:
  Sequence:
    name: main
    children:
      - AlwaysSuccess: {}
      - Inverter:
          child: { AlwaysFailure: {} }
      - MoveTo: { goal: "{goal}" }   # keep me
`;

test("a node goes into a block list at its place; nothing else changes", () => {
  const t = ok(insertNode(BLOCK, [], 1, newNodeText("Fallback", "Fallback"), CLASSES));
  assert.equal(t, BLOCK.replace("      - Inverter:", "      - Fallback: { name: Fallback }\n      - Inverter:"));
  const end = ok(insertNode(BLOCK, [], 3, newNodeText("AlwaysSuccess", "AlwaysSuccess_2"), CLASSES));
  assert.equal(end, BLOCK + "      - AlwaysSuccess: { name: AlwaysSuccess_2 }\n");
});

test("a node is not put under a leaf, nor a second child under a decorator", () => {
  assert.match(err(insertNode(BLOCK, [0], 0, "X: {}", CLASSES)), /leaf: it has no children/);
  assert.match(err(insertNode(BLOCK, [1], 0, "X: {}", CLASSES)), /already has its child/);
});

test("a flow node that gets a child is written over several lines, its children keeping their text", () => {
  const text =
    'version: 1\nroot:\n  Sequence: { name: s, children: [ { AlwaysSuccess: {} }, { MoveTo: { goal: "{g}" } } ] }\n';
  const t = ok(insertNode(text, [], 2, "Fallback: { name: f }", CLASSES));
  assert.equal(
    t,
    "version: 1\nroot:\n  Sequence:\n    name: s\n    children:\n      - { AlwaysSuccess: {} }\n" +
      '      - { MoveTo: { goal: "{g}" } }\n      - Fallback: { name: f }\n',
  );
  // A flow node inside a flow decorator: both are written out
  const nested =
    "version: 1\nroot:\n  Sequence:\n    children:\n      - SkipUnlessUpdated: { entry: goal, child: { Sequence: { children: [ { A: {} } ] } } }\n";
  const n = ok(insertNode(nested, [0, 0], 1, "B: {}", CLASSES));
  assert.equal(
    n,
    "version: 1\nroot:\n  Sequence:\n    children:\n      - SkipUnlessUpdated:\n          entry: goal\n" +
      "          child:\n            Sequence:\n              children:\n                - { A: {} }\n                - B: {}\n",
  );
});

test("a control node without children gets them; an empty decorator gets its child", () => {
  const text = "version: 1\nroot:\n  Sequence: { name: s }\n";
  assert.equal(
    ok(insertNode(text, [], 0, "A: {}", CLASSES)),
    "version: 1\nroot:\n  Sequence:\n    name: s\n    children:\n      - A: {}\n",
  );
  const dec = "version: 1\nroot:\n  Inverter:\n";
  assert.equal(
    ok(insertNode(dec, [], 0, "A: {}", CLASSES)),
    "version: 1\nroot:\n  Inverter:\n    child:\n      A: {}\n",
  );
});

test("the root goes in when there is none", () => {
  assert.equal(
    ok(insertNode("version: 1\n", null, 0, "Sequence: { name: s }", CLASSES)),
    "version: 1\nroot:\n  Sequence: { name: s }\n",
  );
  assert.equal(
    ok(insertNode("version: 1\nroot:\n", null, 0, "Sequence: { name: s }", CLASSES)),
    "version: 1\nroot:\n  Sequence: { name: s }\n",
  );
  assert.match(err(insertNode(BLOCK, null, 0, "A: {}", CLASSES)), /has its root/);
});

test("removing takes the node's lines with its children; of a node and its descendant the node is enough", () => {
  assert.equal(
    ok(removeNodes(BLOCK, [[1]])),
    BLOCK.replace("      - Inverter:\n          child: { AlwaysFailure: {} }\n", ""),
  );
  assert.equal(
    ok(removeNodes(BLOCK, [[1, 0], [1]])),
    BLOCK.replace("      - Inverter:\n          child: { AlwaysFailure: {} }\n", ""),
  );
  assert.equal(ok(removeNodes(BLOCK, [[1, 0]])), BLOCK.replace("          child: { AlwaysFailure: {} }\n", ""));
  assert.equal(
    ok(removeNodes(BLOCK, [[0], [2]])),
    BLOCK.replace("      - AlwaysSuccess: {}\n", "").replace('      - MoveTo: { goal: "{goal}" }   # keep me\n', ""),
  );
  assert.equal(ok(removeNodes(BLOCK, [[]])), BLOCK.slice(0, BLOCK.indexOf("root:")));
  const flow = "version: 1\nroot:\n  Sequence: { children: [ { A: {} }, { B: {} } ] }\n";
  assert.equal(ok(removeNodes(flow, [[0]])), "version: 1\nroot:\n  Sequence:\n    children:\n      - { B: {} }\n");
});

test("moving keeps the node's text, within its list and to another parent", () => {
  const down = ok(moveNode(BLOCK, [0], [], 3, CLASSES));
  assert.equal(down, BLOCK.replace("      - AlwaysSuccess: {}\n", "") + "      - AlwaysSuccess: {}\n");
  const up = ok(moveNode(BLOCK, [2], [], 0, CLASSES));
  assert.ok(
    up.startsWith(
      BLOCK.slice(0, BLOCK.indexOf("      - AlwaysSuccess")) +
        '      - MoveTo: { goal: "{goal}" }\n      - AlwaysSuccess: {}',
    ),
    up,
  );
  // A block node with its children, into a decorator that has none
  const text =
    "version: 1\nroot:\n  Sequence:\n    children:\n      - Inverter:\n      - Fallback:\n          children:\n            - A: {}\n";
  assert.equal(
    ok(moveNode(text, [1], [0], 0, CLASSES)),
    "version: 1\nroot:\n  Sequence:\n    children:\n      - Inverter:\n          child:\n            Fallback:\n              children:\n                - A: {}\n",
  );
  assert.equal(ok(moveNode(BLOCK, [0], [], 1, CLASSES)), BLOCK, "to where it is: nothing changes");
  assert.match(err(moveNode(BLOCK, [1], [1], 0, CLASSES)), /inside itself/);
});

test("settings: changed in place, added, removed; values quoted only when they must be", () => {
  assert.equal(ok(setNodeKey(BLOCK, [], "name", "top")), BLOCK.replace("name: main", "name: top"));
  assert.match(err(setNodeKey(BLOCK, [], "name", "2x")), /not a node name/);
  assert.equal(ok(setNodeKey(BLOCK, [2], "goal", "{other}")), BLOCK.replace('"{goal}"', '"{other}"'));
  assert.equal(
    ok(setNodeKey(BLOCK, [2], "speed", "0.5")),
    BLOCK.replace('{ goal: "{goal}" }', '{ goal: "{goal}", speed: 0.5 }'),
  );
  assert.equal(ok(setNodeKey(BLOCK, [2], "goal", null)), BLOCK.replace('{ goal: "{goal}" }', "{}"));
  assert.equal(
    ok(setNodeKey(BLOCK, [0], "name", "a")),
    BLOCK.replace("AlwaysSuccess: {}", "AlwaysSuccess: { name: a }"),
  );
  assert.equal(ok(setNodeKey(BLOCK, [], "num", "3")), BLOCK + "    num: 3\n");
  assert.equal(ok(setNodeKey(BLOCK, [], "name", null)), BLOCK.replace("    name: main\n", ""));
  assert.equal(
    ok(setNodeKey("version: 1\nroot:\n  Sequence:\n", [], "name", "s")),
    "version: 1\nroot:\n  Sequence: { name: s }\n",
  );
  assert.match(err(setNodeKey(BLOCK, [], "children", "x")), /moving nodes/);
  assert.equal(valueText("3"), "3");
  assert.equal(valueText("500ms"), "500ms");
  assert.equal(valueText("{goal}"), '"{goal}"');
  assert.equal(valueText("a: b"), '"a: b"');
  assert.equal(valueText("true"), "true");
  assert.equal(valueText(""), '""');
  // What would end or split it inside the node's { ... }, where most values stand
  for (const t of ["hello, world", "a}b", "[1", "x # y", "'", 'say "hi"']) {
    const text = ok(setNodeKey("root:\n  LogMessage: { name: say, message: x }\n", [], "message", t));
    assert.equal(parseYaml(text).root.LogMessage.message, t, text);
    assert.deepEqual(Object.keys(parseYaml(text).root.LogMessage), ["name", "message"]);
  }
});

test("YAML typed as a key's start value is one value inside the key's braces", () => {
  for (const ok of ["0", "-1.5", "true", "word", '"a: b # c"', "[1, 2]", "{ x: 1, y: [2] }", "''"])
    assert.equal(flowValueProblem(ok), null, ok);
  for (const bad of ["a: b", "1 # one", "1, w: 2", "1, 2", "[1", "'", "}", "1 }", '"', "{ x: 1"])
    assert.match(flowValueProblem(bad) ?? "", /not one YAML value/, bad);
});

test("a new node's name is its kind, numbered past the names taken", () => {
  assert.equal(freeName("MoveTo", new Set()), "MoveTo");
  assert.equal(freeName("MoveTo", new Set(["MoveTo", "MoveTo_2"])), "MoveTo_3");
});

// ---- What the canvas draws ----

const MANIFEST: Manifest = {
  blocks: new Map([
    [
      "MoveTo",
      {
        name: "MoveTo",
        kind: "algorithm",
        bt_kind: "stateful",
        package: "nav",
        source: { file: "algorithms/move_to/move_to.cpp", line: 3 },
        inputs: [
          { name: "goal", type: "fw/bool" },
          { name: "n", type: "fw/int32", inout: true },
        ],
        outputs: [
          { name: "n", type: "fw/int32", inout: true },
          { name: "cmd", type: "fw/int32" },
        ],
        calls: [],
        serves: [],
        resources: [],
      },
    ],
  ]),
  palette: [],
  btBuiltins: [
    { kind: "Sequence", class: "control", children: { min: 1, max: -1 }, params: [] },
    { kind: "Inverter", class: "decorator", children: { min: 1, max: 1 }, params: [] },
    { kind: "AlwaysSuccess", class: "leaf", children: { min: 0, max: 0 }, params: [] },
    { kind: "AlwaysFailure", class: "leaf", children: { min: 0, max: 0 }, params: [] },
  ],
  btBlocks: [],
  params: new Map(),
};
const info = (names: [string, string][]): TreeInfo => ({
  path: "trees/t.tree.yaml",
  sha256: "",
  inputs: [],
  outputs: [],
  resources: [],
  blackboard: [],
  keys: null,
  nodes: names.map(([kind, name], i) => ({
    name,
    kind,
    class: "leaf",
    builtin: false,
    parent: i - 1,
    line: 0,
    column: 0,
    tree: "",
  })),
});

test("the structure comes from the text, the names from fw check when it read the same structure", () => {
  const { tree } = parseTree(BLOCK, null, [], MANIFEST);
  assert.ok(tree);
  assert.deepEqual(
    tree.nodes.map((n) => [n.id, n.kind, n.cls, n.name]),
    [
      ["", "Sequence", "control", "main"],
      ["0", "AlwaysSuccess", "leaf", null],
      ["1", "Inverter", "decorator", null],
      ["1.0", "AlwaysFailure", "leaf", null],
      ["2", "MoveTo", "leaf", null],
    ],
  );
  assert.deepEqual(tree.nodes[0]!.children, ["0", "1", "2"]);
  const checked = info([
    ["Sequence", "main"],
    ["AlwaysSuccess", "AlwaysSuccess"],
    ["Inverter", "Inverter"],
    ["AlwaysFailure", "AlwaysFailure"],
    ["MoveTo", "MoveTo"],
  ]);
  const named = parseTree(BLOCK, checked, [], MANIFEST).tree!;
  assert.deepEqual(
    named.nodes.map((n) => n.name),
    ["main", "AlwaysSuccess", "Inverter", "AlwaysFailure", "MoveTo"],
  );
  assert.deepEqual([...takenNames(named)].sort(), ["AlwaysFailure", "AlwaysSuccess", "Inverter", "MoveTo", "main"]);
  const stale = parseTree(BLOCK.replace("      - AlwaysSuccess: {}\n", ""), checked, [], MANIFEST).tree!;
  assert.equal(stale.nodes[1]!.name, null, "a structure fw check has not seen yet has no names but the written ones");
  // A leaf's ports from the manifest, with what is written for them; an InOut port once
  assert.deepEqual(named.nodes[4]!.ports, [
    { name: "goal", dir: "in", type: "fw/bool", value: '"{goal}"' },
    { name: "n", dir: "inout", type: "fw/int32", value: null },
    { name: "cmd", dir: "out", type: "fw/int32", value: null },
  ]);
  assert.ok(named.nodes[4]!.source);
});

test("the palette has the built-in nodes and the BT algorithms", () => {
  const items = treePalette({ ...MANIFEST, btBlocks: [{ ...MANIFEST.blocks.get("MoveTo")!, package: "nav" }] });
  assert.deepEqual(
    items.find((i) => i.kind === "MoveTo"),
    { group: "nav", section: "stateful", kind: "MoveTo" },
  );
  assert.deepEqual(
    items.find((i) => i.kind === "Inverter"),
    { group: "built-in", section: "decorator", kind: "Inverter" },
  );
});

test("the layout goes top to bottom in file order, with drop places around children", () => {
  const tree = parseTree(BLOCK, null, [], MANIFEST).tree!;
  const layout = layoutTree(tree);
  const box = (id: string) => layout.boxes.get(id)!;
  assert.ok(box("0").x < box("1").x && box("1").x < box("2").x, "children left to right in file order");
  assert.ok(box("").y < box("0").y && box("1").y < box("1.0").y, "children under their parent");
  assert.equal(box("2").height, cardHeight(tree.nodes[4]!));
  const around = layout.slots.filter((s) => s.parent?.length === 0);
  assert.deepEqual(
    around.map((s) => s.index),
    [0, 1, 2, 3],
  );
  // The Inverter has its child: no place under it
  assert.equal(layout.slots.filter((s) => s.parent?.join(".") === "1").length, 0);
  const mid = around[2];
  assert.equal(nearestSlot(layout, { x: mid!.x, y: mid!.y + 5 }, null), mid);
  assert.equal(nearestSlot(layout, { x: mid!.x, y: mid!.y + 5 }, [1]), null, "not where it already is");
  assert.equal(nearestSlot(layout, { x: mid!.x, y: mid!.y + 5 }, [2]), null, "nor right next to itself");
  assert.equal(nearestSlot(layout, { x: mid!.x + 2000, y: mid!.y }, null), null, "out of reach");
  const empty = layoutTree(parseTree("version: 1\n", null, [], MANIFEST).tree!);
  assert.deepEqual(
    empty.slots.map((s) => s.parent),
    [null],
  );
  assert.equal(
    nearestSlot(empty, { x: 5000, y: 3000 }, null),
    empty.slots[0],
    "an empty tree takes its root wherever it is dropped",
  );
});

// ---- The data view ----

const DATA_MANIFEST: Manifest = {
  ...MANIFEST,
  blocks: new Map([
    ...MANIFEST.blocks,
    [
      "Plan",
      {
        name: "Plan",
        kind: "algorithm",
        bt_kind: "action",
        package: "nav",
        inputs: [{ name: "goal", type: "fw/bool" }],
        outputs: [{ name: "path", type: "fw/int32" }],
        calls: [],
        serves: [],
        resources: [{ name: "map", type: "nav/Map" }],
      },
    ],
  ]),
  btBuiltins: [
    ...MANIFEST.btBuiltins,
    {
      kind: "SkipUnlessUpdated",
      class: "decorator",
      children: { min: 1, max: 1 },
      params: [{ name: "entry", form: "key", required: true, default: "" }],
    },
    {
      kind: "SetBlackboard",
      class: "leaf",
      children: { min: 0, max: 0 },
      params: [
        { name: "output_key", form: "key", required: true, default: "" },
        { name: "value", form: "value", required: true, default: "" },
      ],
    },
  ],
};
const PARAMS: KeyParams = new Map([
  ["SkipUnlessUpdated", new Map([["entry", { form: "key", required: true }]])],
  [
    "SetBlackboard",
    new Map([
      ["output_key", { form: "key", required: true }],
      ["value", { form: "value", required: true }],
    ]),
  ],
]);

const DATA = `version: 1
inputs:
  goal: { type: fw/bool, mode: trigger, queue: { depth: 1 } }
blackboard:
  count: { type: fw/int32, init: 0 }
resources:
  map: { type: nav/Map }
root:
  Sequence:
    children:
      - SkipUnlessUpdated:
          entry: goal
          child:
            Plan: { goal: "{goal}", path: "{route}" }
      - SetBlackboard: { output_key: count, value: "{route}" }
      - MoveTo: { goal: true, n: "{count}" }
`;

test("the data view: leaves and the built-in nodes that name keys, the keys as declared and then as connected", () => {
  const checked: TreeInfo = { ...info([]), keys: { goal: "fw/bool", count: "fw/int32", route: "fw/int32" }, nodes: [] };
  const tree = parseTree(DATA, checked, [], DATA_MANIFEST).tree!;
  const d = tree.data;
  assert.deepEqual(
    d.cards.map((c) => [c.id, c.kind]),
    [
      ["0", "SkipUnlessUpdated"],
      ["0.0", "Plan"],
      ["1", "SetBlackboard"],
      ["2", "MoveTo"],
    ],
  );
  assert.deepEqual(
    d.keys.map((k) => [k.name, k.origin, k.type, k.inferred]),
    [
      ["goal", "inputs", "fw/bool", false],
      ["count", "blackboard", "fw/int32", false],
      ["route", "implicit", "fw/int32", true],
    ],
  );
  assert.deepEqual(
    d.resources.map((r) => [r.name, r.type]),
    [["map", "nav/Map"]],
  );
  const plan = d.cards[1]!.ports;
  assert.deepEqual(
    plan.map((p) => [p.name, p.dir, p.key, p.literal]),
    [
      ["goal", "in", "goal", null],
      ["path", "out", "route", null],
      ["map", "resource", null, null],
    ],
  );
  assert.deepEqual(
    d.cards[2]!.ports.map((p) => [p.name, p.dir, p.key, p.form]),
    [
      ["output_key", "out", "count", "key"],
      ["value", "in", "route", "value"],
    ],
  );
  // A literal is no wire; an inout port reads and writes its key
  assert.deepEqual(
    d.cards[3]!.ports.map((p) => [p.name, p.key, p.literal]),
    [
      ["goal", null, "true"],
      ["n", "count", null],
      ["cmd", null, null],
    ],
  );
  const wires = d.edges.map(
    (e) => `${e.source}.${e.sourceHandle}>${e.target}.${e.targetHandle}${e.implied ? " (implied)" : ""}`,
  );
  assert.deepEqual(wires, [
    "key:goal.r>0.in:entry",
    "key:goal.r>0.0.in:goal",
    "0.0.out:path>key:route.w",
    "0.0.res:map>resource:map.u (implied)",
    "1.out:output_key>key:count.w",
    "key:route.r>1.in:value",
    "key:count.r>2.in:n",
    "2.out:n>key:count.w",
  ]);
});

test("the data view's layout: by what writes what, file order in a column; the layout file wins", () => {
  const tree = parseTree(DATA, null, [], DATA_MANIFEST).tree!;
  const x = (id: string) => [...tree.data.cards, ...tree.data.keys, ...tree.data.resources].find((n) => n.id === id)!.x;
  assert.ok(
    x("key:goal") < x("0.0") && x("0.0") < x("key:route") && x("key:route") < x("1"),
    "left to right along the data",
  );
  const y = (id: string) => [...tree.data.cards, ...tree.data.keys].find((n) => n.id === id)!.y;
  assert.ok(y("0") < y("0.0"), "file order in one column");
  // fw check names the nodes; until then a card has no place in the file
  const nameOf = (id: string) => (id === "0.0" ? "Plan" : null);
  const placed = layoutData(tree.data, { "key:goal": { x: 900, y: 40 }, Plan: { x: 5, y: 6 } }, nameOf);
  assert.deepEqual([placed.keys[0]!.x, placed.keys[0]!.y], [900, 40]);
  assert.deepEqual([placed.cards[1]!.x, placed.cards[1]!.y], [5, 6], "a card by its instance name");
});

test("the data view's auto layout: ELK places every card, key and resource, the lines in right angles", async () => {
  const d = parseTree(DATA, null, [], DATA_MANIFEST).tree!.data;
  // Each handle of an edge where the canvas would have it: a card's ports down its sides, a key's two at the middle
  const handles = new Map<string, { source: Set<string>; target: Set<string> }>();
  const of = (id: string) => handles.get(id) ?? handles.set(id, { source: new Set(), target: new Set() }).get(id)!;
  for (const e of d.edges) {
    of(e.source).source.add(e.sourceHandle);
    of(e.target).target.add(e.targetHandle);
  }
  const internal = (id: string) => {
    const h = of(id);
    const bounds = (type: "source" | "target") =>
      [...h[type]].map((hid, i) => ({
        id: hid,
        x: type === "source" ? 156 : -4,
        y: 30 + 20 * i,
        width: 8,
        height: 8,
        position: type === "source" ? "right" : "left",
        type,
        nodeId: id,
      }));
    return {
      measured: { width: 160, height: 40 + 20 * Math.max(h.source.size, h.target.size) },
      internals: {
        positionAbsolute: { x: 0, y: 0 },
        handleBounds: { source: bounds("source"), target: bounds("target") },
      },
    } as unknown as InternalNode;
  };
  const items = [...d.cards.map((c) => c.id), ...d.keys.map((k) => k.id), ...d.resources.map((r) => r.id)];
  const laid = await elkLayout(items, d.edges, internal);
  assert.deepEqual(laid.nodes.map((n) => n.id).sort(), [...items].sort());
  const at = new Map(laid.nodes.map((n) => [n.id, n]));
  assert.ok(
    at.get("key:goal")!.x < at.get("0.0")!.x && at.get("0.0")!.x < at.get("key:route")!.x,
    "left to right along the data",
  );
  assert.equal(Object.keys(laid.routes).length, d.edges.length);
  for (const line of Object.values(laid.routes))
    for (let i = 1; i < line.length; i++)
      assert.ok(line[i]![0] === line[i - 1]![0] || line[i]![1] === line[i - 1]![1], "right angles");
});

test("connecting writes the key as the port takes it; types are checked when both are known", () => {
  assert.equal(
    ok(connectPort(DATA, [2], "cmd", "out", null)),
    DATA.replace('n: "{count}" }', 'n: "{count}", cmd: "{out}" }'),
  );
  assert.equal(
    ok(connectPort(DATA, [2], "goal", "goal", null)),
    DATA.replace("goal: true,", 'goal: "{goal}",'),
    "a literal is replaced",
  );
  assert.equal(
    ok(connectPort(DATA, [0], "entry", "count", "key")),
    DATA.replace("entry: goal", "entry: count"),
    "entry takes the bare name",
  );
  assert.match(err(connectPort(DATA, [2], "cmd", "a-b", null)), /not a key name/);
  const checked: TreeInfo = { ...info([]), keys: { route: "fw/int32" }, nodes: [] };
  const d = parseTree(DATA, checked, [], DATA_MANIFEST).tree!.data;
  assert.match(connectProblem(d, "0.0", "goal", "count")!, /goal is fw\/bool, key 'count' is fw\/int32/);
  assert.equal(connectProblem(d, "0.0", "path", "count"), null);
  assert.match(connectProblem(d, "1", "value", "goal")!, /SetBlackboard copies value into output_key/);
  assert.equal(connectProblem(d, "0.0", "map", "map"), null);
  const other = parseTree(
    DATA.replace("map: { type: nav/Map }", "map: { type: nav/Grid }"),
    checked,
    [],
    DATA_MANIFEST,
  );
  assert.match(
    connectProblem(other.tree!.data, "0.0", "map", "map")!,
    /map is nav\/Map, resource 'map' is nav\/Grid/,
    "a resource port's resource",
  );
});

test("a key that nothing declares has the type of what writes it, else of what reads it, as fw finds it", () => {
  const types = (text: string, checked: TreeInfo | null = null) =>
    Object.fromEntries(
      parseTree(text, checked, [], DATA_MANIFEST).tree!.data.keys.map((k) => [k.name, [k.type, k.inferred]]),
    );
  // route is written by Plan's path, and SetBlackboard's value says nothing of its type
  assert.deepEqual(types(DATA), { goal: ["fw/bool", false], count: ["fw/int32", false], route: ["fw/int32", true] });
  // Read only: of the port that reads it
  const read = DATA.replace('goal: "{goal}", path: "{route}"', 'goal: "{start}"');
  assert.deepEqual(types(read)["start"], ["fw/bool", true]);
  assert.deepEqual(types(read)["route"], [null, false], "named by SetBlackboard only");
  // Read as one type before MoveTo's n reads and writes it as another
  const both = DATA.replace('goal: "{goal}"', 'goal: "{n}"').replace('n: "{count}"', 'n: "{n}"');
  assert.deepEqual(types(both)["n"], ["fw/int32", true]);
  const checked: TreeInfo = { ...info([]), keys: { route: "fw/float64" }, nodes: [] };
  assert.deepEqual(types(DATA, checked)["route"], ["fw/float64", true], "what fw check found wins");
});

test("a new input, output or blackboard key can be one that the nodes name and nothing declares", () => {
  const text = DATA.replace('goal: "{goal}"', 'goal: "{start}"');
  const { data } = parseTree(text, null, [], DATA_MANIFEST).tree!;
  const names = (section: "inputs" | "outputs" | "blackboard") => declarable(data, section).map((k) => k.name);
  assert.deepEqual(names("inputs"), ["start"], "nothing writes it");
  assert.deepEqual(names("outputs"), ["route"], "Plan writes it");
  assert.deepEqual(names("blackboard"), ["start", "route"]);
  assert.equal(declaredNameProblem("start", data.keys), null);
  assert.equal(declaredNameProblem("brand_new", data.keys), null);
  assert.match(declaredNameProblem("goal", data.keys)!, /a key 'goal' already \(tree input\): its Details.*its role/);
  assert.match(declaredNameProblem("count", data.keys)!, /\(blackboard\)/);
  assert.match(declaredNameProblem("status", data.keys)!, /built-in output/);
});

test("a new key is named after its port, or is the key of that name when the type fits", () => {
  const keys = [
    { id: "key:goal", name: "goal", origin: "inputs" as const, type: "fw/bool", inferred: false, init: null, line: 3 },
  ];
  assert.deepEqual(newKeyFor({ name: "goal", type: "fw/bool" }, keys), { name: "goal", exists: true });
  assert.deepEqual(newKeyFor({ name: "goal", type: null }, keys), { name: "goal", exists: true });
  assert.deepEqual(newKeyFor({ name: "goal", type: "fw/int32" }, keys), { name: "goal_2", exists: false });
  assert.deepEqual(newKeyFor({ name: "status", type: null }, keys), { name: "status_2", exists: false });
  assert.deepEqual(newKeyFor({ name: "cmd", type: "fw/int32" }, keys), { name: "cmd", exists: false });
  assert.equal(freeKeyName("goal", keys), "goal_2");
  assert.equal(freeKeyName("goal", [...keys, { name: "goal_2" }]), "goal_3");
  assert.match(newNameProblem("status", keys)!, /built-in output/);
  assert.match(newNameProblem("2x", keys)!, /not a key name/);
  assert.match(newNameProblem("goal", keys)!, /a 'goal' already: the port's menu has it/);
  assert.equal(newNameProblem("cmd", keys), null);
  assert.match(renameProblem("goal", keys, "other")!, /make the two one/);
  assert.match(renameProblem("status", keys, "goal")!, /built-in output/);
  assert.equal(renameProblem("goal", keys, "goal"), null);
});

test("renaming a key changes its declaration and every place that names it, and nothing else", () => {
  const t = ok(renameKey(DATA, "goal", "target", PARAMS));
  assert.equal(
    t,
    DATA.replace("  goal: { type", "  target: { type")
      .replace("entry: goal", "entry: target")
      .replace('Plan: { goal: "{goal}"', 'Plan: { goal: "{target}"'),
  );
  const c = ok(renameKey(DATA, "count", "total", PARAMS));
  assert.equal(
    c,
    DATA.replace("  count: {", "  total: {")
      .replace("output_key: count", "output_key: total")
      .replace('"{count}"', '"{total}"'),
  );
  // A resource port written "{map}" names the resource, not a key of that name
  const withMap = DATA.replace('path: "{route}" }', 'path: "{route}", map: "{map}" }');
  assert.equal(ok(renameKey(withMap, "map", "m", PARAMS, [{ path: [0, 0], port: "map" }])), withMap);
  assert.match(err(renameKey(DATA, "goal", "status", PARAMS)), /built-in output/);
});

test("removing a key takes its declaration and connections; not while a built-in node needs it", () => {
  assert.match(err(removeKey(DATA, "goal", PARAMS)), /SkipUnlessUpdated\.entry \(line 12\)/);
  // value is not required here, so its wire goes with the key
  const loose: KeyParams = new Map([
    ...PARAMS,
    [
      "SetBlackboard",
      new Map([
        ["output_key", { form: "key", required: true }],
        ["value", { form: "value", required: false }],
      ]),
    ],
  ]);
  assert.match(err(removeKey(DATA, "route", PARAMS)), /SetBlackboard\.value/);
  const t = ok(removeKey(DATA, "route", loose));
  assert.equal(t, DATA.replace(', path: "{route}"', "").replace(', value: "{route}"', ""));
  const last = ok(
    removeKey(DATA.replace("SetBlackboard: { output_key: count, ", "SetBlackboard: { "), "count", PARAMS),
  );
  assert.match(last, /^blackboard: \{\}$/m, "the last key leaves an empty map, which fw check reads");
  assert.ok(!last.includes("{count}"));
  const noMap = ok(removeResource(DATA, "map", []));
  assert.match(noMap, /^resources: \{\}$/m);
});

test("header entries: added under what is there or in a new section, fields set", () => {
  assert.equal(
    ok(addEntry(DATA, "blackboard", "route", "{ type: fw/int32 }")),
    DATA.replace(
      "  count: { type: fw/int32, init: 0 }\n",
      "  count: { type: fw/int32, init: 0 }\n  route: { type: fw/int32 }\n",
    ),
  );
  const fresh = "version: 1\nroot:\n  AlwaysSuccess: {}\n";
  assert.equal(
    ok(addEntry(fresh, "resources", "map", "{ type: nav/Map }")),
    "version: 1\nresources:\n  map: { type: nav/Map }\nroot:\n  AlwaysSuccess: {}\n",
  );
  assert.equal(
    ok(addEntry("version: 1\nblackboard: {}\nroot:\n  AlwaysSuccess: {}\n", "blackboard", "k", "{ type: fw/bool }")),
    "version: 1\nblackboard:\n  k: { type: fw/bool }\nroot:\n  AlwaysSuccess: {}\n",
  );
  assert.match(err(addEntry(DATA, "blackboard", "count", "{ type: fw/int32 }")), /already/);
  assert.equal(ok(setEntryField(DATA, "blackboard", "count", "init", "5")), DATA.replace("init: 0", "init: 5"));
  assert.equal(ok(setEntryField(DATA, "blackboard", "count", "init", null)), DATA.replace(", init: 0", ""));
});

// ---- What runs ----

const runInfo = (path: string, subtrees: [string, string][]): TreeInfo => ({
  path,
  sha256: "",
  inputs: [],
  outputs: [],
  resources: [],
  blackboard: [],
  keys: null,
  nodes: [
    { name: "main", kind: "Sequence", class: "control", builtin: true, parent: -1, line: 1, column: 1, tree: "" },
    ...subtrees.map(([name, tree]) => ({
      name,
      kind: "SubTree",
      class: "subtree" as const,
      builtin: true,
      parent: 0,
      line: 2,
      column: 3,
      tree,
    })),
  ],
});

test("instances: each behavior block, then its SubTrees in preorder; a loop is not followed again", () => {
  const graph =
    "version: 1\nboxes:\n  b:\n    blocks:\n      nav: { tree: trees/nav.tree.yaml }\n      k: { algorithm: ksink }\n  c:\n    blocks:\n      arm: { tree: trees/arm.tree.yaml }\n";
  const blocks = blockTrees(graph);
  assert.deepEqual(blocks, [
    { block: "nav", tree: "trees/nav.tree.yaml" },
    { block: "arm", tree: "trees/arm.tree.yaml" },
  ]);
  assert.deepEqual(blockTrees("boxes: [oops"), []);
  const infos = [
    runInfo("trees/nav.tree.yaml", [
      ["approach", "trees/go.tree.yaml"],
      ["back", "trees/go.tree.yaml"],
    ]),
    runInfo("trees/go.tree.yaml", [["deep", "trees/nav.tree.yaml"]]),
  ];
  assert.deepEqual(treeInstances(blocks, infos), [
    { instance: "nav", tree: "trees/nav.tree.yaml" },
    { instance: "nav/approach", tree: "trees/go.tree.yaml" },
    { instance: "nav/approach/deep", tree: "trees/nav.tree.yaml" },
    { instance: "nav/back", tree: "trees/go.tree.yaml" },
    { instance: "nav/back/deep", tree: "trees/nav.tree.yaml" },
    { instance: "arm", tree: "trees/arm.tree.yaml" },
  ]);
});

test("an installed package's tree is named pkg://<pkg>/<rel>, as fw names it; its SubTrees run under the instance's block", () => {
  assert.equal(
    installedTree("/ws/install/orb_slam3_fw/share/orb_slam3_fw/trees/tracking/track_frame.tree.yaml"),
    "pkg://orb_slam3_fw/tracking/track_frame.tree.yaml",
  );
  assert.equal(installedTree("C:\\ws\\install\\share\\p\\trees\\a.tree.yaml"), "pkg://p/a.tree.yaml");
  assert.equal(installedTree("/ws/install/share/p/graphs/a.tree.yaml"), null);
  assert.equal(installedTree("/ws/install/share/p/trees/a.graph.yaml"), null);
  assert.equal(installedTree("/ws/src/p/graphs/trees/a.tree.yaml"), null);
  assert.ok(isInstalledTree("pkg://p/a.tree.yaml") && !isInstalledTree("trees/a.tree.yaml") && !isInstalledTree(null));
  // A block inside a sub-graph instance, as fw check lists it: its name is the one that runs
  const infos = [
    runInfo("pkg://orb/tracking/track.tree.yaml", [["initialize", "pkg://orb/tracking/init.tree.yaml"]]),
    runInfo("pkg://orb/tracking/init.tree.yaml", []),
  ];
  assert.deepEqual(treeInstances([{ block: "slam__tracking", tree: "pkg://orb/tracking/track.tree.yaml" }], infos), [
    { instance: "slam__tracking", tree: "pkg://orb/tracking/track.tree.yaml" },
    { instance: "slam__tracking/initialize", tree: "pkg://orb/tracking/init.tree.yaml" },
  ]);
});

const statsNode = (path: string, status: number, last: number, lastTick: number, ticks: number) => ({
  path,
  kind: "X",
  status,
  last_result: last,
  last_tick: lastTick,
  ticks,
  success: 1,
  failure: 0,
  running: 0,
  skipped: 0,
  missing_input: 0,
  bad_status: 0,
  exceptions: 0,
  exec_total_ns: ticks * 1000,
  exec_max_ns: 5000,
});

function sample(at: number, ticks: number, files: TreeStatsJson["files"]): LiveSample {
  const tree: TreeStatsJson = {
    block: "nav",
    tree: "trees/nav.tree.yaml",
    sha256: "aaa",
    files,
    tick_seq: 9,
    root: 1,
    root_running_ns: 0,
    snapshot_tick: 9,
    nodes: [
      statsNode("main", 1, 2, 9, ticks),
      statsNode("approach", 1, 0, 9, ticks),
      statsNode("approach/MoveTo", 2, 2, 8, ticks),
      statsNode("approach/deep", 3, 3, 9, ticks),
      statsNode("approach/deep/X", 3, 3, 9, ticks),
      statsNode("never", 0, 0, 0, 0),
    ],
    keys: [
      {
        name: "goal",
        aliases: ["approach/target"],
        type: "fw/int32",
        writes: 3,
        has_value: true,
        stamp: 2_500_000_000,
        value: "7",
      },
      { name: "approach/own", aliases: [], type: "fw/bool", writes: 1, has_value: false, stamp: 0, value: "" },
    ],
  };
  return {
    box: "b",
    pid: 42,
    state: "active",
    at,
    stats: boxStats({ taps: [{ block: "nav", port: "_key/goal", record: false, publish: true }], trees: [tree] }),
  };
}

test("an instance's numbers: its own nodes and keys by their names in its file, aliases included", () => {
  const files = [
    { path: "trees/nav.tree.yaml", sha256: "aaa" },
    { path: "trees/go.tree.yaml", sha256: "bbb" },
  ];
  const root = treeLive(sample(2000, 20, files), sample(1000, 10, files), "nav", "trees/nav.tree.yaml", "aaa", [])!;
  assert.deepEqual(Object.keys(root.nodes), ["main", "approach", "never"]);
  assert.equal(root.nodes.main!.status, "running");
  assert.equal(root.nodes.main!.rate, 10);
  assert.equal(root.nodes.never!.last, null, "never ticked: no dot");
  assert.equal(root.nodes.never!.current, false);
  assert.deepEqual(Object.keys(root.keys), ["goal"]);
  assert.equal(root.stale, false);
  const sub = treeLive(sample(2000, 20, files), null, "nav/approach", "trees/go.tree.yaml", "bbb", [
    { target: "nav._key/goal", which: "record", why: "no tap_record" },
    { target: "nav.y", which: "record", why: "x" },
  ])!;
  assert.deepEqual(Object.keys(sub.nodes), ["MoveTo", "deep"]);
  assert.equal(sub.nodes.MoveTo!.current, false, "ticked by tick 8, the snapshot is of 9: faded");
  assert.equal(sub.nodes.MoveTo!.last, "success");
  assert.equal(sub.nodes.MoveTo!.rate, null, "one sample: no rate");
  assert.equal(sub.keys.target!.slot, "goal", "the parent's key it is remapped to");
  assert.deepEqual(sub.keys.target!.tap, { record: false, publish: true });
  assert.equal(sub.keys.own!.hasValue, false);
  assert.deepEqual(sub.refused, [{ slot: "goal", which: "record", why: "no tap_record" }]);
  assert.equal(
    treeLive(sample(2000, 20, files), null, "nav/approach", "trees/go.tree.yaml", "changed", [])!.stale,
    true,
  );
  assert.equal(
    treeLive(sample(2000, 20, files), null, "arm", "trees/nav.tree.yaml", "aaa", []),
    null,
    "no box runs it",
  );
});

test("tap requests: what the agent is asked, from the statistics' names", () => {
  assert.deepEqual(tapRequest("trace", "nav._trace"), { trace: "nav" });
  assert.deepEqual(tapRequest("key", "nav._key/approach/own"), { key: "nav/approach/own" });
  assert.deepEqual(tapRequest("output", "k.y"), { output: "k.y" });
  assert.deepEqual(tapRequest("resource", "map"), { resource: "map" });
});

test("a card lists its ports as written: a key read or written, a value; not what is not written", () => {
  const n = {
    ports: [
      { name: "goal", dir: "in", type: "fw/int32", value: '"{goal}"' },
      { name: "speed", dir: "in", type: "fw/float64", value: "0.5" },
      { name: "cmd", dir: "out", type: "fw/int32", value: '"{cmd}"' },
      { name: "loose", dir: "in", type: "fw/int32", value: null },
    ],
    settings: [],
  } as unknown as TreeNodeView;
  assert.deepEqual(cardLines(n), ['goal ← "{goal}"', "speed = 0.5", 'cmd → "{cmd}"']);
});

// ---- A replay in a tree tab: the viewer's state as the tab shows it ----

const STATE: ReplayTreeState = {
  box: "main",
  block: "nav",
  path: ["main", "ok", "s", "s/inner", "s/no"],
  tick_seq: 2n,
  stamp: 200n,
  segment: 1,
  segments: 1,
  known: true,
  gap_after: 0n,
  status: [1, 2, 1, 1, 1],
  result: [1, 2, 1, 1, 1],
  last_tick: [2n, 1n, 2n, 2n, 0n],
  ticked: [true, false, true, true, false],
  root_since: 1n,
};

test("a replay's state: the root file's nodes by name, the SubTree's under its instance", () => {
  const root = replayLive(STATE, "nav", {});
  assert.deepEqual(Object.keys(root.nodes), ["main", "ok", "s"]);
  assert.equal(root.nodes.main!.status, "running");
  assert.equal(root.nodes.ok!.current, false, "not ticked by this tick: faded");
  assert.equal(root.nodes.ok!.last, "success");
  assert.equal(root.nodes.ok!.lastTick, 1);
  assert.deepEqual(root.replay, { known: true, gapAfter: 0, tick: 2, segment: 1, segments: 1, rootSince: 1 });
  const sub = replayLive(STATE, "nav/s", {});
  assert.deepEqual(Object.keys(sub.nodes), ["inner", "no"]);
  assert.equal(sub.nodes.no!.last, null, "never ticked");
  assert.equal(nodeIndex(STATE, "nav/s", "no"), 4);
  assert.equal(nodeIndex(STATE, "nav", "no"), -1);
});

test("a replay whose state is unknown shows no node", () => {
  const gap = replayLive({ ...STATE, known: false, gap_after: 3n }, "nav", {});
  assert.deepEqual(gap.nodes, {});
  assert.equal(gap.replay?.gapAfter, 3);
});

test("a replay's keys: the tap's topic, a SubTree's interface key as the parent's, the value's text", () => {
  assert.equal(keyTopic("main", "nav", keySlot("nav", "goal", {})), "/fw/tap/main/nav/_key/goal");
  assert.equal(keySlot("nav/s", "own", {}), "s/own");
  assert.equal(keySlot("nav/s", "x", { x: "goal" }), "goal");
  assert.equal(messageText({ data: 7 }), "7");
  assert.equal(messageText({ a: 1n, b: "x" }), '{"a":"1","b":"x"}');
  const live = replayLive(STATE, "nav", {
    goal: { recorded: true, stamp: 250n, value: { data: 7 }, slot: "goal", type: "fw/int32" },
    other: { recorded: false, slot: "other", type: "fw/bool" },
    early: { recorded: true, slot: "early", type: "fw/bool" }, // tapped, nothing yet at the cursor
  });
  assert.equal(live.keys.goal!.value, "7");
  assert.equal(live.keys.goal!.hasValue, true);
  assert.equal(live.keys.other!.recorded, false);
  assert.equal(live.keys.early!.hasValue, false);
});

// ---- The tree's interface ----

const HEADER = `version: 1
inputs:
  goal: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  a: { type: fw/float64, mode: sync }
  b: { type: fw/float64, mode: sync }
blackboard:
  n: { type: fw/int32, init: 0 }
sync: { slop: 10ms }
root:
  AlwaysSuccess: {}
`;

test("the header as written: an input's mode and queue, the tree's tick and sync", () => {
  const h = readHeader(parseDocument(HEADER).contents as YAMLMap, HEADER);
  assert.deepEqual(
    h.inputs.map((e) => [e.name, e.mode, e.queue]),
    [
      ["goal", "trigger", { depth: "4", policy: "drop_oldest" }],
      ["a", "sync", null],
      ["b", "sync", null],
    ],
  );
  assert.deepEqual(h.settings, { tickPeriod: null, tickLine: 0, syncSlop: "10ms", syncExact: null, syncLine: 8 });
  const q =
    "version: 1\ninputs:\n  x: { type: fw/int32, mode: wake, queue: 2 }\ntick:\n  period: 1s\nroot:\n  AlwaysSuccess: {}\n";
  const h2 = readHeader(parseDocument(q).contents as YAMLMap, q);
  assert.deepEqual(h2.inputs[0]!.queue, { depth: "2", policy: null }, "queue: 2 is a depth");
  assert.equal(h2.settings.tickPeriod, "1s");
  assert.equal(h2.settings.tickLine, 4);
});

test("the tree's settings: added before root, changed in place, a field and then the setting removed", () => {
  const plain = "version: 1\nroot:\n  AlwaysSuccess: {}\n";
  const ticked = ok(setTreeSetting(plain, "tick", "period", "100ms"));
  assert.equal(ticked, "version: 1\ntick: { period: 100ms }\nroot:\n  AlwaysSuccess: {}\n");
  assert.equal(ok(setTreeSetting(ticked, "tick", "period", "1s")), ticked.replace("100ms", "1s"));
  assert.equal(ok(setTreeSetting(ticked, "tick", "period", null)), plain);
  assert.equal(ok(setTreeSetting(plain, "tick", "period", null)), plain, "nothing to remove");
  // slop and exact: one or the other
  const exact = ok(
    chain(HEADER, [(t) => setTreeSetting(t, "sync", "exact", "true"), (t) => setTreeSetting(t, "sync", "slop", null)]),
  );
  assert.ok(exact.includes("sync: { exact: true }\n"), exact);
  // Written over lines: a field set in place
  const block = HEADER.replace("sync: { slop: 10ms }\n", "sync:\n  slop: 10ms  # how close\n");
  assert.equal(ok(setTreeSetting(block, "sync", "slop", "5ms")), block.replace("10ms", "5ms"), "the comment stays");
  assert.equal(ok(setTreeSetting(block, "sync", null, null)), block.replace("sync:\n  slop: 10ms  # how close\n", ""));
});

test("an input's fields written as they are; a key moved between sections; sync goes with the last sync input", () => {
  assert.equal(
    ok(setEntryText(HEADER, "inputs", "goal", "queue", "{ depth: 8 }")),
    HEADER.replace("{ depth: 4, policy: drop_oldest }", "{ depth: 8 }"),
  );
  assert.equal(
    ok(setEntryText(HEADER, "inputs", "goal", "mode", "latest")),
    HEADER.replace("mode: trigger", "mode: latest"),
  );
  assert.match(err(setEntryText(HEADER, "inputs", "nope", "mode", "latest")), /no 'nope'/);
  // blackboard -> inputs, its fields anew
  const moved = ok(moveEntry(HEADER, "n", "blackboard", "inputs", "{ type: fw/int32, mode: latest, init: 0 }"));
  assert.ok(
    moved.includes("  b: { type: fw/float64, mode: sync }\n  n: { type: fw/int32, mode: latest, init: 0 }\n"),
    moved,
  );
  assert.ok(moved.includes("blackboard: {}"), "the last key leaves an empty map");
  // To an implicit key: the declaration goes, nothing else
  assert.equal(
    ok(moveEntry(HEADER, "n", "blackboard", null, "")),
    HEADER.replace("  n: { type: fw/int32, init: 0 }\n", "").replace("blackboard:\n", "blackboard: {}\n"),
  );
  // From an implicit key: declared
  assert.ok(
    ok(moveEntry(HEADER, "k", null, "outputs", "{ type: fw/bool }")).includes(
      "outputs:\n  k: { type: fw/bool }\nroot:",
    ),
  );
  // sync: while an input is sync
  assert.equal(ok(dropStaleSync(HEADER)), HEADER);
  const noSync = ok(
    chain(HEADER, [
      (t) => setEntryText(t, "inputs", "a", "mode", "latest"),
      (t) => setEntryText(t, "inputs", "b", "mode", "trigger"),
      dropStaleSync,
    ]),
  );
  assert.ok(!noSync.includes("sync:"), noSync);
});
