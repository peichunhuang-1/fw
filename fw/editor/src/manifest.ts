// fw manifest: what blocks exist on this machine, for the palette and the ports on the canvas (§4.9)
import * as fs from "node:fs";
import * as path from "node:path";
import { lastLine, runFw } from "./fw_process";
import type { PaletteItem } from "./protocol";

interface ManifestPort {
  name: string;
  type: string;
  trigger?: "trigger" | "latest" | "sync";
  generic?: boolean;
  params?: string | null;
}
interface ManifestCall {
  name: string;
  request: string;
  response: string;
}
export interface ManifestHandler {
  name: string;
  kind: string;
  triggers: string[];
  uses: { port: string; optional: boolean }[];
  emits: string[];
  calls: string[];
  resources: string[];
}
export interface ManifestBlock {
  name: string;
  kind: string;
  package?: string;
  inputs: ManifestPort[];
  source?: { file: string; line: number } | null;
  outputs: ManifestPort[];
  calls: ManifestCall[];
  serves: ManifestCall[];
  resources: { name: string; type: string; file?: boolean }[];
  handlers?: ManifestHandler[];
  options?: { reentrant?: boolean; threads?: number };
}
export interface Manifest {
  blocks: Map<string, ManifestBlock>;
  palette: PaletteItem[];
}

// The key a block of this kind is written with in a graph file; the others do not go in `blocks:`
const GRAPH_KEY: Record<string, string> = {
  algorithm: "algorithm",
  driver: "driver",
  ros_input: "ros",
  ros_output: "ros",
  ros_service_in: "ros",
  ros_service_out: "ros",
};

export const FILE_RESOURCE = "fw/File";

export function readManifest(stdout: string): Manifest | string {
  let doc: { fw_manifest?: unknown; packages?: { package: string; blocks: ManifestBlock[] }[]; builtin?: ManifestBlock[] };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw manifest gave no result";
  }
  if (doc.fw_manifest !== 1 || !Array.isArray(doc.packages) || !Array.isArray(doc.builtin))
    return `this editor reads fw manifest format 1, fw gave ${JSON.stringify(doc.fw_manifest)}; update the extension or fw`;

  const blocks = new Map<string, ManifestBlock>();
  const palette: PaletteItem[] = [];
  const resourceTypes = new Map<string, string>();  // a resource type is known from the blocks that use it
  const read = (group: string, list: ManifestBlock[]) => {
    for (const b of list) {
      blocks.set(b.name, { ...b, package: group });
      const key = GRAPH_KEY[b.kind];
      if (key) palette.push({ group, section: key, key, name: b.name });
      for (const r of b.resources) if (!resourceTypes.has(r.type)) resourceTypes.set(r.type, group);
    }
  };
  for (const p of doc.packages) read(p.package, p.blocks);
  read("built-in", doc.builtin);
  for (const [type, group] of resourceTypes) palette.push({ group, section: "resource", key: "resource", name: type });
  return { blocks, palette };
}

export type ManifestOutcome = { manifest: Manifest; failure: null } | { manifest: null; failure: string };

export async function runManifest(cwd: string, env: NodeJS.ProcessEnv, signal: AbortSignal): Promise<ManifestOutcome> {
  const run = await runFw(["manifest"], { cwd, env, signal });
  const fail = (failure: string): ManifestOutcome => ({ manifest: null, failure });
  switch (run.kind) {
    case "timeout": return fail("fw manifest did not finish in time");
    case "not_found": return fail("fw is not on the PATH after sourcing the setup script");
    case "failed": return fail(`could not run fw manifest: ${run.message}`);
  }
  if (run.signal || run.code !== 0) return fail(`fw manifest failed: ${lastLine(run.stderr)}`);
  const read = readManifest(run.stdout);
  return typeof read === "string" ? fail(read) : { manifest: read, failure: null };
}

// What a build leaves, by where colcon puts it: install/share/<pkg>/ when merged, install/<pkg>/share/<pkg>/ when not.
// Read by asking every so often: VS Code's recursive file watcher did not fire on Linux in a container (§4.9).
export function manifestStamp(install: string): string {
  const entries = (dir: string) => {
    try {
      return fs.readdirSync(dir);
    } catch {
      return [];
    }
  };
  const shares = [path.join(install, "share"), ...entries(install).map((p) => path.join(install, p, "share"))];
  const stamps: string[] = [];
  for (const share of shares) {
    for (const pkg of entries(share)) {
      const file = path.join(share, pkg, "fw_manifest.json");
      try {
        const stat = fs.statSync(file);
        stamps.push(`${file}:${stat.mtimeMs}:${stat.size}`);
      } catch {
        // Not a package with blocks
      }
    }
  }
  return stamps.sort().join("\n");
}
