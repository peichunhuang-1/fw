// fw as a child process: what it printed and how it ended, or why it could not run
import { spawn } from "node:child_process";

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
    case "timeout": return `fw ${args[0]} did not finish in time`;
    case "not_found": return "fw is not on the PATH after sourcing the setup script";
    case "failed": return run.message;
  }
  if (!run.signal && run.code === 0) return null;
  const errors = run.stderr.split("\n").filter((l) => l.startsWith("error: ")).map((l) => l.slice(7));
  return errors.length === 0 ? lastLine(run.stderr) : errors.length === 1 ? errors[0] : `${errors[0]} (and ${errors.length - 1} more: see Problems)`;
}

export function runFw(args: string[], options: { cwd: string; env: NodeJS.ProcessEnv; signal: AbortSignal; stdin?: string; timeoutMs?: number; program?: string }): Promise<FwRun> {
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
      // Not waiting for close: something it started may still hold the pipes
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
    child.stdin.on("error", () => {});  // it may die before reading all of it; the exit says why
    child.stdin.end(options.stdin ?? "");
    child.on("error", (e: NodeJS.ErrnoException) =>
      finish(e.code === "ENOENT" ? { kind: "not_found" } : { kind: "failed", message: e.message }));
    child.on("close", (code, signal) => finish({ kind: "ended", code, signal, stdout, stderr }));
  });
}
