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

const hits = (a: Rect, b: Rect) =>
  a.x < b.x + b.width + GAP && b.x < a.x + a.width + GAP && a.y < b.y + b.height + GAP && b.y < a.y + a.height + GAP;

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
