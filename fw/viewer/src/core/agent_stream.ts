// The viewer's own connection to fw_agent (§6 M9 S5-1): it only watches. JSON lines and binary frames on one socket
// (S5-7); fw_agent is not started from here: without it there is no running graph to watch. No VS Code here.
import { EventEmitter } from "node:events";
import * as net from "node:net";
import * as os from "node:os";
import * as path from "node:path";

// The same place as agent_socket_path in fw/src/agent.cpp (and the editor's agent_client.ts)
export function agentSocketPath(env: NodeJS.ProcessEnv = process.env): string {
  const uid = os.userInfo().uid;
  const dir = env.XDG_RUNTIME_DIR ? path.join(env.XDG_RUNTIME_DIR, "fw") : `/tmp/fw-${uid}`;
  return path.join(dir, "agent.sock");
}

export type StreamKind = "output" | "trace" | "key" | "resource";

export interface Tappable {
  kind: StreamKind;
  name: string;
  topic: string;
  type: string;
  period?: boolean;  // a resource: whether it has a period, so it can stream
}

export interface LiveBox {
  box: string;
  pid: number;
  graph: string;
  sha256: string;
  launch_pid: number | null;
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

const FRAME_PAYLOAD_LIMIT = 16 * 1024 * 1024;  // kStreamBudget in fw/include/fw/detail/stream_queue.hpp

type Reply = Record<string, unknown> & { ok?: boolean; error?: string };

// Splits what came into lines and frames (fw/include/fw/detail/stream_queue.hpp)
export class FrameParser {
  // What came without making a whole message, in pieces: they are joined once the message can be whole (joining
  // on every piece copies a large frame once per piece)
  #parts: Buffer[] = [];
  #size = 0;
  #need = 0;      // bytes the pending frame takes in all; 0: not known yet, or a line
  #line = false;  // the pending bytes are a line without its end
  // False: a frame's length cannot be, so nothing after it can be read (the connection is of no use any more)
  push(chunk: Buffer, line: (text: string) => void, frame: (f: StreamFrame) => void): boolean {
    let b = chunk;
    if (this.#size) {
      this.#parts.push(chunk);
      this.#size += chunk.length;
      if (this.#need ? this.#size < this.#need : this.#line && chunk.indexOf(10) < 0) return true;
      b = Buffer.concat(this.#parts, this.#size);
    }
    let off = 0;
    this.#need = 0;
    this.#line = false;
    for (;;) {
      if (off >= b.length) break;
      if (b[off] === 0) {
        if (b.length - off < 5) break;
        const len = b.readUInt32LE(off + 1);
        if (len < 12 || len - 12 > FRAME_PAYLOAD_LIMIT) return false;
        if (b.length - off < 5 + len) {
          this.#need = 5 + len;
          break;
        }
        const channel = b.readUInt32LE(off + 5);
        const logTime = b.readBigInt64LE(off + 9);
        // A copy: the frame outlives this buffer
        const data = new Uint8Array(b.subarray(off + 17, off + 5 + len));
        frame({ channel, logTime, data });
        off += 5 + len;
      } else {
        const nl = b.indexOf(10, off);
        if (nl < 0) {
          this.#line = true;
          break;
        }
        line(b.toString("utf8", off, nl));
        off = nl + 1;
      }
    }
    const rest = off ? b.subarray(off) : b;
    this.#parts = rest.length ? [rest] : [];
    this.#size = rest.length;
    return true;
  }
}

export interface AgentStreamEvents {
  connected: [];
  disconnected: [];
  boxes: [LiveBox[]];  // all of them, whenever that changes
  channel: [StreamChannel];
  frame: [StreamFrame];
}

// Connects while somebody needs it (want), again every RETRY_MS when it goes away; what is watched is asked for
// again. Not otherwise: a connection keeps fw_agent from ending when idle (§4.11)
export class AgentStream extends EventEmitter<AgentStreamEvents> {
  static RETRY_MS = 2000;
  #socket: net.Socket | null = null;
  #replies: ((r: Reply) => void)[] = [];
  #boxes = new Map<number, LiveBox>();
  #watched = new Map<string, { pid: number; kind: StreamKind; name: string; n: number }>();
  #timer: NodeJS.Timeout | undefined;
  #closed = false;
  #connecting = false;
  #wanted = new Set<string>();

  constructor(private socketPath = agentSocketPath()) {
    super();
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
    this.#connecting = true;
    const s = await new Promise<net.Socket | null>((resolve) => {
      const c = net.createConnection(this.socketPath);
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
    const parser = new FrameParser();
    s.on("data", (chunk: Buffer) => {
      if (!parser.push(chunk, (l) => this.#line(l), (f) => this.emit("frame", f))) s.destroy();  // close follows: connected again
    });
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
      this.emit("boxes", this.boxes());
    }
    for (const w of this.#watched.values()) void this.request({ op: "stream", pid: w.pid, kind: w.kind, name: w.name, on: true });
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
      this.#boxes.delete(m.pid as number);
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

  // Watching is counted: the box streams while any of this window's users watches (S5-3)
  async watch(pid: number, kind: StreamKind, name: string): Promise<string | undefined> {
    const key = `${pid}\n${kind}\n${name}`;
    const w = this.#watched.get(key);
    if (w) {
      w.n++;
      return undefined;
    }
    this.#watched.set(key, { pid, kind, name, n: 1 });
    const r = await this.request({ op: "stream", pid, kind, name, on: true });
    if (r.ok) return undefined;
    if (this.#watched.get(key)?.n === 1) this.#watched.delete(key);
    return r.error ?? "refused";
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
