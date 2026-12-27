// The environment of fw check, fw manifest and fw launch: the window's, with the project's setup script on top.
// colcon build rewrites the script, so its time tells when to read it again.
import * as fs from "node:fs";
import { type EnvOutcome, sourceSetupScript } from "../../shared/fw_process";

export type { EnvOutcome };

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
    const result = sourceSetupScript(script).then((res) => {
      if (!res.env && this.cached.get(script)?.result === result) this.cached.delete(script);
      return res;
    });
    this.cached.set(script, { stamp, result });
    return result;
  }
}
