// fw as a child process: what it printed and how it ended, or why it could not run
import { spawn } from "node:child_process";
import * as fs from "node:fs";

export const FW_TIMEOUT_MS = 30_000;

export type FwRun =
  | { kind: "ended"; code: number | null; signal: NodeJS.Signals | null; stdout: string; stderr: string }
  | { kind: "timeout" }
  | { kind: "not_found" }
  | { kind: "failed"; message: string };

export const lastLine = (text: string) => text.trim().split("\n").pop() ?? "";

// Why a run of fw failed, or null when it did not. An error of its own is all its "error:" lines.
export function fwRunProblem(args: string[], run: FwRun): string | null {
  switch (run.kind) {
    case "timeout":
      return `fw ${args[0]} did not finish in time`;
    case "not_found":
      return "fw is not on the PATH after sourcing the setup script";
    case "failed":
      return run.message;
  }
  if (!run.signal && run.code === 0) return null;
  const errors = run.stderr
    .split("\n")
    .filter((l) => l.startsWith("error: "))
    .map((l) => l.slice(7));
  return errors.length === 0
    ? lastLine(run.stderr)
    : errors.length === 1
      ? errors[0]
      : `${errors[0]} (and ${errors.length - 1} more: see Problems)`;
}

export function runFw(
  args: string[],
  options: {
    cwd: string;
    env: NodeJS.ProcessEnv;
    signal: AbortSignal;
    stdin?: string;
    timeoutMs?: number;
    program?: string;
  },
): Promise<FwRun> {
  return new Promise((resolve) => {
    const child = spawn(options.program ?? "fw", args, {
      cwd: options.cwd,
      env: options.env,
      signal: options.signal,
      killSignal: "SIGKILL",
      stdio: ["pipe", "pipe", "pipe"],
    });
    let stdout = "";
    let stderr = "";
    const timer = setTimeout(() => {
      child.kill("SIGKILL");
      // Something it started may still hold the pipes: neither wait for them to close nor keep them
      child.stdout.destroy();
      child.stderr.destroy();
      finish({ kind: "timeout" });
    }, options.timeoutMs ?? FW_TIMEOUT_MS);
    let finished = false;
    const finish = (run: FwRun) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      resolve(run);
    };
    child.stdout.setEncoding("utf8").on("data", (d) => (stdout += d));
    child.stderr.setEncoding("utf8").on("data", (d) => (stderr += d));
    child.stdin.on("error", () => {}); // it may die before reading all of it; the exit says why
    child.stdin.end(options.stdin ?? "");
    child.on("error", (e: NodeJS.ErrnoException) =>
      finish(e.code === "ENOENT" ? { kind: "not_found" } : { kind: "failed", message: e.message }),
    );
    child.on("close", (code, signal) => finish({ kind: "ended", code, signal, stdout, stderr }));
  });
}

// ---- A colcon build's progress, from its log while it runs ----

export interface BuildProgress {
  line: string; // what it does now, short: "Compiling example_pulse.cpp", "Linking libdemo_fw_blocks.so"
  percent: number | null; // make's [ 45%], or ninja's [3/10] as a percent
}

// The last progress line of a build's output: make's "[ 45%] Building CXX object …/x.cpp.o", ninja's "[3/10] …".
// Null when there is none yet (CMake still configuring).
export function buildProgress(log: string): BuildProgress | null {
  const lines = log.split("\n");
  for (let i = lines.length - 1; i >= 0; i--) {
    const make = /^\[\s*(\d+)%\]\s*(.*)$/.exec(lines[i].trim());
    const ninja = make ? null : /^\[(\d+)\/(\d+)\]\s*(.*)$/.exec(lines[i].trim());
    if (!make && !ninja) continue;
    const percent = make ? Number(make[1]) : Math.round((Number(ninja![1]) / Math.max(1, Number(ninja![2]))) * 100);
    const what = (make ? make[2] : ninja![3])
      .replace(/^Building (CXX|C) object (\S+\/)?([^/\s]+?)\.o$/, "Compiling $3")
      .replace(
        /^Linking (CXX|C) (shared module|shared library|executable|static library) (\S+\/)?(\S+)$/,
        "Linking $4",
      );
    return { line: what.length > 60 ? what.slice(0, 59) + "…" : what, percent: Math.min(100, percent) };
  }
  return null;
}

// colcon writes a package's output to <workspace>/log/latest_build/<pkg>/stdout.log as it builds. A log older than
// this build (the last one's, before colcon moved latest_build) says nothing about it: null then, and when unreadable.
export function readBuildProgress(workspace: string, pkg: string, since: number): BuildProgress | null {
  const file = `${workspace}/log/latest_build/${pkg}/stdout.log`;
  try {
    const st = fs.statSync(file);
    if (st.mtimeMs < since - 1000) return null;
    const length = Math.min(st.size, 8192);
    const buf = Buffer.alloc(length);
    const fd = fs.openSync(file, "r");
    try {
      fs.readSync(fd, buf, 0, length, st.size - length);
    } finally {
      fs.closeSync(fd);
    }
    return buildProgress(buf.toString("utf8"));
  } catch {
    return null;
  }
}
