// A behavior block's state at any time, rebuilt from its checkpoints and traces (§6 M9 S2-8): the rules of
// fw/src/rec.cpp (S1b-2 and its 實作時另定), rule for rule, so that it says what fw bt trace --json says. Every state
// after a checkpoint is kept, so a time is reached from the last one before it rather than from the segment's start.

export const IDLE = 0, RUNNING = 1, SUCCESS = 2, FAILURE = 3, SKIPPED = 4;
export const STATUS_NAMES = ["IDLE", "RUNNING", "SUCCESS", "FAILURE", "SKIPPED"];
export const ACTIVATE = 0;

export interface TraceMsg {
  tick_seq: bigint;
  stamp: bigint;
  node: ArrayLike<number>;
  status: ArrayLike<number>;
  ticked?: ArrayLike<number>;  // absent in recordings older than M9
}
export interface CheckpointMsg {
  tick_seq: bigint;
  stamp: bigint;
  reason: number;
  status: ArrayLike<number>;
  result: ArrayLike<number>;
  last_tick: ArrayLike<bigint>;
  root_since: bigint;
}
export interface TreeInfoMsg {
  block: string;
  tree: string;
  sha256: string;
  path: string[];
  kind: string[];
  parent: ArrayLike<number>;
}

export type BtEvent =
  | { kind: "info"; stamp: bigint; msg: TreeInfoMsg }
  | { kind: "trace"; stamp: bigint; msg: TraceMsg }
  | { kind: "checkpoint"; stamp: bigint; msg: CheckpointMsg };

export interface TreeState {
  box: string;
  block: string;
  tree: string;
  tree_sha256: string;
  path: string[];
  kind: string[];
  parent: number[];
  tick_seq: bigint;
  stamp: bigint;  // of the last tick applied
  origin: bigint;  // the block's first trace
  segment: number;  // 1, 2, ...: one per activate
  segments: number;
  known: boolean;
  gap_after: bigint;
  status: number[];
  result: number[];
  last_tick: bigint[];
  ticked: boolean[];
  changed: boolean[];  // the status set by the last tick applied (shown instead of ticked by recordings without it)
  root_since: bigint;
  checked: number;
  mismatched: number;
}

function fresh(box: string, block: string, origin: bigint, segment: number, segments: number): TreeState {
  return {
    box, block, tree: "", tree_sha256: "", path: [], kind: [], parent: [],
    tick_seq: 0n, stamp: 0n, origin, segment, segments, known: false, gap_after: 0n,
    status: [], result: [], last_tick: [], ticked: [], changed: [], root_since: 0n, checked: 0, mismatched: 0,
  };
}

function clone(s: TreeState): TreeState {
  return { ...s, status: [...s.status], result: [...s.result], last_tick: [...s.last_tick], ticked: [...s.ticked], changed: [...s.changed] };
}

function sameArray<T>(a: T[], b: ArrayLike<T>): boolean {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

function sameState(s: TreeState, c: CheckpointMsg): boolean {
  return sameArray(s.status, c.status) && sameArray(s.result, c.result) && sameArray(s.last_tick, c.last_tick) && s.root_since === c.root_since;
}

function applyCheckpoint(s: TreeState, c: CheckpointMsg) {
  // Sent at the end of the tick just applied: what that tick ticked stays shown
  if (!s.known || c.tick_seq !== s.tick_seq || s.ticked.length !== c.status.length) {
    s.ticked = new Array(c.status.length).fill(false);
    s.changed = new Array(c.status.length).fill(false);
  }
  s.tick_seq = c.tick_seq;
  s.stamp = c.stamp;
  s.status = Array.from(c.status);
  s.result = Array.from(c.result);
  s.last_tick = Array.from(c.last_tick);
  s.root_since = c.root_since;
  s.known = true;
  s.gap_after = 0n;
}

// The executor's rules: a ticked node returned the last non-IDLE status it was set to in the tick; without one the
// status it had, or SKIPPED while still IDLE
function applyTrace(s: TreeState, t: TraceMsg): boolean {
  const n = s.status.length;
  const ticked = t.ticked ?? [];
  for (let k = 0; k < t.node.length; k++) if (t.node[k] >= n) return false;
  for (let k = 0; k < ticked.length; k++) if (ticked[k] >= n) return false;
  if (t.node.length !== t.status.length) return false;
  const before = [...s.status];
  const set = new Map<number, number>();
  for (let k = 0; k < t.node.length; k++) {
    s.status[t.node[k]] = t.status[k];
    if (t.status[k] !== IDLE) set.set(t.node[k], t.status[k]);
  }
  s.ticked = new Array(n).fill(false);
  s.changed = new Array(n).fill(false);
  for (let k = 0; k < t.node.length; k++) s.changed[t.node[k]] = true;
  for (let k = 0; k < ticked.length; k++) {
    const i = ticked[k];
    s.ticked[i] = true;
    s.last_tick[i] = t.tick_seq;
    s.result[i] = set.get(i) ?? (before[i] !== IDLE ? before[i] : SKIPPED);
  }
  if (n && s.status[0] === RUNNING) {
    if (!s.root_since) s.root_since = t.tick_seq;
  } else {
    s.root_since = 0n;
  }
  s.tick_seq = t.tick_seq;
  s.stamp = t.stamp;
  return true;
}

// One event of the walk; false: a trace past the target, where the walk stops
function step(s: TreeState, e: BtEvent, target: bigint | undefined): boolean {
  if (e.kind === "checkpoint") {
    const c = e.msg;
    if (s.known && c.reason !== ACTIVATE && c.tick_seq === s.tick_seq) {
      ++s.checked;
      if (!sameState(s, c)) ++s.mismatched;
    }
    applyCheckpoint(s, c);
  } else if (e.kind === "trace") {
    const t = e.msg;
    if (target !== undefined && t.stamp > target) return false;
    if (s.known && t.tick_seq !== s.tick_seq && t.tick_seq !== s.tick_seq + 1n) {
      s.known = false;  // a trace is missing: wait for the next checkpoint (C5)
      s.gap_after = s.tick_seq;
    }
    if (!s.known || !applyTrace(s, t)) {
      if (s.known) s.gap_after = s.tick_seq;
      s.known = false;
      s.tick_seq = t.tick_seq;
      s.stamp = t.stamp;
    }
  }
  return true;
}

export interface Segment {
  index: number;  // 1, 2, ...
  start: bigint;  // its first trace (else checkpoint)
  end: bigint;  // its last trace or checkpoint
}
export interface Tick {
  event: number;  // index in events
  tick_seq: bigint;
  stamp: bigint;
  segment: number;
  known: boolean;  // after it
  clockBack: boolean;  // stamped before the trace before it in the segment (S2-6)
}
export interface Gap {
  after: bigint;  // the last tick known
  from: bigint;  // stamp where the data went missing
  to?: bigint;  // the checkpoint that resumed it; none: the end
}
export interface Completion {
  stamp: bigint;
  tick_seq: bigint;
  result: number;  // SUCCESS or FAILURE
}

export class BtBlock {
  readonly box: string;
  readonly block: string;
  readonly events: BtEvent[];
  readonly origin: bigint;
  readonly segments: Segment[] = [];
  readonly ticks: Tick[] = [];
  readonly gaps: Gap[] = [];
  readonly completions: Completion[] = [];  // from the traces' ticked (S2-7); see completionsFrom
  readonly hasTicked: boolean;
  #starts: number[] = [];
  #snapshots: { event: number; state: TreeState }[][] = [];  // per segment, after each checkpoint
  #traceEvent: number[][] = [];  // per segment: its traces' event indexes
  #traceMax: bigint[][] = [];  // per segment: the largest trace stamp up to each of them

  // events: the block's _tree_info, _trace and _checkpoint messages in file order
  constructor(box: string, block: string, events: BtEvent[], hasTicked: boolean) {
    this.box = box;
    this.block = block;
    this.events = events;
    this.hasTicked = hasTicked;
    const ev = events;
    this.origin = ev.find((e) => e.kind === "trace")?.stamp ?? ev.find((e) => e.kind === "checkpoint")?.stamp ?? 0n;
    // Segments: each activate starts one; what came before the first (a tap opened while running) is one too
    const starts: number[] = [];
    ev.forEach((e, i) => {
      if (e.kind === "checkpoint" && e.msg.reason === ACTIVATE) starts.push(i);
    });
    if (starts.length === 0 || starts[0] !== 0) {
      let before = false;
      for (let i = 0; i < (starts.length ? starts[0] : ev.length); i++) if (ev[i].kind !== "info") before = true;
      if (before || starts.length === 0) starts.unshift(0);
    }
    this.#starts = starts;
    for (let k = 0; k < starts.length; k++) this.#walkSegment(k);
  }

  #end(k: number): number {
    return k + 1 < this.#starts.length ? this.#starts[k + 1] : this.events.length;
  }

  #firstStamp(k: number): bigint {
    const ev = this.events;
    const end = this.#end(k);
    for (let i = this.#starts[k]; i < end; i++) if (ev[i].kind === "trace") return ev[i].stamp;
    for (let i = this.#starts[k]; i < end; i++) if (ev[i].kind === "checkpoint") return ev[i].stamp;
    return ev[this.#starts[k]].stamp;
  }

  // The whole segment once: the states after its checkpoints, and what the timeline shows
  #walkSegment(k: number) {
    const ev = this.events;
    const s = fresh(this.box, this.block, this.origin, k + 1, this.#starts.length);
    const snaps: { event: number; state: TreeState }[] = [];
    const traceEvent: number[] = [], traceMax: bigint[] = [];
    let last = 0n, lastTrace: bigint | undefined, max: bigint | undefined;
    let gap: Gap | undefined;
    const end = this.#end(k);
    for (let i = this.#starts[k]; i < end; i++) {
      const e = ev[i];
      const wasKnown = s.known;
      step(s, e, undefined);
      if (e.kind !== "info") last = e.stamp;
      if (e.kind === "checkpoint") {
        snaps.push({ event: i, state: clone(s) });
        if (gap) {
          gap.to = e.stamp;
          gap = undefined;
        }
      } else if (e.kind === "trace") {
        max = max === undefined || e.stamp > max ? e.stamp : max;
        traceEvent.push(i);
        traceMax.push(max);
        this.ticks.push({ event: i, tick_seq: e.msg.tick_seq, stamp: e.stamp, segment: k + 1, known: s.known,
                          clockBack: lastTrace !== undefined && e.stamp < lastTrace });
        lastTrace = e.stamp;
        if (wasKnown && !s.known) {
          gap = { after: s.gap_after, from: e.stamp };
          this.gaps.push(gap);
        }
        const r = s.result[0];
        if (this.hasTicked && s.known && s.ticked[0] && (r === SUCCESS || r === FAILURE))
          this.completions.push({ stamp: e.stamp, tick_seq: e.msg.tick_seq, result: r });
      }
    }
    this.segments.push({ index: k + 1, start: this.#firstStamp(k), end: last });
    this.#snapshots.push(snaps);
    this.#traceEvent.push(traceEvent);
    this.#traceMax.push(traceMax);
  }

  // The segment a time falls in (0-based) and the event where the walk to it stops
  #locate(target: bigint | undefined): { seg: number; stop: number } {
    let seg = 0;
    for (let k = 0; k < this.#starts.length; k++) if (target === undefined || this.#firstStamp(k) <= target) seg = k;
    let stop = this.#end(seg);
    if (target !== undefined) {
      // The first trace stamped after the target, in file order: the first whose running maximum passes it
      const mx = this.#traceMax[seg];
      let lo = 0, hi = mx.length;
      while (lo < hi) {
        const mid = (lo + hi) >> 1;
        if (mx[mid] > target) hi = mid;
        else lo = mid + 1;
      }
      if (lo < mx.length) stop = this.#traceEvent[seg][lo];
    }
    return { seg, stop };
  }

  // The state at an absolute time (ns); none: the end of the recording
  stateAt(target?: bigint): TreeState {
    const { seg, stop } = this.#locate(target);
    const snaps = this.#snapshots[seg];
    let lo = 0, hi = snaps.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (snaps[mid].event < stop) lo = mid + 1;
      else hi = mid;
    }
    const snap = lo > 0 ? snaps[lo - 1] : undefined;
    const s = snap ? clone(snap.state) : fresh(this.box, this.block, this.origin, seg + 1, this.#starts.length);
    for (let i = snap ? snap.event + 1 : this.#starts[seg]; i < stop; i++) step(s, this.events[i], target);
    // The tree: the last _tree_info before where the walk stopped (or the first, recorded later)
    let info: TreeInfoMsg | undefined;
    for (let i = 0; i < this.events.length; i++) {
      const e = this.events[i];
      if (e.kind === "info" && (i < stop || !info)) info = e.msg;
    }
    if (info) {
      s.tree = info.tree;
      s.tree_sha256 = info.sha256;
      s.path = [...info.path];
      s.kind = [...info.kind];
      s.parent = Array.from(info.parent);
    }
    return s;
  }

  // As fw bt trace --at: seconds from the block's first trace
  stateAtSeconds(at?: number): TreeState {
    return this.stateAt(at === undefined ? undefined : this.origin + BigInt(Math.trunc(at * 1e9)));
  }

  // The tick shown at a time: its index in ticks, or -1 before the first
  tickAt(t: bigint): number {
    const { stop } = this.#locate(t);
    let lo = 0, hi = this.ticks.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (this.ticks[mid].event < stop) lo = mid + 1;
      else hi = mid;
    }
    return lo - 1;
  }

  // The stamp of the next (+1) or previous (-1) tick in file order from what a time shows (S2-6)
  stepFrom(t: bigint, dir: 1 | -1): bigint | undefined {
    const k = this.tickAt(t);
    if (dir > 0) {
      for (let j = k + 1; j < this.ticks.length; j++) if (this.ticks[j].stamp > t) return this.ticks[j].stamp;
    } else {
      for (let j = k - 1; j >= 0; j--) if (this.ticks[j].stamp < t) return this.ticks[j].stamp;
    }
    return undefined;
  }

  // The next (+1) or previous (-1) trace from a time that changes a node's status
  nextChange(node: number, t: bigint, dir: 1 | -1 = 1): bigint | undefined {
    const changes = (k: number) => {
      const e = this.events[this.ticks[k].event];
      return e.kind === "trace" && Array.prototype.includes.call(e.msg.node, node);
    };
    if (dir > 0) {
      for (let k = 0; k < this.ticks.length; k++) if (this.ticks[k].stamp > t && changes(k)) return this.ticks[k].stamp;
    } else {
      for (let k = this.ticks.length - 1; k >= 0; k--) if (this.ticks[k].stamp < t && changes(k)) return this.ticks[k].stamp;
    }
    return undefined;
  }
}

// The root's completions of a recording without ticked: its status output, when that was tapped
export function completionsFrom(status: { stamp: bigint; result: number; tick_seq: bigint }[]): Completion[] {
  return status.filter((s) => s.result === SUCCESS || s.result === FAILURE).map((s) => ({ ...s }));
}

// What fw bt trace --json prints for a state (the reference the tests compare with)
export function stateJson(s: TreeState): Record<string, unknown> {
  const stamp = (ns: bigint) => {
    const neg = ns < 0n;
    const a = neg ? -ns : ns;
    return `${neg ? "-" : ""}${a / 1000000000n}.${(a % 1000000000n).toString().padStart(9, "0")}`;
  };
  return {
    box: s.box, block: s.block, tree: s.tree, tree_sha256: s.tree_sha256, tick_seq: Number(s.tick_seq),
    stamp: stamp(s.stamp), at: stamp(s.stamp - s.origin), segment: s.segment, segments: s.segments, known: s.known,
    gap_after: Number(s.gap_after), root_since: Number(s.root_since), checked: s.checked, mismatched: s.mismatched,
    nodes: s.status.map((st, n) => ({
      path: s.path[n] ?? "", kind: s.kind[n] ?? "", parent: s.parent[n] ?? -1, status: STATUS_NAMES[st],
      result: STATUS_NAMES[s.result[n]], last_tick: Number(s.last_tick[n]), ticked: s.ticked[n],
    })),
  };
}
