// A graph running from the editor. fw launch writes to a file and not to a pipe of ours: it must outlive this
// window (a reload comes back to it), and a closed pipe would end what writes to it. A terminal follows the file.
import { execFile, spawn } from "node:child_process";
import type { ChildProcess } from "node:child_process";
import * as crypto from "node:crypto";
import * as fs from "node:fs";
import * as path from "node:path";
import { StringDecoder } from "node:string_decoder";
import * as vscode from "vscode";
import type { BoxFailure } from "../shared/protocol";
import type { BoxInfo } from "./agent_client";
import { LaunchLog, rotateLogs } from "./launch_log";
import { isFwLaunch } from "./run_state";

const FOLLOW_MS = 200;
const WATCH_MS = 500;
const KEEP_RECENT = 16 * 1024;
const KEEP_LOGS = 5; // earlier runs' output, beside the newest

export function projectRoot(file: string): string {
  let dir = path.dirname(file);
  for (;;) {
    if (fs.existsSync(path.join(dir, "package.xml"))) return dir;
    const up = path.dirname(dir);
    if (up === dir) return path.dirname(file);
    dir = up;
  }
}

function commandOf(pid: number): Promise<string> {
  return new Promise((resolve) =>
    execFile("ps", ["-o", "command=", "-p", String(pid)], (_, out) => resolve(out?.trim() ?? "")),
  );
}

export class GraphRun {
  child: ChildProcess | null = null;
  stopping = false;
  exit: string | null = null;
  failure: string | null = null;
  recent = ""; // the end of what the terminal shows, for tests
  private log = new LaunchLog();
  private logOffset = 0;
  private logDecoder = new StringDecoder("utf8");
  private watcher: NodeJS.Timeout | undefined; // reads for log, with or without a terminal
  private boxes: BoxInfo[] = [];
  private terminal: vscode.Terminal | null = null;
  private writer = new vscode.EventEmitter<string>();
  private follower: NodeJS.Timeout | undefined;
  private offset = 0;
  private decoder = new StringDecoder("utf8");
  private opened = false;
  private ended: string | null = null;
  private logFile: string;
  private pidFile: string;

  constructor(
    readonly file: string,
    private changed: () => void,
  ) {
    const dir = path.join(projectRoot(file), ".fw", "launch");
    const name = `${path.basename(file)}-${crypto.createHash("sha256").update(file).digest("hex").slice(0, 8)}`;
    this.logFile = path.join(dir, `${name}.log`);
    this.pidFile = path.join(dir, `${name}.pid`);
  }

  get childAlive(): boolean {
    return this.child !== null;
  }

  get boxFailures(): BoxFailure[] {
    return this.log.failures;
  }

  // args: after the graph, e.g. --target sim
  start(env: NodeJS.ProcessEnv, args: string[] = []) {
    this.exit = null;
    this.failure = null;
    this.stopping = false;
    this.log = new LaunchLog();
    let fd: number;
    try {
      fs.mkdirSync(path.dirname(this.logFile), { recursive: true });
      fs.writeFileSync(path.join(path.dirname(this.logFile), ".gitignore"), "*\n");
      rotateLogs(this.logFile, KEEP_LOGS);
      fd = fs.openSync(this.logFile, "w");
    } catch (e) {
      this.failure = `could not write ${this.logFile}: ${(e as Error).message}`;
      return this.changed();
    }
    const child = spawn("fw", ["launch", this.file, ...args], {
      cwd: path.dirname(this.file),
      env,
      detached: true,
      stdio: ["ignore", fd, fd],
    });
    fs.closeSync(fd);
    child.once("error", (e: NodeJS.ErrnoException) => {
      this.child = null;
      this.failure =
        e.code === "ENOENT"
          ? "fw is not on the PATH after sourcing the setup script"
          : `could not run fw launch: ${e.message}`;
      this.changed();
    });
    if (child.pid === undefined) return;
    fs.writeFileSync(this.pidFile, String(child.pid));
    this.child = child;
    child.once("exit", (code, signal) => {
      const stopped = this.stopping;
      this.child = null;
      if (!stopped && (signal || code !== 0))
        this.exit = signal ? `fw launch ended with ${signal}` : `fw launch ended with exit code ${code}`;
      this.endWatching();
      this.endFollowing(`[fw launch ended: ${signal ?? `exit code ${code}`}]`);
      this.changed();
    });
    this.watch();
    this.follow(true);
    this.changed();
  }

  // The window came back to boxes that a fw launch of ours started: their output is still in the file
  boxesChanged(boxes: BoxInfo[]) {
    this.boxes = boxes;
    if (this.child) return;
    if (boxes.length === 0) {
      this.stopping = false;
      this.endWatching();
      this.endFollowing("[the graph stopped]");
      return;
    }
    if (this.follower) return;
    const ours = (() => {
      try {
        return Number(fs.readFileSync(this.pidFile, "utf8"));
      } catch {
        return 0;
      }
    })();
    if (ours > 0 && boxes.some((b) => b.launch_pid === ours)) {
      if (!this.watcher) this.watch();
      this.follow(false);
    }
  }

  async stop(boxes: BoxInfo[]) {
    if (this.stopping) return; // one signal: its own flow takes it from there
    this.failure = null;
    if (this.child) {
      this.stopping = true;
      this.child.kill("SIGINT");
      return this.changed();
    }
    const pids = [...new Set(boxes.flatMap((b) => (b.launch_pid === null ? [] : [b.launch_pid])))];
    for (const pid of pids) {
      if (!isFwLaunch(await commandOf(pid))) {
        this.failure = `process ${pid} that started this graph is not fw launch any more; stop its boxes yourself`;
        return this.changed();
      }
    }
    try {
      for (const pid of pids) process.kill(pid, "SIGINT");
      this.stopping = pids.length > 0;
    } catch (e) {
      this.failure = `could not stop the graph: ${(e as Error).message}`;
    }
    this.changed();
  }

  dispose() {
    clearInterval(this.watcher);
    clearInterval(this.follower);
    this.terminal?.dispose();
    this.writer.dispose();
  }

  // What the output says of boxes that failed, from its start
  private watch() {
    this.log = new LaunchLog();
    this.logOffset = 0;
    this.logDecoder = new StringDecoder("utf8");
    clearInterval(this.watcher);
    this.watcher = setInterval(() => this.watchMore() && this.changed(), WATCH_MS);
  }

  private watchMore(): boolean {
    const chunk = this.newIn(this.logOffset);
    if (!chunk) return false;
    this.logOffset += chunk.length;
    // Boxes that end because the run is being stopped have not failed
    return !this.stopping && this.log.feed(this.logDecoder.write(chunk));
  }

  private endWatching() {
    if (!this.watcher) return;
    clearInterval(this.watcher);
    this.watcher = undefined;
    this.watchMore();
  }

  private follow(show: boolean) {
    this.offset = 0;
    this.decoder = new StringDecoder("utf8");
    this.ended = null;
    clearInterval(this.follower);
    this.follower = setInterval(() => this.readMore(), FOLLOW_MS);
    if (this.terminal) {
      if (this.opened) this.write("\r\n--- fw launch ---\r\n");
    } else {
      this.terminal = this.openTerminal();
    }
    if (show) this.terminal.show(true);
  }

  private openTerminal(): vscode.Terminal {
    const terminal = vscode.window.createTerminal({
      name: `fw: ${path.basename(this.file)}`,
      pty: {
        onDidWrite: this.writer.event,
        open: () => {
          this.opened = true;
          this.readMore();
        },
        close: () => {
          // Only the view of it: the graph runs on, and the button still stops it
          this.opened = false;
          this.terminal = null;
          clearInterval(this.follower);
          this.follower = undefined;
        },
        handleInput: (data: string) => {
          if (data === "\x03") void this.stop(this.boxes);
        },
      },
    });
    return terminal;
  }

  private write(text: string) {
    this.recent = (this.recent + text).slice(-KEEP_RECENT);
    this.writer.fire(text);
  }

  // Only what is new, from where the last read ended: reading the whole log each tick cost more the longer it ran
  private newIn(from: number): Buffer | null {
    let fd: number | undefined;
    try {
      fd = fs.openSync(this.logFile, "r");
      const size = fs.fstatSync(fd).size;
      const chunk = Buffer.alloc(Math.max(0, size - from));
      let at = 0;
      while (at < chunk.length) {
        const n = fs.readSync(fd, chunk, at, chunk.length - at, from + at);
        if (n === 0) break;
        at += n;
      }
      return chunk.subarray(0, at);
    } catch {
      return null;
    } finally {
      if (fd !== undefined) fs.closeSync(fd);
    }
  }

  private readMore() {
    if (!this.opened) return;
    const chunk = this.newIn(this.offset);
    if (!chunk) return;
    this.offset += chunk.length;
    const text = this.decoder.write(chunk);
    if (text) this.write(text.replace(/\r?\n/g, "\r\n"));
    if (this.ended) {
      clearInterval(this.follower);
      this.follower = undefined;
      this.write(`\r\n${this.ended}\r\n`);
      this.ended = null;
    }
  }

  private endFollowing(line: string) {
    if (!this.follower) return;
    this.ended = line;
    this.readMore();
    // No terminal open yet: it reads to the end on opening, and then says this
  }
}
