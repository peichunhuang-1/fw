// What the canvas shows of a running graph (§4.9). The agent forwards each box's statistics as they are; the numbers on
// the page come from here, separate from the page so that a test can run it without one.
import type { GraphEdge, GraphView } from "./protocol";
import type { TreeStatsJson } from "./tree_live";

interface Latency { count: number; mean_ns: number; p95_ns: number; max_ns: number }

// The fields of src/stats_json.cpp that the page uses
export interface BoxStatsJson {
  ports: { block: string; port: string; received: number; dropped: number; coalesced: number; discarded: number; sync_unmatched: number }[];
  remote_in: { topic: string; received: number; lost: number }[];
  remote_out: { block: string; port: string; sent: number; failed: number }[];
  outputs: { block: string; port: string; sent: number; age: Latency }[];
  handlers: { block: string; handler: string; calls: number; exceptions: number; exec_total_ns: number; exec_max_ns: number }[];
  calls: { block: string; port: string; sent: number; ok: number; failed: number; timeouts: number; unavailable: number }[];
  health: { block: string; health: string; message: string; sources: { source: string; health: string; message: string }[]; restarts: number }[];
  taps: { block: string; port: string; record: boolean; publish: boolean }[];
  resources: { name: string; reads: number; writes: number; version: number; wait: Latency; hold: Latency }[];
  trees?: TreeStatsJson[];  // behavior blocks (§4.13); none from an fw before M8
  // actuators and devices (§4.7); none from an fw before them. safe_stops by StopReason
  actuators?: { block: string; latched: boolean; safe_stops: Record<string, number>; latched_commands: number; watchdog_trips: number }[];
  devices?: { block: string; drives: boolean; writes: number; write_errors: number; reads: number; read_errors: number; suppressed: number }[];
  // control-loop groups (§4.3 groups); none from an fw before them
  groups?: { name: string; period_ns: number; cycles: number; late_starts: number; overruns: number; skipped: number; aborted: number; start_delay: Latency; cycle_time: Latency; longest_gap_ns?: number }[];
}

export interface LiveSample {
  box: string;
  pid: number;
  state: string;  // the box's lifecycle state
  at: number;     // ms, when the extension host got it: a page behind others would count late
  stats: BoxStatsJson;
}

// The last two samples of each box, by box name; the earlier one only if it is the same process
export type Live = ReadonlyMap<string, { now: LiveSample; before: LiveSample | null }>;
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
function perSecond(s: { now: LiveSample; before: LiveSample | null }, value: (stats: BoxStatsJson) => number | undefined): number | null {
  if (!s.before) return null;
  const now = value(s.now.stats);
  const before = value(s.before.stats);
  const seconds = (s.now.at - s.before.at) / 1000;
  if (now === undefined || before === undefined || seconds <= 0 || now < before) return null;
  return (now - before) / seconds;
}

export interface EdgeLive {
  rate: number | null;
  dropped: number;    // the receiving port's queue was full
  discarded: number;  // waiting at that port when the box drained
  lost: number;       // on the way between boxes, of the whole subscription: every input of this output in that box
}

export const dropsOf = (e: EdgeLive) => e.dropped + e.discarded + e.lost;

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
const isInstance = (block: string, uri: string, box: string | null) => block === uri || (box !== null && block === `${uri}@${box}`);

// What arrives at the edge's end. A port is the receiver's, whichever box sends. An edge into a URI that names no port
// goes to its only write port or serve port; the statistics do not tell those apart, so it takes all of the instance's.
export function edgeLive(graph: GraphView, edge: GraphEdge, live: Live): EdgeLive | null {
  const isUri = edge.target.includes("://");
  const targetBox = isUri ? boxOf(graph, edge.source) : boxOf(graph, edge.target);
  const sample = targetBox === null ? undefined : live.get(targetBox);
  if (!sample) return null;
  const end = isUri ? splitUri(edge.target) : null;
  const matches = (p: { block: string; port: string }) => (end
    ? isInstance(p.block, end.uri, targetBox) && (end.port === null || p.port === end.port)
    : p.block === edge.target && p.port === edge.targetPort);
  const ports = sample.now.stats.ports.filter(matches);
  if (ports.length === 0) return null;
  const sum = (stats: BoxStatsJson) => {
    const found = stats.ports.filter(matches);
    return found.length === 0 ? undefined : found.reduce((n, p) => n + p.received, 0);
  };
  const sourceBox = boxOf(graph, edge.source);
  const topic = sourceBox !== null && sourceBox !== targetBox ? `/fw/${sourceBox}/${edge.source}/${edge.sourcePort}` : null;
  return {
    rate: perSecond(sample, sum),
    dropped: ports.reduce((n, p) => n + p.dropped, 0),
    discarded: ports.reduce((n, p) => n + p.discarded, 0),
    lost: topic === null ? 0 : sample.now.stats.remote_in.filter((r) => r.topic === topic).reduce((n, r) => n + r.lost, 0),
  };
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
  return parts.join(" · ");
}

export interface NodeHealth { health: string; message: string }

const RANK: Record<string, number> = { ok: 0, degraded: 1, error: 2 };

// A URI has an instance in each box that uses it: the worst of them
export function healthOf(live: Live, node: string): NodeHealth | null {
  let worst: NodeHealth | null = null;
  const isUri = node.includes("://");
  const uri = isUri ? splitUri(node).uri : node;
  for (const [box, s] of live) {
    for (const h of s.now.stats.health) {
      if (!(isUri ? isInstance(h.block, uri, box) : h.block === node)) continue;
      if (!worst || (RANK[h.health] ?? 3) > (RANK[worst.health] ?? 3)) worst = { health: h.health, message: h.message };
    }
  }
  return worst;
}

export interface PortRow { port: string; rate: number | null; count: number; note: string }
export interface HandlerRow { name: string; calls: number; rate: number | null; meanNs: number; maxNs: number; exceptions: number }
export interface CallRow { port: string; sent: number; ok: number; failed: number; timeouts: number; unavailable: number }
export interface BlockLive {
  state: string;
  pid: number;
  health: BlockHealthText | null;
  inputs: PortRow[];
  outputs: PortRow[];
  handlers: HandlerRow[];
  calls: CallRow[];
}
export interface BlockHealthText { health: string; message: string; sources: string[]; restarts: number }

const notes = (items: [string, number][]) => items.filter(([, n]) => n > 0).map(([what, n]) => `${what} ${n}`).join(", ");

export function blockLive(live: Live, block: string, box: string): BlockLive | null {
  const s = live.get(box);
  if (!s) return null;
  const { stats } = s.now;
  const health = stats.health.find((h) => h.block === block);
  return {
    state: s.now.state,
    pid: s.now.pid,
    health: health ? {
      health: health.health,
      message: health.message,
      sources: health.sources.filter((x) => x.health !== "ok").map((x) => `${x.source}: ${x.health}${x.message ? `, ${x.message}` : ""}`),
      restarts: health.restarts,
    } : null,
    inputs: stats.ports.filter((p) => p.block === block).map((p) => ({
      port: p.port,
      rate: perSecond(s, (x) => x.ports.find((o) => o.block === block && o.port === p.port)?.received),
      count: p.received,
      note: notes([["dropped", p.dropped], ["coalesced", p.coalesced], ["discarded", p.discarded], ["unpaired", p.sync_unmatched]]),
    })),
    outputs: stats.outputs.filter((o) => o.block === block).map((o) => {
      const remote = stats.remote_out.find((r) => r.block === block && r.port === o.port);
      return {
        port: o.port,
        rate: perSecond(s, (x) => x.outputs.find((y) => y.block === block && y.port === o.port)?.sent),
        count: o.sent,
        note: [o.age.count > 0 ? `age p95 ${formatNs(o.age.p95_ns)}` : "", notes([["failed to send", remote?.failed ?? 0]])].filter(Boolean).join(", "),
      };
    }),
    handlers: stats.handlers.filter((h) => h.block === block).map((h) => ({
      name: h.handler,
      calls: h.calls,
      rate: perSecond(s, (x) => x.handlers.find((y) => y.block === block && y.handler === h.handler)?.calls),
      meanNs: h.calls > 0 ? Math.round(h.exec_total_ns / h.calls) : 0,
      maxNs: h.exec_max_ns,
      exceptions: h.exceptions,
    })),
    calls: stats.calls.filter((c) => c.block === block).map((c) => ({ port: c.port, sent: c.sent, ok: c.ok, failed: c.failed, timeouts: c.timeouts, unavailable: c.unavailable })),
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
export interface TapState { record: boolean; publish: boolean }
export interface TapRefused { target: string; which: TapSwitch; why: string }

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
