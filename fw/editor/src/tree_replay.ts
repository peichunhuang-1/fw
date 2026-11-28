// What a tree tab shows of a recording (§6 M9 S3): the fw viewer's rebuilt state at its cursor, in the shape of what
// runs (TreeLive), so that the page draws both alike. No vscode here: the tests use it too.
import type { KeyLive, LiveStatus, NodeLive, TreeLive } from "../shared/tree_live";

// The part of the viewer's TreeState (fw/viewer/src/core/bt.ts) read here; nothing of the viewer is imported (V2)
export interface ReplayTreeState {
  box: string;
  block: string;
  path: string[];  // instance paths, BtTreeInfo's order
  tick_seq: bigint;
  stamp: bigint;
  segment: number;
  segments: number;
  known: boolean;
  gap_after: bigint;
  status: number[];
  result: number[];
  last_tick: bigint[];
  ticked: boolean[];
  changed?: boolean[];
  root_since: bigint;
}

// A key's last recorded message at the cursor; recorded false: its key tap is not in the recording
export interface ReplayKeyValue {
  recorded: boolean;
  stamp?: bigint;
  value?: unknown;
}

const STATUS: LiveStatus[] = ["idle", "running", "success", "failure", "skipped"];
const statusOf = (n: number): LiveStatus => STATUS[n] ?? "idle";

// The instance's prefix within its block's paths: nav → "", nav/s → "s/"
export function instancePrefix(instance: string): string {
  const rest = instance.split("/").slice(1);
  return rest.length > 0 ? `${rest.join("/")}/` : "";
}

// The index in the state of a node of this file, by its name (S3-5); -1: not there
export function nodeIndex(state: ReplayTreeState, instance: string, name: string): number {
  return state.path.indexOf(instancePrefix(instance) + name);
}

// The topic of a key tap (§4.10): what runs names the slot, the parent's key for a SubTree's interface key
export function keyTopic(box: string, block: string, slot: string): string {
  return `/fw/tap/${box}/${block}/_key/${slot}`;
}

// The slot that runs a key of this file: an interface key of a SubTree, the parent's key it is remapped to
export function keySlot(instance: string, name: string, aliases: Record<string, string>): string {
  return aliases[name] ?? instancePrefix(instance) + name;
}

// A decoded message as a line: a message of one field (std_msgs/Int32, say) as that field
export function messageText(v: unknown): string {
  const text = (x: unknown): string => JSON.stringify(x, (_, y) => (typeof y === "bigint" ? y.toString() : y));
  if (v !== null && typeof v === "object" && !Array.isArray(v) && !ArrayBuffer.isView(v)) {
    const keys = Object.keys(v);
    if (keys.length === 1) return messageText((v as Record<string, unknown>)[keys[0]]);
  }
  if (ArrayBuffer.isView(v)) return `[${(v as unknown as ArrayLike<number>).length} items]`;
  return typeof v === "string" ? v : text(v);
}

// The tab's numbers from the state (S3-6, S3-7). hasTicked false: an older recording, whose traces say what changed
// only, so that is what is shown as ticked. Counts and times are not recorded: zero, and the page says so.
export function replayLive(state: ReplayTreeState, instance: string, hasTicked: boolean,
                           keys: Record<string, ReplayKeyValue & { slot: string; type: string }>): TreeLive {
  const prefix = instancePrefix(instance);
  const nodes: Record<string, NodeLive> = {};
  if (state.known)
    state.path.forEach((p, i) => {
      if (!p.startsWith(prefix)) return;
      const name = p.slice(prefix.length);
      if (name === "" || name.includes("/")) return;
      const last = state.last_tick[i] ?? 0n;
      nodes[name] = {
        status: statusOf(state.status[i]),
        last: last === 0n ? null : statusOf(state.result[i]),
        current: hasTicked ? !!state.ticked[i] : !!state.changed?.[i],
        lastTick: Number(last),
        ticks: 0, rate: null, success: 0, failure: 0, running: 0, skipped: 0, missingInput: 0, badStatus: 0, exceptions: 0,
        meanNs: 0, maxNs: 0,
      };
    });
  const out: Record<string, KeyLive> = {};
  for (const [name, k] of Object.entries(keys))
    out[name] = {
      slot: k.slot, type: k.type, writes: 0, hasValue: k.recorded && k.stamp !== undefined,
      stamp: k.stamp === undefined ? 0 : Number(k.stamp), value: k.recorded && k.stamp !== undefined ? messageText(k.value) : "",
      tap: { record: false, publish: false }, recorded: k.recorded,
    };
  return {
    pid: 0, box: state.box, block: state.block, state: "replay", snapshotTick: Number(state.tick_seq), stale: false, nodes, keys: out,
    refused: [],
    replay: {
      known: state.known, gapAfter: Number(state.gap_after), tick: Number(state.tick_seq), segment: state.segment,
      segments: state.segments, rootSince: Number(state.root_since), hasTicked,
    },
  };
}
