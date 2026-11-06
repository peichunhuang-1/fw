// Which edges the canvas brings forward: those of what the mouse is on, or else of what is selected. Separate from
// the page so that a test can run it without one.
import type { GraphEdge } from "./protocol";

export type EdgeFocus =
  | { kind: "edge"; id: string }
  | { kind: "node"; id: string }
  | { kind: "port"; node: string; port: string; side: "in" | "out" };

export function edgesInFocus(edges: GraphEdge[], focus: EdgeFocus[]): Set<string> {
  const touches = (e: GraphEdge, f: EdgeFocus) => {
    if (f.kind === "edge") return e.id === f.id;
    if (f.kind === "node") return e.source === f.id || e.target === f.id;
    return f.side === "out" ? e.source === f.node && e.sourcePort === f.port : e.target === f.node && e.targetPort === f.port;
  };
  return new Set(edges.filter((e) => focus.some((f) => touches(e, f))).map((e) => e.id));
}
