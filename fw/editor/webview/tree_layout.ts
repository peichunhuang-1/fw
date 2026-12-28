// The control view's layout: top to bottom, children in file order, nothing placed by hand; and the places
// a node can be dropped, between siblings or under a node that takes a child
import type { TreeNodeView, TreeView } from "../shared/tree_protocol";

const CARD_WIDTH = 208;
const GAP = 28; // between siblings' subtrees
const ROW_GAP = 56; // between rows
const HEAD = 44; // a card's kind and name
const LINE = 20; // each port or setting under them

export interface Box {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface Slot {
  parent: number[] | null; // null: the root, for a file without one
  index: number;
  x: number; // its middle
  y: number; // its top
  height: number;
}

export interface TreeLayout {
  boxes: Map<string, Box>;
  slots: Slot[];
}

// What a card lists: a built-in node's settings; a leaf's or SubTree's ports as written, a key read
// (goal ← {goal}), written (cmd → {cmd}) or a value (speed = 0.5); a port not written is left out
export function cardLines(n: TreeNodeView): string[] {
  if (n.ports.length > 0) {
    const arrow = { in: "←", out: "→", inout: "↔", resource: "◇" } as const;
    return n.ports
      .filter((p) => p.value !== null)
      .map((p) =>
        /^["']?\{.*\}["']?$/.test(p.value!) || p.dir !== "in"
          ? `${p.name} ${arrow[p.dir]} ${p.value}`
          : `${p.name} = ${p.value}`,
      );
  }
  return n.settings.map((s) => `${s.key}: ${s.text}`);
}

export const cardHeight = (n: TreeNodeView) => HEAD + LINE * cardLines(n).length;

const takesChild = (n: TreeNodeView) => n.cls === "control" || (n.cls === "decorator" && n.children.length === 0);

export function layoutTree(tree: TreeView): TreeLayout {
  const byId = new Map(tree.nodes.map((n) => [n.id, n]));
  const boxes = new Map<string, Box>();
  const slots: Slot[] = [];
  if (!tree.hasRoot || tree.nodes.length === 0) {
    slots.push({ parent: null, index: 0, x: CARD_WIDTH / 2, y: 0, height: HEAD });
    return { boxes, slots };
  }
  // Row heights: the tallest card of each depth
  const rows: number[] = [];
  const depthOf = new Map<string, number>();
  for (const n of tree.nodes) {
    const d = n.parent === null ? 0 : depthOf.get(n.parent)! + 1;
    depthOf.set(n.id, d);
    rows[d] = Math.max(rows[d] ?? 0, cardHeight(n));
  }
  // One more than rows: rowTop[d + 1] is under the deepest row
  const rowTop: number[] = [0];
  for (const row of rows) rowTop.push(rowTop[rowTop.length - 1]! + (row ?? HEAD) + ROW_GAP);
  // Subtree widths, then places from the left
  const width = new Map<string, number>();
  const measure = (n: TreeNodeView): number => {
    const kids = n.children.map((c) => measure(byId.get(c)!));
    const w = Math.max(CARD_WIDTH, kids.reduce((a, b) => a + b, 0) + GAP * Math.max(0, kids.length - 1));
    width.set(n.id, w);
    return w;
  };
  const root = tree.nodes[0]!; // not empty, as checked above
  measure(root);
  const place = (n: TreeNodeView, left: number) => {
    const w = width.get(n.id)!;
    const d = depthOf.get(n.id)!;
    boxes.set(n.id, { x: left + (w - CARD_WIDTH) / 2, y: rowTop[d]!, width: CARD_WIDTH, height: cardHeight(n) });
    const kidsWidth = n.children.reduce((a, c) => a + width.get(c)!, 0) + GAP * Math.max(0, n.children.length - 1);
    let x = left + (w - kidsWidth) / 2;
    for (const c of n.children) {
      place(byId.get(c)!, x);
      x += width.get(c)! + GAP;
    }
  };
  place(root, 0);
  // Drop places: around each child of a control node; under a node with room for a child
  for (const n of tree.nodes) {
    if (!takesChild(n)) continue;
    const d = depthOf.get(n.id)!;
    const top = rowTop[d + 1]!;
    const own = boxes.get(n.id)!;
    if (n.children.length === 0) {
      slots.push({ parent: n.path, index: 0, x: own.x + CARD_WIDTH / 2, y: top, height: HEAD });
      continue;
    }
    const kids = n.children.map((c) => boxes.get(c)!);
    for (let i = 0; i <= kids.length; i++) {
      const before = kids[i - 1],
        after = kids[i]; // at least one of them is there
      const x = !before
        ? after!.x - GAP / 2
        : !after
          ? before.x + CARD_WIDTH + GAP / 2
          : (before.x + CARD_WIDTH + after.x) / 2;
      slots.push({ parent: n.path, index: i, x, y: top, height: rows[d + 1] ?? HEAD });
    }
  }
  return { boxes, slots };
}

const within = (path: number[], of: number[]) => path.length >= of.length && of.every((v, i) => path[i] === v);

// The nearest place to drop at (flow coordinates), within reach; for a node being moved, none inside it and none that
// leaves it where it is
export function nearestSlot(
  layout: TreeLayout,
  at: { x: number; y: number },
  moving: number[] | null,
  reach = 160,
): Slot | null {
  // A tree with no root has one place, and whatever is dropped becomes the root wherever it is let go: the canvas says
  // "drag a node here" in its middle, and the place itself is at the origin, which need not be in view
  const [first] = layout.slots;
  if (!moving && layout.slots.length === 1 && first?.parent === null) return first;
  let best: Slot | null = null;
  let bestDistance = reach;
  for (const s of layout.slots) {
    if (moving && s.parent && within(s.parent, moving)) continue;
    if (moving && s.parent && moving.length > 0) {
      const parent = moving.slice(0, -1);
      const i = moving[moving.length - 1]!;
      if (parent.length === s.parent.length && within(s.parent, parent) && (s.index === i || s.index === i + 1))
        continue;
    }
    if (moving && s.parent === null) continue;
    const dy = at.y < s.y ? s.y - at.y : at.y > s.y + s.height ? at.y - (s.y + s.height) : 0;
    const distance = Math.hypot(at.x - s.x, dy);
    if (distance < bestDistance) {
      best = s;
      bestDistance = distance;
    }
  }
  return best;
}
