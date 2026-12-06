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

// The executor's rules: a ticked node returned the last non-IDLE status it was set to in the tick, a SKIPPED entry
// meaning it returned SKIPPED (its status unchanged); without one the status it had, or SKIPPED while still IDLE
// (recordings before the SKIPPED entries)
function applyTrace(s: TreeState, t: TraceMsg): boolean {
  const n = s.status.length;
  const ticked = t.ticked ?? [];
  for (let k = 0; k < t.node.length; k++) if (t.node[k] >= n) return false;
  for (let k = 0; k < ticked.length; k++) if (ticked[k] >= n) return false;
  if (t.node.length !== t.status.length) return false;
  const before = [...s.status];
  const set = new Map<number, number>();
  for (let k = 0; k < t.node.length; k++) {
    if (t.status[k] !== SKIPPED) s.status[t.node[k]] = t.status[k];
    if (t.status[k] !== IDLE) set.set(t.node[k], t.status[k]);
  }
  s.ticked = new Array(n).fill(false);
  s.changed = new Array(n).fill(false);
  for (let k = 0; k < t.node.length; k++) if (t.status[k] !== SKIPPED) s.changed[t.node[k]] = true;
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
  event: number;  // which of the events (its number in the store; the index in events while nothing was dropped)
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

// What a block is built from: its _tree_info, _trace and _checkpoint messages in file order. Each has a number that
// stays its own while older ones leave at the front and new ones come at the end (a live window, §6 M9 S5-5); when
// what is before the first checkpoint left goes, a _tree_info kept from there takes the place just before it.
export interface BtEventStore {
  readonly first: number;
  readonly end: number;  // one past the last
  at(n: number): BtEvent;
}

interface Snapshot {
  event: number;
  state: TreeState;
}

// Where the walk of the last segment is, to go on from when more comes
interface Walk {
  s: TreeState;
  lastTrace?: bigint;
  max?: bigint;  // the largest trace stamp so far
  gap?: Gap;  // open
  start: 0 | 1 | 2;  // what the segment's start is from: nothing yet, a checkpoint, a trace
}

// The first position of a sorted array whose key is not below n
function lowerBound<T>(a: T[], n: number, key: (x: T) => number): number {
  let lo = 0, hi = a.length;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (key(a[mid]) < n) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}
const self = (x: number) => x;

export class BtBlock {
  readonly box: string;
  readonly block: string;
  readonly segments: Segment[] = [];
  readonly ticks: Tick[] = [];
  readonly gaps: Gap[] = [];
  readonly completions: Completion[] = [];  // from the traces' ticked (S2-7); see completionsFrom
  readonly hasTicked: boolean;
  #store: BtEventStore;
  #first: number;  // what of the store is walked: [#first, #end)
  #end: number;
  #origin = 0n;
  #starts: number[] = [];
  #snapshots: Snapshot[][] = [];  // per segment, after each checkpoint
  #traceEvent: number[][] = [];  // per segment: its traces' events
  #traceMax: bigint[][] = [];  // per segment: the largest trace stamp up to each of them
  // Per segment: what its kept states' counts of compared checkpoints start from (not 0 once its beginning left)
  #counted: { checked: number; mismatched: number }[] = [];
  #infos: number[] = [];  // the _tree_info messages' events, in file order
  #gapAt: number[] = [];  // per gap: the trace that opened it
  #doneAt: number[] = [];  // per completion: its trace
  #tail?: Walk;  // of the last segment
  #onlyInfo = false;  // nothing but _tree_info yet: one segment stands for it, made again when more comes

  // events: the block's _tree_info, _trace and _checkpoint messages in file order
  constructor(box: string, block: string, events: BtEvent[] | BtEventStore, hasTicked: boolean) {
    this.box = box;
    this.block = block;
    this.hasTicked = hasTicked;
    this.#store = Array.isArray(events) ? { first: 0, end: events.length, at: (n) => events[n] } : events;
    this.#first = this.#end = this.#store.first;
    this.#append();
  }

  get events(): BtEvent[] {
    const out: BtEvent[] = [];
    for (let i = this.#first; i < this.#end; i++) out.push(this.#store.at(i));
    return out;
  }

  // The block's first trace (else checkpoint)
  get origin(): bigint {
    return this.#origin;
  }

  // What its store dropped at the front and got at the end since it was last read, without walking the rest again:
  // the block is then what a new one made of the store would be. false: this cannot be done (another store, more
  // dropped than was walked, or what is left starts at a trace), and a new one is to be made.
  sync(store: BtEventStore): boolean {
    if (store !== this.#store || store.first < this.#first || store.end < this.#end) return false;
    if (store.first > this.#first && (store.first >= this.#end || !this.#dropTo(store.first))) return false;
    this.#append();
    return true;
  }

  #segEnd(k: number): number {
    return k + 1 < this.#starts.length ? this.#starts[k + 1] : this.#end;
  }

  #setOrigin() {
    const at = (n: number) => this.#store.at(n).stamp;
    for (const te of this.#traceEvent)
      if (te.length) {
        this.#origin = at(te[0]);
        return;
      }
    for (const sn of this.#snapshots)
      if (sn.length) {
        this.#origin = at(sn[0].event);
        return;
      }
    this.#origin = 0n;
  }

  // A segment begins at an event: each activate starts one; what came before the first (a tap opened while
  // running) is one too, from the first event on
  #open(start: number) {
    const k = this.#starts.length;
    this.#starts.push(start);
    this.#snapshots.push([]);
    this.#traceEvent.push([]);
    this.#traceMax.push([]);
    this.#counted.push({ checked: 0, mismatched: 0 });
    this.segments.push({ index: k + 1, start: this.#store.at(start).stamp, end: 0n });
    this.#tail = { s: fresh(this.box, this.block, 0n, k + 1, k + 1), start: 0 };
  }

  // The events from #end on, each once: the states after the checkpoints, and what the timeline shows
  #append() {
    const st = this.#store, end = st.end;
    if (this.#onlyInfo) {  // again from the first: the segment that stood for the _tree_info alone is not one
      this.#onlyInfo = false;
      this.#end = this.#first;
      this.#starts.length = this.#snapshots.length = this.#traceEvent.length = this.#traceMax.length = 0;
      this.#counted.length = this.#infos.length = this.segments.length = 0;
      this.#tail = undefined;
    }
    for (let i = this.#end; i < end; i++) {
      const e = st.at(i);
      if (e.kind === "info") {
        this.#infos.push(i);
        continue;
      }
      if (e.kind === "checkpoint" && e.msg.reason === ACTIVATE) this.#open(i);
      else if (!this.#tail) this.#open(this.#first);
      const w = this.#tail!, s = w.s;
      const k = this.#starts.length - 1, seg = this.segments[k];
      const wasKnown = s.known;
      step(s, e, undefined);
      seg.end = e.stamp;
      if (e.kind === "checkpoint") {
        if (w.start < 1) {
          seg.start = e.stamp;
          w.start = 1;
        }
        this.#snapshots[k].push({ event: i, state: clone(s) });
        if (w.gap) {
          w.gap.to = e.stamp;
          w.gap = undefined;
        }
      } else {
        if (w.start < 2) {
          seg.start = e.stamp;
          w.start = 2;
        }
        w.max = w.max === undefined || e.stamp > w.max ? e.stamp : w.max;
        this.#traceEvent[k].push(i);
        this.#traceMax[k].push(w.max);
        this.ticks.push({ event: i, tick_seq: e.msg.tick_seq, stamp: e.stamp, segment: k + 1, known: s.known,
                          clockBack: w.lastTrace !== undefined && e.stamp < w.lastTrace });
        w.lastTrace = e.stamp;
        if (wasKnown && !s.known) {
          w.gap = { after: s.gap_after, from: e.stamp };
          this.gaps.push(w.gap);
          this.#gapAt.push(i);
        }
        const r = s.result[0];
        if (this.hasTicked && s.known && s.ticked[0] && (r === SUCCESS || r === FAILURE)) {
          this.completions.push({ stamp: e.stamp, tick_seq: e.msg.tick_seq, result: r });
          this.#doneAt.push(i);
        }
      }
    }
    this.#end = end;
    if (!this.#starts.length && end > this.#first) {
      this.#onlyInfo = true;
      this.#open(this.#first);
      this.#tail = undefined;
    }
    this.#setOrigin();
  }

  // The events before `first` left. The segments wholly before it go; the one it cuts goes on from its first
  // checkpoint left, which a walk from there reaches unknowing: the states kept after it are those of such a walk,
  // but for the counts of compared checkpoints (kept as they were, #counted taken off when read) and for what
  // the last tick ticked, which a walk from there does not know until the next trace or checkpoint that sets it.
  #dropTo(first: number): boolean {
    if (this.#onlyInfo) return false;
    const st = this.#store;
    // A _tree_info there may be the kept one, in the place of what left: nothing known of that place stays
    const cut = st.at(first).kind === "info" ? first + 1 : first;
    let j = -1;  // the last segment that starts before it
    while (j + 1 < this.#starts.length && this.#starts[j + 1] < cut) j++;
    let gone = j + 1, p = 0, q = 0;
    if (j >= 0) {
      const te = this.#traceEvent[j], sn = this.#snapshots[j];
      p = lowerBound(te, cut, self);
      q = lowerBound(sn, cut, (x) => x.event);
      const t0 = p < te.length ? te[p] : Infinity, c0 = q < sn.length ? sn[q].event : Infinity;
      if (t0 < c0) return false;  // starts at a trace: unknown up to the next checkpoint, unlike before
      if (c0 !== Infinity) gone = j;  // something of it is left
    }
    this.ticks.splice(0, lowerBound(this.ticks, cut, (t) => t.event));
    const g = lowerBound(this.#gapAt, cut, self);
    this.gaps.splice(0, g);
    this.#gapAt.splice(0, g);
    const d = lowerBound(this.#doneAt, cut, self);
    this.completions.splice(0, d);
    this.#doneAt.splice(0, d);
    if (gone) {
      for (const a of [this.#starts, this.#snapshots, this.#traceEvent, this.#traceMax, this.#counted, this.segments] as unknown[][])
        a.splice(0, gone);
      this.segments.forEach((s, k) => (s.index = k + 1));
      for (const t of this.ticks) t.segment -= gone;
      if (!this.#starts.length) this.#tail = undefined;
    }
    if (gone === j) {  // segment 0 is now what is left of the one cut
      const te = this.#traceEvent[0], mx = this.#traceMax[0], sn = this.#snapshots[0];
      te.splice(0, p);
      mx.splice(0, p);
      sn.splice(0, q);
      let m: bigint | undefined;  // the largest stamp counts from here: the same again from where it is the same
      for (let i = 0; i < te.length; i++) {
        const stamp = st.at(te[i]).stamp;
        m = m === undefined || stamp > m ? stamp : m;
        if (mx[i] === m) break;
        mx[i] = m;
      }
      this.#starts[0] = first;
      const head = sn[0], n = head.state.status.length;
      this.#counted[0] = { checked: head.state.checked, mismatched: head.state.mismatched };
      head.state.ticked = new Array(n).fill(false);
      head.state.changed = new Array(n).fill(false);
      // On from it until what the last tick ticked is set anew (a trace applied, a checkpoint met unknowing)
      const w = clone(head.state);
      const end = this.#segEnd(0);
      let same = false;
      for (let i = head.event + 1, k = 1; i < end && !same; i++) {
        const e = st.at(i);
        const was = w.known;
        step(w, e, undefined);
        if (e.kind === "checkpoint") {
          sn[k++].state = clone(w);
          same = !was;
        } else if (e.kind === "trace") {
          same = was && w.known;
        }
      }
      if (te.length) this.ticks[0].clockBack = false;
      this.segments[0].start = st.at(te.length ? te[0] : head.event).stamp;
      if (this.#starts.length === 1) {
        const t = this.#tail!;
        if (!same) t.s = w;
        t.max = mx.length ? mx[mx.length - 1] : undefined;
        t.lastTrace = te.length ? st.at(te[te.length - 1]).stamp : undefined;
        t.start = te.length ? 2 : 1;
      }
    }
    this.#infos.splice(0, lowerBound(this.#infos, first, self));
    if (st.at(first).kind === "info" && this.#infos[0] !== first) this.#infos.unshift(first);
    this.#first = first;
    return true;
  }

  // The segment a time falls in (0-based) and the event where the walk to it stops
  #locate(target: bigint | undefined): { seg: number; stop: number } {
    let seg = 0;
    // (segments[k].start is the segment's first stamp, kept by its walk)
    for (let k = 0; k < this.#starts.length; k++) if (target === undefined || this.segments[k].start <= target) seg = k;
    let stop = this.#segEnd(seg);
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
    if (!this.#starts.length) return fresh(this.box, this.block, 0n, 1, 1);
    const { seg, stop } = this.#locate(target);
    const snaps = this.#snapshots[seg];
    let lo = lowerBound(snaps, stop, (x) => x.event), hi = 0;
    const snap = lo > 0 ? snaps[lo - 1] : undefined;
    const counted = this.#counted[seg];
    const s = snap ? clone(snap.state) : fresh(this.box, this.block, this.#origin, seg + 1, this.#starts.length);
    if (!snap) {
      s.checked = counted.checked;
      s.mismatched = counted.mismatched;
    }
    for (let i = snap ? snap.event + 1 : this.#starts[seg]; i < stop; i++) step(s, this.#store.at(i), target);
    s.checked -= counted.checked;
    s.mismatched -= counted.mismatched;
    s.origin = this.#origin;
    s.segment = seg + 1;
    s.segments = this.#starts.length;
    // The tree: the last _tree_info before where the walk stopped (or the first, recorded later)
    const infos = this.#infos;
    lo = 0;
    hi = infos.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (infos[mid] < stop) lo = mid + 1;
      else hi = mid;
    }
    const at = infos.length ? this.#store.at(infos[lo > 0 ? lo - 1 : 0]) : undefined;
    const info: TreeInfoMsg | undefined = at?.kind === "info" ? at.msg : undefined;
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
      const e = this.#store.at(this.ticks[k].event);
      if (e.kind !== "trace") return false;
      for (let i = 0; i < e.msg.node.length; i++) if (e.msg.node[i] === node && e.msg.status[i] !== SKIPPED) return true;
      return false;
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
