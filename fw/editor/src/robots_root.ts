// Fixed robots root constants and helpers:
// Shared robot repositories live on the host at ~/<HOST_ASSETS_REL>/robots (managed by fw_sim) and are mounted
// at ROBOTS_ROOT (/robots) in fw's dev container, where fw writes only in fw robots sync.
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";

// As include/fw/sim_protocol.hpp has them (test/unit_programs.ts compares both)
export const ROBOTS_ROOT = "/robots";
export const HOST_ASSETS_REL = ".local/share/fw/assets";

export interface RobotsRootInfo {
  host: string;
  target: string;
  dir: string;
  status: string;
  available: boolean;
  inContainer: boolean;
  devcontainer: string;
}

// Parses `fw robots root --json` output; null when unreadable or an unknown format version.
export function readRobotsRoot(stdout: string): RobotsRootInfo | null {
  let doc: Record<string, unknown>;
  try {
    doc = JSON.parse(stdout) as Record<string, unknown>;
  } catch {
    return null;
  }
  if (doc.fw_robots_root !== 1 || typeof doc.host !== "string" || typeof doc.target !== "string") return null;
  return {
    host: doc.host,
    target: doc.target,
    dir: typeof doc.dir === "string" ? doc.dir : doc.target,
    status: typeof doc.status === "string" ? doc.status : "unknown",
    available: doc.available === true,
    inContainer: doc.in_container === true,
    devcontainer: typeof doc.devcontainer === "string" ? doc.devcontainer : "none",
  };
}

// Effective directory on this filesystem for discovering robots under the fixed root (mirrors fw/src/robots_root.hpp).
export function resolveRobotsRootDir(env: NodeJS.ProcessEnv = process.env): string {
  const override = env.FW_ASSETS_DIR?.trim();
  if (override) return path.join(override, "robots");
  const inContainer = fs.existsSync("/.dockerenv") || fs.existsSync("/run/.containerenv");
  if (inContainer || fs.existsSync(ROBOTS_ROOT)) return ROBOTS_ROOT;
  const home = env.HOME || os.homedir();
  return home ? path.join(home, HOST_ASSETS_REL, "robots") : ROBOTS_ROOT;
}
