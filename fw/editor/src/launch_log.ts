// What fw launch's output says of the boxes that failed. While other boxes of the launch run on, nothing else tells:
// fw launch has not ended, and the box is gone from the agent before it reported anything. Separate from VS Code so
// that a test can run it.
import * as fs from "node:fs";
import type { BoxFailure } from "../shared/protocol";

// A box's process is named fw_container_<box> in the generated launch file (fw/src/launch_file.cpp), and ros2 launch
// adds a number
const FROM_BOX = /^\[fw_container_(.+)-\d+\] (.*)$/;
const DIED = /^\[ERROR\] \[fw_container_(.+)-\d+\]: process has died \[pid \d+, exit code (-?\d+),/;
const LOGGED = /^\[(?:ERROR|FATAL)\] \[[\d.]+\] \[[^\]]*\]: (.*)$/;
const NOT_STARTED = /^error: box '.*' did not start/;
const OWN_ERROR = /^error: (.*)$/;
// "plugin 'x' (y): ", "block 'x' reports error (lifecycle): ", then the handler: what the framework puts before a reason
const PREFIX =
  /^(?:(?:plugin|block) '[^']*'(?: \([^)]*\))?(?: reports error \([^)]*\))?: )?(?:configure: |activate: )?/;

// Strip ANSI CSI color/formatting sequences (e.g. RCUTILS_COLORIZED_OUTPUT=1) before matching launch output
// eslint-disable-next-line no-control-regex -- intentional ANSI CSI escape strip
const ANSI_CSI = /\x1b\[[0-9;?]*[ -/]*[@-~]/g;

export class LaunchLog {
  readonly failures: BoxFailure[] = [];
  private rest = "";
  private first = new Map<string, string>(); // a box's first error: why it did not start
  private last = new Map<string, string>(); // its last one: why it ended later
  private notStarted = new Set<string>();

  // The next part of the output; true when a box failed in it
  feed(text: string): boolean {
    const lines = (this.rest + text).split(/\r?\n/);
    this.rest = lines.pop()!;
    const before = this.failures.length;
    for (const line of lines) this.line(line.replace(ANSI_CSI, ""));
    return this.failures.length > before;
  }

  private line(line: string) {
    const died = DIED.exec(line);
    if (died) {
      const box = died[1]!,
        code = died[2]!; // neither group is optional
      // A negative one is a signal: a crash, which the canvas shows as one (RunView.crashes)
      if (Number(code) <= 0) return;
      const started = !this.notStarted.has(box);
      this.failures.push({
        box,
        started,
        code: Number(code),
        reason: (started ? this.last : this.first).get(box) ?? null,
      });
      return;
    }
    const from = FROM_BOX.exec(line);
    if (!from) return;
    const box = from[1]!,
      said = from[2]!; // neither group is optional
    if (NOT_STARTED.test(said)) {
      this.notStarted.add(box);
      return;
    }
    const error = (LOGGED.exec(said) ?? OWN_ERROR.exec(said))?.[1];
    if (!error) return;
    const reason = error.replace(PREFIX, "");
    if (!this.first.has(box)) this.first.set(box, reason);
    this.last.set(box, reason);
  }
}

// Before a new run writes <log>: the earlier ones become <name>.1.log (the newest), .2.log, ... up to keep of them
export function rotateLogs(log: string, keep: number) {
  const nth = (n: number) => (n === 0 ? log : log.replace(/\.log$/, `.${n}.log`));
  for (let n = keep - 1; n >= 0; n--) if (fs.existsSync(nth(n))) fs.renameSync(nth(n), nth(n + 1));
}
