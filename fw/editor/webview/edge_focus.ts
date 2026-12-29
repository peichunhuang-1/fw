// Which line the mouse is on, and which lines the canvas brings forward: those of what the mouse is on, or else of what
// is selected. Separate from the page so that a test can run it without one.
import type { Edge } from "@xyflow/react";
import type { Point } from "./ortho_route";

export type EdgeFocus =
  | { kind: "edge"; id: string }
  | { kind: "node"; id: string }
  | { kind: "port"; node: string; port: string; side: "in" | "out" };

type Ends = Pick<Edge, "id" | "source" | "sourceHandle" | "target" | "targetHandle">;

export function edgesInFocus(edges: Ends[], focus: EdgeFocus[]): Set<string> {
  const touches = (e: Ends, f: EdgeFocus) => {
    if (f.kind === "edge") return e.id === f.id;
    if (f.kind === "node") return e.source === f.id || e.target === f.id;
    return f.side === "out"
      ? e.source === f.node && e.sourceHandle === f.port
      : e.target === f.node && e.targetHandle === f.port;
  };
  return new Set(edges.filter((e) => focus.some((f) => touches(e, f))).map((e) => e.id));
}

// What is in focus: a clicked line stays lit until it is no longer selected (a click on the empty canvas, or on
// something else), so the mouse passing over other things lights theirs as well, not instead. A selected node is
// replaced by what the mouse is on, as before.
export function focusOf(over: EdgeFocus | null, selectedNodes: string[], selectedEdges: string[]): EdgeFocus[] {
  const pinned = selectedEdges.map((id): EdgeFocus => ({ kind: "edge", id }));
  return [...pinned, ...(over ? [over] : selectedNodes.map((id): EdgeFocus => ({ kind: "node", id })))];
}

// ---- The line the mouse is on ----
// px on the screen. STAY: the line lit stays the one until another is nearer by this, or the light would jump between
// two of them as the hand shakes. ON: lines this close to each other where the mouse is lie on each other.
const STAY = 1;
const ON = 1.5;

/** The point of the line nearest to p, and how far it is */
function nearest(line: Point[], p: Point): { at: Point; far: number } {
  const [first] = line;
  if (!first) return { at: p, far: Infinity }; // a line of no points is nowhere
  let best = { at: first, far: Math.hypot(first.x - p.x, first.y - p.y) };
  for (let i = 1; i < line.length; i++) {
    const a = line[i - 1]!,
      b = line[i]!;
    const [dx, dy] = [b.x - a.x, b.y - a.y];
    const t = Math.max(0, Math.min(1, ((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy || 1)));
    const at = { x: a.x + t * dx, y: a.y + t * dy };
    const far = Math.hypot(at.x - p.x, at.y - p.y);
    if (far < best.far) best = { at, far };
  }
  return best;
}

export type Line = { id: string; points: Point[] };
/** The line pointed at, and all that lie there, itself among them, in the order given */
export type LineAt = { id: string; here: string[] };

// prefer: the ones to stay on among those as near as the nearest, the first of them there is. What lies there is told
// from the nearest line, not from the one lit: clicks in one place then go round the same lines, all of them.
export function lineAt(all: Line[], p: Point, zoom: number, prefer: (string | null)[] = []): LineAt | null {
  const lines = all.filter((l) => l.points.length > 0); // one of no points is nowhere to be pointed at
  if (lines.length === 0) return null;
  const found = lines.map((l) => ({ ...l, ...nearest(l.points, p) }));
  const least = found.reduce((a, b) => (b.far < a.far ? b : a));
  const by = (at: Point) => found.filter((l) => nearest(l.points, at).far * zoom <= ON).map((l) => l.id);
  const there = by(least.at);
  const near = found.filter((l) => (l.far - least.far) * zoom <= STAY || there.includes(l.id));
  const on = prefer.flatMap((id) => near.filter((l) => l.id === id))[0] ?? least;
  // Not among them, one at the other side of the mouse
  return { id: on.id, here: there.includes(on.id) ? there : by(on.at) };
}

/** What a click there selects: what is lit, and if that is the one selected, the next that lies there */
export function clickedLine(at: LineAt, selected: string | null): string {
  return at.id === selected ? (at.here[(at.here.indexOf(at.id) + 1) % at.here.length] ?? at.id) : at.id;
}
