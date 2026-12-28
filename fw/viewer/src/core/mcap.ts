// One mcap file, opened for random access: its summary, and per channel where each message is, without
// decompressing a chunk; a file without a summary (a .partial, or one some other tool cut short) is scanned record by
// record up to its damaged tail. Messages are read on demand through an LRU cache of decompressed chunks.
import * as fs from "node:fs/promises";
import type { McapTypes } from "@mcap/core";
import { McapByteReader, McapIndexedReader, parseMagic, parseRecord } from "@mcap/core";
import { decompress } from "./decompress";

type TypedRecord = McapTypes.TypedMcapRecord;

export interface ChannelInfo {
  id: number;
  topic: string;
  messageEncoding: string;
  metadata: Record<string, string>;
  schemaName: string;
  schemaEncoding: string;
  schemaData: string;
  count: number;
  start?: bigint; // logTime of the first and last message
  end?: bigint;
}

export interface AttachmentInfo {
  name: string;
  mediaType: string;
  logTime: bigint;
  offset: bigint; // of the Attachment record
  length: bigint;
}

export interface Message {
  channel: number;
  sequence: number;
  logTime: bigint;
  publishTime: bigint;
  data: Uint8Array;
}

// Where a message's record is: a chunk (its records decompressed) or, outside chunks, the record itself
interface Blob {
  offset: number;
  length: number;
  chunk: boolean;
}

// One channel's messages in file order
class ChannelIndex {
  logTime: BigInt64Array;
  blob: Int32Array;
  at: Uint32Array; // offset in the blob's records
  byTime: Uint32Array | undefined; // positions sorted by logTime when the file order is not
  constructor(times: bigint[], blobs: number[], ats: number[]) {
    this.logTime = BigInt64Array.from(times);
    this.blob = Int32Array.from(blobs);
    this.at = Uint32Array.from(ats);
    let sorted = true;
    for (let i = 1; i < times.length && sorted; i++) if (times[i]! < times[i - 1]!) sorted = false;
    if (!sorted)
      this.byTime = Uint32Array.from(
        times.map((_, i) => i).sort((a, b) => (times[a]! < times[b]! ? -1 : times[a]! > times[b]! ? 1 : a - b)),
      );
  }
  get length(): number {
    return this.logTime.length;
  }
  // Every position and k is in [0, length)
  timeAt(position: number): bigint {
    return this.logTime[position]!;
  }
  // The position (file order) of the k-th message by logTime
  byTimeAt(k: number): number {
    return this.byTime ? this.byTime[k]! : k;
  }
  // The position (file order) of the last message with logTime <= t, or -1
  lastAtOrBefore(t: bigint): number {
    const key = (k: number) => this.timeAt(this.byTimeAt(k));
    let lo = 0,
      hi = this.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (key(mid) <= t) lo = mid + 1;
      else hi = mid;
    }
    if (lo === 0) return -1;
    return this.byTimeAt(lo - 1);
  }
}

export interface OpenOptions {
  cacheBytes?: number; // decompressed chunks kept (default 64 MB)
  progress?: (done: number, total: number) => void;
}

const SCAN_STEP = 4 << 20;

export class McapFile {
  readonly path: string;
  size = 0;
  summary = false; // the file has a summary section (false: scanned)
  truncated = false; // the scan stopped at a damaged or cut-off tail
  error = ""; // why the scan stopped there
  channels = new Map<number, ChannelInfo>();
  index = new Map<number, ChannelIndex>();
  metadata = new Map<string, Record<string, string>>();
  attachments: AttachmentInfo[] = [];
  start?: bigint;
  end?: bigint;
  messages = 0;
  #fh: fs.FileHandle;
  #blobs: Blob[] = [];
  #cache = new Map<number, Uint8Array>();
  #cacheBytes = 0;
  #cacheLimit: number;

  private constructor(path: string, fh: fs.FileHandle, cacheBytes: number) {
    this.path = path;
    this.#fh = fh;
    this.#cacheLimit = cacheBytes;
  }

  static async open(path: string, options: OpenOptions = {}): Promise<McapFile> {
    const fh = await fs.open(path, "r");
    const f = new McapFile(path, fh, options.cacheBytes ?? 64 << 20);
    try {
      f.size = (await fh.stat()).size;
      if (!(await f.#openIndexed(options))) await f.#scan(options);
      f.#finish();
      return f;
    } catch (e) {
      await fh.close();
      throw e;
    }
  }

  async close(): Promise<void> {
    await this.#fh.close();
  }

  async #read(offset: number, length: number): Promise<Uint8Array> {
    const buf = new Uint8Array(length);
    let got = 0;
    while (got < length) {
      const { bytesRead } = await this.#fh.read(buf, got, length - got, offset + got);
      if (bytesRead === 0) break;
      got += bytesRead;
    }
    return got === length ? buf : buf.subarray(0, got);
  }

  // With a summary and message indexes: the index comes from them, no chunk is decompressed
  async #openIndexed(options: OpenOptions): Promise<boolean> {
    const readable = {
      size: async () => BigInt(this.size),
      read: async (offset: bigint, size: bigint) => this.#read(Number(offset), Number(size)),
    };
    let reader: McapIndexedReader;
    try {
      reader = await McapIndexedReader.Initialize({ readable });
    } catch {
      return false; // no summary: a cut-off file
    }
    const chunks = [...reader.chunkIndexes].sort((a, b) => (a.chunkStartOffset < b.chunkStartOffset ? -1 : 1));
    const counted = reader.statistics ? Number(reader.statistics.messageCount) : -1;
    if (chunks.length === 0 && counted !== 0) return false; // messages outside chunks: scan
    // A chunk without message indexes (a writer that left them out): scan
    if (chunks.some((c) => c.messageIndexLength === 0n && c.uncompressedSize > 0n)) return false;
    this.summary = true;
    for (const s of reader.schemasById.values()) this.#schemas.set(s.id, s);
    for (const c of reader.channelsById.values()) this.#addChannel(c);
    for await (const m of reader.readMetadata()) this.metadata.set(m.name, Object.fromEntries(m.metadata));
    for (const a of reader.attachmentIndexes)
      this.attachments.push({
        name: a.name,
        mediaType: a.mediaType,
        logTime: a.logTime,
        offset: a.offset,
        length: a.length,
      });
    const acc = new Map<number, { t: bigint[]; b: number[]; a: number[] }>();
    for (const [k, c] of chunks.entries()) {
      const blob =
        this.#blobs.push({ offset: Number(c.chunkStartOffset), length: Number(c.chunkLength), chunk: true }) - 1;
      if (c.messageIndexLength > 0n) {
        const bytes = await this.#read(Number(c.chunkStartOffset + c.chunkLength), Number(c.messageIndexLength));
        const r = new McapByteReader(new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength));
        for (let rec; (rec = parseRecord(r, false));) {
          if (rec.type !== "MessageIndex") continue;
          let e = acc.get(rec.channelId);
          if (!e) acc.set(rec.channelId, (e = { t: [], b: [], a: [] }));
          // Sorted by offset: the file order (a writer may sort the records by time)
          const recs = [...rec.records].sort((x, y) => (x[1] < y[1] ? -1 : x[1] > y[1] ? 1 : 0));
          for (const [t, off] of recs) {
            e.t.push(t);
            e.b.push(blob);
            e.a.push(Number(off));
          }
        }
      }
      options.progress?.(k + 1, chunks.length);
    }
    for (const [id, e] of acc) this.index.set(id, new ChannelIndex(e.t, e.b, e.a));
    return true;
  }

  #schemas = new Map<number, McapTypes.Schema & { id: number }>();

  #addChannel(c: McapTypes.Channel & { id: number }) {
    if (this.channels.has(c.id)) return;
    const s = this.#schemas.get(c.schemaId);
    this.channels.set(c.id, {
      id: c.id,
      topic: c.topic,
      messageEncoding: c.messageEncoding,
      metadata: Object.fromEntries(c.metadata),
      schemaName: s?.name ?? "",
      schemaEncoding: s?.encoding ?? "",
      schemaData: s ? new TextDecoder().decode(s.data) : "",
      count: 0,
    });
  }

  // No summary: every record from the start, until the end or the first one that cannot be read
  async #scan(options: OpenOptions) {
    this.summary = false;
    const acc = new Map<number, { t: bigint[]; b: number[]; a: number[] }>();
    const push = (channel: number, t: bigint, blob: number, at: number) => {
      let e = acc.get(channel);
      if (!e) acc.set(channel, (e = { t: [], b: [], a: [] }));
      e.t.push(t);
      e.b.push(blob);
      e.a.push(at);
    };
    const inner = (rec: TypedRecord, blob: number, at: number) => {
      if (rec.type === "Schema") this.#schemas.set(rec.id, rec);
      else if (rec.type === "Channel") this.#addChannel(rec);
      else if (rec.type === "Message") push(rec.channelId, rec.logTime, blob, at);
    };
    let base = 0; // file offset of buf[0]
    let buf = await this.#read(0, Math.min(SCAN_STEP, this.size));
    let reader = new McapByteReader(new DataView(buf.buffer, buf.byteOffset, buf.byteLength));
    if (!parseMagic(reader)) {
      this.truncated = true;
      this.error = "not an mcap file (no magic at its start)";
      return;
    }
    let done = false;
    while (!done) {
      const start = base + reader.offset;
      let rec: TypedRecord | undefined;
      try {
        rec = parseRecord(reader, true);
      } catch (e) {
        this.truncated = true;
        this.error = `a damaged record at byte ${start}: ${(e as Error).message}`;
        break;
      }
      if (!rec) {
        // More bytes, or the end of the file in the middle of a record
        const kept = buf.subarray(reader.offset);
        const next = base + reader.offset + kept.length;
        if (next >= this.size) {
          if (kept.length > 0) {
            this.truncated = true;
            this.error = `the file ends in the middle of a record at byte ${start}`;
          } else {
            this.truncated = true;
            this.error = "the file ends without a footer";
          }
          break;
        }
        const more = await this.#read(next, Math.max(SCAN_STEP, kept.length));
        const joined = new Uint8Array(kept.length + more.length);
        joined.set(kept);
        joined.set(more, kept.length);
        base = start;
        buf = joined;
        reader = new McapByteReader(new DataView(buf.buffer, buf.byteOffset, buf.byteLength));
        options.progress?.(base, this.size);
        continue;
      }
      const length = base + reader.offset - start;
      switch (rec.type) {
        case "Chunk": {
          let records: Uint8Array;
          try {
            records = decompress(rec.compression, rec.records, Number(rec.uncompressedSize));
          } catch (e) {
            this.truncated = true;
            this.error = `a chunk at byte ${start} cannot be decompressed: ${(e as Error).message}`;
            done = true;
            break;
          }
          const blob = this.#blobs.push({ offset: start, length, chunk: true }) - 1;
          const r = new McapByteReader(new DataView(records.buffer, records.byteOffset, records.byteLength));
          // A damaged record inside the chunk ends the scan there, as damage outside one does: what came before it
          // is still read, and the file is told as cut short
          try {
            for (;;) {
              const at = r.offset;
              const x = parseRecord(r, false);
              if (!x) break;
              inner(x, blob, at);
            }
          } catch (e) {
            this.truncated = true;
            this.error = `a record in the chunk at byte ${start} cannot be read: ${(e as Error).message}`;
            done = true;
          }
          break;
        }
        case "Message": {
          const blob = this.#blobs.push({ offset: start, length, chunk: false }) - 1;
          push(rec.channelId, rec.logTime, blob, 0);
          break;
        }
        case "Metadata":
          this.metadata.set(rec.name, Object.fromEntries(rec.metadata));
          break;
        case "Attachment":
          this.attachments.push({
            name: rec.name,
            mediaType: rec.mediaType,
            logTime: rec.logTime,
            offset: BigInt(start),
            length: BigInt(length),
          });
          break;
        case "DataEnd":
        case "Footer":
          done = true; // a summary that the indexed open could not use: what the data section held is enough
          break;
        default:
          inner(rec, -1, 0);
      }
    }
    for (const [id, e] of acc) this.index.set(id, new ChannelIndex(e.t, e.b, e.a));
  }

  #finish() {
    for (const [id, ix] of this.index) {
      const c = this.channels.get(id);
      if (!c || ix.length === 0) continue;
      c.count = ix.length;
      const first = ix.timeAt(ix.byTimeAt(0));
      const last = ix.timeAt(ix.byTimeAt(ix.length - 1));
      c.start = first;
      c.end = last;
      this.messages += ix.length;
      if (this.start === undefined || first < this.start) this.start = first;
      if (this.end === undefined || last > this.end) this.end = last;
    }
  }

  // The records of a blob: a chunk decompressed (cached), or the message record itself
  async #records(blob: number): Promise<Uint8Array> {
    const hit = this.#cache.get(blob);
    if (hit) {
      this.#cache.delete(blob); // most recently used last
      this.#cache.set(blob, hit);
      return hit;
    }
    const b = this.#blobs[blob]!; // a blob an index has
    const bytes = await this.#read(b.offset, b.length);
    let records = bytes;
    if (b.chunk) {
      const r = new McapByteReader(new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength));
      const rec = parseRecord(r, false);
      if (!rec || rec.type !== "Chunk") throw new Error(`${this.path}: no chunk at byte ${b.offset}`);
      records = decompress(rec.compression, rec.records, Number(rec.uncompressedSize));
    }
    // Two reads of the same blob at once (a panel and the timeline) each decompress it: the second replaces the
    // first, and only its bytes count, or the count would grow for good and the cache keep less and less
    const was = this.#cache.get(blob);
    if (was) {
      this.#cache.delete(blob);
      this.#cacheBytes -= was.byteLength;
    }
    this.#cache.set(blob, records);
    this.#cacheBytes += records.byteLength;
    for (const [k, v] of this.#cache) {
      if (this.#cacheBytes <= this.#cacheLimit || this.#cache.size <= 1) break;
      this.#cache.delete(k);
      this.#cacheBytes -= v.byteLength;
    }
    return records;
  }

  get cachedBytes(): number {
    return this.#cacheBytes;
  }

  // The message at a position of a channel's index
  async message(channel: number, position: number): Promise<Message> {
    const ix = this.index.get(channel);
    if (!ix || position < 0 || position >= ix.length)
      throw new Error(`${this.path}: no message ${position} on channel ${channel}`);
    const records = await this.#records(ix.blob[position]!);
    const r = new McapByteReader(new DataView(records.buffer, records.byteOffset, records.byteLength), ix.at[position]);
    const rec = parseRecord(r, false);
    if (!rec || rec.type !== "Message")
      throw new Error(`${this.path}: no message record where the index points (channel ${channel})`);
    return {
      channel: rec.channelId,
      sequence: rec.sequence,
      logTime: rec.logTime,
      publishTime: rec.publishTime,
      data: rec.data,
    };
  }

  // The file-order key of a message: comparing two keys compares where the messages are in the file
  fileOrder(channel: number, position: number): [number, number] {
    const ix = this.index.get(channel)!;
    return [this.#blobs[ix.blob[position]!]!.offset, ix.at[position]!];
  }

  async attachment(name: string): Promise<Uint8Array | undefined> {
    const a = this.attachments.find((x) => x.name === name);
    if (!a) return undefined;
    const bytes = await this.#read(Number(a.offset), Number(a.length));
    const r = new McapByteReader(new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength));
    const rec = parseRecord(r, false);
    return rec && rec.type === "Attachment" ? rec.data : undefined;
  }
}

// The head of a file, for a listing: the summary when it has one, else the records before the first chunk or message
export interface FileSummary {
  path: string;
  size: number;
  summary: boolean;
  run?: Record<string, string>;
  start?: bigint;
  end?: bigint;
  messages?: number;
  attachments: string[];
  error?: string;
}

export async function readSummary(path: string): Promise<FileSummary> {
  const fh = await fs.open(path, "r");
  try {
    const size = (await fh.stat()).size;
    const read = async (offset: number, length: number) => {
      const buf = new Uint8Array(length);
      const { bytesRead } = await fh.read(buf, 0, length, offset);
      return buf.subarray(0, bytesRead);
    };
    const out: FileSummary = { path, size, summary: false, attachments: [] };
    try {
      const reader = await McapIndexedReader.Initialize({
        readable: { size: async () => BigInt(size), read: async (o: bigint, n: bigint) => read(Number(o), Number(n)) },
      });
      out.summary = true;
      for await (const m of reader.readMetadata({ name: "fw_run" })) out.run = Object.fromEntries(m.metadata);
      out.attachments = reader.attachmentIndexes.map((a) => a.name);
      if (reader.statistics) {
        out.messages = Number(reader.statistics.messageCount);
        if (out.messages > 0) {
          out.start = reader.statistics.messageStartTime;
          out.end = reader.statistics.messageEndTime;
        }
      }
      return out;
    } catch {
      // no summary
    }
    const head = await read(0, Math.min(size, 1 << 20));
    const r = new McapByteReader(new DataView(head.buffer, head.byteOffset, head.byteLength));
    if (!parseMagic(r)) {
      out.error = "not an mcap file";
      return out;
    }
    for (;;) {
      let rec: TypedRecord | undefined;
      try {
        rec = parseRecord(r, false);
      } catch {
        break;
      }
      if (!rec || rec.type === "Chunk" || rec.type === "Message") break;
      if (rec.type === "Metadata" && rec.name === "fw_run") out.run = Object.fromEntries(rec.metadata);
      else if (rec.type === "Attachment") out.attachments.push(rec.name);
    }
    return out;
  } finally {
    await fh.close();
  }
}
