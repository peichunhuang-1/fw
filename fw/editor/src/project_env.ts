// The environment of fw check, fw manifest and fw launch: the window's, with the project's setup script on top.
// colcon build rewrites the script, so its time tells when to read it again.
import { spawn } from "node:child_process";
import * as fs from "node:fs";

const SOURCE_TIMEOUT_MS = 30_000;

export type EnvOutcome = { env: NodeJS.ProcessEnv; failure: null } | { env: null; failure: string };

function source(script: string): Promise<EnvOutcome> {
  return new Promise((resolve) => {
    // What the script itself prints must not end up in the variables
    const child = spawn("bash", ["-c", 'source "$0" >&2 && exec env -0', script], {
      timeout: SOURCE_TIMEOUT_MS,
      killSignal: "SIGKILL",
    });
    let out = "";
    let err = "";
    child.stdout.setEncoding("utf8").on("data", (d) => (out += d));
    child.stderr.setEncoding("utf8").on("data", (d) => (err += d));
    child.on("error", (e) => resolve({ env: null, failure: `could not run bash: ${e.message}` }));
    child.on("close", (code, sig) => {
      if (code !== 0) {
        const why = err.trim().split("\n").pop() ?? "";
        return resolve({ env: null, failure: `sourcing ${script} failed (${sig ?? "exit code " + code}): ${why}` });
      }
      const env: NodeJS.ProcessEnv = {};
      for (const entry of out.split("\0")) {
        const eq = entry.indexOf("=");
        if (eq > 0) env[entry.slice(0, eq)] = entry.slice(eq + 1);
      }
      resolve({ env, failure: null });
    });
  });
}

export class ProjectEnv {
  private cached = new Map<string, { stamp: string; result: Promise<EnvOutcome> }>();

  get(script: string): Promise<EnvOutcome> {
    let stat: fs.Stats;
    try {
      stat = fs.statSync(script);
    } catch {
      this.cached.delete(script);
      return Promise.resolve({
        env: null,
        failure: `${script} does not exist: build the project first (Build on the canvas, or fw: Build), or set fw.setupScript`,
      });
    }
    const stamp = `${stat.mtimeMs}:${stat.size}`;
    const hit = this.cached.get(script);
    if (hit && hit.stamp === stamp) return hit.result;
    const result = source(script).then((res) => {
      if (!res.env && this.cached.get(script)?.result === result) this.cached.delete(script);
      return res;
    });
    this.cached.set(script, { stamp, result });
    return result;
  }
}
