// An edge's line, all in right angles: the one the last automatic layout drew while its ends are where they were, or
// else one worked out here. Every edge leaves its node to the right and comes into the other from the left.
export type Point = { x: number; y: number };
export type Rect = { x: number; y: number; width: number; height: number };

export const STUB = 20;  // how far a line goes straight out of a port before it turns
const LANE = 8;          // between the lines of one node that go round
const RADIUS = 8;        // of a corner
const STANDS = 2;        // how far an end may be from where the layout had it, rounding included

// The layout's line, while both its ends are still where they were; the turns next to an end follow it the little
// that rounding moved it
export function keptRoute(route: [number, number][] | undefined, s: Point, t: Point): Point[] | null {
  if (!route || route.length < 2) return null;
  const points = route.map(([x, y]) => ({ x, y }));
  const first = points[0], last = points[points.length - 1];
  const near = (a: Point, b: Point) => Math.abs(a.x - b.x) <= STANDS && Math.abs(a.y - b.y) <= STANDS;
  if (!near(first, s) || !near(last, t)) return null;
  for (let i = 1; i < points.length - 1 && points[i].y === first.y; i++) points[i] = { ...points[i], y: s.y };
  for (let i = points.length - 2; i > 0 && points[i].y === last.y; i--) points[i] = { ...points[i], y: t.y };
  points[0] = s;
  points[points.length - 1] = t;
  return points;
}

// A line from s to t, out of the right side of from and into the left side of to. Forward, it turns once halfway; back
// to its own node or one left of its end, it goes round: through the gap between the two nodes when one is above the
// other, or else above or below both, whichever is shorter. lane spreads the lines of one node that go round.
export function orthoRoute(s: Point, t: Point, from: Rect | null, to: Rect | null, lane = 0): Point[] {
  if (t.x - s.x >= 2 * STUB) {
    if (Math.abs(t.y - s.y) < 0.5) return [s, t];
    const mx = (s.x + t.x) / 2;
    return [s, { x: mx, y: s.y }, { x: mx, y: t.y }, t];
  }
  const out = STUB + lane * LANE;
  const a = Math.max(s.x, from ? from.x + from.width : s.x) + out;
  const b = Math.min(t.x, to ? to.x : t.x) - out;
  const boxes = [from, to].filter((r): r is Rect => r !== null);
  if (boxes.length === 0) boxes.push({ x: Math.min(s.x, t.x), y: Math.min(s.y, t.y), width: 0, height: Math.abs(t.y - s.y) });
  let y: number;
  if (from && to && from !== to && from.y + from.height + 2 * STUB <= to.y) y = (from.y + from.height + to.y) / 2;
  else if (from && to && from !== to && to.y + to.height + 2 * STUB <= from.y) y = (to.y + to.height + from.y) / 2;
  else {
    const above = Math.min(...boxes.map((r) => r.y)) - out;
    const below = Math.max(...boxes.map((r) => r.y + r.height)) + out;
    y = Math.abs(s.y - above) + Math.abs(t.y - above) < Math.abs(s.y - below) + Math.abs(t.y - below) ? above : below;
  }
  return [s, { x: a, y: s.y }, { x: a, y }, { x: b, y }, { x: b, y: t.y }, t];
}

// The SVG path through the points, corners rounded as far as the two lines at each allow
export function roundedPath(points: Point[]): string {
  const p = points.filter((q, i) => i === 0 || q.x !== points[i - 1].x || q.y !== points[i - 1].y);
  if (p.length === 0) return "";
  let d = `M ${p[0].x} ${p[0].y}`;
  for (let i = 1; i < p.length - 1; i++) {
    const [a, b, c] = [p[i - 1], p[i], p[i + 1]];
    const r = Math.min(RADIUS, Math.hypot(b.x - a.x, b.y - a.y) / 2, Math.hypot(c.x - b.x, c.y - b.y) / 2);
    const towards = (from: Point, to: Point, by: number) => {
      const len = Math.hypot(to.x - from.x, to.y - from.y) || 1;
      return { x: from.x + ((to.x - from.x) * by) / len, y: from.y + ((to.y - from.y) * by) / len };
    };
    const before = towards(b, a, r), after = towards(b, c, r);
    d += ` L ${before.x} ${before.y} Q ${b.x} ${b.y} ${after.x} ${after.y}`;
  }
  const end = p[p.length - 1];
  return `${d} L ${end.x} ${end.y}`;
}

