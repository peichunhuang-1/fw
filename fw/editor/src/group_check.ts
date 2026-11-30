// What fw check would refuse of a control-loop group (§4.3 groups), said while the blocks are chosen, before anything is
// written. The same rules as validate.cpp's check_groups, from what the canvas knows (the manifest's ports and handlers).
import type { GraphView } from "../shared/protocol";

// Why these blocks cannot be a group, or null. own: the group being changed (its blocks may stay in it)
export function groupProblem(graph: GraphView, members: string[], own: string | null = null): string | null {
  if (members.length === 0) return "a group needs blocks: select the devices and blocks it runs";
  const blocks = members.map((id) => graph.blocks.find((b) => b.id === id));
  const notBlock = members.find((_, i) => !blocks[i]);
  if (notBlock !== undefined) return `'${notBlock}' is not a block: a group runs blocks`;
  const boxes = new Set(blocks.map((b) => b!.box));
  if (boxes.size > 1) return `the blocks are in ${[...boxes].map((b) => `'${b}'`).join(" and ")}: a group runs in one box, on one thread`;
  for (const b of blocks.map((x) => x!)) {
    const other = graph.groups.find((g) => g.id !== own && g.blocks.includes(b.id));
    if (other) return `'${b.id}' is in group '${other.id}': a block runs in one group`;
    if (b.kind === "driver")
      return `'${b.id}' is a driver: it runs its own loop, so a group cannot call it once per cycle; what it reads belongs in a device`;
    if (b.kind !== "device" && b.kind !== "algorithm")
      return `'${b.id}' is ${b.kind ? `a ${b.kind} block` : "of no kind"}: a group runs devices and algorithms`;
    for (const h of b.handlers) {
      const sync = h.kind === "data" && h.triggers.some((t) => b.inputs.find((p) => p.name === t)?.trigger === "sync");
      const why = h.kind === "reply" ? "CALLS" : h.kind === "serve" ? "SERVES" : sync ? "ON_SYNC" : null;
      if (why) return `'${b.id}' has ${why}, which keeps its own timing; a group's blocks run when the cycle reaches them`;
    }
  }
  // A cycle starts with its devices' reads and its members' PERIOD handlers (once a cycle): without either, none would run
  if (!blocks.some((b) => b!.handlers.some((h) => h.kind === "period")))
    return "nothing here runs every cycle: a cycle starts with a device that reads, or a block with PERIOD; select one";
  const inside = new Set(members);
  // A block's output into an input, as fw check's edges are: a resource, a URI or a call is not data that triggers
  for (const e of graph.edges) {
    if (!inside.has(e.target) || inside.has(e.source) || e.targetPort === null || e.sourcePort === null) continue;
    if (!graph.blocks.some((b) => b.id === e.source)) continue;
    const target = graph.blocks.find((b) => b.id === e.target);
    const port = target?.inputs.find((p) => p.name === e.targetPort && p.role === "input");
    // An actuator's emergency input may come from anywhere: it is handled when it comes, not in a cycle (§4.7)
    if (target?.handlers.some((h) => h.emergency && h.triggers.includes(e.targetPort!))) continue;
    if (port && port.trigger !== "latest")
      return `'${e.target}.${e.targetPort}' is triggered by '${e.from}', outside the group: put '${e.source}' in it too, or make the input latest`;
  }
  return null;
}

// The group's name as fw check takes it: a segment of a ROS name
export function groupNameProblem(name: string, taken: string[]): string | null {
  if (!/^[A-Za-z][A-Za-z0-9_]*$/.test(name)) return "letters, digits and _, starting with a letter";
  return taken.includes(name) ? `there is a group '${name}' already` : null;
}

// jitter_warn as the graph file reads it: 10% (or 10), more than 0 and at most 100
export function jitterProblem(v: string): string | null {
  const t = v.trim().replace(/%$/, "");
  const n = Number(t);
  return t !== "" && Number.isFinite(n) && n > 0 && n <= 100 ? null : "a part of the period, more than 0% and at most 100%, as 10%";
}

export function intProblem(v: string, min: number, max: number | null): string | null {
  if (!/^\d+$/.test(v.trim())) return "a whole number";
  const n = Number(v.trim());
  return n < min || (max !== null && n > max) ? `from ${min}${max !== null ? ` to ${max}` : " up"}` : null;
}
