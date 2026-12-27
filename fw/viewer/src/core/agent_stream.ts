// The viewer's own connection to fw_agent: it only watches. JSON lines and binary frames on one socket
//; fw_agent is not started from here: without it there is no running graph to watch. No VS Code here.
import { EventEmitter } from "node:events";
import * as net from "node:net";
import { agentDirProblem, agentSocketPath } from "../../../shared/agent_socket";

export type StreamKind = "output" | "trace" | "key" | "resource";

export interface Tappable {
  kind: StreamKind;
  name: string;
  topic: string;
  type: string;
  period?: boolean; // a resource: whether it has a period, so it can stream
}

export interface LiveBox {
  box: string;
  pid: number;
  graph: string;
  sha256: string;
  launch_pid: number | null;
  session?: string; // the folder it records to; none or empty: not told
  tappable: Tappable[];
}

export interface StreamChannel {
  id: number;
  box: string;
  pid: number;
  kind: StreamKind;
  name: string;
  trace: boolean;
  block: string;
  port: string;
  topic: string;
  type: string;
  schema: string;
  encoding: string;
}

export interface StreamFrame {
  channel: number;
  logTime: bigint;
  data: Uint8Array;
}

const FRAME_PAYLOAD_LIMIT = 16 * 1024 * 1024; // kStreamBudget in fw/include/fw/detail/stream_queue.hpp
const READ_BYTES = 1 << 20; // what one read of the connection takes at most

type Reply = Record<string, unknown> & { ok?: boolean; error?: string };

// Where a frame's data is to be kept, asked once its length is known (n bytes, exactly); none: an array of its own
export type FrameSlot = (channel: number, n: number) => Uint8Array | undefined;

// Splits what came into lines and frames (fw/include/fw/detail/stream_queue.hpp). A frame's data is copied, as its
// pieces come, into where it is kept (slot): nothing of what was read is kept, so the socket may read every time
// into the same buffer (AgentStream), and a large frame (a camera's image) is neither joined from its pieces nor
// copied out of them into an array of its own. What is allocated at a camera's rate is what the extension host's GC
// runs after: external memory, a whole-heap mark-compact every few tens of MB (60% of a core for two 20 Hz cameras).
export class FrameParser {
  #head = Buffer.alloc(17); // a frame's header: 0, its length, channel, logTime
  #headN = 0; // bytes of it that came; 0: not in one
  #data: Uint8Array | null = null; // the data of the frame that comes, and how much of it came
  #at = 0;
  #channel = 0;
  #logTime = 0n;
  #line: Buffer[] = []; // a line that came without its end, in pieces (copied: what was read is not kept)

  constructor(private slot?: FrameSlot) {}

  // False: a frame's length cannot be, so nothing after it can be read (the connection is of no use any more)
  push(chunk: Buffer, line: (text: string) => void, frame: (f: StreamFrame) => void): boolean {
    const n = chunk.length;
    let i = 0;
    while (i < n) {
      if (this.#data) {
        const k = Math.min(n - i, this.#data.length - this.#at);
        this.#data.set(chunk.subarray(i, i + k), this.#at);
        this.#at += k;
        i += k;
        if (this.#at === this.#data.length) this.#emit(frame);
      } else if (this.#headN || (!this.#line.length && chunk[i] === 0)) {
        const was = this.#headN,
          k = Math.min(n - i, 17 - was);
        chunk.copy(this.#head, was, i, i + k);
        this.#headN += k;
        i += k;
        if (this.#headN < 5) continue;
        const len = this.#head.readUInt32LE(1);
        if (len < 12 || len - 12 > FRAME_PAYLOAD_LIMIT) return false;
        if (this.#headN < 17) continue;
        this.#headN = 0;
        this.#channel = this.#head.readUInt32LE(5);
        this.#logTime = this.#head.readBigInt64LE(9);
        const size = len - 12,
          kept = this.slot?.(this.#channel, size);
        this.#data = kept && kept.length === size ? kept : new Uint8Array(size);
        this.#at = 0;
        if (!size) this.#emit(frame);
      } else {
        const nl = chunk.indexOf(10, i);
        if (nl < 0) {
          this.#line.push(Buffer.from(chunk.subarray(i)));
          break;
        }
        const text = this.#line.length
          ? Buffer.concat([...this.#line, chunk.subarray(i, nl)]).toString("utf8")
          : chunk.toString("utf8", i, nl);
        this.#line = [];
        i = nl + 1;
        line(text);
      }
    }
    return true;
  }

  #emit(frame: (f: StreamFrame) => void) {
    const data = this.#data!;
    this.#data = null;
    frame({ channel: this.#channel, logTime: this.#logTime, data });
  }
}

export interface AgentStreamEvents {
  connected: [];
  disconnected: [];
  boxes: [LiveBox[]]; // all of them, whenever that changes
  channel: [StreamChannel];
  frame: [StreamFrame];
}

// Connects while somebody needs it (want), again every RETRY_MS when it goes away; what is watched is asked for
// again. Not otherwise: a connection keeps fw_agent from ending when idle
export class AgentStream extends EventEmitter<AgentStreamEvents> {
  static RETRY_MS = 2000;
  #socket: net.Socket | null = null;
  #replies: ((r: Reply) => void)[] = [];
  #boxes = new Map<number, LiveBox>();
  #watched = new Map<
    string,
    { pid: number; kind: StreamKind; name: string; n: number; ready: Promise<string | undefined> }
  >();
  #timer: NodeJS.Timeout | undefined;
  #closed = false;
  #connecting = false;
  #wanted = new Set<string>();
  #slots = new Set<FrameSlot>();

  constructor(private socketPath = agentSocketPath()) {
    super();
  }

  // Where frames are kept (a live window's channels, LiveFile.slot): asked in turn as each frame begins; none that
  // takes it: an array of its own
  addSlot(slot: FrameSlot): { dispose(): void } {
    this.#slots.add(slot);
    return { dispose: () => this.#slots.delete(slot) };
  }

  #slot(channel: number, n: number): Uint8Array | undefined {
    for (const s of this.#slots) {
      const d = s(channel, n);
      if (d) return d;
    }
    return undefined;
  }

  // Who needs the connection now (the Live view open, a live window); none: it closes
  want(who: string, on: boolean) {
    if (on) this.#wanted.add(who);
    else this.#wanted.delete(who);
    if (this.#wanted.size) void this.#connect();
    else {
      if (this.#timer) clearTimeout(this.#timer);
      this.#timer = undefined;
      this.#socket?.destroy();
    }
  }

  get connected(): boolean {
    return this.#socket !== null;
  }

  boxes(): LiveBox[] {
    return [...this.#boxes.values()];
  }

  async #connect(): Promise<void> {
    if (this.#closed || this.#socket || this.#connecting || !this.#wanted.size) return;
    // Not into a folder another user made: what answers there is not our agent (it is started by the editor or a box)
    if (agentDirProblem(this.socketPath, false) !== undefined) {
      this.#later();
      return;
    }
    this.#connecting = true;
    // Read every time into the same buffer (the parser keeps nothing of it): reading a camera's frames into a new
    // one each time was half of what the extension host's GC ran after (FrameParser)
    const parser = new FrameParser((channel, n) => this.#slot(channel, n));
    const read = Buffer.allocUnsafeSlow(READ_BYTES);
    const s = await new Promise<net.Socket | null>((resolve) => {
      const c = net.createConnection({
        path: this.socketPath,
        onread: {
          buffer: read,
          callback: (n: number, b: Uint8Array) => {
            if (
              !parser.push(
                (b as Buffer).subarray(0, n),
                (l) => this.#line(l),
                (f) => this.emit("frame", f),
              )
            )
              c.destroy(); // close follows: connected again
            return true;
          },
        },
      });
      c.once("connect", () => resolve(c));
      c.once("error", () => resolve(null));
    });
    this.#connecting = false;
    if (!s || this.#closed || !this.#wanted.size) {
      s?.destroy();
      this.#later();
      return;
    }
    this.#socket = s;
    s.on("error", () => s.destroy());
    s.on("close", () => {
      if (this.#socket !== s) return;
      this.#socket = null;
      for (const r of this.#replies.splice(0)) r({ ok: false, error: "the connection to fw_agent closed" });
      this.#boxes.clear();
      this.emit("boxes", []);
      this.emit("disconnected");
      this.#later();
    });
    this.emit("connected");
    const r = await this.request({ op: "subscribe" });
    if (Array.isArray(r.boxes)) {
      this.#boxes.clear();
      for (const b of r.boxes as LiveBox[]) this.#boxes.set(b.pid, { ...b, tappable: b.tappable ?? [] });
      // Prune streams for PIDs that died while disconnected so dead boxes are never re-requested
      for (const [k, w] of this.#watched) if (!this.#boxes.has(w.pid)) this.#watched.delete(k);
      this.emit("boxes", this.boxes());
    }
    for (const w of this.#watched.values())
      void this.request({ op: "stream", pid: w.pid, kind: w.kind, name: w.name, on: true });
  }

  #later() {
    if (this.#closed || this.#timer || !this.#wanted.size) return;
    this.#timer = setTimeout(() => {
      this.#timer = undefined;
      void this.#connect();
    }, AgentStream.RETRY_MS);
  }

  #line(text: string) {
    let m: Record<string, unknown>;
    try {
      m = JSON.parse(text);
    } catch {
      return;
    }
    const op = m.op as string | undefined;
    if (!op) {
      this.#replies.shift()?.(m as Reply);
      return;
    }
    if (op === "channel") this.emit("channel", m as unknown as StreamChannel);
    else if (op === "box_up") {
      const b = m.info as LiveBox;
      this.#boxes.set(b.pid, { ...b, tappable: b.tappable ?? [] });
      // Its watchers' streams are gone with its old connection (a link that came back)
      for (const w of this.#watched.values())
        if (w.pid === b.pid) void this.request({ op: "stream", pid: w.pid, kind: w.kind, name: w.name, on: true });
      this.emit("boxes", this.boxes());
    } else if (op === "box_down") {
      const pid = m.pid as number;
      this.#boxes.delete(pid);
      for (const [k, w] of this.#watched) if (w.pid === pid) this.#watched.delete(k);
      this.emit("boxes", this.boxes());
    } else if (op === "tappable") {
      const b = this.#boxes.get(m.pid as number);
      if (b) {
        b.tappable = m.items as Tappable[];
        this.emit("boxes", this.boxes());
      }
    }
  }

  request(m: Record<string, unknown>): Promise<Reply> {
    const s = this.#socket;
    if (!s) return Promise.resolve({ ok: false, error: "fw_agent is not running" });
    return new Promise((resolve) => {
      this.#replies.push(resolve);
      s.write(`${JSON.stringify(m)}\n`);
    });
  }

  // Watching is counted: the box streams while any of this window's users watches
  async watch(pid: number, kind: StreamKind, name: string): Promise<string | undefined> {
    const key = `${pid}\n${kind}\n${name}`;
    const w = this.#watched.get(key);
    if (w) {
      // the box was asked already: its answer is this one's too (it may not have come yet)
      w.n++;
      return w.ready;
    }
    const entry = { pid, kind, name, n: 1, ready: Promise.resolve<string | undefined>(undefined) };
    entry.ready = this.request({ op: "stream", pid, kind, name, on: true }).then((r) => {
      if (r.ok) return undefined;
      // Refused: nobody watches it, those who asked meanwhile included (each is told, and none unwatches); kept, it
      // would count them for good and never ask again
      if (this.#watched.get(key) === entry) this.#watched.delete(key);
      return r.error ?? "refused";
    });
    this.#watched.set(key, entry);
    return entry.ready;
  }

  unwatch(pid: number, kind: StreamKind, name: string) {
    const key = `${pid}\n${kind}\n${name}`;
    const w = this.#watched.get(key);
    if (!w || --w.n > 0) return;
    this.#watched.delete(key);
    void this.request({ op: "stream", pid, kind, name, on: false });
  }

  close() {
    this.#closed = true;
    if (this.#timer) clearTimeout(this.#timer);
    this.#socket?.destroy();
    this.#socket = null;
  }
}
