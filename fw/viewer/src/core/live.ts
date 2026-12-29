// A running graph's live window: what was streamed to this window, kept in memory within a byte
// budget per channel and in all, read as one recording by the replay. No VS Code here.
import type { AgentStream, LiveBox, StreamChannel, StreamFrame, StreamKind, Tappable } from "./agent_stream";
import type { BtEvent, BtEventStore } from "./bt";
import type { ChannelInfo, Message } from "./mcap";
import type { ChannelIndexLike, RecordingSource } from "./replay";
import { decoderFor } from "./ros";

export const MB = 1024 * 1024;

export interface Budgets {
  channel: number; // bytes per channel (a block's trace: its three channels together)
  total: number;
}

class LiveChannel implements ChannelIndexLike {
  readonly info: ChannelInfo;
  readonly group: Group;
  readonly port: string;
  times: bigint[] = [];
  datas: Uint8Array[] = [];
  seqs: number[] = [];
  values: unknown[] = []; // decoded, for a trace's channels (the replay walks them all at every refresh)
  head = 0; // positions before it are dropped (compacted now and then)
  // Large messages (an image) kept in one buffer of the channel's budget, round and round (LiveFile.slot): where the
  // next goes from
  ring?: ArrayBuffer;
  ringPos = 0;
  constructor(info: ChannelInfo, group: Group, port: string) {
    this.info = info;
    this.group = group;
    this.port = port;
  }
  get length(): number {
    return this.times.length - this.head;
  }
  // Of the message at position p, 0 <= p < length
  timeAt(p: number): bigint {
    return this.times[this.head + p]!;
  }
  seqAt(p: number): number {
    return this.seqs[this.head + p]!;
  }
  dataAt(p: number): Uint8Array {
    return this.datas[this.head + p]!;
  }
  lastAtOrBefore(t: bigint): number {
    let lo = this.head,
      hi = this.times.length; // in arrival order; the box's clock goes forward
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (this.times[mid]! <= t) lo = mid + 1;
      else hi = mid;
    }
    return lo - 1 - this.head;
  }
  dropOldest(): number {
    const n = this.dataAt(0).length; // called only with a message to drop
    this.datas[this.head] = EMPTY;
    this.values[this.head] = undefined;
    this.head++;
    if (this.head > 4096 && this.head * 2 > this.times.length) {
      for (const a of [this.times, this.datas, this.seqs, this.values] as unknown[][]) a.splice(0, this.head);
      this.head = 0;
    }
    this.info.count = this.length;
    this.info.start = this.length ? this.timeAt(0) : undefined;
    return n;
  }
}

const EMPTY = new Uint8Array(0);

// A channel whose messages are this large keeps them in a ring (LiveFile.slot); smaller ones in arrays of their own
export const RING_MIN = 32 * 1024;

const BT_KIND: Record<string, BtEvent["kind"]> = { _trace: "trace", _checkpoint: "checkpoint", _tree_info: "info" };

// A behavior block's trace as it came, its three channels in one order: what its timeline is kept up from without
// reading the window again at every refresh (BtBlock.sync)
class TraceEvents implements BtEventStore {
  #events: BtEvent[] = [];
  #seqs: number[] = [];
  #head = 0;
  #base = 0; // the number of #events[0]
  nonInfo = 0; // how many are a trace or a checkpoint
  bad = false; // a message could not be decoded, or one left out of order: the window is to be read instead
  get first(): number {
    return this.#base + this.#head;
  }
  get end(): number {
    return this.#base + this.#events.length;
  }
  at(n: number): BtEvent {
    return this.#events[n - this.#base]!; // first <= n < end
  }
  push(e: BtEvent, seq: number) {
    this.#events.push(e);
    this.#seqs.push(seq);
    if (e.kind !== "info") this.nonInfo++;
  }
  // The message of this sequence number left the window: the oldest, or the one after a _tree_info that stays
  // (the block's last one, LiveFile's #oldest), which then stands before what is left
  drop(seq: number) {
    const h = this.#head;
    const here = this.#events[h];
    if (this.#seqs[h] !== seq) {
      if (this.#seqs[h + 1] !== seq || here?.kind !== "info") {
        this.bad = true;
        return;
      }
      if (this.#events[h + 1]!.kind !== "info") this.nonInfo--; // it has the sequence number
      this.#events[h + 1] = here;
      this.#seqs[h + 1] = this.#seqs[h]!;
    } else if (here!.kind !== "info") {
      this.nonInfo--;
    }
    this.#events[h] = undefined as never;
    this.#head++;
    if (this.#head > 4096 && this.#head * 2 > this.#events.length) {
      this.#events.splice(0, this.#head);
      this.#seqs.splice(0, this.#head);
      this.#base += this.#head;
      this.#head = 0;
    }
  }
}

interface Group {
  key: string;
  trace: boolean;
  channels: LiveChannel[];
  bytes: number;
  events?: TraceEvents; // a trace's
}

// The window as a recording (RecordingSource), all boxes of the graph in one
export class LiveFile implements RecordingSource {
  readonly path: string;
  size = 0;
  summary = false;
  truncated = false;
  error = "";
  channels = new Map<number, ChannelInfo>();
  index = new Map<number, ChannelIndexLike>();
  metadata = new Map<string, Record<string, string>>();
  attachments = [];
  start?: bigint;
  end?: bigint;
  messages = 0;
  dropped = 0; // messages that left the window (its budgets)
  #byTopic = new Map<string, LiveChannel>();
  #byId = new Map<number, LiveChannel>();
  #groups = new Map<string, Group>();
  #seq = 0;
  #ids = 0;
  #ringBytes = 0; // of all channels' rings

  constructor(
    name: string,
    private budgets: Budgets,
  ) {
    this.path = name;
  }

  channelOf(topic: string): LiveChannel | undefined {
    return this.#byTopic.get(topic);
  }

  // A streamed channel; the same topic again (a reconnect, a restarted box) goes on in the one it had
  addChannel(c: StreamChannel): LiveChannel {
    const had = this.#byTopic.get(c.topic);
    if (had) return had;
    const gkey = c.trace ? `trace:${c.box}/${c.block}` : `topic:${c.topic}`;
    let g = this.#groups.get(gkey);
    if (!g)
      this.#groups.set(
        gkey,
        (g = { key: gkey, trace: c.trace, channels: [], bytes: 0, ...(c.trace ? { events: new TraceEvents() } : {}) }),
      );
    const info: ChannelInfo = {
      id: ++this.#ids,
      topic: c.topic,
      messageEncoding: c.encoding || "cdr",
      metadata: { fw_box: c.box, fw_block: c.block, fw_port: c.port, fw_stream: c.kind },
      schemaName: c.type,
      schemaEncoding: "ros2msg",
      schemaData: c.schema ?? "",
      count: 0,
    };
    const ch = new LiveChannel(info, g, c.port);
    g.channels.push(ch);
    this.#byTopic.set(c.topic, ch);
    this.#byId.set(info.id, ch);
    this.channels.set(info.id, info);
    this.index.set(info.id, ch);
    return ch;
  }

  append(ch: LiveChannel, f: StreamFrame) {
    ch.times.push(f.logTime);
    ch.datas.push(f.data);
    ch.seqs.push(++this.#seq);
    let value: unknown;
    if (ch.group.trace) {
      try {
        value = decoderFor(ch.info)(f.data);
      } catch {
        value = undefined;
      }
    }
    ch.values.push(value);
    const kind = BT_KIND[ch.port];
    if (ch.group.events && kind) {
      const stamp = kind === "info" ? f.logTime : (value as { stamp?: bigint } | undefined)?.stamp;
      if (value === undefined || stamp === undefined) ch.group.events.bad = true;
      else ch.group.events.push({ kind, stamp, msg: value } as BtEvent, this.#seq);
    }
    ch.info.count = ch.length;
    if (ch.info.start === undefined) ch.info.start = f.logTime;
    ch.info.end = f.logTime;
    ch.group.bytes += f.data.length;
    this.size += f.data.length;
    this.messages++;
    if (this.start === undefined || f.logTime < this.start) this.start = f.logTime;
    if (this.end === undefined || f.logTime > this.end) this.end = f.logTime;
    this.#trim(ch.group);
  }

  // Where a message of the channel that comes (n bytes) is kept, before it is appended: in a large-message channel's
  // ring, what it is written over leaving the window (the oldest first, as the budget has them go); none: an array
  // of its own. In a ring nothing is allocated for each message, so a camera streamed at full rate does not make the
  // extension host's GC run (external memory: a whole-heap mark-compact every few tens of MB, FrameParser). Not a
  // trace's channels: what of them stays (its latest tree info) is not the oldest.
  slot(ch: LiveChannel, n: number): Uint8Array | undefined {
    if (ch.group.trace || n === 0 || n > this.budgets.channel) return undefined;
    if (!ch.ring) {
      if (n < RING_MIN || this.#ringBytes + this.budgets.channel > this.budgets.total) return undefined;
      ch.ring = new ArrayBuffer(this.budgets.channel);
      this.#ringBytes += ch.ring.byteLength;
    }
    const ring = ch.ring;
    // The oldest message the ring holds (an older one may be an array of its own, from before the ring)
    const first = () => {
      for (let p = 0; p < ch.length; p++) if (ch.dataAt(p).buffer === ring) return ch.dataAt(p);
      return undefined;
    };
    const before = this.messages;
    let at = (ch.ringPos + 7) & ~7; // 8-aligned: a decoder may view its arrays as Float64Array and the like
    if (at + n > ring.byteLength) {
      // Round to the beginning: what is from the last one written on is the oldest, and goes first
      for (let d = first(); d && d.byteOffset >= ch.ringPos; d = first()) this.#drop(ch);
      at = 0;
    }
    for (let d = first(); d && d.byteOffset < at + n && d.byteOffset + d.byteLength > at; d = first()) this.#drop(ch);
    ch.ringPos = at + n;
    if (this.messages !== before) this.#start();
    return new Uint8Array(ring, at, n);
  }

  // Within the budgets: a group loses its oldest; a trace then also what comes before its next checkpoint (a tree's
  // state is known from a checkpoint on), keeping its latest tree info (the nodes' names)
  #trim(g: Group) {
    let more = true;
    while (more && g.bytes > this.budgets.channel) more = this.#dropFrom(g);
    while (this.size > this.budgets.total) {
      let oldest: Group | undefined,
        seq = Infinity;
      for (const x of this.#groups.values()) {
        const c = this.#oldest(x);
        if (c && c.seqAt(0) < seq) {
          seq = c.seqAt(0);
          oldest = x;
        }
      }
      if (!oldest || !this.#dropFrom(oldest)) break;
    }
    this.#start();
  }

  #start() {
    this.start = undefined;
    for (const c of this.#byId.values())
      if (c.length && (this.start === undefined || c.timeAt(0) < this.start)) this.start = c.timeAt(0);
  }

  // The group's channel with the oldest message; a trace's latest tree info stays
  #oldest(g: Group): LiveChannel | undefined {
    let best: LiveChannel | undefined;
    for (const c of g.channels) {
      if (!c.length) continue;
      if (g.trace && c.port === "_tree_info" && c.length === 1) continue;
      if (!best || c.seqAt(0) < best.seqAt(0)) best = c;
    }
    return best;
  }

  #dropFrom(g: Group): boolean {
    const c = this.#oldest(g);
    if (!c) return false;
    this.#drop(c);
    // On to a checkpoint: a trace left before it could not be replayed (older tree infos go too)
    for (let n = this.#oldest(g); g.trace && n && n.port !== "_checkpoint"; n = this.#oldest(g)) this.#drop(n);
    return true;
  }

  #drop(c: LiveChannel) {
    if (c.group.events && BT_KIND[c.port]) c.group.events.drop(c.seqAt(0));
    const n = c.dropOldest();
    c.group.bytes -= n;
    this.size -= n;
    this.messages--;
    this.dropped++;
  }

  async message(channel: number, position: number): Promise<Message> {
    const c = this.#byId.get(channel)!;
    const at = c.timeAt(position);
    return { channel, sequence: c.seqAt(position), logTime: at, publishTime: at, data: c.dataAt(position) };
  }

  // A behavior block's trace in the order it came, kept up as the window moves; none: read it from the channels
  btEvents(box: string, block: string): (BtEventStore & { nonInfo: number }) | undefined {
    const e = this.#groups.get(`trace:${box}/${block}`)?.events;
    return e && !e.bad ? e : undefined;
  }

  value(channel: number, position: number): unknown {
    const c = this.#byId.get(channel);
    return c?.values[c.head + position];
  }

  seqOf(channel: number, position: number): number {
    return this.#byId.get(channel)!.seqAt(position);
  }

  // Per bin, by a binary search at each bin's end: the times of a channel are in arrival order, and the box's clock
  // goes forward (lastAtOrBefore). A refresh at every 500 ms read every message's time otherwise.
  density(channel: number, start: bigint, end: bigint, bins: number): number[] | undefined {
    const c = this.#byId.get(channel);
    if (!c) return undefined;
    const out = new Array(bins).fill(0);
    const span = end - start;
    if (span <= 0n || !c.length) return out;
    if (c.timeAt(0) < start || c.timeAt(c.length - 1) > end) return undefined; // not within: count each
    let before = 0;
    for (let k = 0; k < bins; k++) {
      // Bin k holds the times t with floor((t - start) * bins / span) == k, i.e. t < start + ceil((k + 1) * span / bins)
      const edge = k === bins - 1 ? end : start + (BigInt(k + 1) * span + BigInt(bins) - 1n) / BigInt(bins) - 1n;
      const upto = c.lastAtOrBefore(edge) + 1;
      out[k] = upto - before;
      before = upto;
    }
    return out;
  }

  keyOf(channel: number, position: number): string {
    const c = this.#byId.get(channel)!;
    return `${channel}:${c.seqAt(position)}`;
  }

  fileOrder(channel: number, position: number): [number, number] {
    const c = this.#byId.get(channel)!;
    return [c.seqAt(position), 0];
  }

  async attachment(): Promise<Uint8Array | undefined> {
    return undefined;
  }

  async close(): Promise<void> {}
}

export interface LiveTappable extends Tappable {
  box: string;
  pid: number;
  watched: boolean;
  error?: string;
}

// One graph's boxes, watched through the agent connection this window shares
export class LiveSession {
  readonly file: LiveFile;
  readonly graph: string;
  #stream: AgentStream;
  #ids = new Map<number, LiveChannel | null>(); // the connection's channel id -> ours (null: another graph's)
  #watching = new Map<string, { pid: number; kind: StreamKind; name: string }>();
  #byPanel = new Set<string>(); // watched for a panel, not checked by hand
  #panelTopics = new Set<string>(); // topics panels show: watched again in whichever box streams them now
  #errors = new Map<string, string>();
  #off = new Set<string>(); // traces turned off by hand: not watched again by default
  #listeners = new Set<(what: "data" | "boxes") => void>();
  #onBoxes = (b: LiveBox[]) => this.#boxes(b);
  #onChannel = (c: StreamChannel) => this.#channel(c);
  #onFrame = (f: StreamFrame) => this.#frame(f);
  #onDown = () => this.#ids.clear();
  #slot: { dispose(): void };

  constructor(stream: AgentStream, graph: string, budgets: Budgets) {
    this.#stream = stream;
    this.graph = graph;
    this.file = new LiveFile(`live:${graph}`, budgets);
    stream.on("boxes", this.#onBoxes);
    stream.on("channel", this.#onChannel);
    stream.on("frame", this.#onFrame);
    stream.on("disconnected", this.#onDown);
    // This graph's frames are written where its window keeps them (a camera's: in its channel's ring)
    this.#slot = stream.addSlot((channel, n) => {
      const ch = this.#ids.get(channel);
      return ch ? this.file.slot(ch, n) : undefined;
    });
    stream.want(this.file.path, true);
    this.#boxes(stream.boxes());
  }

  get connected(): boolean {
    return this.#stream.connected;
  }

  boxes(): LiveBox[] {
    return this.#stream.boxes().filter((b) => b.graph === this.graph);
  }

  onChange(l: (what: "data" | "boxes") => void): { dispose(): void } {
    this.#listeners.add(l);
    return { dispose: () => this.#listeners.delete(l) };
  }

  #fire(what: "data" | "boxes") {
    for (const l of this.#listeners) l(what);
  }

  static key(pid: number, kind: string, name: string) {
    return `${pid}\n${kind}\n${name}`;
  }

  tappables(): LiveTappable[] {
    const out: LiveTappable[] = [];
    for (const b of this.boxes())
      for (const t of b.tappable) {
        const k = LiveSession.key(b.pid, t.kind, t.name);
        out.push({
          ...t,
          box: b.box,
          pid: b.pid,
          watched: this.#watching.has(k),
          ...(this.#errors.has(k) ? { error: this.#errors.get(k) } : {}),
        });
      }
    return out;
  }

  // Behavior blocks' traces are watched once their boxes are there (the lanes are what a live window is for); so are
  // panels' topics, in a box that came after the panel (a restarted one has another pid: what was watched in the
  // one before is not)
  #boxes(_: LiveBox[]) {
    // When connected, prune state for boxes that have ended (kept across transient agent disconnects)
    if (this.#stream.connected) {
      const alive = new Set(this.boxes().map((b) => b.pid));
      const pidOf = (k: string) => Number(k.slice(0, k.indexOf("\n")));
      for (const [k, w] of this.#watching) if (!alive.has(w.pid)) this.#watching.delete(k);
      for (const k of this.#byPanel) if (!alive.has(pidOf(k))) this.#byPanel.delete(k);
      for (const k of this.#errors.keys()) if (!alive.has(pidOf(k))) this.#errors.delete(k);
      for (const k of this.#off) if (!alive.has(pidOf(k))) this.#off.delete(k);
    }
    for (const t of this.tappables())
      if (t.kind === "trace" && !t.watched && !t.error && !this.#off.has(LiveSession.key(t.pid, t.kind, t.name)))
        void this.watch(t.pid, t.kind, t.name, true);
    for (const topic of this.#panelTopics) {
      const t = this.#tappableOf(topic);
      if (t && !t.watched && !t.error) void this.watch(t.pid, t.kind, t.name, true, false);
    }
    this.#fire("boxes");
  }

  #tappableOf(topic: string): LiveTappable | undefined {
    const bt = (x: LiveTappable) => ["_trace", "_checkpoint", "_tree_info"].map((p) => x.topic.replace(/_trace$/, p));
    return this.tappables().find((x) => x.topic === topic || (x.kind === "trace" && bt(x).includes(topic)));
  }

  // byHand: checked in the list (kept until unchecked); else for a panel, let go when no panel shows it
  async watch(pid: number, kind: StreamKind, name: string, on: boolean, byHand = true): Promise<string | undefined> {
    const k = LiveSession.key(pid, kind, name);
    if (!on) {
      if (kind === "trace") this.#off.add(k);
      this.#byPanel.delete(k);
      if (this.#watching.delete(k)) this.#stream.unwatch(pid, kind, name);
      this.#fire("boxes");
      return undefined;
    }
    this.#off.delete(k);
    if (byHand) this.#byPanel.delete(k);
    else if (!this.#watching.has(k)) this.#byPanel.add(k);
    if (this.#watching.has(k)) return undefined;
    this.#watching.set(k, { pid, kind, name });
    this.#errors.delete(k);
    const why = await this.#stream.watch(pid, kind, name);
    if (why) {
      this.#watching.delete(k);
      this.#errors.set(k, why);
    }
    this.#fire("boxes");
    return why;
  }

  // A panel's topic: whatever of this graph's boxes streams it
  async watchTopic(topic: string): Promise<string | undefined> {
    this.#panelTopics.add(topic);
    const t = this.#tappableOf(topic);
    if (!t) return `no running box of this graph can stream ${topic}`;
    return this.watch(t.pid, t.kind, t.name, true, false);
  }

  // No panel shows the topic any more: its stream ends, if a panel began it (a trace's goes on: it is the lanes')
  releaseTopic(topic: string) {
    this.#panelTopics.delete(topic);
    const t = this.tappables().find((x) => x.topic === topic && x.kind !== "trace");
    if (t && this.#byPanel.has(LiveSession.key(t.pid, t.kind, t.name))) void this.watch(t.pid, t.kind, t.name, false);
  }

  #channel(c: StreamChannel) {
    if (!this.boxes().some((b) => b.pid === c.pid)) {
      this.#ids.set(c.id, null);
      return;
    }
    this.#ids.set(c.id, this.file.addChannel(c));
  }

  #frame(f: StreamFrame) {
    const ch = this.#ids.get(f.channel);
    if (!ch) return;
    this.file.append(ch, f);
    this.#fire("data");
  }

  dispose() {
    this.#stream.off("boxes", this.#onBoxes);
    this.#stream.off("channel", this.#onChannel);
    this.#stream.off("frame", this.#onFrame);
    this.#stream.off("disconnected", this.#onDown);
    this.#slot.dispose();
    for (const w of this.#watching.values()) this.#stream.unwatch(w.pid, w.kind, w.name);
    this.#watching.clear();
    this.#stream.want(this.file.path, false);
    this.#listeners.clear();
  }
}
