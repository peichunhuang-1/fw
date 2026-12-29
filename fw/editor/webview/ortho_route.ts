// An edge's line, all in right angles: the one the last automatic layout drew while its ends are where they were, or
// else one worked out here. Every edge leaves its node to the right and comes into the other from the left.
export type Point = { x: number; y: number };
export type Rect = { x: number; y: number; width: number; height: number };

export const STUB = 20; // how far a line goes straight out of a port before it turns
const LANE = 8; // between the lines of one node that go round
const RADIUS = 8; // of a corner
const STANDS = 2; // how far an end may be from where the layout had it, rounding included

// The layout's line, while both its ends are still where they were; the turns next to an end follow it the little
// that rounding moved it
export function keptRoute(route: [number, number][] | undefined, s: Point, t: Point): Point[] | null {
  if (!route || route.length < 2) return null;
  const points = route.map(([x, y]) => ({ x, y }));
  const first = points[0]!,
    last = points[points.length - 1]!;
  const near = (a: Point, b: Point) => Math.abs(a.x - b.x) <= STANDS && Math.abs(a.y - b.y) <= STANDS;
  if (!near(first, s) || !near(last, t)) return null;
  for (let i = 1; i < points.length - 1 && points[i]!.y === first.y; i++) points[i] = { ...points[i]!, y: s.y };
  for (let i = points.length - 2; i > 0 && points[i]!.y === last.y; i--) points[i] = { ...points[i]!, y: t.y };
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
  if (boxes.length === 0)
    boxes.push({ x: Math.min(s.x, t.x), y: Math.min(s.y, t.y), width: 0, height: Math.abs(t.y - s.y) });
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
  const p = tidyRepeats(points);
  const start = p[0];
  if (!start) return "";
  let d = `M ${start.x} ${start.y}`;
  for (let i = 1; i < p.length - 1; i++) {
    const [a, b, c] = [p[i - 1]!, p[i]!, p[i + 1]!];
    const r = Math.min(RADIUS, Math.hypot(b.x - a.x, b.y - a.y) / 2, Math.hypot(c.x - b.x, c.y - b.y) / 2);
    const towards = (from: Point, to: Point, by: number) => {
      const len = Math.hypot(to.x - from.x, to.y - from.y) || 1;
      return { x: from.x + ((to.x - from.x) * by) / len, y: from.y + ((to.y - from.y) * by) / len };
    };
    const before = towards(b, a, r),
      after = towards(b, c, r);
    d += ` L ${before.x} ${before.y} Q ${b.x} ${b.y} ${after.x} ${after.y}`;
  }
  const end = p[p.length - 1]!;
  return `${d} L ${end.x} ${end.y}`;
}

// The points less each that is where the one before it is
function tidyRepeats(points: Point[]): Point[] {
  return points.filter((q, i) => {
    const before = points[i - 1];
    return !before || q.x !== before.x || q.y !== before.y;
  });
}

// The points of a roundedPath, with one more in the middle of each corner's curve
export function pathPoints(d: string): Point[] {
  const out: Point[] = [];
  for (const [, op, args = ""] of d.matchAll(/([MLQ])([^MLQ]*)/g)) {
    const [n0 = NaN, n1 = NaN, n2 = NaN, n3 = NaN] = args
      .trim()
      .split(/[\s,]+/)
      .map(Number);
    const from = out[out.length - 1];
    if (op === "Q" && from)
      out.push({ x: (from.x + 2 * n0 + n2) / 4, y: (from.y + 2 * n1 + n3) / 4 }, { x: n2, y: n3 });
    else if (op === "Q") out.push({ x: n2, y: n3 });
    else out.push({ x: n0, y: n1 });
  }
  return out;
}

// ---- Routing round the nodes, all lines at once ----
// What a line needs: its ends (s leaves to the right, t comes in from the left), and the nodes at its ends. kept: a line
// that stands as it is (the last automatic layout's): it is not routed again, only taken into account.
export type Wire = { id: string; s: Point; t: Point; kept: Point[] | null };

const CLEAR = 12; // how far a line stays from a node it goes round
const BEND = 40; // what a turn costs, in pixels of length
const SHARED = 60; // what running along another line costs, per segment: they are moved apart afterwards
const NEAR = 4; // two lines this close on the same axis lie on each other
const WINDOW = 320; // how far round its ends a line looks for its way, before it looks everywhere

class Taken {
  private v = new Map<number, [number, number][]>(); // by x: the y spans of vertical segments
  private h = new Map<number, [number, number][]>(); // by y: the x spans of horizontal ones
  add(a: Point, b: Point) {
    if (a.x === b.x && a.y === b.y) return;
    const [m, k, lo, hi] =
      a.x === b.x
        ? [this.v, a.x, Math.min(a.y, b.y), Math.max(a.y, b.y)]
        : [this.h, a.y, Math.min(a.x, b.x), Math.max(a.x, b.x)];
    const key = Math.round(k / NEAR);
    for (const kk of [key - 1, key, key + 1]) if (!m.has(kk)) m.set(kk, []);
    m.get(key)!.push([lo, hi]);
  }
  // Whether the segment runs along one taken, more than where lines meet at a port
  overlaps(a: Point, b: Point): boolean {
    const vertical = a.x === b.x;
    const m = vertical ? this.v : this.h;
    const k = vertical ? a.x : a.y;
    const lo = vertical ? Math.min(a.y, b.y) : Math.min(a.x, b.x),
      hi = vertical ? Math.max(a.y, b.y) : Math.max(a.x, b.x);
    const key = Math.round(k / NEAR);
    for (const kk of [key - 1, key, key + 1])
      for (const [l, h] of m.get(kk) ?? []) if (Math.min(h, hi) - Math.max(l, lo) > 1) return true;
    return false;
  }
}

const inside = (p: Point, r: Rect) => p.x > r.x && p.x < r.x + r.width && p.y > r.y && p.y < r.y + r.height;
// Whether the segment (across or down) goes into the node
const cuts = (p: Point, q: Point, r: Rect) =>
  Math.max(p.x, q.x) > r.x &&
  Math.min(p.x, q.x) < r.x + r.width &&
  Math.max(p.y, q.y) > r.y &&
  Math.min(p.y, q.y) < r.y + r.height;
// Each segment of a line: the point it starts from and the one it ends at
const segments = (ps: Point[]): [Point, Point][] => ps.slice(1).map((q, i) => [ps[i]!, q]);
const clear = (ps: Point[], walls: Rect[]) => segments(ps).every(([p, q]) => walls.every((r) => !cuts(p, q, r)));
const grow = (r: Rect, by: number): Rect => ({
  x: r.x - by,
  y: r.y - by,
  width: r.width + 2 * by,
  height: r.height + 2 * by,
});

// The fewest turns and the shortest way from a to b on lines between the nodes, avoiding running along taken lines
function search(a: Point, b: Point, walls: Rect[], taken: Taken, extraX: number[], extraY: number[]): Point[] | null {
  const xs = [
    ...new Set([a.x, b.x, ...extraX, ...walls.flatMap((r) => [r.x, r.x + r.width])].map((v) => Math.round(v * 2) / 2)),
  ].sort((p, q) => p - q);
  const ys = [
    ...new Set([a.y, b.y, ...extraY, ...walls.flatMap((r) => [r.y, r.y + r.height])].map((v) => Math.round(v * 2) / 2)),
  ].sort((p, q) => p - q);
  // A channel's middle too: lines between two nodes go down the middle of the gap
  const mids = (vs: number[]) => {
    const out: number[] = [];
    for (let i = 1; i < vs.length; i++) {
      const lo = vs[i - 1]!,
        hi = vs[i]!;
      if (hi - lo > 2 * NEAR) out.push((lo + hi) / 2);
    }
    return out;
  };
  const X = [...new Set([...xs, ...mids(xs)])].sort((p, q) => p - q);
  const Y = [...new Set([...ys, ...mids(ys)])].sort((p, q) => p - q);
  const W = X.length,
    H = Y.length;
  const ai = X.indexOf(Math.round(a.x * 2) / 2),
    aj = Y.indexOf(Math.round(a.y * 2) / 2);
  const bi = X.indexOf(Math.round(b.x * 2) / 2),
    bj = Y.indexOf(Math.round(b.y * 2) / 2);
  if (ai < 0 || aj < 0 || bi < 0 || bj < 0) return null;
  // What is in a node, by cell and by step: each node marks the cells and steps strictly inside it (its sides are on
  // the grid's lines)
  const firstAbove = (vs: number[], v: number) => {
    let lo = 0,
      hi = vs.length;
    while (lo < hi) {
      const m = (lo + hi) >> 1;
      if (vs[m]! > v) hi = m;
      else lo = m + 1;
    }
    return lo;
  };
  const free = new Uint8Array(W * H).fill(1);
  const across = new Uint8Array(W * H).fill(1); // the step from (i, j) to (i + 1, j)
  const down = new Uint8Array(W * H).fill(1); // from (i, j) to (i, j + 1)
  for (const r of walls) {
    const i0 = firstAbove(X, r.x),
      i1 = firstAbove(X, r.x + r.width - 1e-9); // X[i0..i1) strictly inside
    const j0 = firstAbove(Y, r.y),
      j1 = firstAbove(Y, r.y + r.height - 1e-9);
    const il = Math.max(0, i0 - 1),
      jl = Math.max(0, j0 - 1); // the line on its left side, or above it
    for (let i = il; i < Math.min(W, i1 + 1); i++)
      for (let j = jl; j < Math.min(H, j1 + 1); j++) {
        const inX = i >= i0 && i < i1,
          inY = j >= j0 && j < j1;
        if (inX && inY) free[i * H + j] = 0;
        if (inY && i + 1 < W && X[i]! >= r.x && X[i + 1]! <= r.x + r.width) across[i * H + j] = 0;
        if (inX && j + 1 < H && Y[j]! >= r.y && Y[j + 1]! <= r.y + r.height) down[i * H + j] = 0;
      }
  }
  const open = (i: number, j: number, i2: number, j2: number) => {
    if (free[i2 * H + j2] === 0) return false;
    if (j === j2) return across[Math.min(i, i2) * H + j] === 1;
    return down[i * H + Math.min(j, j2)] === 1;
  };
  // State: a point and the way it was reached (0 right, 1 left, 2 down, 3 up); it starts going right
  const N = W * H * 4;
  const cost = new Float64Array(N).fill(Infinity);
  const from = new Int32Array(N).fill(-1);
  // A binary heap of [estimate, state]; every index below is under heap.length
  const heap: [number, number][] = [];
  const key = (i: number) => heap[i]![0];
  const swap = (i: number, k: number) => ([heap[i], heap[k]] = [heap[k]!, heap[i]!]);
  const push = (f: number, s: number) => {
    heap.push([f, s]);
    let i = heap.length - 1;
    while (i > 0) {
      const p = (i - 1) >> 1;
      if (key(p) <= key(i)) break;
      swap(p, i);
      i = p;
    }
  };
  // Called only while the heap is not empty
  const pop = (): [number, number] => {
    const top = heap[0]!,
      last = heap.pop()!;
    if (heap.length > 0) {
      heap[0] = last;
      let i = 0;
      for (;;) {
        const l = 2 * i + 1,
          r = l + 1;
        let m = i;
        if (l < heap.length && key(l) < key(m)) m = l;
        if (r < heap.length && key(r) < key(m)) m = r;
        if (m === i) break;
        swap(m, i);
        i = m;
      }
    }
    return top;
  };
  // X and Y below are indexed only with i in [0, W) and j in [0, H)
  const h = (i: number, j: number) => Math.abs(X[i]! - b.x) + Math.abs(Y[j]! - b.y);
  const start = (ai * H + aj) * 4 + 0;
  cost[start] = 0;
  push(h(ai, aj), start);
  const DI = [1, -1, 0, 0],
    DJ = [0, 0, 1, -1];
  let end = -1,
    best = Infinity;
  while (heap.length > 0) {
    const [f, s] = pop();
    if (f >= best) break;
    const d = s & 3,
      p = s >> 2,
      i = Math.floor(p / H),
      j = p % H;
    const here = cost[s]!;
    if (f - h(i, j) > here + 1e-6) continue;
    if (i === bi && j === bj) {
      // From here it goes right, into the port: not after coming in going left
      const total = d === 1 ? Infinity : here + (d === 0 ? 0 : BEND);
      if (total < best) {
        best = total;
        end = s;
      }
      continue;
    }
    for (let nd = 0; nd < 4; nd++) {
      if ((d ^ 1) === nd && d >> 1 === nd >> 1) continue; // no going back
      const i2 = i + DI[nd]!,
        j2 = j + DJ[nd]!;
      if (i2 < 0 || j2 < 0 || i2 >= W || j2 >= H || !open(i, j, i2, j2)) continue;
      const pa = { x: X[i]!, y: Y[j]! },
        pb = { x: X[i2]!, y: Y[j2]! };
      const c =
        here +
        Math.abs(pb.x - pa.x) +
        Math.abs(pb.y - pa.y) +
        (nd !== d ? BEND : 0) +
        (taken.overlaps(pa, pb) ? SHARED : 0);
      const s2 = (i2 * H + j2) * 4 + nd;
      if (c < cost[s2]! - 1e-6) {
        cost[s2] = c;
        from[s2] = s;
        push(c + h(i2, j2), s2);
      }
    }
  }
  if (end < 0) return null;
  const path: Point[] = [];
  for (let s = end; s >= 0; s = from[s]!) {
    const p = s >> 2;
    path.push({ x: X[Math.floor(p / H)]!, y: Y[p % H]! });
  }
  path.reverse();
  return turnsOnly(path);
}

// The line's ends and the points where it turns
function turnsOnly(line: Point[]): Point[] {
  return line.filter((q, k) => {
    const before = line[k - 1],
      after = line[k + 1];
    return !before || !after || !((before.x === q.x && q.x === after.x) || (before.y === q.y && q.y === after.y));
  });
}

// The room round a node, less the side a point is on, so that the point is outside it
function giveWay(r: Rect, raw: Rect, p: Point): Rect {
  const right = raw.x + raw.width,
    bottom = raw.y + raw.height;
  if (p.x >= right) return { ...r, width: p.x - r.x };
  if (p.x <= raw.x) return { ...r, x: p.x, width: r.x + r.width - p.x };
  if (p.y >= bottom) return { ...r, height: p.y - r.y };
  return { ...r, y: p.y, height: r.y + r.height - p.y };
}

// The points where a line turns, its ends kept
function tidy(line: Point[]): Point[] {
  return turnsOnly(tidyRepeats(line));
}

// Every line, round the nodes: the kept ones as they are, then the others one by one, each keeping off what the ones
// before it took. A line with no way round has the simple one (orthoRoute).
export function routeAll(wires: Wire[], nodes: Rect[]): Record<string, Point[]> {
  const out: Record<string, Point[]> = {};
  const taken = new Taken();
  const take = (ps: Point[]) => segments(ps).forEach(([p, q]) => taken.add(p, q));
  // A layout's line that goes far round (ELK does that with a line back across levels) is routed here instead
  const length = (ps: Point[]) => segments(ps).reduce((n, [p, q]) => n + Math.abs(q.x - p.x) + Math.abs(q.y - p.y), 0);
  wires = wires.map((w) =>
    w.kept && length(w.kept) > 2 * (Math.abs(w.t.x - w.s.x) + Math.abs(w.t.y - w.s.y)) + 400 ? { ...w, kept: null } : w,
  );
  for (const w of wires)
    if (w.kept) {
      out[w.id] = w.kept;
      take(w.kept);
    }
  const walls = nodes.map((r) => ({ raw: r, grown: grow(r, CLEAR) }));
  // The short ones first: they have the fewest ways
  const rest = wires
    .filter((w) => !w.kept)
    .sort(
      (p, q) => Math.abs(p.t.x - p.s.x) + Math.abs(p.t.y - p.s.y) - (Math.abs(q.t.x - q.s.x) + Math.abs(q.t.y - q.s.y)),
    );
  for (const w of rest) {
    // Ends closer than two stubs (forward) meet halfway; a node closer to a port than a stub, halfway to it
    const stub = w.t.x > w.s.x && w.t.x - w.s.x < 2 * STUB ? (w.t.x - w.s.x) / 2 : STUB;
    const across = (y: number, r: Rect) => y > r.y && y < r.y + r.height;
    const ahead = nodes
      .filter((r) => across(w.s.y, r) && r.x >= w.s.x && r.x < w.s.x + stub)
      .map((r) => (r.x - w.s.x) / 2);
    const behind = nodes
      .filter((r) => across(w.t.y, r) && r.x + r.width <= w.t.x && r.x + r.width > w.t.x - stub)
      .map((r) => (w.t.x - r.x - r.width) / 2);
    const a = { x: w.s.x + Math.min(stub, ...ahead), y: w.s.y },
      b = { x: w.t.x - Math.min(stub, ...behind), y: w.t.y };
    // Next to an end, where two nodes are closer than the room a line needs, the node's room gives way on that side
    const mine = walls.flatMap(({ raw, grown }) => {
      if (inside(a, raw) || inside(b, raw)) return [];
      let r = grown;
      for (const p of [a, b]) if (inside(p, r)) r = giveWay(r, raw, p);
      return [r];
    });
    const mid = (a.x + b.x) / 2,
      midY = (a.y + b.y) / 2;
    const extraX = [mid, mid - LANE, mid + LANE, mid - 2 * LANE, mid + 2 * LANE];
    const extraY = [midY];
    const box = {
      x: Math.min(a.x, b.x) - WINDOW,
      y: Math.min(a.y, b.y) - WINDOW,
      width: Math.abs(a.x - b.x) + 2 * WINDOW,
      height: Math.abs(a.y - b.y) + 2 * WINDOW,
    };
    const near = mine.filter(
      (r) => r.x < box.x + box.width && r.x + r.width > box.x && r.y < box.y + box.height && r.y + r.height > box.y,
    );
    let found = search(a, b, near, taken, extraX, extraY);
    if ((!found || !clear(found, mine)) && near.length < mine.length) found = search(a, b, mine, taken, extraX, extraY);
    const line = found ? [w.s, ...found, w.t] : orthoRoute(w.s, w.t, null, null);
    const clean = tidy(line);
    out[w.id] = clean;
    take(clean);
  }
  nudge(out, new Set(wires.filter((w) => w.kept).map((w) => w.id)));
  return out;
}

// Lines that run along each other are moved apart, LANE by LANE, round where they were: a segment between two turns
// moves, the ones at the ends (out of a port and into one) stay. A kept line stays where it is; the others go round it.
function nudge(lines: Record<string, Point[]>, fixed: Set<string>) {
  // ps[k] to ps[k + 1], with 1 <= k < ps.length - 2
  type S = { ps: Point[]; k: number; vertical: boolean; at: number; lo: number; hi: number; still: boolean };
  const segs: S[] = [];
  for (const [id, ps] of Object.entries(lines))
    for (let k = 1; k < ps.length - 2; k++) {
      const a = ps[k]!,
        b = ps[k + 1]!;
      const vertical = a.x === b.x;
      segs.push({
        ps,
        k,
        vertical,
        at: vertical ? a.x : a.y,
        lo: vertical ? Math.min(a.y, b.y) : Math.min(a.x, b.x),
        hi: vertical ? Math.max(a.y, b.y) : Math.max(a.x, b.x),
        still: fixed.has(id),
      });
    }
  for (const vertical of [true, false]) {
    const mine = segs.filter((g) => g.vertical === vertical).sort((p, q) => p.at - q.at || p.lo - q.lo);
    const done = new Set<S>();
    for (const g of mine) {
      if (done.has(g)) continue;
      // The segments on this line that overlap it, and those that overlap them
      const bunch = [g];
      done.add(g);
      for (let grew = true; grew;) {
        grew = false;
        for (const o of mine)
          if (
            !done.has(o) &&
            Math.abs(o.at - g.at) < NEAR &&
            bunch.some((x) => Math.min(x.hi, o.hi) - Math.max(x.lo, o.lo) > 1)
          ) {
            bunch.push(o);
            done.add(o);
            grew = true;
          }
      }
      const moving = bunch.filter((x) => !x.still);
      if (bunch.length < 2 || moving.length === 0) continue;
      // Ordered so that they cross least: by where they come from
      moving.sort((p, q) => side(p.ps, p.k, vertical) - side(q.ps, q.k, vertical) || p.lo - q.lo);
      const keepsMiddle = bunch.some((x) => x.still);
      const offsets = keepsMiddle
        ? moving.map((_, i) => (i % 2 === 0 ? 1 : -1) * Math.ceil((i + 1) / 2))
        : moving.map((_, i) => i - (moving.length - 1) / 2);
      moving.forEach(({ ps, k }, i) => {
        const by = offsets[i]! * LANE;
        for (const n of [k, k + 1]) {
          const p = ps[n]!;
          ps[n] = vertical ? { ...p, x: p.x + by } : { ...p, y: p.y + by };
        }
      });
    }
  }
}

// Which way the line comes into the segment from: before it, how far along the other axis
function side(ps: Point[], k: number, vertical: boolean): number {
  const a = ps[k - 1]!,
    b = ps[k]!,
    c = ps[k + 1]!;
  return vertical ? a.x - b.x + (c.y > b.y ? 0 : 1e4) : a.y - b.y;
}
