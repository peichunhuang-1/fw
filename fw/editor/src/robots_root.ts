// The robots root (plan isaac-sim D10): the folder of every robot repository, mounted read-only at ROBOTS_ROOT in the
// dev container (and in the world). fw robots root sets the mount in devcontainer.json; fw robots root --json says
// which host folder it is, and this editor reads devcontainer.json through it only.

// As include/fw/sim_protocol.hpp has it (a unit test compares the two)
export const ROBOTS_ROOT = "/robots";

// The host folder of fw robots root --json, as the robot node shows it (~ for ${localEnv:HOME}); null: none set, or
// not an answer this editor reads
export function readRobotsRoot(stdout: string): string | null {
  let doc: { fw_robots_root?: unknown; host?: unknown };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return null;
  }
  if (doc.fw_robots_root !== 1 || typeof doc.host !== "string" || doc.host === "") return null;
  return doc.host.replace(/^\$\{localEnv:HOME\}/, "~");
}
