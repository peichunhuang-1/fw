// Which edges the canvas brings forward: those of what the mouse is on, or else of what is selected. Separate from
// the page so that a test can run it without one.
import type { GraphEdge } from "../shared/protocol";

export type EdgeFocus =
  | { kind: "edge"; id: string }
  | { kind: "node"; id: string }
  | { kind: "port"; node: string; port: string; side: "in" | "out" };

export function edgesInFocus(edges: GraphEdge[], focus: EdgeFocus[]): Set<string> {
  const touches = (e: GraphEdge, f: EdgeFocus) => {
    if (f.kind === "edge") return e.id === f.id;
    if (f.kind === "node") return e.source === f.id || e.target === f.id;
    return f.side === "out"
      ? e.source === f.node && e.sourcePort === f.port
      : e.target === f.node && e.targetPort === f.port;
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
