// A replay (§6 M9 S2-5): a set of recordings opened together, their behavior blocks, and one time cursor
import { BtBlock, completionsFrom, type BtEvent, type BtEventStore, type Completion } from "./bt";
import { decompressReady } from "./decompress";
import { McapFile, type AttachmentInfo, type ChannelInfo, type Message } from "./mcap";
import { decoderFor, hasField } from "./ros";

// What a replay reads: an mcap file, or the live window of a running graph (§6 M9 S5-2)
export interface ChannelIndexLike {
  readonly length: number;
  timeAt(position: number): bigint;
  lastAtOrBefore(t: bigint): number;  // a position, -1: none
}

export interface RecordingSource {
  readonly path: string;
  size: number;
  summary: boolean;
  truncated: boolean;
  error: string;
  channels: Map<number, ChannelInfo>;
  index: Map<number, ChannelIndexLike>;
  metadata: Map<string, Record<string, string>>;
  attachments: AttachmentInfo[];
  start?: bigint;
  end?: bigint;
  messages: number;
  message(channel: number, position: number): Promise<Message>;
  fileOrder(channel: number, position: number): [number, number];
  attachment(name: string): Promise<Uint8Array | undefined>;
  close(): Promise<void>;
  value?(channel: number, position: number): unknown;  // already decoded, if it keeps that
  keyOf?(channel: number, position: number): string;  // which message it is, while positions move
  // Its arrival number, growing along a channel (a live window): what came since is told from what was there
  seqOf?(channel: number, position: number): number;
  // Messages per bin over [start, end], when the source can count them without reading each (a live window)
  density?(channel: number, start: bigint, end: bigint, bins: number): number[] | undefined;
  // A behavior block's _tree_info, _trace and _checkpoint messages in file order, kept up while the source moves
  // (nonInfo: how many are not a _tree_info); none: they are read from the channels
  btEvents?(box: string, block: string): (BtEventStore & { nonInfo: number }) | undefined;
}

export interface ReplayBlock {
  id: string;  // box/block, with #2, #3 ... when another file has the same block (a restart)
  file: RecordingSource;
  bt: BtBlock;
  completions: Completion[];  // the root's: from ticked, else from the status tap, else none (S2-7)
  completionSource: "ticked" | "status" | "none";
}

export interface ReplayChannel {
  file: RecordingSource;
  info: ChannelInfo;
}

const SUFFIX: Record<string, BtEvent["kind"]> = { _trace: "trace", _checkpoint: "checkpoint", _tree_info: "info" };

function blockOf(c: ChannelInfo): { box: string; block: string; port: string } {
  const parts = c.topic.split("/");  // /fw/tap/<box>/<block>/<port>
  return {
    box: c.metadata.fw_box ?? parts[3] ?? "",
    block: c.metadata.fw_block ?? parts[parts.length - 2] ?? "",
    port: c.metadata.fw_port ?? parts[parts.length - 1] ?? "",
  };
}

// kept: the blocks made of a source's own events (btEvents) at the last load, by box/block: brought up to date
// rather than made again
async function loadBlocks(file: RecordingSource, kept: Map<string, BtBlock>): Promise<{ box: string; block: string; bt: BtBlock; completions: Completion[]; source: ReplayBlock["completionSource"] }[]> {
  const groups = new Map<string, { box: string; block: string; channels: ChannelInfo[]; status?: ChannelInfo }>();
  for (const c of file.channels.values()) {
    const b = blockOf(c);
    const kind = SUFFIX[b.port];
    const key = `${b.box}/${b.block}`;
    if (!kind && b.port !== "status") continue;
    let g = groups.get(key);
    if (!g) groups.set(key, (g = { box: b.box, block: b.block, channels: [] }));
    if (kind) g.channels.push(c);
    else if (c.schemaName === "fw_msgs/msg/BtStatus") g.status = c;
  }
  const out = [];
  const was = new Map(kept);
  kept.clear();
  for (const [key, g] of groups) {
    const trace = g.channels.find((c) => blockOf(c).port === "_trace");
    const ticked = trace ? hasField(trace, "ticked") : false;
    const store = file.btEvents?.(g.box, g.block);
    if (store && (ticked || !g.status)) {
      if (!store.nonInfo) continue;
      let bt = was.get(key);
      if (!bt || bt.hasTicked !== ticked || !bt.sync(store)) bt = new BtBlock(g.box, g.block, store, ticked);
      kept.set(key, bt);
      out.push({ box: g.box, block: g.block, bt, completions: bt.completions, source: (ticked ? "ticked" : "none") as ReplayBlock["completionSource"] });
      continue;
    }
    const items: { order: [number, number]; kind: BtEvent["kind"]; channel: ChannelInfo; position: number }[] = [];
    for (const c of g.channels) {
      const n = file.index.get(c.id)?.length ?? 0;
      for (let p = 0; p < n; p++) items.push({ order: file.fileOrder(c.id, p), kind: SUFFIX[blockOf(c).port], channel: c, position: p });
    }
    if (!items.some((x) => x.kind !== "info")) continue;
    items.sort((a, b) => a.order[0] - b.order[0] || a.order[1] - b.order[1]);
    const events: BtEvent[] = [];
    for (const it of items) {
      const m = await file.message(it.channel.id, it.position);
      const msg = (file.value?.(it.channel.id, it.position) ?? decoderFor(it.channel)(m.data)) as never;
      const stamp = it.kind === "info" ? m.publishTime : (msg as { stamp: bigint }).stamp;
      events.push({ kind: it.kind, stamp, msg } as BtEvent);
    }
    const bt = new BtBlock(g.box, g.block, events, ticked);
    let completions = bt.completions, source: ReplayBlock["completionSource"] = ticked ? "ticked" : "none";
    if (!ticked && g.status) {
      const st = [];
      const n = file.index.get(g.status.id)?.length ?? 0;
      for (let p = 0; p < n; p++) {
        const m = await file.message(g.status.id, p);
        const v = decoderFor(g.status)(m.data) as { result: number; tick_seq: bigint };
        st.push({ stamp: m.publishTime, result: v.result, tick_seq: v.tick_seq });
      }
      completions = completionsFrom(st);
      source = "status";
    }
    out.push({ box: g.box, block: g.block, bt, completions, source });
  }
  return out;
}

export class Replay {
  readonly files: RecordingSource[];
  readonly blocks: ReplayBlock[] = [];
  readonly errors: string[] = [];  // per file: why it could not be read, or where its scan stopped
  start = 0n;  // of all the files' messages
  end = 0n;
  #cursor = 0n;
  #listeners = new Set<(t: bigint) => void>();
  #kept = new Map<RecordingSource, Map<string, BtBlock>>();  // see loadBlocks

  private constructor(files: RecordingSource[]) {
    this.files = files;
  }

  static async open(paths: string[], progress?: (path: string, done: number, total: number) => void): Promise<Replay> {
    await decompressReady();
    const files: McapFile[] = [];
    const errors: string[] = [];
    for (const p of paths) {
      try {
        files.push(await McapFile.open(p, { progress: (d, t) => progress?.(p, d, t) }));
      } catch (e) {
        errors.push(`${p}: ${(e as Error).message}`);
      }
    }
    return Replay.fromFiles(files, errors);
  }

  // Files already open (and owned by the replay from now on); errors: those that could not be opened
  static async fromFiles(files: RecordingSource[], errors: string[] = []): Promise<Replay> {
    const r = new Replay(files);
    r.errors.push(...errors);
    await r.#load();
    r.#cursor = r.start;
    return r;
  }

  // Again from the sources (a live window that moved, S5-5); the cursor stays where it is, within the new range
  async refresh(): Promise<void> {
    this.blocks.splice(0);
    this.errors.splice(0);
    await this.#load();
    const c = this.#cursor;
    this.#cursor = c < this.start ? this.start : c > this.end ? this.end : c;
  }

  async #load() {
    const r = this;
    const files = this.files;
    const seen = new Map<string, number>();
    for (const f of files) {
      if (f.truncated) r.errors.push(`${f.path}: read up to where it is cut off (${f.error})`);
      try {
        let kept = this.#kept.get(f);
        if (!kept) this.#kept.set(f, (kept = new Map()));
        for (const b of await loadBlocks(f, kept)) {
          const base = `${b.box}/${b.block}`;
          const n = (seen.get(base) ?? 0) + 1;
          seen.set(base, n);
          r.blocks.push({ id: n > 1 ? `${base}#${n}` : base, file: f, bt: b.bt, completions: b.completions, completionSource: b.source });
        }
      } catch (e) {
        r.errors.push(`${f.path}: the behavior tree trace cannot be read: ${(e as Error).message}`);
      }
    }
    const times: bigint[] = [];
    for (const f of files) {
      if (f.start !== undefined) times.push(f.start);
      if (f.end !== undefined) times.push(f.end);
    }
    // A tree's stamps may lie outside the logTimes of other channels (S2-6): the axis covers both
    for (const b of r.blocks)
      for (const s of b.bt.segments) times.push(s.start, s.end);
    if (times.length) {
      r.start = times.reduce((a, b) => (b < a ? b : a));
      r.end = times.reduce((a, b) => (b > a ? b : a));
    }
  }

  async close(): Promise<void> {
    await Promise.all(this.files.map((f) => f.close()));
  }

  get cursor(): bigint {
    return this.#cursor;
  }

  setCursor(t: bigint): void {
    const c = t < this.start ? this.start : t > this.end ? this.end : t;
    if (c === this.#cursor) return;
    this.#cursor = c;
    for (const l of this.#listeners) l(c);
  }

  onCursor(listener: (t: bigint) => void): { dispose(): void } {
    this.#listeners.add(listener);
    return { dispose: () => this.#listeners.delete(listener) };
  }

  block(id: string): ReplayBlock | undefined {
    return this.blocks.find((b) => b.id === id);
  }

  // From the cursor: a block's next or previous tick (S2-6), root completion (S2-7)
  stepFrom(id: string, dir: 1 | -1): bigint | undefined {
    return this.block(id)?.bt.stepFrom(this.#cursor, dir);
  }

  completionFrom(id: string, dir: 1 | -1): bigint | undefined {
    const c = this.block(id)?.completions ?? [];
    const t = this.#cursor;
    // In file order, not by stamp: a clock that went back leaves the stamps unsorted, so no binary search
    if (dir > 0) return c.find((x) => x.stamp > t)?.stamp;
    for (let i = c.length - 1; i >= 0; i--) if (c[i].stamp < t) return c[i].stamp;
    return undefined;
  }

  channels(): ReplayChannel[] {
    const out: ReplayChannel[] = [];
    for (const f of this.files) for (const info of f.channels.values()) out.push({ file: f, info });
    return out;
  }

  // The last message on a topic at or before a time, over every file (D3), decoded; none: not recorded then
  async readChannel(topic: string, t: bigint): Promise<{ logTime: bigint; publishTime: bigint; value: unknown; file: string } | undefined> {
    const m = await this.messageAt(topic, t);
    return m && { logTime: m.logTime, publishTime: m.publishTime, value: m.value, file: m.file };
  }

  // The same, with which message it is (key: the same message, the same key) and its channel's type (§6 M9 S4)
  async messageAt(topic: string, t: bigint): Promise<{ key: string; logTime: bigint; publishTime: bigint; value: unknown; file: string; type: string } | undefined> {
    let best: { f: RecordingSource; c: ChannelInfo; p: number; time: bigint } | undefined;
    for (const f of this.files)
      for (const c of f.channels.values()) {
        if (c.topic !== topic) continue;
        const ix = f.index.get(c.id);
        const p = ix ? ix.lastAtOrBefore(t) : -1;
        if (p >= 0 && (!best || ix!.timeAt(p) > best.time)) best = { f, c, p, time: ix!.timeAt(p) };
      }
    if (!best) return undefined;
    const m = await best.f.message(best.c.id, best.p);
    const key = best.f.keyOf?.(best.c.id, best.p) ?? `${best.c.id}:${best.p}`;
    return { key: `${this.files.indexOf(best.f)}:${key}`, logTime: m.logTime, publishTime: m.publishTime,
             value: best.f.value?.(best.c.id, best.p) ?? decoderFor(best.c)(m.data), file: best.f.path, type: best.c.schemaName };
  }

  // The type of a topic's channel (the first file's that has it); undefined: not recorded
  topicType(topic: string): string | undefined {
    for (const f of this.files) for (const c of f.channels.values()) if (c.topic === topic) return c.schemaName;
    return undefined;
  }

  // Every message on a topic over all the files, in logTime order (S4-4: a curve's whole channel); a decoder's error
  // is thrown before the first message. progress: messages done, of all.
  async eachMessage(topic: string, fn: (logTime: bigint, value: unknown) => void, progress?: (done: number, total: number) => void): Promise<void> {
    const all: { time: bigint; f: RecordingSource; c: ChannelInfo; p: number }[] = [];
    for (const f of this.files)
      for (const c of f.channels.values()) {
        if (c.topic !== topic) continue;
        decoderFor(c);
        const ix = f.index.get(c.id);
        for (let p = 0; ix && p < ix.length; p++) all.push({ time: ix.timeAt(p), f, c, p });
      }
    all.sort((a, b) => (a.time < b.time ? -1 : a.time > b.time ? 1 : 0));
    for (let i = 0; i < all.length; i++) {
      const x = all[i];
      const m = await x.f.message(x.c.id, x.p);
      fn(m.logTime, x.f.value?.(x.c.id, x.p) ?? decoderFor(x.c)(m.data));
      if (progress && (i % 2000 === 1999 || i === all.length - 1)) progress(i + 1, all.length);
    }
  }

  // Messages per bin over [start, end] (the density shown under each channel, S2-5)
  density(file: RecordingSource, channel: number, bins: number): number[] {
    const quick = file.density?.(channel, this.start, this.end, bins);
    if (quick) return quick;
    const out = new Array(bins).fill(0);
    const ix = file.index.get(channel);
    const span = this.end - this.start;
    if (!ix || span <= 0n) return out;
    for (let i = 0; i < ix.length; i++) {
      const k = Number(((ix.timeAt(i) - this.start) * BigInt(bins)) / span);
      out[Math.min(bins - 1, Math.max(0, k))]++;
    }
    return out;
  }

  async attachment(path: string, name: string): Promise<Uint8Array | undefined> {
    return this.files.find((f) => f.path === path)?.attachment(name);
  }
}
