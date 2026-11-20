// Edges brought above the nodes, in the graph editor and the tree's data view alike
import type { Edge } from "@xyflow/react";

// An edge comes forward as a copy above the nodes that takes no mouse, so that a line over a port never gets in the
// way of connecting from it; the edge itself stays where it is, below the nodes, and is what takes the mouse.
// lit: in focus (what the mouse is on, or else what is selected): drawn lit, and with any lit the rest are dimmed.
// raised: drawn as they are, only above the nodes: a line that runs back under a card would otherwise be hidden by it.
export function withFocus(edges: Edge[], lit: Set<string>, raised: Set<string> = new Set()): Edge[] {
  if (lit.size === 0 && raised.size === 0) return edges;
  const dim = (e: Edge) => lit.size > 0 && !lit.has(e.id);
  const copies = edges.filter((e) => lit.has(e.id) || raised.has(e.id)).map((e): Edge => {
    const own = (e.className ?? "").split(" ").filter(Boolean);
    return {
      ...e,
      id: `lit:${e.id}`,
      className: (lit.has(e.id) ? ["edge-lit", ...own.map((c) => `lit-${c}`)] : ["edge-raised", ...own, ...(dim(e) ? ["edge-dim"] : [])]).join(" "),
      selected: false,
      selectable: false,
      focusable: false,
      deletable: false,
      interactionWidth: 0,
      zIndex: 2000,
    };
  });
  return [...edges.map((e) => (dim(e) ? { ...e, className: `${e.className ?? ""} edge-dim`.trim() } : e)), ...copies];
}
