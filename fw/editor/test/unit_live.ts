// The live view: rates, drops and health on the graph, taps, pending changes
import assert from "node:assert/strict";
import * as fs from "node:fs";
import * as path from "node:path";
import test from "node:test";
import { foldGroups } from "../shared/group_view";
import type { BoxStatsJson, Live, LiveSample } from "../shared/live_stats";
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
import type { PendingLine } from "../shared/pending_view";
import { configFilesOf, pendingGroups, unitKey } from "../shared/pending_view";
import type { CrashRecord, GraphView } from "../shared/protocol";
import { treeRootLive } from "../shared/tree_live";
import type { BoxInfo } from "../src/agent_client";
import { readCheckOutput, runningPorts } from "../src/check";
import { boxStats } from "./samples";
import { parse } from "./support";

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
        { topic: "/_fw/one/a/out", received: 4, lost: 5 },
        { topic: "/_fw/one/other/out", received: 4, lost: 100 },
      ],
    }),
  );
  const within = edgeLive(LIVE_GRAPH, liveEdge("a.out", "b.a"), live)!;
  assert.equal(dropsOf(within), 0, "another port's do not count");
  const across = edgeLive(LIVE_GRAPH, liveEdge("a.out", "c.a"), live)!;
  assert.deepEqual([across.dropped, across.lost], [2, 5]);
  assert.equal(edgeText(across), "– /s · dropped 2 (queue full) · lost 5 (between boxes)");
  const older = addSample(
    NO_LIVE,
    sample("two", 2, 1000, {
      ports: [port("c", "a", 4)],
      remote_in: [{ topic: "/fw/one/a/out", received: 4, lost: 3 }],
    }),
  );
  assert.equal(edgeLive(LIVE_GRAPH, liveEdge("a.out", "c.a"), older)!.lost, 3, "the name a box of fw 0.3 has");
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
  assert.equal(d.handlers[0]!.meanNs, 1000);
  assert.equal(blockLive(live, "a", "two"), null);
  const paired = blockLive(
    addSample(NO_LIVE, sample("one", 1, 1000, { ports: [{ ...port("a", "left", 9), sync_unmatched: 4 }] })),
    "a",
    "one",
  )!;
  assert.equal(paired.inputs[0]!.note, "unpaired 4");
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
    sample("two", 2, 0, {
      ports: [port("c", "a", 1)],
      remote_in: [{ topic: "/_fw/one/b__q/y", received: 1, lost: 4 }],
    }),
  );
  assert.equal(edgeLive(across, across.edges.at(-1)!, remote)!.lost, 4);
});

test("in a sub-graph's view, an edge into its output port shows the inner output's rate as it sends", () => {
  const g: GraphView = structuredClone(LIVE_GRAPH);
  g.edges.push({
    ...g.edges[0]!,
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
    ...g.edges[0]!,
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
      remote_in: [{ topic: "/_fw/one/drv/state", received: 100, lost: 4 }],
    }),
  );
  live = addSample(
    live,
    sample("two", 2, 3000, {
      ports: [port("sink", "in", 300)],
      remote_in: [{ topic: "/_fw/one/drv/state", received: 300, lost: 4 }],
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
  assert.equal(sliced.stats.ros_in?.[0]!.block, "drv");
  assert.equal(sliced.stats.ros_out?.[0]!.block, "drv");
  assert.equal(sliced.stats.ros_services?.[0]!.block, "svc");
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
  assert.deepEqual((old as { instancePorts: { trees?: unknown }[] }).instancePorts[0]!.trees, {});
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
  assert.equal(gains!.conflict, true, "one line in conflict: the group is, as it is committed whole");
  assert.deepEqual(
    gains!.lines.map((l) => [l.key, l.now, l.conflict, l.proposal]),
    [
      ["/b", "1", false, false],
      ["/c", null, true, true],
    ],
  );
  assert.equal(groups[1]!.persist, false);
  assert.equal(
    new Set(groups.map(unitKey)).size,
    groups.length,
    "the default group and the file's root are groups of their own",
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
