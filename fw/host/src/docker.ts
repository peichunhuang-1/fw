// Thin host-side Docker CLI and HTTPS helpers (zero external dependencies).
import { execFile } from "node:child_process";
import * as https from "node:https";

export interface ExecOutcome {
  ok: boolean;
  code: number | null;
  stdout: string;
  stderr: string;
  notFound?: boolean;
  timedOut?: boolean;
}

export function runDocker(args: string[], opts: { cwd?: string; timeoutMs?: number } = {}): Promise<ExecOutcome> {
  return new Promise((resolve) => {
    execFile(
      "docker",
      args,
      { cwd: opts.cwd, timeout: opts.timeoutMs ?? 60_000, maxBuffer: 8 * 1024 * 1024 },
      (err, stdout, stderr) => {
        if (!err) {
          resolve({ ok: true, code: 0, stdout, stderr });
          return;
        }
        const e = err as NodeJS.ErrnoException & { killed?: boolean; code?: number | string };
        resolve({
          ok: false,
          code: typeof e.code === "number" ? e.code : null,
          stdout,
          stderr: stderr || e.message,
          notFound: e.code === "ENOENT",
          timedOut: e.killed === true,
        });
      },
    );
  });
}

/** Where a redirect goes: its Location against the URL it came from, https only, while `left` hops remain. */
export function redirectTarget(from: string, location: string, left: number): string | null {
  if (left <= 0) return null;
  try {
    const to = new URL(location, from);
    return to.protocol === "https:" ? to.toString() : null;
  } catch {
    return null;
  }
}

export function fetchText(url: string, timeoutMs = 8_000, redirects = 5): Promise<string | null> {
  return new Promise((resolve) => {
    if (!url.startsWith("https://")) {
      resolve(null);
      return;
    }
    const req = https.get(
      url,
      {
        headers: {
          "User-Agent": "fw-host-vscode",
          Accept: "application/vnd.github+json",
        },
        timeout: timeoutMs,
      },
      (res) => {
        if (res.statusCode && res.statusCode >= 300 && res.statusCode < 400 && res.headers.location) {
          res.resume();
          const next = redirectTarget(url, res.headers.location, redirects);
          if (next) void fetchText(next, timeoutMs, redirects - 1).then(resolve);
          else resolve(null);
          return;
        }
        if (res.statusCode !== 200) {
          res.resume();
          resolve(null);
          return;
        }
        let body = "";
        res.setEncoding("utf8");
        res.on("data", (chunk: string) => {
          body += chunk;
        });
        res.on("end", () => resolve(body));
      },
    );
    req.on("timeout", () => {
      req.destroy();
      resolve(null);
    });
    req.on("error", () => resolve(null));
  });
}

export function lastLine(text: string): string {
  const lines = text
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter(Boolean);
  return lines.length > 0 ? lines[lines.length - 1] : text.trim();
}
