// An edge of the graph editor and of the tree's data view: a line in right angles (ortho_route.ts)
import { BaseEdge, useInternalNode } from "@xyflow/react";
import type { Edge, EdgeProps, InternalNode } from "@xyflow/react";
import { keptRoute, orthoRoute, roundedPath } from "./ortho_route";
import type { Rect } from "./ortho_route";

// route: the last automatic layout's line, ends included; lane: which of the lines out of its node it is. The rest is
// the view's own.
export type OrthoData = { route?: [number, number][]; lane?: number; [k: string]: unknown };
export type OrthoEdge = Edge<OrthoData, "ortho">;

const rectOf = (n: InternalNode | undefined): Rect | null =>
  n
    ? {
        x: n.internals.positionAbsolute.x,
        y: n.internals.positionAbsolute.y,
        width: n.measured.width ?? 0,
        height: n.measured.height ?? 0,
      }
    : null;

export function OrthoEdgeView({
  source,
  target,
  sourceX,
  sourceY,
  targetX,
  targetY,
  data,
  style,
  markerStart,
  markerEnd,
  interactionWidth,
}: EdgeProps<OrthoEdge>) {
  const from = useInternalNode(source);
  const to = useInternalNode(target);
  const s = { x: sourceX, y: sourceY };
  const t = { x: targetX, y: targetY };
  const points = keptRoute(data?.route, s, t) ?? orthoRoute(s, t, rectOf(from), rectOf(to), data?.lane ?? 0);
  return (
    <BaseEdge
      path={roundedPath(points)}
      style={style}
      markerStart={markerStart}
      markerEnd={markerEnd}
      interactionWidth={interactionWidth}
    />
  );
}
