// What a tree tab shows of a running tree (§4.13, K2, K3, K11; S6d L1–L8): which instances of the open graphs run this
// file, and the numbers of one of them from the box's statistics. No vscode here: the page and the tests use it too.
import { parse as parseYaml } from "yaml";
import type { TreeInfo } from "./tree_info";
import type { Live, LiveSample, TapRefused, TapState } from "./live_stats";

// ---- The statistics' trees (src/stats_json.cpp) ----

export interface TreeNodeStatsJson {
  path: string;  // instance path: approach/MoveTo
  kind: string;
  status: number;  // fw::bt::Status
  last_result: number;
  last_tick: number;
  ticks: number;
  success: number;
  failure: number;
  running: number;
  skipped: number;
  missing_input: number;
  bad_status: number;
  exceptions: number;
  exec_total_ns: number;
  exec_max_ns: number;
}

export interface TreeKeyStatsJson {
  name: string;  // a SubTree's own keys prefixed: approach/target
  aliases?: string[];  // a SubTree's interface keys remapped to this one; none from an fw before M8 S6d
  type: string;
  writes: number;
  has_value: boolean;
  stamp: number;  // ns, on the box's clock
  value: string;
}

export interface TreeStatsJson {
  block: string;
  tree: string;
  sha256: string;
  files?: { path: string; sha256: string }[];  // none from an fw before M8 S6d
  tick_seq: number;
  root: number;
  root_running_ns: number;
  snapshot_tick: number;
  nodes: TreeNodeStatsJson[];
  keys: TreeKeyStatsJson[];
}

export type LiveStatus = "idle" | "running" | "success" | "failure" | "skipped";
const STATUS: LiveStatus[] = ["idle", "running", "success", "failure", "skipped"];
const statusOf = (n: number): LiveStatus => STATUS[n] ?? "idle";

// ---- Instances (L1) ----

export interface TreeInstance {
  instance: string;  // nav, nav/approach
  tree: string;      // its file, relative to graphs/
}

// The behavior blocks of a graph text and their tree files, as written (tree: <file>)
export function blockTrees(graphText: string): { block: string; tree: string }[] {
  let doc: unknown;
  try {
    doc = parseYaml(graphText);
  } catch {
    return [];
  }
  const obj = (v: unknown) => (v !== null && typeof v === "object" && !Array.isArray(v) ? (v as Record<string, unknown>) : {});
  const out: { block: string; tree: string }[] = [];
  for (const box of Object.values(obj(obj(doc).boxes)))
    for (const [block, spec] of Object.entries(obj(obj(box).blocks))) {
      const tree = obj(spec).tree;
      if (typeof tree === "string") out.push({ block, tree });
    }
  return out;
}

// Every instance, the SubTrees' too (from fw check's trees, K5), each block's in preorder. A SubTree that refers back to
// a tree containing it (an error of fw check) is not followed again.
export function treeInstances(blocks: { block: string; tree: string }[], infos: TreeInfo[]): TreeInstance[] {
  const out: TreeInstance[] = [];
  const expand = (tree: string, at: string, stack: string[]) => {
    const info = infos.find((t) => t.path === tree);
    if (!info) return;
    for (const n of info.nodes) {
      if (n.class !== "subtree" || !n.tree || !n.name) continue;
      const instance = `${at}/${n.name}`;
      out.push({ instance, tree: n.tree });
      if (!stack.includes(n.tree)) expand(n.tree, instance, [...stack, n.tree]);
    }
  };
  for (const { block, tree } of blocks) {
    out.push({ instance: block, tree });
    expand(tree, block, [tree]);
  }
  return out;
}

// ---- One instance's numbers (L2, L3, L5, L6) ----

export interface NodeLive {
  status: LiveStatus;
  last: LiveStatus | null;  // what it returned last; null: never ticked
  current: boolean;         // ticked by the tick the snapshot is from
  ticks: number;
  rate: number | null;      // ticks per second, between the last two samples
  success: number;
  failure: number;
  running: number;
  skipped: number;
  missingInput: number;
  badStatus: number;
  exceptions: number;
  meanNs: number;  // leaves: time in their handlers per tick
  maxNs: number;
  lastTick?: number;  // a replay's (§6 M9 S3-6): the tick seq it was last ticked by
}

export interface KeyLive {
  slot: string;  // the key's name in what runs (the tap names it so): the parent's for a remapped interface key
  type: string;
  writes: number;
  hasValue: boolean;
  stamp: number;
  value: string;  // empty: an in-process type (no text)
  tap: TapState;
  recorded?: boolean;  // a replay's: false when its key tap is not in the recording (S3-7)
}

export interface TreeLive {
  pid: number;
  box: string;
  block: string;
  state: string;  // the box's lifecycle state
  snapshotTick: number;
  stale: boolean;  // what runs is another version of this file
  nodes: Record<string, NodeLive>;  // by instance name within this file
  keys: Record<string, KeyLive>;    // by key name within this file
  refused: { slot: string; which: TapRefused["which"]; why: string }[];  // key taps refused until the box next starts
  // A recording at the fw viewer's cursor (§6 M9 S3), not what runs: no counts, times, taps
  replay?: { known: boolean; gapAfter: number; tick: number; segment: number; segments: number; rootSince: number; hasTicked: boolean };
}

// An installed package's tree file (<prefix>/share/<pkg>/trees/<rel>) as fw names it: pkg://<pkg>/<rel>; null when the
// file is not one
export function installedTree(file: string): string | null {
  const parts = file.split(/[\\/]/);
  const share = parts.lastIndexOf("share");
  if (share < 0 || parts[share + 2] !== "trees" || parts.length < share + 4 || !file.endsWith(".tree.yaml")) return null;
  return `pkg://${parts[share + 1]}/${parts.slice(share + 3).join("/")}`;
}

// What an installed package installs: it is not edited here (its project is)
export const isInstalledTree = (rel: string | null) => rel !== null && rel.startsWith("pkg://");

export const keyTapTarget = (block: string, slot: string) => `${block}._key/${slot}`;
export const traceTapTarget = (block: string) => `${block}._trace`;

// What the agent's tap request names (§4.13 U2, U3) for a target as the statistics' taps name it (block.port)
export function tapRequest(kind: "output" | "resource" | "trace" | "key", target: string): Record<string, string> {
  if (kind === "trace") return { trace: target.replace(/\._trace$/, "") };
  if (kind === "key") {
    const at = target.indexOf("._key/");
    return { key: at < 0 ? target : `${target.slice(0, at)}/${target.slice(at + "._key/".length)}` };
  }
  return { [kind]: target };
}

// The instance's numbers from its box's last sample (and the one before, for rates); null when no box runs it.
// sha256: of this file's text now, to tell whether what runs is this version.
export function treeLive(now: LiveSample, before: LiveSample | null, instance: string, file: string, sha256: string,
                         refused: TapRefused[]): TreeLive | null {
  const [block, ...rest] = instance.split("/");
  const prefix = rest.length > 0 ? `${rest.join("/")}/` : "";
  const t = now.stats.trees?.find((x) => x.block === block);
  if (!t) return null;
  const b = before && before.pid === now.pid ? before.stats.trees?.find((x) => x.block === block) ?? null : null;
  const seconds = before ? (now.at - before.at) / 1000 : 0;
  const local = (name: string) => {
    if (!name.startsWith(prefix)) return null;
    const rest = name.slice(prefix.length);
    return rest === "" || rest.includes("/") ? null : rest;
  };
  const nodes: Record<string, NodeLive> = {};
  for (const n of t.nodes) {
    const name = local(n.path);
    if (name === null) continue;
    const old = b?.nodes.find((x) => x.path === n.path);
    nodes[name] = {
      status: statusOf(n.status),
      last: n.last_tick === 0 ? null : statusOf(n.last_result),
      current: n.last_tick !== 0 && n.last_tick === t.snapshot_tick,
      ticks: n.ticks,
      rate: old && seconds > 0 && n.ticks >= old.ticks ? (n.ticks - old.ticks) / seconds : null,
      success: n.success,
      failure: n.failure,
      running: n.running,
      skipped: n.skipped,
      missingInput: n.missing_input,
      badStatus: n.bad_status,
      exceptions: n.exceptions,
      meanNs: n.ticks > 0 ? Math.round(n.exec_total_ns / n.ticks) : 0,
      maxNs: n.exec_max_ns,
    };
  }
  const taps = now.stats.taps ?? [];
  const keys: Record<string, KeyLive> = {};
  for (const k of t.keys) {
    const tap = taps.find((x) => x.block === block && x.port === `_key/${k.name}`);
    for (const name of [k.name, ...(k.aliases ?? [])]) {
      const here = local(name);
      if (here === null) continue;
      keys[here] = {
        slot: k.name, type: k.type, writes: k.writes, hasValue: k.has_value, stamp: k.stamp, value: k.value,
        tap: { record: tap?.record ?? false, publish: tap?.publish ?? false },
      };
    }
  }
  // An fw before M8 S6d says the root file's only
  const ran = t.files?.find((f) => f.path === file)?.sha256 ?? (t.tree === file ? t.sha256 : null);
  const mine = `${block}._key/`;
  return {
    pid: now.pid,
    box: now.box,
    block,
    state: now.state,
    snapshotTick: t.snapshot_tick,
    stale: ran !== sha256,
    nodes,
    keys,
    refused: refused.filter((r) => r.target.startsWith(mine)).map((r) => ({ slot: r.target.slice(mine.length), which: r.which, why: r.why })),
  };
}

// A key's stamp: the box's clock, which may be simulated, so it is shown as it is rather than as "how long ago"
export function stampText(ns: number): string {
  return `${(ns / 1e9).toFixed(3)} s`;
}

// A behavior block on the graph's canvas (S6e E3), as a tree tab shows its root (L3): the status now (IDLE again once a
// round is over), what it returned last (null: not ticked yet), and while it runs for how long, on the box's clock
export function treeRootLive(live: Live, block: string, box: string): { status: LiveStatus; last: LiveStatus | null; running: string | null } | null {
  const t = live.get(box)?.now.stats.trees?.find((x) => x.block === block);
  if (!t) return null;
  const status = statusOf(t.root);
  const root = t.nodes[0];  // preorder: the root first
  return {
    status,
    last: root && root.last_tick > 0 ? statusOf(root.last_result) : null,
    running: status === "running" ? `RUNNING ${(t.root_running_ns / 1e9).toFixed(1)} s` : null,
  };
}
