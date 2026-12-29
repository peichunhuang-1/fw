// Where the nodes are on the canvas. It is kept out of the graph file; a file missing or not matching just means the
// nodes it does not place are placed automatically.
import * as fs from "node:fs";
import type { Positions } from "../shared/protocol";

// An edge's line as the last automatic layout drew it, ends included; it stands only while its ends are still there
export type Routes = Record<string, [number, number][]>;

// The ports of a group's blocks its folded node shows, by group: chosen in the group's tab
export type Exposed = Record<string, string[]>;

export const layoutPath = (graphFile: string) => graphFile.replace(/\.yaml$/, "") + ".layout.json";

// Where one target's canvas has the nodes, and the lines of its last automatic layout
export interface Placed {
  nodes: Positions;
  edges: Routes;
}

// The lines that go with a set of nodes moved as one, each set from the same place to another: those between two of its
// nodes, moved as far. A set whose nodes moved apart keeps none: another of them may be in a line's way.
export function carriedRoutes(
  sets: string[][],
  edges: { id: string; source: string; target: string }[],
  routes: Routes,
  before: Positions,
  after: Positions,
): Routes {
  const out: Routes = {};
  for (const set of sets) {
    const ids = set.filter((id) => id in before);
    if (ids.length === 0 || ids.some((id) => !(id in after))) continue;
    // Every id is in both, as checked above
    const by = ids.map((id): [number, number] => [after[id]!.x - before[id]!.x, after[id]!.y - before[id]!.y]);
    const [dx, dy] = by[0]!;
    if (by.some(([x, y]) => Math.abs(x - dx) > 0.5 || Math.abs(y - dy) > 0.5)) continue;
    for (const e of edges) {
      const route = routes[e.id];
      if (route && ids.includes(e.source) && ids.includes(e.target))
        out[e.id] = route.map(([x, y]) => [x + dx, y + dy]);
    }
  }
  return out;
}

// A record's entries in the order sort() puts its keys
const byKey = <T>(r: Record<string, T>): [string, T][] =>
  Object.entries(r).sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0));

const sortedNodes = (nodes: Positions): Positions =>
  Object.fromEntries(byKey(nodes).map(([id, n]) => [id, { x: Math.round(n.x), y: Math.round(n.y) }]));

// Sorted and whole numbers, so that a move is one line in a diff; an edge's line on one line of its own.
// sim: the sim target's own places, when they are not the real target's; without them it has the same.
export function writeLayoutText(
  nodes: Positions,
  edges: Routes = {},
  exposed: Exposed = {},
  sim: Placed | null = null,
): string {
  const own = layoutText(nodes, edges, exposed);
  if (!sim) return own;
  const simText = layoutText(sim.nodes, sim.edges, {});
  if (simText === layoutText(nodes, edges, {})) return own;
  const inside = simText.replace('  "version": 1,\n', "").trimEnd().replace(/\n/g, "\n  ");
  return `${own.slice(0, -3)},\n  "sim": ${inside}\n}\n`;
}

function layoutText(nodes: Positions, edges: Routes, exposed: Exposed): string {
  const sorted = sortedNodes(nodes);
  const groups: Exposed = {};
  for (const [g, ports] of byKey(exposed)) if (ports.length > 0) groups[g] = [...new Set(ports)].sort();
  const text = JSON.stringify(
    { version: 1, nodes: sorted, ...(Object.keys(groups).length > 0 ? { exposed: groups } : {}) },
    null,
    2,
  );
  const sortedEdges = byKey(edges);
  if (sortedEdges.length === 0) return text + "\n";
  const lines = sortedEdges.map(
    ([id, route]) =>
      `    ${JSON.stringify(id)}: ${JSON.stringify(route.map(([x, y]) => [Math.round(x), Math.round(y)]))}`,
  );
  return `${text.slice(0, -2)},\n  "edges": {\n${lines.join(",\n")}\n  }\n}\n`;
}

export function readLayoutRoutes(text: string): Routes {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch {
    return {};
  }
  const edges = (doc as { version?: unknown; edges?: unknown } | null)?.edges;
  if ((doc as { version?: unknown } | null)?.version !== 1 || typeof edges !== "object" || edges === null) return {};
  const out: Routes = {};
  const point = (p: unknown): p is [number, number] =>
    Array.isArray(p) && p.length === 2 && p.every((v) => typeof v === "number" && Number.isFinite(v));
  for (const [id, line] of Object.entries(edges))
    if (Array.isArray(line) && line.length >= 2 && line.every(point)) out[id] = line;
  return out;
}

export function readLayoutText(text: string): Positions {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch {
    return {};
  }
  const nodes = (doc as { version?: unknown; nodes?: unknown } | null)?.nodes;
  if ((doc as { version?: unknown } | null)?.version !== 1 || typeof nodes !== "object" || nodes === null) return {};
  const out: Positions = {};
  for (const [id, p] of Object.entries(nodes)) {
    const { x, y } = (p ?? {}) as { x?: unknown; y?: unknown };
    if (typeof x === "number" && typeof y === "number" && Number.isFinite(x) && Number.isFinite(y)) out[id] = { x, y };
  }
  return out;
}

export function readLayoutExposed(text: string): Exposed {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch {
    return {};
  }
  const exposed = (doc as { exposed?: unknown } | null)?.exposed;
  if ((doc as { version?: unknown } | null)?.version !== 1 || typeof exposed !== "object" || exposed === null)
    return {};
  const out: Exposed = {};
  for (const [g, ports] of Object.entries(exposed))
    if (Array.isArray(ports))
      out[g] = ports.filter((p): p is string => typeof p === "string" && /^[^.]+\.[^.]+$/.test(p));
  return out;
}

// The sim target's own places; null: it has the real target's
export function readLayoutSim(text: string): Placed | null {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch {
    return null;
  }
  const { version, sim } = (doc ?? {}) as { version?: unknown; sim?: unknown };
  if (version !== 1 || typeof sim !== "object" || sim === null) return null;
  const own = JSON.stringify({ ...sim, version });
  return { nodes: readLayoutText(own), edges: readLayoutRoutes(own) };
}

export function readLayoutFile(file: string): Placed & { text: string; exposed: Exposed; sim: Placed | null } {
  let text = "";
  try {
    text = fs.readFileSync(file, "utf8");
  } catch {
    return { text, nodes: {}, edges: {}, exposed: {}, sim: null };
  }
  return {
    text,
    nodes: readLayoutText(text),
    edges: readLayoutRoutes(text),
    exposed: readLayoutExposed(text),
    sim: readLayoutSim(text),
  };
}

// One write at a time, the last one wins; a rename makes it whole for anyone reading
export class LayoutWriter {
  private writing: Promise<void> = Promise.resolve();

  constructor(
    private file: string,
    private onError: (message: string) => void,
  ) {}

  write(text: string): Promise<void> {
    this.writing = this.writing.then(async () => {
      const temp = `${this.file}.${process.pid}.tmp`;
      try {
        await fs.promises.writeFile(temp, text);
        await fs.promises.rename(temp, this.file);
      } catch (e) {
        this.onError(`could not write ${this.file}: ${String(e)}`);
        await fs.promises.rm(temp, { force: true }).catch(() => {});
      }
    });
    return this.writing;
  }
}
