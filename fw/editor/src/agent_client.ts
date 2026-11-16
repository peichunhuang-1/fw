// The extension host's one connection to fw_agent (§4.11): one JSON message per line. Replies come in the order of the
// requests and have no op; what is pushed has one. Started when it does not answer, connected again when it goes away.
import { spawn } from "node:child_process";
import * as fs from "node:fs";
import * as net from "node:net";
import * as path from "node:path";

const RETRY_MS = 1000;
const LISTEN_WAIT_MS = 3000;
const CRASH_LIMIT = 50;  // as many as the agent keeps

export interface BoxInfo {
  box: string;
  pid: number;
  graph: string;      // absolute
  sha256: string;     // of its text when the box read it
  launch_pid: number | null;  // the fw launch that started it; none when something else did
}

// A box whose connection ended without goodbye (§4.9): that is all the agent can see of it
export interface CrashRecord {
  box: string;
  pid: number;
  graph: string;  // absolute; empty when the box did not say
  time: number;   // seconds since the epoch, when the agent saw it
}

// The same place as agent_socket_path in src/agent.cpp
export function agentSocket(env: NodeJS.ProcessEnv, uid: number): string {
  const dir = env.XDG_RUNTIME_DIR ? path.join(env.XDG_RUNTIME_DIR, "fw") : `/tmp/fw-${uid}`;
  return path.join(dir, "agent.sock");
}

function connectTo(file: string): Promise<net.Socket | null> {
  return new Promise((resolve) => {
    const s = net.createConnection(file);
    s.once("connect", () => {
      s.removeAllListeners("error");
      resolve(s);
    });
    s.once("error", () => resolve(null));
  });
}

// As start_agent in src/agent.cpp does: what it prints goes to its log, next to the socket
function startAgent(env: NodeJS.ProcessEnv, socket: string): Promise<string | null> {
  return new Promise((resolve) => {
    let log: number;
    try {
      fs.mkdirSync(path.dirname(socket), { recursive: true, mode: 0o700 });
      log = fs.openSync(path.join(path.dirname(socket), "agent.log"), "a", 0o600);
    } catch (e) {
      return resolve(`could not write next to ${socket}: ${(e as Error).message}`);
    }
    const child = spawn("fw_agent", ["--detach"], { env, stdio: ["ignore", log, log] });
    fs.closeSync(log);
    child.once("error", (e: NodeJS.ErrnoException) =>
      resolve(e.code === "ENOENT" ? "fw_agent is not on the PATH after sourcing the setup script" : `could not start fw_agent: ${e.message}`));
    child.once("close", () => resolve(null));
  });
}

export class AgentClient {
  private socket: net.Socket | null = null;
  private wanted = false;
  private timer: NodeJS.Timeout | undefined;
  private connecting = false;
  private pending: { resolve: (reply: Record<string, unknown>) => void; reject: (e: Error) => void }[] = [];
  private known = new Map<number, BoxInfo>();
  private crashList: CrashRecord[] = [];
  failure: string | null = null;

  // env: the environment to find and start fw_agent with; null when there is none yet (the check's banner says why)
  constructor(private env: () => Promise<NodeJS.ProcessEnv | null>, private changed: () => void, private pushed: (message: Record<string, unknown>) => void = () => {}, private log: (line: string) => void = () => {}) {}

  // What it last said: kept while it is away, so a box that still runs does not look stopped. Replaced on connecting.
  get boxes(): BoxInfo[] {
    return [...this.known.values()];
  }

  // Oldest first, of all graphs; like the boxes, kept while it is away
  get crashes(): CrashRecord[] {
    return this.crashList;
  }

  box(pid: number): BoxInfo | undefined {
    return this.known.get(pid);
  }

  get connected(): boolean {
    return this.socket !== null;
  }

  open() {
    if (this.wanted) return;
    this.wanted = true;
    void this.connect();
  }

  // Nobody is looking: no statistics are sent for this connection any more (§4.11)
  close() {
    this.wanted = false;
    clearTimeout(this.timer);
    this.socket?.destroy();
    this.socket = null;
    // Its close event no longer finds this socket: what waits for a reply ends here, or the next connection's
    // replies would go to these requests
    const gone = new Error("fw_agent is not connected");
    for (const p of this.pending.splice(0)) p.reject(gone);
    this.known.clear();
    this.crashList = [];
  }

  request(message: Record<string, unknown>): Promise<Record<string, unknown>> {
    return new Promise((resolve, reject) => {
      if (!this.socket) return reject(new Error("fw_agent is not connected"));
      this.pending.push({ resolve, reject });
      this.socket.write(JSON.stringify(message) + "\n");
    });
  }

  private setFailure(failure: string | null) {
    if (failure === this.failure) return;
    this.failure = failure;
    this.changed();
  }

  private retry() {
    clearTimeout(this.timer);
    if (this.wanted) this.timer = setTimeout(() => void this.connect(), RETRY_MS);
  }

  private async connect() {
    if (this.connecting || this.socket || !this.wanted) return;
    this.connecting = true;
    try {
      const env = await this.env();
      if (!env) return this.retry();
      const file = agentSocket(env, process.getuid?.() ?? 0);
      let socket = await connectTo(file);
      if (!socket) {
        const why = await startAgent(env, file);
        if (why) {
          this.setFailure(why);
          return this.retry();
        }
        for (const end = Date.now() + LISTEN_WAIT_MS; !socket && Date.now() < end; ) {
          socket = await connectTo(file);
          if (!socket) await new Promise((r) => setTimeout(r, 50));
        }
      }
      if (!socket) {
        this.setFailure(`fw_agent does not answer on ${file} (see agent.log next to it)`);
        return this.retry();
      }
      if (!this.wanted) return void socket.destroy();
      this.attach(socket);
      await this.subscribe();
    } finally {
      this.connecting = false;
    }
  }

  private attach(socket: net.Socket) {
    this.socket = socket;
    let buffer = "";
    socket.setEncoding("utf8");
    socket.on("data", (data: string) => {
      buffer += data;
      for (let end = buffer.indexOf("\n"); end >= 0; end = buffer.indexOf("\n")) {
        const line = buffer.slice(0, end);
        buffer = buffer.slice(end + 1);
        this.message(line);
      }
    });
    socket.on("error", () => {});  // close follows
    socket.on("close", () => {
      if (this.socket !== socket) return;
      this.socket = null;
      const gone = new Error("fw_agent went away");
      for (const p of this.pending.splice(0)) p.reject(gone);
      this.retry();
      this.changed();
    });
  }

  private async subscribe() {
    try {
      const reply = await this.request({ op: "subscribe" });
      this.known = new Map((reply.boxes as BoxInfo[]).map((b) => [b.pid, b]));
      this.crashList = reply.crashes as CrashRecord[];
      this.failure = null;
      this.changed();
    } catch {
      // It went away again: close tries again
    }
  }

  private message(line: string) {
    let m: Record<string, unknown>;
    try {
      m = JSON.parse(line);
    } catch {
      return this.log(`fw_agent sent something that is not JSON: ${line.slice(0, 200)}`);
    }
    if (typeof m.op !== "string") {
      this.pending.shift()?.resolve(m);
    } else if (m.op === "box_up") {
      const info = m.info as BoxInfo;
      this.known.set(info.pid, info);
      this.changed();
    } else if (m.op === "box_down") {
      this.known.delete(m.pid as number);
      if (m.crash) this.crashList = [...this.crashList, m.crash as CrashRecord].slice(-CRASH_LIMIT);
      this.changed();
    }
    if (m.op === "crashes_cleared") {
      this.crashList = this.crashList.filter((c) => c.graph !== m.graph);
      this.changed();
    }
    if (typeof m.op === "string") this.pushed(m);
  }
}
