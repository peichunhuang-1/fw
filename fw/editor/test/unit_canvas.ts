// The canvas: the lines round the nodes, auto layout, the layout file, focus and the magnifier
import assert from "node:assert/strict";
import test from "node:test";
import type { InternalNode } from "@xyflow/react";
import { parseGraph } from "../src/graph_model";
import {
  layoutPath,
  readLayoutExposed,
  readLayoutRoutes,
  readLayoutSim,
  readLayoutText,
  writeLayoutText,
} from "../src/layout";
import type { EdgeFocus } from "../webview/edge_focus";
import { clickedLine, edgesInFocus, focusOf, lineAt } from "../webview/edge_focus";
import { autoLayout } from "../webview/elk_layout";
import { asideOf, freeSpot, NEW_NODE } from "../webview/free_spot";
import {
  bezel,
  clampScale,
  flatness,
  JELLY_MAX,
  jellyAtRest,
  jellyMatrix,
  jellyStep,
  jellyTarget,
  lensOffset,
  lensShown,
  lensZoom,
  READ_ZOOM,
  SCALE_MAX,
  SCALE_MIN,
  SHOWN_BELOW,
  shownZoom,
} from "../webview/lens_math";
import type { Point, Rect } from "../webview/ortho_route";
import { keptRoute, orthoRoute, pathPoints, roundedPath, routeAll, STUB } from "../webview/ortho_route";

test("focus: a node, a port, an edge, and several at once", () => {
  const edges = [
    { id: "a.o -> b.i", source: "a", sourceHandle: "o", target: "b", targetHandle: "i" },
    { id: "a.p -> c.i", source: "a", sourceHandle: "p", target: "c", targetHandle: "i" },
    { id: "b.o -> c.j", source: "b", sourceHandle: "o", target: "c", targetHandle: "j" },
  ];
  const ids = (focus: EdgeFocus[]) => [...edgesInFocus(edges, focus)].sort();
  assert.deepEqual(ids([{ kind: "node", id: "a" }]), ["a.o -> b.i", "a.p -> c.i"], "out of it");
  assert.deepEqual(ids([{ kind: "node", id: "b" }]), ["a.o -> b.i", "b.o -> c.j"], "in and out");
  assert.deepEqual(ids([{ kind: "port", node: "a", port: "p", side: "out" }]), ["a.p -> c.i"]);
  assert.deepEqual(ids([{ kind: "port", node: "c", port: "j", side: "in" }]), ["b.o -> c.j"]);
  assert.deepEqual(
    ids([{ kind: "port", node: "b", port: "i", side: "out" }]),
    [],
    "the same name on the other side is another port",
  );
  assert.deepEqual(ids([{ kind: "edge", id: "a.p -> c.i" }]), ["a.p -> c.i"]);
  assert.deepEqual(
    ids([
      { kind: "edge", id: "a.p -> c.i" },
      { kind: "node", id: "b" },
    ]).length,
    3,
  );
  assert.deepEqual(ids([]), []);
  assert.deepEqual(ids([{ kind: "node", id: "gone" }]), [], "what is no longer there lights nothing");
});

test("focus: a clicked line stays lit while the mouse is on other things; a selected node gives way", () => {
  const edge = (id: string): EdgeFocus => ({ kind: "edge", id });
  const node = (id: string): EdgeFocus => ({ kind: "node", id });
  assert.deepEqual(focusOf(null, [], ["e1"]), [edge("e1")]);
  assert.deepEqual(
    focusOf(edge("e2"), [], ["e1"]),
    [edge("e1"), edge("e2")],
    "another line under the mouse lights as well",
  );
  assert.deepEqual(focusOf(node("b"), [], ["e1"]), [edge("e1"), node("b")], "a node under the mouse lights as well");
  assert.deepEqual(focusOf(null, ["a"], []), [node("a")]);
  assert.deepEqual(focusOf(node("b"), ["a"], []), [node("b")], "a selected node is replaced by what the mouse is on");
  assert.deepEqual(focusOf(null, ["a"], ["e1"]), [edge("e1"), node("a")]);
  assert.deepEqual(
    focusOf(null, [], []),
    [],
    "nothing selected: nothing lit, the clicked line is gone with its selection",
  );
});

test("the line the mouse is on: the nearest, and what is lit until another is nearer by more than a hand shakes", () => {
  const across = (id: string, y: number) => ({
    id,
    points: [
      { x: 0, y },
      { x: 100, y },
    ],
  });
  // As React Flow gives them, the one drawn last first: 8 px apart, both under the mouse between them
  const lines = [across("b", 8), across("a", 0)];
  const on = (y: number, prefer?: (string | null)[], zoom = 1) => lineAt(lines, { x: 50, y }, zoom, prefer)?.id;
  assert.equal(on(1), "a", "the nearest, not the one on top");
  assert.equal(on(7), "b");
  assert.equal(on(4.4, ["a", null]), "a", "in the middle what is lit stays");
  assert.equal(on(3.6, ["b", null]), "b");
  assert.equal(on(4.6, ["a", null]), "b", "until another is nearer by more than 1 px");
  assert.equal(on(5, ["a", null], 0.4), "a", "px of the screen: zoomed out the same 2 px are less than one");
  assert.equal(on(4, [null, "a"]), "a", "nothing lit: the selected one of those as near");
  assert.equal(on(50, []), "b", "beside both");
  assert.equal(lineAt(lines, { x: 500, y: 1 }, 1)?.id, "a", "a line ends where its last point is");
  assert.equal(lineAt([], { x: 0, y: 0 }, 1), null);
  const none = { id: "none", points: [] };
  assert.equal(lineAt([none], { x: 0, y: 0 }, 1), null, "a line of no points is not one the mouse is on");
  assert.deepEqual(lineAt([none, ...lines], { x: 50, y: 1 }, 1), { id: "a", here: ["a"] }, "nor among others");
});

test("lines that lie on each other: clicks select them in turn, and only where they do", () => {
  // Out of one port together, apart from x = 50 on
  const fork = (id: string, y: number) => ({
    id,
    points: [
      { x: 0, y: 0 },
      { x: 50, y: 0 },
      { x: 50, y },
      { x: 100, y },
    ],
  });
  const lines = [fork("c", 60), fork("b", 30), fork("a", 1)];
  const clicks = (p: Point, zoom = 1) => {
    const seen: string[] = [];
    let selected: string | null = null;
    for (let i = 0; i < 4; i++) {
      const at = lineAt(lines, p, zoom, [selected])!;
      selected = clickedLine(at, selected);
      seen.push(selected);
    }
    return seen.join("");
  };
  assert.equal(clicks({ x: 20, y: 3 }), "cbac", "on the trunk: each, and round again");
  assert.equal(clicks({ x: 80, y: 28 }), "bbbb", "past it one line alone: it stays selected");
  assert.equal(clicks({ x: 50, y: 20 }), "cbcb", "where two of the three still run together");
  // Where they part, the outer two are farther from each other than from the one between them: all three all the same
  const ray = (id: string, y: number) => ({
    id,
    points: [
      { x: 0, y: 0 },
      { x: 10, y },
    ],
  });
  const parting = [ray("x", -1.2), ray("y", 0), ray("z", 1.2)];
  for (const lit of ["x", "y", "z"])
    assert.deepEqual(lineAt(parting, { x: 10, y: 0.3 }, 1, [lit]), { id: lit, here: ["x", "y", "z"] });
  assert.deepEqual(lineAt(lines, { x: 80, y: 0 }, 1)?.here, ["a"]);
  const at = lineAt(lines, { x: 20, y: 0 }, 1, ["b"])!;
  assert.deepEqual(at, { id: "b", here: ["c", "b", "a"] }, "the order stays, whichever is lit");
  assert.equal(clickedLine(at, null), "b", "the first click selects what is lit");
  assert.equal(clickedLine(at, "c"), "b", "so does one with another selected");
});

test("a line's points, read back from the path it is drawn as, are where it runs", () => {
  assert.deepEqual(pathPoints("M 0 0 L 92 0 Q 100 0 100 8 L 100 60"), [
    { x: 0, y: 0 },
    { x: 92, y: 0 },
    { x: 98, y: 2 },
    { x: 100, y: 8 },
    { x: 100, y: 60 },
  ]);
  const route = orthoRoute({ x: -10.5, y: 0 }, { x: 200, y: 60.25 }, null, null);
  const back = pathPoints(roundedPath(route));
  assert.deepEqual([back[0], back[back.length - 1]], [route[0], route[route.length - 1]]);
  assert.equal(back.length, 2 + 3 * (route.length - 2), "both ends, and three for each corner");
  assert.deepEqual(
    pathPoints("Q 0 0 4 4 L 4 10"),
    [
      { x: 4, y: 4 },
      { x: 4, y: 10 },
    ],
    "a corner with no line before it: its end",
  );
});

test("the layout file: sorted whole numbers; anything else reads as nothing", () => {
  assert.equal(layoutPath("/g/foo.graph.yaml"), "/g/foo.graph.layout.json");
  const text = writeLayoutText({ b: { x: 1.4, y: 2.6 }, a: { x: -3, y: 0 } });
  assert.equal(
    text,
    '{\n  "version": 1,\n  "nodes": {\n    "a": {\n      "x": -3,\n      "y": 0\n    },\n    "b": {\n      "x": 1,\n      "y": 3\n    }\n  }\n}\n',
  );
  assert.deepEqual(readLayoutText(text), { a: { x: -3, y: 0 }, b: { x: 1, y: 3 } });
  for (const bad of [
    "",
    "nope",
    "null",
    "[]",
    '{"version":2,"nodes":{"a":{"x":1,"y":1}}}',
    '{"version":1}',
    '{"version":1,"nodes":3}',
  ])
    assert.deepEqual(readLayoutText(bad), {}, bad);
  assert.deepEqual(readLayoutText('{"version":1,"nodes":{"a":{"x":"1","y":1},"b":null,"c":{"x":1,"y":2}}}'), {
    c: { x: 1, y: 2 },
  });
});

test("the layout file keeps the edges' lines, each on a line of its own", () => {
  const text = writeLayoutText(
    { a: { x: 0, y: 0 } },
    {
      "b->a": [
        [0.4, 1],
        [10, 1],
        [10, 20.6],
      ],
      "a->b": [
        [1, 2],
        [3, 2],
      ],
    },
  );
  assert.equal(
    text,
    '{\n  "version": 1,\n  "nodes": {\n    "a": {\n      "x": 0,\n      "y": 0\n    }\n  },\n  "edges": {\n    "a->b": [[1,2],[3,2]],\n    "b->a": [[0,1],[10,1],[10,21]]\n  }\n}\n',
  );
  assert.deepEqual(readLayoutText(text), { a: { x: 0, y: 0 } });
  assert.deepEqual(readLayoutRoutes(text), {
    "a->b": [
      [1, 2],
      [3, 2],
    ],
    "b->a": [
      [0, 1],
      [10, 1],
      [10, 21],
    ],
  });
  assert.equal(writeLayoutText({}, {}), writeLayoutText({}));
  // A group's chosen ports, sorted, beside the places; none chosen: nothing written
  const withPins = writeLayoutText({ a: { x: 0, y: 0 } }, {}, { loop: ["e.spare", "a.joint"], empty: [] });
  assert.deepEqual(readLayoutExposed(withPins), { loop: ["a.joint", "e.spare"] });
  assert.deepEqual(readLayoutText(withPins), { a: { x: 0, y: 0 } });
  assert.equal(writeLayoutText({}, {}, { empty: [] }), writeLayoutText({}));
  assert.deepEqual(
    readLayoutRoutes('{"version":1,"nodes":{},"edges":{"x":[[1,2]],"y":[[1,"2"],[3,4]],"z":3,"w":[[1,2],[3,4]]}}'),
    {
      w: [
        [1, 2],
        [3, 4],
      ],
    },
  );
  assert.deepEqual(readLayoutRoutes(writeLayoutText({ a: { x: 0, y: 0 } })), {});
});

test("the layout file keeps the sim target's own places in a section of their own, only when they differ", () => {
  const nodes = { a: { x: 0, y: 0 }, b: { x: 5, y: 6 } };
  const edges: Record<string, [number, number][]> = {
    "a->b": [
      [1, 2],
      [3, 2],
    ],
  };
  const exposed = { loop: ["a.joint"] };
  const real = writeLayoutText(nodes, edges, exposed);
  assert.equal(readLayoutSim(real), null, "a file from before: the sim target has the real one's");
  assert.equal(writeLayoutText(nodes, edges, exposed, { nodes, edges }), real, "the same places are not written twice");
  const sim = { nodes: { a: { x: 9, y: 9 }, "@world": { x: -400, y: 0 } }, edges: {} };
  for (const e of [edges, {}])
    for (const x of [exposed, {}]) {
      const both = writeLayoutText(nodes, e, x, sim);
      assert.ok(both.startsWith(writeLayoutText(nodes, e, x).slice(0, -3)), "what the real target has is as it was");
      assert.deepEqual(readLayoutText(both), nodes);
      assert.deepEqual(readLayoutRoutes(both), e);
      assert.deepEqual(readLayoutExposed(both), x);
      assert.deepEqual(readLayoutSim(both), sim);
    }
  const routed = writeLayoutText(nodes, edges, {}, { nodes: sim.nodes, edges });
  assert.deepEqual(readLayoutSim(routed)!.edges, edges);
  for (const bad of ["", "{", '{"version":2,"sim":{"nodes":{}}}', '{"version":1,"nodes":{},"sim":3}'])
    assert.equal(readLayoutSim(bad), null, bad);
});

// Whether a line in right angles stays out of a node, its two ends aside
function clearOf(points: Point[], r: Rect): boolean {
  for (let i = 1; i < points.length; i++) {
    const [a, b] = [points[i - 1], points[i]];
    if (a!.x !== b!.x && a!.y !== b!.y) return false;
    const [x0, x1, y0, y1] = [Math.min(a!.x, b!.x), Math.max(a!.x, b!.x), Math.min(a!.y, b!.y), Math.max(a!.y, b!.y)];
    if (x1 > r.x + 1 && x0 < r.x + r.width - 1 && y1 > r.y + 1 && y0 < r.y + r.height - 1) return false;
  }
  return true;
}

test("an edge's line: once halfway forward, round its own node or back to one before it", () => {
  assert.deepEqual(orthoRoute({ x: 0, y: 10 }, { x: 100, y: 10 }, null, null), [
    { x: 0, y: 10 },
    { x: 100, y: 10 },
  ]);
  assert.deepEqual(
    orthoRoute({ x: 0, y: 10 }, { x: 100, y: 50 }, null, null).map((p) => p.x),
    [0, 50, 50, 100],
  );
  // Back to itself: out right, round below (the ends are nearer the bottom), in from the left, clear of the node
  const node = { x: 0, y: 0, width: 180, height: 100 };
  const self = orthoRoute({ x: 180, y: 80 }, { x: 0, y: 70 }, node, node);
  assert.ok(clearOf(self, node));
  assert.equal(self[2]!.y, 100 + STUB);
  assert.ok(self[1]!.x > 180 && self[3]!.x < 0);
  // Nearer the top, round above
  assert.equal(orthoRoute({ x: 180, y: 20 }, { x: 0, y: 30 }, node, node)[2]!.y, -STUB);
  // A second line of the same node goes round further out
  const second = orthoRoute({ x: 180, y: 80 }, { x: 0, y: 70 }, node, node, 1);
  assert.ok(second[2]!.y > self[2]!.y && second[1]!.x > self[1]!.x);
  // Back to a node just below: through the gap between them, clear of both
  const lower = { x: 0, y: 160, width: 180, height: 100 };
  const back = orthoRoute({ x: 180, y: 50 }, { x: 0, y: 210 }, node, lower);
  assert.equal(back[2]!.y, 130);
  assert.ok(clearOf(back, node) && clearOf(back, lower));
  // Back to one beside it at the same height: round both
  const left = { x: -300, y: 20, width: 180, height: 60 };
  const beside = orthoRoute({ x: 180, y: 50 }, { x: -300, y: 50 }, node, left);
  assert.ok(clearOf(beside, node) && clearOf(beside, left));
});

test("the layout's line stands while its ends are where they were", () => {
  const route: [number, number][] = [
    [180, 50],
    [200, 50],
    [200, 130],
    [-20, 130],
    [-20, 210],
    [0, 210],
  ];
  const kept = keptRoute(route, { x: 180.6, y: 50.4 }, { x: 0, y: 209 })!;
  assert.deepEqual(kept[0], { x: 180.6, y: 50.4 });
  assert.equal(kept[1]!.y, 50.4); // still level with its end
  assert.equal(kept[4]!.y, 209);
  assert.equal(keptRoute(route, { x: 180, y: 80 }, { x: 0, y: 210 }), null); // a node moved
  assert.equal(keptRoute(undefined, { x: 0, y: 0 }, { x: 1, y: 1 }), null);
});

test("auto layout: no node on another, boxes round what is in them, loops in right angles clear of the nodes", async () => {
  const text = [
    "boxes:",
    "  p:",
    "    blocks:",
    "      a: {algorithm: x/A}",
    "      b: {algorithm: x/B}",
    "  q:",
    "    blocks:",
    "      c: {algorithm: x/C}",
    "edges:",
    "  - a.out -> b.in",
    "  - b.out -> a.in",
    "  - b.out -> b.in",
    "  - b.out -> c.in",
    "",
  ].join("\n");
  const parsed = parseGraph(text);
  assert.ok(parsed.graph, String(parsed.error));
  const graph = parsed.graph;
  // What the canvas would have measured: a card 180 wide, an input at the left 40 down, an output at the right
  const internal = (id: string) =>
    ({
      measured: { width: 180, height: 80 },
      internals: {
        positionAbsolute: { x: 0, y: 0 },
        handleBounds: {
          target: [{ id: "in", x: -4, y: 36, width: 8, height: 8, position: "left", type: "target", nodeId: id }],
          source: [{ id: "out", x: 176, y: 36, width: 8, height: 8, position: "right", type: "source", nodeId: id }],
        },
      },
    }) as unknown as InternalNode;
  const laid = await autoLayout(graph, internal, { margin: 18, title: 30 });
  assert.deepEqual(laid.nodes.map((n) => n.id).sort(), ["@world", "a", "b", "c"]); // the robot's node, no robot yet, with the rest
  assert.equal(Math.min(...laid.nodes.map((n) => n.x)), 0, "from the origin, as before");
  assert.equal(Math.min(...laid.nodes.map((n) => n.y)), 0);
  const rect = new Map(laid.nodes.map((n) => [n.id, { x: n.x, y: n.y, width: 180, height: 80 }]));
  const ids = [...rect.keys()];
  for (const i of ids)
    for (const j of ids) {
      if (i >= j) continue;
      const [r, s] = [rect.get(i)!, rect.get(j)!];
      assert.ok(
        r.x + r.width <= s.x || s.x + s.width <= r.x || r.y + r.height <= s.y || s.y + s.height <= r.y,
        `${i} on ${j}`,
      );
    }
  // c is in another box: its frame (18 round, a title of 30) clear of p's
  const frame = (ns: string[]) => {
    const rs = ns.map((n) => rect.get(n)!);
    const x = Math.min(...rs.map((r) => r.x)) - 18,
      y = Math.min(...rs.map((r) => r.y)) - 48;
    return {
      x,
      y,
      width: Math.max(...rs.map((r) => r.x + r.width)) + 18 - x,
      height: Math.max(...rs.map((r) => r.y + r.height)) + 18 - y,
    };
  };
  const [p, q] = [frame(["a", "b"]), frame(["c"])];
  assert.ok(p.x + p.width <= q.x || q.x + q.width <= p.x || p.y + p.height <= q.y || q.y + q.height <= p.y);
  assert.equal(Object.keys(laid.routes).length, 4);
  for (const e of graph.edges) {
    const line = laid.routes[e.id]!.map(([x, y]) => ({ x, y }));
    const [s, t] = [rect.get(e.source)!, rect.get(e.target)!];
    // Each end where React Flow puts it
    assert.deepEqual(line[0], { x: s.x + 184, y: s.y + 40 }, e.id);
    assert.deepEqual(line[line.length - 1], { x: t.x - 4, y: t.y + 40 }, e.id);
    for (const r of rect.values()) assert.ok(clearOf(line.slice(1, -1), r), `${e.id} through a node`);
  }
});

test("routeAll: every line round the nodes, none on another, short ones straight", () => {
  const a = { x: 0, y: 0, width: 100, height: 60 },
    m = { x: 150, y: -20, width: 100, height: 100 },
    b = { x: 300, y: 0, width: 100, height: 60 };
  const nodes = [a, m, b];
  const lines = routeAll(
    [
      { id: "over", s: { x: 100, y: 30 }, t: { x: 300, y: 30 }, kept: null },
      { id: "beside", s: { x: 100, y: 40 }, t: { x: 300, y: 40 }, kept: null },
      { id: "back", s: { x: 400, y: 30 }, t: { x: 0, y: 30 }, kept: null },
    ],
    nodes,
  );
  for (const [id, line] of Object.entries(lines)) {
    for (const r of nodes) assert.ok(clearOf(line.slice(1, -1), r), `${id} through a node`);
    // in right angles, out to the right of s and into t from the left
    line.slice(1).forEach((q, i) => assert.ok(q.x === line[i]!.x || q.y === line[i]!.y, `${id} not square`));
    assert.ok(line[1]!.x > line[0]!.x && line[line.length - 2]!.x < line[line.length - 1]!.x, id);
  }
  // No two lie on each other: the segments between turns of different lines do not overlap on one axis
  const segs = Object.entries(lines).flatMap(([id, ps]) => ps.slice(2, -1).map((q, i) => ({ id, a: ps[i + 1], b: q })));
  for (const p of segs)
    for (const q of segs) {
      if (p.id >= q.id) continue;
      const vertical = (x: typeof p) => x.a!.x === x.b.x;
      if (vertical(p) !== vertical(q)) continue;
      const [k1, k2] = vertical(p) ? [p.a!.x, q.a!.x] : [p.a!.y, q.a!.y];
      const [l1, h1] = vertical(p)
        ? [Math.min(p.a!.y, p.b.y), Math.max(p.a!.y, p.b.y)]
        : [Math.min(p.a!.x, p.b.x), Math.max(p.a!.x, p.b.x)];
      const [l2, h2] = vertical(q)
        ? [Math.min(q.a!.y, q.b.y), Math.max(q.a!.y, q.b.y)]
        : [Math.min(q.a!.x, q.b.x), Math.max(q.a!.x, q.b.x)];
      assert.ok(Math.abs(k1 - k2) >= 4 || Math.min(h1, h2) - Math.max(l1, l2) <= 1, `${p.id} on ${q.id}`);
    }
  // Two nodes closer than two stubs: straight across
  assert.deepEqual(
    routeAll(
      [{ id: "s", s: { x: 100, y: 30 }, t: { x: 125, y: 30 }, kept: null }],
      [a, { x: 125, y: 0, width: 50, height: 60 }],
    ).s,
    [
      { x: 100, y: 30 },
      { x: 125, y: 30 },
    ],
  );
  // A node closer to a port than a line's room: the line still goes round it, not through
  const speed = { x: 1003, y: 600, width: 212, height: 152 },
    motors = { x: 1240, y: 572, width: 230, height: 130 };
  const hw = routeAll([{ id: "hw", s: { x: 700, y: 636 }, t: { x: 1240, y: 636 }, kept: null }], [speed, motors]).hw;
  assert.ok(clearOf(hw!.slice(1, -1), speed), JSON.stringify(hw));
  // A kept line stays as it is; one that goes far round is routed again
  const kept = [
    { x: 100, y: 30 },
    { x: 120, y: 30 },
    { x: 120, y: -40 },
    { x: 280, y: -40 },
    { x: 280, y: 30 },
    { x: 300, y: 30 },
  ];
  assert.deepEqual(routeAll([{ id: "k", s: kept[0]!, t: kept[5]!, kept }], nodes).k, kept);
  const far = [
    { x: 100, y: 30 },
    { x: 120, y: 30 },
    { x: 120, y: 3000 },
    { x: 280, y: 3000 },
    { x: 280, y: 30 },
    { x: 300, y: 30 },
  ];
  assert.ok(Math.max(...routeAll([{ id: "f", s: far[0]!, t: far[5]!, kept: far }], nodes).f!.map((p) => p.y)) < 200);
});

test("auto layout: the robot's node with the rest, and room between the blocks of a box", async () => {
  const text = [
    "robots:",
    "  rover: { kind: rover }",
    "boxes:",
    "  p:",
    "    blocks:",
    "      a: {algorithm: x/A}",
    "      b: {algorithm: x/B}",
    "edges:",
    "  - a.out -> b.in",
    "  - robot://rover/hardware -> a.in",
    "",
  ].join("\n");
  const parsed = parseGraph(text);
  assert.ok(parsed.graph?.world, String(parsed.error));
  const internal = (id: string) =>
    ({
      measured: { width: 180, height: 80 },
      internals: {
        positionAbsolute: { x: 0, y: 0 },
        handleBounds: {
          target:
            id === "@world"
              ? []
              : [{ id: "in", x: -4, y: 36, width: 8, height: 8, position: "left", type: "target", nodeId: id }],
          source: [
            {
              id: id === "@world" ? "hardware" : "out",
              x: 176,
              y: 36,
              width: 8,
              height: 8,
              position: "right",
              type: "source",
              nodeId: id,
            },
          ],
        },
      },
    }) as unknown as InternalNode;
  const laid = await autoLayout(parsed.graph, internal, { margin: 18, title: 30 });
  const at = new Map(laid.nodes.map((n) => [n.id, n]));
  assert.ok(at.has("@world"), "the robot's node is placed too");
  assert.ok(at.get("@world")!.x + 180 < at.get("a")!.x, "left of what it feeds");
  assert.ok(
    at.get("b")!.x - (at.get("a")!.x + 180) >= 80,
    `the layers of a box as far apart as the graph's: ${JSON.stringify(laid.nodes)}`,
  );
  assert.equal(Object.keys(laid.routes).length, 2, "the line from the robot too, across the box's side");
  // The first column is the robot's, whatever comes before the blocks it feeds
  assert.ok(
    laid.nodes.every((n) => n.id === "@world" || n.x >= at.get("@world")!.x + 180),
    JSON.stringify(laid.nodes),
  );
  assert.deepEqual(await autoLayout(parsed.graph, internal, { margin: 18, title: 30 }), laid, "the same again");
});

test("the magnifier draws at a zoom where text reads, and comes up only where it does not already", () => {
  assert.ok(lensShown(0.15));
  assert.ok(!lensShown(SHOWN_BELOW));
  // Zoomed far out the lens is at the reading zoom; the wheel scales it, within bounds
  assert.equal(lensZoom(0.15, 1), READ_ZOOM);
  assert.equal(lensZoom(0.15, 2), 2 * READ_ZOOM);
  assert.equal(clampScale(100), SCALE_MAX);
  assert.equal(clampScale(0), SCALE_MIN);
  // Never less than a little larger than the canvas around it
  assert.ok(lensZoom(0.7, SCALE_MIN) > 0.7);
  // The flow point under the pointer lies at the lens's centre
  const at = { x: 400, y: -120 };
  const o = lensOffset(at, 1.5, 320, 168);
  assert.deepEqual({ x: at.x * 1.5 + o.x, y: at.y * 1.5 + o.y }, { x: 160, y: 84 });
});

test("a fast move flattens the magnifier, and at rest it is at full", () => {
  assert.equal(flatness(0), 0);
  assert.equal(flatness(10), 1);
  assert.equal(shownZoom(0.2, 1, 0), 1);
  const flat = shownZoom(0.2, 1, 1);
  assert.ok(flat < 1 && flat > 0.2);
});

test("the glass bends only at its rim, and inward", () => {
  const [w, h, r, b] = [320, 168, 34, 18];
  assert.deepEqual(bezel(160, 84, w, h, r, b), { x: 0, y: 0 }); // the middle is clear
  assert.deepEqual(bezel(160, 84 - 30, w, h, r, b), { x: 0, y: 0 });
  const left = bezel(1, 84, w, h, r, b);
  assert.ok(left.x > 0.8 && left.y === 0); // at the left edge it takes from the right
  const bottom = bezel(160, h - 1, w, h, r, b);
  assert.ok(bottom.y < -0.8 && bottom.x === 0);
  const corner = bezel(12, 12, w, h, r, b); // in the round corner, down and to the right
  assert.ok(corner.x > 0 && corner.y > 0);
  assert.deepEqual(bezel(1, 1, w, h, r, b), { x: 0, y: 0 }); // outside the round corner
  for (let x = 0; x < w; x += 7)
    for (let y = 0; y < h; y += 7) {
      const v = bezel(x, y, w, h, r, b);
      assert.ok(Math.abs(v.x) <= 1 && Math.abs(v.y) <= 1);
    }
});

test("the magnifier's jelly stretches along the move, keeps its area, and wobbles back to round", () => {
  const t = jellyTarget(5, 0); // fast to the right: the most it stretches, sideways
  assert.ok(Math.abs(t.x - JELLY_MAX) < 1e-9 && t.y === 0);
  const [a, b, c, d] = jellyMatrix({ x: 0.1, y: 0 });
  assert.ok(Math.abs(a - 1.1) < 1e-9 && Math.abs(d - 1 / 1.1) < 1e-9 && b === 0 && c === 0);
  const m = jellyMatrix({ x: 0.06, y: -0.05 });
  assert.ok(Math.abs(m[0] * m[3] - m[1] * m[2] - 1) < 1e-9); // the same area, whichever way
  assert.deepEqual(jellyMatrix({ x: 0, y: 0 }), [1, 0, 0, 1]);
  // Let go from a stretch: it passes round (the bounce) and comes to rest within a second
  let j = { x: 0.1, y: 0, vx: 0, vy: 0 };
  let crossed = false;
  for (let i = 0; i < 60; i++) {
    j = jellyStep(j, { x: 0, y: 0 }, 16);
    if (j.x < 0) crossed = true;
  }
  assert.ok(crossed);
  for (let i = 0; i < 60; i++) j = jellyStep(j, { x: 0, y: 0 }, 16);
  assert.ok(jellyAtRest(j));
  // A stalled frame does not fling it
  const k = jellyStep({ x: 0.1, y: 0, vx: 0, vy: 0 }, { x: 0, y: 0 }, 5000);
  assert.ok(Math.abs(k.x) < 0.2);
});
test("a dropped node: centered on the pointer, or at the nearest place clear of the others", () => {
  const size = NEW_NODE;
  assert.deepEqual(freeSpot({ x: 100, y: 100 }, size, []), { x: 10, y: 60 });
  const robot = { x: 150, y: 0, width: 220, height: 300 }; // dropped at the robot node's left edge
  const at = freeSpot({ x: 160, y: 150 }, size, [robot]);
  const clear = (a: { x: number; y: number }, b: typeof robot) =>
    a.x + size.width <= b.x || b.x + b.width <= a.x || a.y + size.height <= b.y || b.y + b.height <= a.y;
  assert.ok(clear(at, robot), JSON.stringify(at));
  assert.ok(at.x + size.width <= robot.x, "to the left, the near side");
  assert.ok(Math.abs(at.y - 110) <= 20, "at the pointer's height");
  // Between two nodes, the gap that fits
  const two = [
    { x: 0, y: 0, width: 180, height: 80 },
    { x: 0, y: 200, width: 180, height: 80 },
  ];
  const mid = freeSpot({ x: 90, y: 40 }, size, two);
  assert.ok(
    two.every((b) => clear(mid, b)),
    JSON.stringify(mid),
  );
});

test("a node that a box has grown over goes to the near side of it, clear of the others", () => {
  const robot = { x: 0, y: 0, width: 200, height: 150 };
  const meets = (at: { x: number; y: number }, b: typeof robot) =>
    at.x < b.x + b.width && b.x < at.x + robot.width && at.y < b.y + b.height && b.y < at.y + robot.height;
  // Beside it, or touching it: it stays
  assert.equal(asideOf(robot, []), null);
  assert.equal(asideOf(robot, [{ x: 200, y: 0, width: 500, height: 400 }]), null);
  // Its left edge is over the node's right one: a little to the left, at the same height
  const box = { x: 150, y: -50, width: 500, height: 400 };
  const left = asideOf(robot, [box])!;
  assert.ok(!meets(left, box) && left.x < 0 && left.x > -100 && Math.abs(left.y) < 1, JSON.stringify(left));
  // Another box is at the left: not over that one either
  const other = { x: -400, y: -50, width: 380, height: 400 };
  const between = asideOf(robot, [box, other])!;
  assert.ok(!meets(between, box) && !meets(between, other), JSON.stringify(between));
  // In the middle of one with no near side
  const wide = { x: -3000, y: -3000, width: 6000, height: 6000 };
  const far = asideOf(robot, [wide])!;
  assert.ok(!meets(far, wide) && far.x < -3000, JSON.stringify(far));
});
