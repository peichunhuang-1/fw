// Framework-agnostic SVG geometry for fw VS Code webviews (zero dependencies, strict CSP safe).
// Single 16x16 viewBox, uniform 1.5px stroke, Lucide-style technical line geometry.

export type IconShape =
  | { tag: "path"; d: string; fill?: string; stroke?: string }
  | { tag: "line"; x1: number; y1: number; x2: number; y2: number }
  | { tag: "polyline"; points: string }
  | { tag: "polygon"; points: string; fill?: string; stroke?: string }
  | { tag: "circle"; cx: number; cy: number; r: number; fill?: string; stroke?: string }
  | { tag: "rect"; x: number; y: number; width: number; height: number; rx?: number; fill?: string; stroke?: string };

export const ICON_SHAPES = {
  play: [{ tag: "polygon", points: "4.5,3 13,8 4.5,13", fill: "currentColor", stroke: "none" }],
  pause: [
    { tag: "rect", x: 4, y: 3, width: 2.5, height: 10, rx: 0.6, fill: "currentColor", stroke: "none" },
    { tag: "rect", x: 9.5, y: 3, width: 2.5, height: 10, rx: 0.6, fill: "currentColor", stroke: "none" },
  ],
  skipBack: [
    { tag: "line", x1: 3.5, y1: 3.5, x2: 3.5, y2: 12.5 },
    { tag: "polyline", points: "12,3.5 6.5,8 12,12.5" },
  ],
  skipForward: [
    { tag: "line", x1: 12.5, y1: 3.5, x2: 12.5, y2: 12.5 },
    { tag: "polyline", points: "4,3.5 9.5,8 4,12.5" },
  ],
  chevronLeft: [{ tag: "polyline", points: "10,3.5 5.5,8 10,12.5" }],
  chevronRight: [{ tag: "polyline", points: "6,3.5 10.5,8 6,12.5" }],
  chevronDown: [{ tag: "polyline", points: "3.5,6 8,10.5 12.5,6" }],
  arrowLeft: [
    { tag: "line", x1: 12.5, y1: 8, x2: 3.5, y2: 8 },
    { tag: "polyline", points: "7.5,4 3.5,8 7.5,12" },
  ],
  arrowUp: [
    { tag: "line", x1: 8, y1: 12.5, x2: 8, y2: 3.5 },
    { tag: "polyline", points: "4.5,7 8,3.5 11.5,7" },
  ],
  arrowDown: [
    { tag: "line", x1: 8, y1: 3.5, x2: 8, y2: 12.5 },
    { tag: "polyline", points: "4.5,9 8,12.5 11.5,9" },
  ],
  search: [
    { tag: "circle", cx: 7, cy: 7, r: 4.5 },
    { tag: "line", x1: 10.4, y1: 10.4, x2: 13.5, y2: 13.5 },
  ],
  x: [
    { tag: "line", x1: 4, y1: 4, x2: 12, y2: 12 },
    { tag: "line", x1: 12, y1: 4, x2: 4, y2: 12 },
  ],
  plus: [
    { tag: "line", x1: 8, y1: 3.5, x2: 8, y2: 12.5 },
    { tag: "line", x1: 3.5, y1: 8, x2: 12.5, y2: 8 },
  ],
  check: [{ tag: "polyline", points: "3.5,8.5 6.5,11.5 12.5,4.5" }],
  refresh: [
    { tag: "path", d: "M13 8a5 5 0 1 1-1.3-3.4" },
    { tag: "polyline", points: "13,2.5 13,5.5 10,5.5" },
  ],
  externalLink: [
    { tag: "path", d: "M12.5 9v3a1 1 0 0 1-1 1h-7a1 1 0 0 1-1-1V5a1 1 0 0 1 1-1h3" },
    { tag: "polyline", points: "9.5,3 13,3 13,6.5" },
    { tag: "line", x1: 7.5, y1: 8.5, x2: 13, y2: 3 },
  ],
  alertCircle: [
    { tag: "circle", cx: 8, cy: 8, r: 5.5 },
    { tag: "line", x1: 8, y1: 5.2, x2: 8, y2: 8.4 },
    { tag: "circle", cx: 8, cy: 10.8, r: 0.5, fill: "currentColor", stroke: "none" },
  ],
  alertTriangle: [
    { tag: "path", d: "M8 2.5 14 13H2L8 2.5Z" },
    { tag: "line", x1: 8, y1: 6.4, x2: 8, y2: 9.2 },
    { tag: "circle", cx: 8, cy: 11.2, r: 0.5, fill: "currentColor", stroke: "none" },
  ],
  info: [
    { tag: "circle", cx: 8, cy: 8, r: 5.5 },
    { tag: "line", x1: 8, y1: 7.2, x2: 8, y2: 10.8 },
    { tag: "circle", cx: 8, cy: 5.2, r: 0.5, fill: "currentColor", stroke: "none" },
  ],
  graph: [
    { tag: "rect", x: 1.5, y: 3, width: 5, height: 4, rx: 0.8 },
    { tag: "rect", x: 9.5, y: 9, width: 5, height: 4, rx: 0.8 },
    { tag: "path", d: "M6.5 5H12v4" },
  ],
  tree: [
    { tag: "rect", x: 6, y: 2, width: 4, height: 3, rx: 0.6 },
    { tag: "rect", x: 2, y: 11, width: 4, height: 3, rx: 0.6 },
    { tag: "rect", x: 10, y: 11, width: 4, height: 3, rx: 0.6 },
    { tag: "path", d: "M8 5v3M4 11V8h8v3" },
  ],
  loupe: [
    { tag: "circle", cx: 7, cy: 7, r: 4.5 },
    { tag: "line", x1: 10.4, y1: 10.4, x2: 13.8, y2: 13.8 },
    { tag: "line", x1: 7, y1: 5, x2: 7, y2: 9 },
    { tag: "line", x1: 5, y1: 7, x2: 9, y2: 7 },
  ],
} as const satisfies Record<string, readonly IconShape[]>;

export type IconName = keyof typeof ICON_SHAPES;
