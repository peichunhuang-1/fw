// Which line the mouse is on, in the graph editor and the tree's data view alike. React Flow gives the one drawn last
// of those near the mouse; where lines run a few pixels apart that is often not the one pointed at. Here it is the
// nearest: that one is lit, and a click selects what is lit. Where lines lie on each other no hand can point at one: a
// click on the selected one selects the next of them.
import type { Edge } from "@xyflow/react";
import { useReactFlow, useStore } from "@xyflow/react";
import type { CSSProperties, MouseEvent as ReactMouseEvent } from "react";
import { useEffect, useRef, useState } from "react";
import type { Line, LineAt } from "./edge_focus";
import { clickedLine, lineAt } from "./edge_focus";
import type { Point } from "./ortho_route";
import { pathPoints } from "./ortho_route";

const EDGE = ".react-flow__edge";
const edgeOf = (e: EventTarget | Element) => (e instanceof Element ? e.closest<SVGGElement>(EDGE) : null);
const idOf = (edge: SVGGElement) => edge.getAttribute("data-id")!;

// Give ReactFlow the events; over is the line lit by the mouse, and mouse where the mouse was on it last
export function useEdgePick(edges: Edge[]) {
  const flow = useReactFlow();
  const [over, setOver] = useState<LineAt | null>(null);
  const mouse = useRef<Point>({ x: 0, y: 0 });
  const selected = edges.filter((e) => e.selected);
  const now = { lit: over?.id ?? null, selected: selected.length === 1 ? selected[0]!.id : null };
  const nowRef = useRef(now);
  nowRef.current = now;

  // Zoomed out, the band along a line that takes the mouse would be a few pixels wide on the screen: style.css keeps it
  // wide by this
  const zoom = useStore((s) => Math.max(0.1, Math.min(1, Math.floor(s.transform[2] * 10) / 10)));
  const canvas = useStore((s) => s.domNode);
  useEffect(() => {
    canvas?.querySelector<HTMLElement>(".react-flow__edges")?.style.setProperty("--zoom", String(zoom));
  }, [canvas, zoom]);

  // under: the line that has the mouse event, the topmost
  const lineOn = (event: ReactMouseEvent, under: SVGGElement): LineAt => {
    const there = document.elementsFromPoint(event.clientX, event.clientY).flatMap((e) => edgeOf(e) ?? []);
    const lines = [...new Set([under, ...there])].flatMap((e): Line[] => {
      const d = e.querySelector(".react-flow__edge-path")?.getAttribute("d");
      return d ? [{ id: idOf(e), points: pathPoints(d) }] : [];
    });
    const p = flow.screenToFlowPosition({ x: event.clientX, y: event.clientY });
    const { lit, selected } = nowRef.current;
    return lineAt(lines, p, flow.getZoom(), [lit, selected]) ?? { id: idOf(under), here: [idOf(under)] };
  };
  const point = (event: ReactMouseEvent) => {
    const under = edgeOf(event.target);
    if (!under) return;
    mouse.current = { x: event.clientX, y: event.clientY };
    const next = lineOn(event, under);
    setOver((old) => (old && old.id === next.id && old.here.join("\n") === next.here.join("\n") ? old : next));
  };

  // A press or a click comes to the topmost line, and is handed on to the one it is for. The focus goes with it: a
  // focused line is drawn as a selected one is, and takes the keys.
  const handedOn = useRef(false);
  const lineFor = (event: ReactMouseEvent, under: SVGGElement, id: string): SVGGElement => {
    const all = under.closest(".react-flow__edges");
    const line = all?.querySelector<SVGGElement>(`${EDGE}[data-id="${CSS.escape(id)}"]`) ?? under;
    if (line !== under) event.preventDefault(); // the browser would focus the topmost
    line.focus({ preventScroll: true });
    return line;
  };
  const onMouseDownCapture = (event: ReactMouseEvent) => {
    const under = edgeOf(event.target);
    if (under && event.button === 0) lineFor(event, under, lineOn(event, under).id);
  };
  const onClickCapture = (event: ReactMouseEvent) => {
    const under = edgeOf(event.target);
    if (!under || handedOn.current) return;
    const at = lineOn(event, under);
    const several = event.ctrlKey || event.metaKey; // one more line selected, or one let go
    const id = several ? at.id : clickedLine(at, nowRef.current.selected);
    setOver((old) => old && { ...at, id });
    const line = lineFor(event, under, id);
    if (line === under) return;
    event.stopPropagation();
    handedOn.current = true;
    line.dispatchEvent(new MouseEvent("click", event.nativeEvent));
    handedOn.current = false;
  };

  return {
    over,
    mouse,
    events: {
      onEdgeMouseEnter: point,
      onEdgeMouseMove: point,
      onEdgeMouseLeave: () => setOver(null),
      onMouseDownCapture,
      onClickCapture,
    },
  };
}

/** For the hint, where lines lie on each other: which one is lit, and how to come to the others */
export const lineHint = ({ id, here }: LineAt, name: string): string[] =>
  here.length > 1 ? [name, `${here.indexOf(id) + 1} of ${here.length} lines here: click again for the next`] : [];

// By the mouse, not in a corner of the canvas: there it went under the toolbar, which a run makes wider. It opens
// toward the middle of the window, so that it is never cut by the window's edge. from: where the mouse is as it comes
export function EdgeHint({ from, lines }: { from: Point; lines: string[] }) {
  const [at, setAt] = useState(from);
  useEffect(() => {
    const move = (e: MouseEvent) => setAt({ x: e.clientX, y: e.clientY });
    window.addEventListener("mousemove", move);
    return () => window.removeEventListener("mousemove", move);
  }, []);
  const left = at.x > window.innerWidth / 2;
  const up = at.y > window.innerHeight / 2;
  const GAP = 14;
  const style: CSSProperties = {
    left: left ? undefined : at.x + GAP,
    right: left ? window.innerWidth - at.x + GAP : undefined,
    top: up ? undefined : at.y + GAP,
    bottom: up ? window.innerHeight - at.y + GAP : undefined,
  };
  return (
    <div id="edge-hint" className="edge-hint" style={style}>
      {lines.map((l, i) => (
        <div key={i}>{l}</div>
      ))}
    </div>
  );
}
