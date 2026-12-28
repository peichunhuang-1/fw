// Shared `fw` CLI discovery, setup-script sourcing, and child-process execution for the editor and viewer extensions.
// Destroys stdout/stderr pipes on timeout so grandchildren that inherit them cannot hang Node past the timeout.
import { spawn } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";

export const FW_TIMEOUT_MS = 30_000;

export type FwRun =
  | { kind: "ended"; code: number | null; signal: NodeJS.Signals | null; stdout: string; stderr: string }
  | { kind: "timeout" }
  | { kind: "not_found" }
  | { kind: "failed"; message: string };

export type EnvOutcome = { env: NodeJS.ProcessEnv; failure: null } | { env: null; failure: string };

export const lastLine = (text: string) => text.trim().split("\n").pop() ?? "";

// The fw binary on a PATH, or null
export function fwOnPath(env: NodeJS.ProcessEnv): string | null {
  for (const dir of (env.PATH ?? "").split(path.delimiter)) {
    if (!dir) continue;
    const f = path.join(dir, "fw");
    try {
      fs.accessSync(f, fs.constants.X_OK);
      if (fs.statSync(f).isFile()) return f;
    } catch {
      // not here
    }
  }
  return null;
}

// Run a setup script via bash and capture the resulting environment (null-delimited).
export function sourceSetupScript(script: string, timeoutMs = FW_TIMEOUT_MS): Promise<EnvOutcome> {
  return new Promise((resolve) => {
    // What the script itself prints must not end up in the variables
    const child = spawn("bash", ["-c", 'source "$0" >&2 && exec env -0', script], {
      killSignal: "SIGKILL",
      stdio: ["ignore", "pipe", "pipe"],
    });
    let out = "";
    let err = "";
    let finished = false;
    const finish = (outcome: EnvOutcome) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      resolve(outcome);
    };
    const timer = setTimeout(() => {
      child.kill("SIGKILL");
      child.stdout.destroy();
      child.stderr.destroy();
      finish({ env: null, failure: `sourcing ${script} timed out after ${timeoutMs} ms` });
    }, timeoutMs);
    child.stdout.setEncoding("utf8").on("data", (d) => (out += d));
    child.stderr.setEncoding("utf8").on("data", (d) => (err += d));
    child.on("error", (e) => finish({ env: null, failure: `could not run bash: ${e.message}` }));
    child.on("close", (code, sig) => {
      if (code !== 0) {
        const why = err.trim().split("\n").pop() ?? "";
        return finish({ env: null, failure: `sourcing ${script} failed (${sig ?? "exit code " + code}): ${why}` });
      }
      const env: NodeJS.ProcessEnv = {};
      for (const entry of out.split("\0")) {
        const eq = entry.indexOf("=");
        if (eq > 0) env[entry.slice(0, eq)] = entry.slice(eq + 1);
      }
      finish({ env, failure: null });
    });
  });
}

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
  const [first, ...more] = errors;
  if (first === undefined) return lastLine(run.stderr);
  return more.length === 0 ? first : `${first} (and ${more.length} more: see Problems)`;
}

export function runFw(
  args: string[],
  options: {
    cwd: string;
    env: NodeJS.ProcessEnv;
    signal?: AbortSignal;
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
    let finished = false;
    const finish = (run: FwRun) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      resolve(run);
    };
    const timer = setTimeout(() => {
      child.kill("SIGKILL");
      // Something it started may still hold the pipes: neither wait for them to close nor keep them
      child.stdout.destroy();
      child.stderr.destroy();
      finish({ kind: "timeout" });
    }, options.timeoutMs ?? FW_TIMEOUT_MS);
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
