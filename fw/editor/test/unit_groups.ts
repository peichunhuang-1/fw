// Control-loop groups: their settings, rules and folded nodes
import assert from "node:assert/strict";
import test from "node:test";
import type { InternalNode } from "@xyflow/react";
import { adoptUserNodes } from "@xyflow/system";
import { foldGroups, groupOnly, groupPins, movedAsOne, placePins, unfoldIds, unfoldMoves } from "../shared/group_view";
import type { GraphView } from "../shared/protocol";
import { WORLD_ID } from "../shared/protocol";
import type { EditResult } from "../src/graph_edits";
import { addGroup, groupNames, remove, rename, setGroupBlocks, setGroupKey } from "../src/graph_edits";
import { parseGraph } from "../src/graph_model";
import { groupNameProblem, groupProblem, intProblem, jitterProblem } from "../src/group_check";
import { carriedRoutes } from "../src/layout";
import { readManifest } from "../src/manifest";
import { groupLayout, toFrames, toGroupFrames, toNodes, toPinEdges } from "../webview/graph/layout";
import { HEAD } from "./support";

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
  assert.deepEqual(block("      w: { algorithm: W }\n")!.watchdogs, [{ port: "cmd", time: "200ms" }]);
  assert.ok(block("      w: { algorithm: W }\n")!.actuator);
  const b = block("      w: { algorithm: W, watchdog: { cmd: 0, trim: 50ms } }\n");
  assert.deepEqual(b!.watchdogs, [
    { port: "cmd", time: "0" },
    { port: "trim", time: "50ms" },
  ]);
  const a = block("      a: { algorithm: A }\n");
  assert.ok(!a!.actuator && a!.watchdogs.length === 0, "an algorithm without SAFE_STOP is no actuator");
  assert.equal(block("      d: { device: D }\n")!.actuate, null);
  const d = block("      d: { device: D, actuate: true }\n");
  assert.equal(d!.actuate, true);
  assert.ok(d!.kind === "device" && d!.canRestart);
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
  assert.deepEqual([loop!.x, loop!.y, loop!.box, loop!.kind], [100, 40, "b", "loop"]);
  // a.joint is fed only from inside, e.spare is not chosen: neither is on it; a.stop and e.angle are joined to outside
  assert.deepEqual(
    loop!.inputs.map((p) => p.name),
    ["a.stop"],
  );
  assert.deepEqual(
    loop!.outputs.map((p) => p.name),
    ["e.angle"],
  );
  const chosen = foldGroups(graph, { loop: ["e.spare", "a.joint"] }).blocks[1];
  assert.deepEqual(
    chosen!.inputs.map((p) => p.name),
    ["a.joint", "a.stop"],
  );
  assert.deepEqual(
    chosen!.outputs.map((p) => p.name),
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
      { id: "loop:loop", x: 110, y: 60 }, // its own place too, for the layout file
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
      graph.blocks[2]!,
      k,
    ],
  };
  const moved = foldGroups(hidden).blocks.find((b) => b.id === "loop:loop")!;
  assert.deepEqual([moved.x, moved.y], [400, 40]);
  // Asked for the same place again and again (Auto layout pressed twice), the node and its blocks stay
  let now: GraphView = hidden;
  const places = [1, 2, 3].map(() => {
    const at = new Map(
      unfoldMoves(now, foldGroups(now), [{ id: "loop:loop", x: 700, y: 20 }]).map((m) => [m.id, { x: m.x, y: m.y }]),
    );
    now = {
      ...now,
      blocks: now.blocks.map((b) => ({ ...b, ...at.get(b.id) })),
      groups: now.groups.map((g) => ({ ...g, at: at.get("loop:" + g.id) })),
    };
    const node = foldGroups(now).blocks.find((b) => b.id === "loop:loop")!;
    return [node.x, node.y, ...now.blocks.flatMap((b) => [b.x, b.y])];
  });
  assert.deepEqual(places[0]!.slice(0, 2), [700, 20], "where it was asked to be");
  assert.deepEqual(places[1], places[0]);
  assert.deepEqual(places[2], places[0]);
});

test("a group's node has its ports in the file's order, wherever its blocks are in its tab", () => {
  const full = parseGraph(GROUP_GRAPH + "groups:\n  loop: { period: 2ms, blocks: [e, p] }\n", GROUP_MANIFEST).graph!;
  const exposed = {
    loop: full.blocks.flatMap((b) => [...b.inputs, ...b.outputs].map((p) => `${b.id}.${p.name}`)),
  };
  const ports = (g: GraphView) => {
    const node = foldGroups(g, exposed).blocks.find((b) => b.id === "loop:loop")!;
    return [node.inputs, node.outputs].map((ps) => ps.map((p) => p.name));
  };
  const upsideDown = { ...full, blocks: full.blocks.map((b, i) => ({ ...b, y: -500 * i })) };
  assert.ok(
    new Set(
      ports(full)
        .flat()
        .map((p) => p.split(".")[0]),
    ).size === 2,
    "ports of both blocks",
  );
  assert.deepEqual(ports(upsideDown), ports(full));
});

test("a group moved as one keeps its lines and its view; its blocks moved apart, or a line to outside, do not", () => {
  const edges = [
    { id: "in", source: "a", target: "b" },
    { id: "out", source: "b", target: "x" },
  ];
  const routes: Record<string, [number, number][]> = {
    in: [
      [10, 10],
      [20, 30],
    ],
    out: [
      [30, 30],
      [90, 90],
    ],
  };
  const before = { a: { x: 0, y: 0 }, b: { x: 20, y: 20 }, x: { x: 90, y: 90 } };
  const go = (a: number, b: number) => ({ a: { x: a, y: 5 }, b: { x: 20 + b, y: 25 }, x: { x: 0, y: 0 } });
  const carried = (after: typeof before) => carriedRoutes([["a", "b", "gone"]], edges, routes, before, after);
  assert.deepEqual(carried(go(100, 100)), {
    in: [
      [110, 15],
      [120, 35],
    ],
  });
  assert.deepEqual(carried(go(100, 130)), {});
  const shown = Object.entries(before).map(([id, position]) => ({ id, position }));
  const now = (after: typeof before) => (["a", "b"] as const).map((id) => ({ id, ...after[id] }));
  assert.deepEqual(movedAsOne(shown, now(go(100, 100))), { dx: 100, dy: 5 });
  assert.equal(movedAsOne(shown, now(go(100, 130))), null, "apart");
  assert.equal(movedAsOne(shown, now(before)), null, "not moved");
});

test("Auto layout in a group's tab: the same places each time, its corner where it was", async () => {
  const wheels = ["left", "right", "rear"];
  const text = [
    "boxes:",
    "  b:",
    "    blocks:",
    ...wheels.flatMap((w) => [`      ${w}: {device: x/Wheel}`, `      pid_${w}: {algorithm: x/Pid}`]),
    "      mix: {algorithm: x/Mix}",
    "groups:",
    `  loop: {blocks: [${wheels.flatMap((w) => [w, `pid_${w}`]).join(", ")}, mix], period: 2ms}`,
    "edges:",
    ...wheels.flatMap((w) => [
      `  - ${w}.speed -> pid_${w}.speed`,
      `  - pid_${w}.torque -> ${w}.torque`,
      `  - ${w}.speed -> mix.${w}`,
      `  - mix.${w}_goal -> pid_${w}.goal`,
    ]),
    "",
  ].join("\n");
  const parsed = parseGraph(text);
  assert.ok(parsed.graph, String(parsed.error));
  const names: Record<string, [string[], string[]]> = {
    Wheel: [
      ["torque", "stop"],
      ["speed", "current"],
    ],
    Pid: [
      ["speed", "goal", "limit"],
      ["torque", "error"],
    ],
    Mix: [["cmd", ...wheels], wheels.map((w) => `${w}_goal`)],
  };
  const port = (name: string, role: string) => ({
    name,
    role,
    type: null,
    trigger: null,
    generic: false,
    unknown: false,
  });
  const blocks = parsed.graph.blocks.map((b) => {
    const [inputs, outputs] = names[b.type.slice(b.type.lastIndexOf("/") + 1)]!;
    return { ...b, inputs: inputs.map((p) => port(p, "input")), outputs: outputs.map((p) => port(p, "output")) };
  });
  let now = groupOnly({ ...parsed.graph, blocks } as GraphView, "loop")!;
  // As the canvas measures them: a card 200 wide, a row of 34 for each port
  const internal = (id: string) => {
    const b = now.blocks.find((x) => x.id === id)!;
    const handles = (ps: { name: string }[], type: string, x: number, position: string) =>
      ps.map((p, i) => ({ id: p.name, x, y: 50 + 34 * i, width: 8, height: 8, position, type, nodeId: id }));
    return {
      measured: { width: 200, height: 50 + 34 * Math.max(b.inputs.length, b.outputs.length) },
      internals: {
        positionAbsolute: { x: b.x, y: b.y },
        handleBounds: {
          target: handles(b.inputs, "target", -4, "left"),
          source: handles(b.outputs, "source", 196, "right"),
        },
      },
    } as unknown as InternalNode;
  };
  // Every port that no line inside feeds is shown on the group's node
  const exposed = { loop: blocks.flatMap((b) => [...b.inputs, ...b.outputs].map((p) => `${b.id}.${p.name}`)) };
  const corner = () => [Math.min(...now.blocks.map((b) => b.x)), Math.min(...now.blocks.map((b) => b.y))];
  const was = corner();
  const places = [];
  for (let i = 0; i < 4; i++) {
    const laid = await groupLayout(now, "loop", groupPins(now, "loop", exposed), internal);
    const at = new Map(laid.nodes.map((n) => [n.id, n]));
    now = { ...now, blocks: now.blocks.map((b) => ({ ...b, x: at.get(b.id)!.x, y: at.get(b.id)!.y })) };
    places.push(now.blocks.map((b) => [b.id, Math.round(b.x), Math.round(b.y)].join(" ")));
    assert.deepEqual(corner(), was);
    assert.ok(Object.keys(laid.routes).length === now.edges.length, "a line for each edge, and none for the pins");
  }
  assert.deepEqual(places[1], places[0], "pressed again");
  assert.deepEqual(places[3], places[2]);
  assert.deepEqual(places[2], places[0]);
});

// docs/plans/issues/2026-12-25-pin-lines-gone-after-auto-layout.md: React Flow measures where a node's ends are once,
// and keeps that for a new object of the node only when the object says how large the node is
test("the frames, made again with every change of a node, keep the ends React Flow measured on them", () => {
  const full = parseGraph(GROUP_GRAPH + "groups:\n  loop: { period: 2ms, blocks: [e, p] }\n", GROUP_MANIFEST).graph!;
  const graph = groupOnly(full, "loop")!;
  const pins = groupPins(full, "loop", {});
  assert.ok(pins.inputs.length > 0 && pins.outputs.length > 0);
  // As the canvas gives them to React Flow, a block moved between one time and the next
  const shown = (dx: number) => {
    const nodes = toNodes(graph, "loop").map((n, i) => ({
      ...n,
      position: { x: i * 300 + dx, y: 0 },
      measured: { width: 200, height: 80 },
    }));
    return [
      ...toFrames(graph, nodes, null, null, new Set()),
      ...toGroupFrames(graph, nodes, null, new Set(), pins),
      ...nodes,
    ];
  };
  const lookup = new Map();
  adoptUserNodes(shown(0), lookup, new Map());
  // React Flow has measured them all (updateNodeInternals)
  for (const n of lookup.values()) n.internals.handleBounds = { source: [], target: [] };
  const { nodesInitialized } = adoptUserNodes(shown(20), lookup, new Map());
  const lost = [...lookup.values()].filter((n) => !n.internals.handleBounds).map((n) => n.id);
  assert.deepEqual(lost, [], "a line to a node without its ends is not drawn");
  assert.ok(nodesInitialized, "and the view is not fitted while a node is not measured");
  const joined = toPinEdges("loop", pins).every((e) => lookup.has(e.source) && lookup.has(e.target));
  assert.ok(joined, "the pins' lines run between nodes that are shown");
});

test("a group's pins sit at their ports' heights, in their order, never closer than a step, the unmeasured last", () => {
  assert.deepEqual(placePins([200, 100], 40, 22), [200, 100], "each at its port: the order follows the ports");
  assert.deepEqual(placePins([100, 110, 105], 40, 22), [100, 144, 122], "too close: pushed down in the ports' order");
  assert.deepEqual(placePins([10], 40, 22), [40], "none above the title");
  assert.deepEqual(placePins([null, 100], 40, 22), [122, 100], "not measured yet: after the others");
  assert.deepEqual(placePins([], 40, 22), []);
});
