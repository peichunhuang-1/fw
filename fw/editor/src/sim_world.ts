// fw sim world --json (sim-protocol.md): the running world as a box would find it, for the world node
import type { WorldLive, WorldResource } from "../shared/protocol";

type Described = { kind?: string; type?: string };
type Instance = {
  ns?: string;
  robot?: string;
  sensors?: Record<string, Described>;
  actuators?: Record<string, Described>;
  truth?: Record<string, string> | string[];
  robot_dir?: string;
};

// What the world built of a robot, as the resources a binding names (sim-protocol.md)
export function worldResources(i: Instance): WorldResource[] {
  const out: WorldResource[] = [];
  for (const [name, d] of Object.entries(i.sensors ?? {})) {
    out.push({ name, kind: String(d.kind ?? ""), type: String(d.type ?? ""), actuator: false });
    if (d.kind === "camera" || d.kind === "depth")
      out.push({
        name: `${name}/camera_info`,
        kind: "camera_info",
        type: "sensor_msgs/msg/CameraInfo",
        actuator: false,
      });
  }
  for (const [name, d] of Object.entries(i.actuators ?? {}))
    out.push({ name, kind: String(d.kind ?? ""), type: String(d.type ?? ""), actuator: true });
  const links = Array.isArray(i.truth) ? i.truth : Object.keys(i.truth ?? {});
  for (const l of links)
    out.push({ name: `truth/${l}`, kind: "truth", type: "nav_msgs/msg/Odometry", actuator: false });
  return out.sort((a, b) => a.name.localeCompare(b.name));
}

export function readWorldProbe(stdout: string): WorldLive | string {
  let doc: {
    fw_sim_world?: unknown;
    where?: string;
    world?: { name?: string; mode?: string; instances?: Instance[] } | null;
    problem?: string;
    instance?: string;
    clock?: { count?: number; rate?: number; rtf?: number };
    topics?: WorldLive["topics"];
    ok?: boolean;
  };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw sim world gave no result";
  }
  if (doc.fw_sim_world !== 1)
    return `this editor reads fw sim world format 1, fw gave ${JSON.stringify(doc.fw_sim_world)}; update the extension or fw`;
  const w = doc.world ?? null;
  return {
    found: w !== null,
    where: doc.where ?? "",
    name: w?.name ?? "",
    mode: w?.mode ?? "",
    instances: (Array.isArray(w?.instances) ? w!.instances : []).map((i) => ({
      ns: String(i.ns ?? ""),
      robot: String(i.robot ?? ""),
      resources: worldResources(i),
      robotDir: typeof i.robot_dir === "string" ? i.robot_dir : "",
    })),
    instance: doc.instance ?? "",
    problem: doc.problem ?? "",
    clocks: doc.clock?.count ?? 0,
    rate: doc.clock?.rate ?? 0,
    rtf: doc.clock?.rtf ?? 0,
    topics: Array.isArray(doc.topics) ? doc.topics : [],
    ok: doc.ok === true,
  };
}
