// fw sim world --json (sim-protocol.md): the running world as a box would find it, for the world node
import type { WorldLive } from "./protocol";

export function readWorldProbe(stdout: string): WorldLive | string {
  let doc: {
    fw_sim_world?: unknown; where?: string; world?: { name?: string; mode?: string; instances?: { ns?: string; robot?: string }[] } | null;
    problem?: string; instance?: string; clock?: { count?: number; rate?: number; rtf?: number };
    topics?: WorldLive["topics"]; ok?: boolean;
  };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw sim world gave no result";
  }
  if (doc.fw_sim_world !== 1) return `this editor reads fw sim world format 1, fw gave ${JSON.stringify(doc.fw_sim_world)}; update the extension or fw`;
  const w = doc.world ?? null;
  return {
    found: w !== null,
    where: doc.where ?? "",
    name: w?.name ?? "",
    mode: w?.mode ?? "",
    instances: (Array.isArray(w?.instances) ? w!.instances : []).map((i) => ({ ns: String(i.ns ?? ""), robot: String(i.robot ?? "") })),
    instance: doc.instance ?? "",
    problem: doc.problem ?? "",
    clocks: doc.clock?.count ?? 0,
    rate: doc.clock?.rate ?? 0,
    rtf: doc.clock?.rtf ?? 0,
    topics: Array.isArray(doc.topics) ? doc.topics : [],
    ok: doc.ok === true,
  };
}
