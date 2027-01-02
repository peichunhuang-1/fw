// Where a node dropped from the palette goes: centered on the pointer, or, when that covers another node (the robot
// node's ports, a block), at the nearest place that covers none. Sizes are the measured ones; a new node's is guessed.
export interface Rect {
  x: number;
  y: number;
  width: number;
  height: number;
}

export const NEW_NODE = { width: 180, height: 80 }; // as layout.ts takes an unmeasured node
const GAP = 16; // kept clear round each node
const STEP = 20; // between the places tried
const RINGS = 40; // so no farther than 800 from the pointer

const hits = (a: Rect, b: Rect, gap = GAP) =>
  a.x < b.x + b.width + gap && b.x < a.x + a.width + gap && a.y < b.y + b.height + gap && b.y < a.y + a.height + gap;

// The top-left of the new node
export function freeSpot(
  at: { x: number; y: number },
  size: { width: number; height: number },
  taken: Rect[],
): { x: number; y: number } {
  const start = { x: at.x - size.width / 2, y: at.y - size.height / 2 };
  const free = (x: number, y: number) => !taken.some((t) => hits({ x, y, ...size }, t));
  if (free(start.x, start.y)) return start;
  for (let r = 1; r <= RINGS; r++) {
    let best: { x: number; y: number; d: number } | null = null;
    for (let i = -r; i <= r; i++)
      for (const [dx, dy] of [
        [i, -r],
        [i, r],
        [-r, i],
        [r, i],
      ] as const) {
        const x = start.x + dx * STEP,
          y = start.y + dy * STEP,
          d = Math.hypot(dx, dy);
        if ((!best || d < best.d) && free(x, y)) best = { x, y, d };
      }
    if (best) return { x: best.x, y: best.y };
  }
  return start;
}

// Where a node goes that something has grown over: the nearest place clear of all of it, to the left of everything when
// there is none near. null: nothing is over it
export function asideOf(node: Rect, over: Rect[]): { x: number; y: number } | null {
  const covered = (r: Rect) => over.some((o) => hits(r, o, 0));
  if (!covered(node)) return null;
  const near = freeSpot({ x: node.x + node.width / 2, y: node.y + node.height / 2 }, node, over);
  if (!covered({ ...node, ...near })) return near;
  return { x: Math.min(...over.map((o) => o.x)) - GAP - node.width, y: node.y };
}
