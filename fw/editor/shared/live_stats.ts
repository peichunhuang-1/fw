// What the canvas shows of a running graph. The agent forwards each box's statistics as they are; the numbers on
// the page come from here, separate from the page so that a test can run it without one.
import type { GraphBlock, GraphEdge, GraphView, Target } from "./protocol";
import type { TreeStatsJson } from "./tree_live";

interface Latency {
  count: number;
  mean_ns: number;
  p95_ns: number;
  max_ns: number;
}

// The fields of src/stats_json.cpp that the page uses
export interface BoxStatsJson {
  ports: {
    block: string;
    port: string;
    received: number;
    dropped: number;
    coalesced: number;
    discarded: number;
    sync_unmatched: number;
  }[];
  remote_in: { topic: string; received: number; lost: number }[];
  remote_out: { block: string; port: string; sent: number; failed: number }[];
  outputs: { block: string; port: string; sent: number; age: Latency }[];
  handlers: {
    block: string;
    handler: string;
    calls: number;
    exceptions: number;
    exec_total_ns: number;
    exec_max_ns: number;
  }[];
  calls: {
    block: string;
    port: string;
    sent: number;
    ok: number;
    failed: number;
    timeouts: number;
    unavailable: number;
  }[];
  health: {
    block: string;
    health: string;
    message: string;
    sources: { source: string; health: string; message: string }[];
    restarts: number;
  }[];
  taps: { block: string; port: string; record: boolean; publish: boolean }[];
  resources: { name: string; reads: number; writes: number; version: number; wait: Latency; hold: Latency }[];
  trees: TreeStatsJson[]; // behavior blocks
  actuators: {
    block: string;
    latched: boolean;
    safe_stops: Record<string, number>;
    latched_commands: number;
    watchdog_trips: number;
  }[]; // safe_stops by StopReason
  devices: {
    block: string;
    drives: boolean;
    writes: number;
    write_errors: number;
    reads: number;
    read_errors: number;
    suppressed: number;
  }[];
  // control-loop groups
  groups: {
    name: string;
    period_ns: number;
    cycles: number;
    late_starts: number;
    overruns: number;
    skipped: number;
    aborted: number;
    start_delay: Latency;
    cycle_time: Latency;
    longest_gap_ns?: number;
  }[];
  // ROS boundary blocks and sim bridges
  ros_in: {
    block: string;
    port: string;
    topic: string;
    received: number;
    zero_stamp: number;
    not_active: number;
    malformed: number;
    qos_incompatible: number;
    dropped: number;
    old_epoch: number;
  }[];
  ros_out: { block: string; port: string; topic: string; sent: number; failed: number; qos_incompatible: number }[];
  ros_services: { block: string; service: string; requests: number; unanswered: number; unavailable: number }[];
}

export interface LiveSample {
  box: string;
  pid: number;
  state: string; // the box's lifecycle state
  at: number; // ms, when the extension host got it: a page behind others would count late
  stats: BoxStatsJson;
}

// The last two samples of each box, by box name; the earlier one only if it is the same process
export type Live = ReadonlyMap<string, { now: LiveSample; before: LiveSample | null }>;

// A box's sample as a sub-graph instance's own view shows it (its file opened from the instance): its blocks,
// resources and groups (<instance>__<name> in what runs) by their names in the sub-graph, in the view's one box.
// What is not the instance's is left out.
export function instanceSample(sample: LiveSample, instance: string, box: string): LiveSample {
  const prefix = `${instance}__`;
  const own = <T extends { block: string }>(xs: T[]) =>
    xs.filter((x) => x.block.startsWith(prefix)).map((x) => ({ ...x, block: x.block.slice(prefix.length) }));
  const ownNamed = <T extends { name: string }>(xs: T[]) =>
    xs.filter((x) => x.name.startsWith(prefix)).map((x) => ({ ...x, name: x.name.slice(prefix.length) }));
  const st = sample.stats;
  return {
    ...sample,
    box,
    stats: {
      ...st,
      ports: own(st.ports),
      remote_out: own(st.remote_out),
      outputs: own(st.outputs),
      handlers: own(st.handlers),
      calls: own(st.calls),
      health: own(st.health),
      taps: own(st.taps),
      resources: ownNamed(st.resources),
      trees: own(st.trees),
      actuators: own(st.actuators),
      devices: own(st.devices),
      groups: ownNamed(st.groups),
      ros_in: own(st.ros_in),
      ros_out: own(st.ros_out),
      ros_services: own(st.ros_services),
    },
  };
}
export const NO_LIVE: Live = new Map();

export function addSample(live: Live, sample: LiveSample): Live {
  const old = live.get(sample.box);
  return new Map(live).set(sample.box, { now: sample, before: old?.now.pid === sample.pid ? old.now : null });
}

export function removeBox(live: Live, pid: number): Live {
  const out = new Map(live);
  for (const [box, s] of live) if (s.now.pid === pid) out.delete(box);
  return out.size === live.size ? live : out;
}

// Per second between the two samples. Not known with one sample, or when the counter went back (a new configure).
function perSecond(
  s: { now: LiveSample; before: LiveSample | null },
  value: (stats: BoxStatsJson) => number | undefined,
): number | null {
  if (!s.before) return null;
  const now = value(s.now.stats);
  const before = value(s.before.stats);
  const seconds = (s.now.at - s.before.at) / 1000;
  if (now === undefined || before === undefined || seconds <= 0 || now < before) return null;
  return (now - before) / seconds;
}

export interface EdgeLive {
  rate: number | null;
  dropped: number; // the receiving port's queue was full
  discarded: number; // waiting at that port when the box drained
  lost: number; // on the way between boxes, of the whole subscription: every input of this output in that box
  failed?: number; // failed to publish on a ROS output
}

export const dropsOf = (e: EdgeLive) => e.dropped + e.discarded + e.lost + (e.failed ?? 0);

// What runs names a port by: a folded control-loop group (loop:<group>) names its member's port as <block>.<port>;
// a sub-graph instance's port is the inner block.port it stands for (an input may feed several), as fw check last
// gave them; any other block's is its own
type PortsOfInstance = NonNullable<NonNullable<GraphBlock["subgraph"]>["ports"]>;
const atDot = (ref: string) => {
  const dot = ref.indexOf(".");
  return { block: ref.slice(0, dot), port: ref.slice(dot + 1) };
};
function runningEnds(
  graph: GraphView,
  node: string,
  port: string,
  side: "in" | "out",
): { block: string; port: string }[] {
  if (node.startsWith("loop:") && !node.includes("://") && port.includes(".")) {
    const inner = atDot(port);
    return runningEnds(graph, inner.block, inner.port, side);
  }
  const ports = graph.blocks.find((b) => b.id === node)?.subgraph?.ports;
  if (!ports) return [{ block: node, port }];
  const refs =
    side === "in" ? (ports.inputs[port] ?? []) : ports.outputs[port] !== undefined ? [ports.outputs[port]] : [];
  return refs.filter((r) => r.includes(".")).map(atDot);
}

function boxOf(graph: GraphView, node: string): string | null {
  return graph.blocks.find((b) => b.id === node)?.box ?? graph.resources.find((r) => r.id === node)?.box ?? null;
}

// prefix://path[#fragment][:port], as src/sources.cpp reads it
function splitUri(text: string): { uri: string; port: string | null } {
  const rest = text.indexOf("://") + 3;
  const colon = text.indexOf(":", rest);
  return colon < 0 ? { uri: text, port: null } : { uri: text.slice(0, colon), port: text.slice(colon + 1) };
}

// The block name of a URI's instance in a box (expand_sources): the box joins it only when several boxes use the URI
const isInstance = (block: string, uri: string, box: string | null) =>
  block === uri || (box !== null && block === `${uri}@${box}`);

// A SERVES port's request queue is named "<port> (requests)" in BoxStats.ports (container_build.cpp)
const portMatchesName = (statsPort: string, port: string) => statsPort === port || statsPort === `${port} (requests)`;

function sentFrom(
  s: { now: LiveSample; before: LiveSample | null },
  from: { block: string; port: string },
): EdgeLive | null {
  const sent = (x: BoxStatsJson) => x.outputs.find((o) => o.block === from.block && o.port === from.port)?.sent;
  if (sent(s.now.stats) !== undefined) return { rate: perSecond(s, sent), dropped: 0, discarded: 0, lost: 0 };
  const called = (x: BoxStatsJson) => x.calls.find((c) => c.block === from.block && c.port === from.port)?.sent;
  if (called(s.now.stats) !== undefined) return { rate: perSecond(s, called), dropped: 0, discarded: 0, lost: 0 };
  return null;
}

// What arrives at the edge's end. A port is the receiver's, whichever box sends. An edge into a URI that names no port
// goes to its only write port or serve port; the statistics do not tell those apart, so it takes all of the instance's.
// ROS outputs have no input queue (counted in ros_out); service calls are counted per caller in calls (and on a
// provider's "<port> (requests)" queue, or ros_services for ros_service_out).
export function edgeLive(graph: GraphView, edge: GraphEdge, live: Live): EdgeLive | null {
  // Into a sub-graph's output or call port (its view, port://<name>): no queue receives it there, so the rate is the
  // inner output's or call port's, as it sends
  if (edge.target.startsWith("port://") && edge.sourcePort !== null) {
    const box = boxOf(graph, edge.source);
    const s = box === null ? undefined : live.get(box);
    const from = runningEnds(graph, edge.source, edge.sourcePort, "out")[0];
    return s && from ? sentFrom(s, from) : null;
  }
  const isUri = edge.target.includes("://");
  const sourceBox = boxOf(graph, edge.source);
  const targetBox = isUri ? sourceBox : boxOf(graph, edge.target);
  const sample = targetBox === null ? undefined : live.get(targetBox);
  if (!sample) return null;
  const end = isUri ? splitUri(edge.target) : null;
  const into = !isUri && edge.targetPort !== null ? runningEnds(graph, edge.target, edge.targetPort, "in") : [];
  const matches = (p: { block: string; port: string }) =>
    end
      ? isInstance(p.block, end.uri, targetBox) && (end.port === null || portMatchesName(p.port, end.port))
      : into.some((e) => p.block === e.block && portMatchesName(p.port, e.port));
  const from = edge.sourcePort === null ? undefined : runningEnds(graph, edge.source, edge.sourcePort, "out")[0];

  // A service call connection (CALLS -> SERVES, ros_service_in -> SERVES, CALLS -> ros_service_out, or CALLS -> URI):
  // counted per caller in stats.calls (a serve port may have several callers, and ros_service_out has no port queue)
  if (from && sourceBox !== null) {
    const srcSample = live.get(sourceBox);
    const called = (x: BoxStatsJson) => x.calls.find((c) => c.block === from.block && c.port === from.port)?.sent;
    if (srcSample && called(srcSample.now.stats) !== undefined) {
      const reqPorts = sample.now.stats.ports.filter(matches);
      return {
        rate: perSecond(srcSample, called),
        dropped: reqPorts.reduce((n, p) => n + p.dropped, 0),
        discarded: reqPorts.reduce((n, p) => n + p.discarded, 0),
        lost: 0,
      };
    }
  }

  // /_fw/<box>/<block>/<port>; a box of fw 0.3 says /fw/...
  const topic =
    sourceBox !== null && sourceBox !== targetBox && from ? `fw/${sourceBox}/${from.block}/${from.port}` : null;
  const lost =
    topic === null
      ? 0
      : sample.now.stats.remote_in.filter((r) => r.topic.endsWith(topic)).reduce((n, r) => n + r.lost, 0);

  const ports = sample.now.stats.ports.filter(matches);
  if (ports.length > 0) {
    const sum = (stats: BoxStatsJson) => {
      const found = stats.ports.filter(matches);
      return found.length === 0 ? undefined : found.reduce((n, p) => n + p.received, 0);
    };
    return {
      rate: perSecond(sample, sum),
      dropped: ports.reduce((n, p) => n + p.dropped, 0),
      discarded: ports.reduce((n, p) => n + p.discarded, 0),
      lost,
    };
  }

  // Into a ROS output / TF output block (ros_output): publishes directly on delivery, counted in stats.ros_out
  if (!isUri && into.length > 0) {
    const matchRosOut = (r: { block: string; port: string }) =>
      into.some((e) => r.block === e.block && r.port === e.port);
    const rosOuts = sample.now.stats.ros_out.filter(matchRosOut);
    if (rosOuts.length > 0) {
      const sum = (stats: BoxStatsJson) => {
        const found = stats.ros_out.filter(matchRosOut);
        return found.length === 0 ? undefined : found.reduce((n, r) => n + r.sent, 0);
      };
      const failed = rosOuts.reduce((n, r) => n + r.failed, 0);
      return {
        rate: perSecond(sample, sum),
        dropped: 0,
        discarded: 0,
        lost,
        ...(failed > 0 ? { failed } : {}),
      };
    }
    const matchRosSvc = (r: { block: string }) => into.some((e) => r.block === e.block);
    const rosSvcs = sample.now.stats.ros_services.filter(matchRosSvc);
    if (rosSvcs.length > 0) {
      const sum = (stats: BoxStatsJson) => {
        const found = stats.ros_services.filter(matchRosSvc);
        return found.length === 0 ? undefined : found.reduce((n, r) => n + r.requests, 0);
      };
      return { rate: perSecond(sample, sum), dropped: 0, discarded: 0, lost: 0 };
    }
  }
  return null;
}

// A pin edge in a control-loop group's own tab (pin:<block>.<port>): an input pin shows what arrives at that port
// (from the incoming edge when wired, else the port's own queue); an output pin shows what the block sends
export function pinEdgeLive(
  graph: GraphView,
  block: string,
  port: string,
  side: "in" | "out",
  live: Live,
): EdgeLive | null {
  const box = boxOf(graph, block);
  const s = box === null ? undefined : live.get(box);
  if (!s) return null;
  if (side === "out") {
    const from = runningEnds(graph, block, port, "out")[0];
    return from ? sentFrom(s, from) : null;
  }
  const incoming = graph.edges.find((e) => e.target === block && e.targetPort === port);
  if (incoming) return edgeLive(graph, incoming, live);
  const into = runningEnds(graph, block, port, "in");
  const matches = (p: { block: string; port: string }) =>
    into.some((e) => p.block === e.block && portMatchesName(p.port, e.port));
  const ports = s.now.stats.ports.filter(matches);
  if (ports.length === 0) return null;
  const sum = (stats: BoxStatsJson) => {
    const found = stats.ports.filter(matches);
    return found.length === 0 ? undefined : found.reduce((n, p) => n + p.received, 0);
  };
  return {
    rate: perSecond(s, sum),
    dropped: ports.reduce((n, p) => n + p.dropped, 0),
    discarded: ports.reduce((n, p) => n + p.discarded, 0),
    lost: 0,
  };
}

// A sim: binding edge to the @world node (sim:<block>.<port>): under sim, a bound sensor's output is fed through
// ros_in (falling back to outputs), and a bound actuator's written input publishes through ros_out (falling back to ports)
export function simEdgeLive(
  graph: GraphView,
  block: string,
  port: string,
  side: "in" | "out",
  live: Live,
): EdgeLive | null {
  const box = boxOf(graph, block);
  const s = box === null ? undefined : live.get(box);
  if (!s) return null;
  if (side === "out") {
    const ri = s.now.stats.ros_in.find((r) => r.block === block && r.port === port);
    if (ri) {
      const got = (x: BoxStatsJson) => x.ros_in.find((r) => r.block === block && r.port === port)?.received;
      return { rate: perSecond(s, got), dropped: ri.dropped, discarded: 0, lost: 0 };
    }
    return sentFrom(s, { block, port });
  }
  const ro = s.now.stats.ros_out.find((r) => r.block === block && r.port === port);
  if (ro) {
    const sent = (x: BoxStatsJson) => x.ros_out.find((r) => r.block === block && r.port === port)?.sent;
    return {
      rate: perSecond(s, sent),
      dropped: 0,
      discarded: 0,
      lost: 0,
      ...(ro.failed > 0 ? { failed: ro.failed } : {}),
    };
  }
  const p = s.now.stats.ports.find((x) => x.block === block && x.port === port);
  if (!p) return null;
  const got = (x: BoxStatsJson) => x.ports.find((y) => y.block === block && y.port === port)?.received;
  return { rate: perSecond(s, got), dropped: p.dropped, discarded: p.discarded, lost: 0 };
}

export function formatRate(rate: number | null): string {
  return rate === null ? "– /s" : `${rate < 10 ? rate.toFixed(1) : Math.round(rate)} /s`;
}

export function formatNs(ns: number): string {
  if (ns < 1e3) return `${ns} ns`;
  if (ns < 1e6) return `${(ns / 1e3).toFixed(1)} µs`;
  if (ns < 1e9) return `${(ns / 1e6).toFixed(1)} ms`;
  return `${(ns / 1e9).toFixed(2)} s`;
}

export function edgeText(e: EdgeLive): string {
  const parts = [formatRate(e.rate)];
  if (e.dropped > 0) parts.push(`dropped ${e.dropped} (queue full)`);
  if (e.discarded > 0) parts.push(`discarded ${e.discarded} (draining)`);
  if (e.lost > 0) parts.push(`lost ${e.lost} (between boxes)`);
  if ((e.failed ?? 0) > 0) parts.push(`failed ${e.failed}`);
  return parts.join(" · ");
}

function unwrapEnd(node: string, port: string | null): { node: string; port: string | null } {
  if (node.startsWith("loop:") && !node.includes("://") && port !== null && port.includes(".")) {
    const inner = atDot(port);
    return { node: inner.block, port: inner.port };
  }
  return { node, port };
}

// Under the sim target (sim_target.cpp: retire_inputs), a device or driver bound to the world is replaced by a bridge:
// a driver bridge retires all inputs; a device bridge keeps only its trigger (written actuator) inputs and retires its
// latest / parameter / hardware inputs.
function isSimRetiredInput(block: GraphBlock, portName: string): boolean {
  if (Object.keys(block.sim).length === 0) return false;
  if (block.kind === "driver") return true;
  if (block.kind !== "device") return false;
  if (portName in block.sim) return false;
  const p = block.inputs.find((x) => x.name === portName);
  if (!p || p.unknown) return false;
  return (p.trigger !== null && p.trigger !== "trigger") || (p.hardware?.length ?? 0) > 0;
}

// Why an edge has no runtime traffic stats in the active target: sub-graph config overrides (applied at load), an
// endpoint excluded by targets:, or an input retired when its device/driver is replaced by a sim bridge.
export function edgeNote(graph: GraphView, edge: GraphEdge, target: Target): string | null {
  const src = unwrapEnd(edge.source, edge.sourcePort);
  const dst = unwrapEnd(edge.target, edge.targetPort);
  const fromBlock = graph.blocks.find((b) => b.id === src.node);
  const toBlock = graph.blocks.find((b) => b.id === dst.node);
  const toPort = dst.port !== null ? toBlock?.inputs.find((p) => p.name === dst.port) : undefined;
  if (toPort?.config) return "Config overrides (applied at load)";
  if (
    (fromBlock?.targets && !fromBlock.targets.includes(target)) ||
    (toBlock?.targets && !toBlock.targets.includes(target))
  ) {
    return `Not active under ${target}`;
  }
  if (target === "sim" && toBlock && dst.port !== null && isSimRetiredInput(toBlock, dst.port)) {
    return "Not used under sim (replaced by sim bridge)";
  }
  return null;
}

// Same explanation for a group tab's pin edge (pin:<block>.<port>) when pinEdgeLive has no runtime stats
export function pinEdgeNote(
  graph: GraphView,
  block: string,
  port: string,
  side: "in" | "out",
  target: Target,
): string | null {
  const b = graph.blocks.find((x) => x.id === block);
  if (!b) return null;
  if (side === "in" && b.inputs.find((p) => p.name === port)?.config) return "Config overrides (applied at load)";
  if (b.targets && !b.targets.includes(target)) return `Not active under ${target}`;
  if (side === "in" && target === "sim" && isSimRetiredInput(b, port)) {
    return "Not used under sim (replaced by sim bridge)";
  }
  return null;
}

export interface NodeHealth {
  health: string;
  message: string;
}

const RANK: Record<string, number> = { ok: 0, degraded: 1, error: 2 };

// A URI has an instance in each box that uses it: the worst of them. A sub-graph instance (instance): the worst of its
// blocks, <instance>__<block> in what runs
export function healthOf(live: Live, node: string, instance = false): NodeHealth | null {
  let worst: NodeHealth | null = null;
  const isUri = node.includes("://");
  const uri = isUri ? splitUri(node).uri : node;
  for (const [box, s] of live) {
    for (const h of s.now.stats.health) {
      if (!(isUri ? isInstance(h.block, uri, box) : h.block === node || (instance && h.block.startsWith(`${node}__`))))
        continue;
      if (!worst || (RANK[h.health] ?? 3) > (RANK[worst.health] ?? 3)) worst = { health: h.health, message: h.message };
    }
  }
  return worst;
}

// tap: what a tap of an output is asked for by (block.port in what runs)
export interface PortRow {
  port: string;
  rate: number | null;
  count: number;
  note: string;
  tap?: string;
}
export interface HandlerRow {
  name: string;
  calls: number;
  rate: number | null;
  meanNs: number;
  maxNs: number;
  exceptions: number;
}
export interface CallRow {
  port: string;
  sent: number;
  ok: number;
  failed: number;
  timeouts: number;
  unavailable: number;
}
export interface BlockLive {
  state: string;
  pid: number;
  health: BlockHealthText | null;
  inputs: PortRow[];
  outputs: PortRow[];
  handlers: HandlerRow[];
  calls: CallRow[];
}
export interface BlockHealthText {
  health: string;
  message: string;
  sources: string[];
  restarts: number;
}

const notes = (items: [string, number][]) =>
  items
    .filter(([, n]) => n > 0)
    .map(([what, n]) => `${what} ${n}`)
    .join(", ");

export function blockLive(live: Live, block: string, box: string, ports?: PortsOfInstance): BlockLive | null {
  const s = live.get(box);
  if (!s) return null;
  if (ports) return instanceLive(s, block, ports);
  const { stats } = s.now;
  const health = stats.health.find((h) => h.block === block);
  return {
    state: s.now.state,
    pid: s.now.pid,
    health: health
      ? {
          health: health.health,
          message: health.message,
          sources: health.sources
            .filter((x) => x.health !== "ok")
            .map((x) => `${x.source}: ${x.health}${x.message ? `, ${x.message}` : ""}`),
          restarts: health.restarts,
        }
      : null,
    inputs: (() => {
      const portInputs: PortRow[] = stats.ports
        .filter((p) => p.block === block)
        .map((p) => {
          const ro = stats.ros_out.find((r) => r.block === block && r.port === p.port);
          return {
            port: p.port,
            rate: perSecond(s, (x) => x.ports.find((o) => o.block === block && o.port === p.port)?.received),
            count: p.received,
            note: notes([
              ["dropped", p.dropped],
              ["coalesced", p.coalesced],
              ["discarded", p.discarded],
              ["unpaired", p.sync_unmatched],
              ["failed to send", ro?.failed ?? 0],
              ["QoS mismatch", ro?.qos_incompatible ?? 0],
            ]),
          };
        });
      const seen = new Set(portInputs.map((p) => p.port));
      const rosInputs: PortRow[] = stats.ros_out
        .filter((r) => r.block === block && !seen.has(r.port))
        .map((r) => ({
          port: r.port,
          rate: perSecond(s, (x) => x.ros_out.find((y) => y.block === block && y.port === r.port)?.sent),
          count: r.sent,
          note: notes([
            ["failed to send", r.failed],
            ["QoS mismatch", r.qos_incompatible],
          ]),
        }));
      const hasCalls = stats.calls.some((c) => c.block === block);
      const rosSvcInputs: PortRow[] = hasCalls
        ? []
        : stats.ros_services
            .filter((r) => r.block === block)
            .map((r) => ({
              port: "serve",
              rate: perSecond(
                s,
                (x) => x.ros_services.find((y) => y.block === block && y.service === r.service)?.requests,
              ),
              count: r.requests,
              note: notes([["unavailable", r.unavailable]]),
            }));
      return [...portInputs, ...rosInputs, ...rosSvcInputs];
    })(),
    outputs: stats.outputs
      .filter((o) => o.block === block)
      .map((o) => {
        const remote = stats.remote_out.find((r) => r.block === block && r.port === o.port);
        const ri = stats.ros_in.find((r) => r.block === block && r.port === o.port);
        return {
          port: o.port,
          rate: perSecond(s, (x) => x.outputs.find((y) => y.block === block && y.port === o.port)?.sent),
          count: o.sent,
          note: [
            o.age.count > 0 ? `age p95 ${formatNs(o.age.p95_ns)}` : "",
            notes([
              ["failed to send", remote?.failed ?? 0],
              ["dropped", ri?.dropped ?? 0],
              ["malformed", ri?.malformed ?? 0],
              ["zero stamp", ri?.zero_stamp ?? 0],
              ["QoS mismatch", ri?.qos_incompatible ?? 0],
            ]),
          ]
            .filter(Boolean)
            .join(", "),
        };
      }),
    handlers: stats.handlers
      .filter((h) => h.block === block)
      .map((h) => ({
        name: h.handler,
        calls: h.calls,
        rate: perSecond(s, (x) => x.handlers.find((y) => y.block === block && y.handler === h.handler)?.calls),
        meanNs: h.calls > 0 ? Math.round(h.exec_total_ns / h.calls) : 0,
        maxNs: h.exec_max_ns,
        exceptions: h.exceptions,
      })),
    calls: stats.calls
      .filter((c) => c.block === block)
      .map((c) => ({
        port: c.port,
        sent: c.sent,
        ok: c.ok,
        failed: c.failed,
        timeouts: c.timeouts,
        unavailable: c.unavailable,
      })),
  };
}

// A sub-graph instance's numbers by its own ports: an input's are those of the inner ports it feeds, an output's the inner
// one's; its health the worst of its blocks (<instance>__<block>). Its handlers and calls are its blocks'.
function instanceLive(
  s: { now: LiveSample; before: LiveSample | null },
  block: string,
  ports: PortsOfInstance,
): BlockLive {
  const { stats } = s.now;
  const inner = stats.health.filter((h) => h.block.startsWith(`${block}__`));
  const worst = inner.reduce<(typeof inner)[number] | null>(
    (w, h) => (!w || (RANK[h.health] ?? 3) > (RANK[w.health] ?? 3) ? h : w),
    null,
  );
  const sum = (found: number[]) => (found.length === 0 ? undefined : found.reduce((n, x) => n + x, 0));
  return {
    state: s.now.state,
    pid: s.now.pid,
    health: worst
      ? {
          health: worst.health,
          message: worst.message ? `${worst.block.slice(block.length + 2)}: ${worst.message}` : "",
          sources: worst.sources
            .filter((x) => x.health !== "ok")
            .map((x) => `${x.source}: ${x.health}${x.message ? `, ${x.message}` : ""}`),
          restarts: inner.reduce((n, h) => n + h.restarts, 0),
        }
      : null,
    inputs: Object.entries(ports.inputs).flatMap(([port, refs]) => {
      const ends = refs.filter((r) => r.includes(".")).map(atDot);
      const at = (x: BoxStatsJson) => x.ports.filter((p) => ends.some((e) => e.block === p.block && e.port === p.port));
      const found = at(stats);
      if (found.length === 0) return [];
      const total = (k: "dropped" | "coalesced" | "discarded" | "sync_unmatched") =>
        found.reduce((n, p) => n + p[k], 0);
      return [
        {
          port,
          rate: perSecond(s, (x) => sum(at(x).map((p) => p.received))),
          count: found.reduce((n, p) => n + p.received, 0),
          note: notes([
            ["dropped", total("dropped")],
            ["coalesced", total("coalesced")],
            ["discarded", total("discarded")],
            ["unpaired", total("sync_unmatched")],
          ]),
        },
      ];
    }),
    outputs: Object.entries(ports.outputs).flatMap(([port, ref]) => {
      if (!ref.includes(".")) return [];
      const end = atDot(ref);
      const o = stats.outputs.find((y) => y.block === end.block && y.port === end.port);
      if (!o) return [];
      const remote = stats.remote_out.find((r) => r.block === end.block && r.port === end.port);
      return [
        {
          port,
          rate: perSecond(s, (x) => x.outputs.find((y) => y.block === end.block && y.port === end.port)?.sent),
          count: o.sent,
          note: [
            o.age.count > 0 ? `age p95 ${formatNs(o.age.p95_ns)}` : "",
            notes([["failed to send", remote?.failed ?? 0]]),
          ]
            .filter(Boolean)
            .join(", "),
          tap: ref,
        },
      ];
    }),
    handlers: [],
    calls: [],
  };
}

// A resource may be declared at the top of the graph, so the box that has it says where it is
export function resourceLive(live: Live, name: string) {
  for (const s of live.values()) {
    const r = s.now.stats.resources.find((x) => x.name === name);
    if (r) return { pid: s.now.pid, reads: r.reads, writes: r.writes, wait: r.wait, hold: r.hold };
  }
  return null;
}

// ---- Taps ----

export type TapSwitch = "record" | "publish";
export interface TapState {
  record: boolean;
  publish: boolean;
}
export interface TapRefused {
  target: string;
  which: TapSwitch;
  why: string;
}

// target: block.port, or a resource's name. No entry is an output nobody tapped.
export function tapOf(live: Live, target: string): TapState {
  for (const s of live.values()) {
    for (const t of s.now.stats.taps) {
      if ((t.port ? `${t.block}.${t.port}` : t.block) === target) return { record: t.record, publish: t.publish };
    }
  }
  return { record: false, publish: false };
}

// What was asked for shows until the statistics say the same; they come once a second. Nothing runs: nothing to wait for.
export function settleAsked(asked: ReadonlyMap<string, TapState>, live: Live): ReadonlyMap<string, TapState> {
  if (asked.size === 0) return asked;
  const out = new Map<string, TapState>();
  if (live.size > 0) {
    for (const [target, want] of asked) {
      const now = tapOf(live, target);
      if (now.record !== want.record || now.publish !== want.publish) out.set(target, want);
    }
  }
  return out.size === asked.size ? asked : out;
}
