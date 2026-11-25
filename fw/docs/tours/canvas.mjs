// Draws the pictures of the walkthrough that show a graph (the start of steps 6, 7, 8 and 11, and the README's finished flow)
// with the editor's own canvas: the page of fw/editor/webview in a headless browser, given the graph the way the extension
// gives it. It needs no VS Code and no tour; canvas.sh runs it with what it needs.
//   node canvas.mjs <manifest.json> <check.json> [figure...]
// manifest.json: `fw manifest` of the built ekf_nav; check.json: `fw check --json` of its graph (the ports of the trees).
import { chromium } from "playwright";
import { createRequire } from "node:module";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { pathToFileURL, fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const editor = path.resolve(here, "../../editor");
const graphFile = path.resolve(here, "../../examples/ekf_nav/graphs/nav_live.graph.yaml");
const outDir = path.resolve(here, "../img");
const req = createRequire(path.join(editor, "package.json"));
const esbuild = req("esbuild");
const YAML = req("yaml");

const [manifestFile, checkFile, ...only] = process.argv.slice(2);
if (!manifestFile || !checkFile) throw new Error("usage: node canvas.mjs <manifest.json> <check.json> [figure...]");
const work = fs.mkdtempSync(path.join(os.tmpdir(), "fw-canvas-"));

// The page's own bundle and the model that turns a graph file into what the page draws
await esbuild.build({
  entryPoints: [path.join(editor, "webview/main.tsx")], outfile: path.join(work, "webview.js"),
  bundle: true, platform: "browser", format: "iife", target: "es2022", jsx: "automatic", minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
});
await esbuild.build({
  stdin: { contents: 'export { parseGraph } from "./src/graph_model"; export { readManifest } from "./src/manifest";', resolveDir: editor, loader: "ts" },
  outfile: path.join(work, "model.cjs"), bundle: true, platform: "node", format: "cjs", target: "node18", external: ["vscode"],
});
const { parseGraph, readManifest } = createRequire(import.meta.url)(path.join(work, "model.cjs"));

// A figure: what a step adds and the blocks it connects to, where a person would put them. The ports are
// the ones the blocks declared by then: Ekf has no `last` before 7.4, nav_ros_out no `cmd` before 8.4. Parameter files
// (config://) are left out: every block with parameters has one, and they are not the flow. Positions are what the
// canvas keeps in <graph>.layout.json.
const STAGES = {
  // The finished project's flow (the README of the walkthrough): everything but the crash demonstration `chaos`
  "overview": {
    file: "ui-canvas-flow.png",
    added: ["imu", "wheel", "gps", "lidar", "reset", "ekf", "deskew", "match", "paint", "grid", "export", "kfr", "tfm", "graph", "pg", "opt", "bat", "mission", "ros", "tf",
            "encoder", "speed", "motors", "motor_bus", "estop"],
    also: [], uris: [], hide: {}, topics: ["pose", "status", "map", "cmd", "stop"],
    at: { lidar: [0, 20], imu: [0, 330], wheel: [0, 430], gps: [0, 530],
          reset: [300, 200], ekf: [300, 330],
          deskew: [590, 30], grid: [590, 210], match: [880, 30], paint: [880, 160], export: [880, 290],
          kfr: [590, 520], graph: [590, 690], tfm: [590, 860], pg: [880, 520], opt: [880, 730],
          mission: [1170, 20], bat: [1170, 190], ros: [1470, 430], tf: [1470, 860],
          // drive_loop's node is where its blocks' corner is; what it is joined to, to its left
          motor_bus: [1170, 1200], estop: [1170, 1370], encoder: [1500, 1220], speed: [1800, 1090], motors: [2100, 1090] },
  },
  "06-mapping": {
    file: "ui-canvas-stage6.png",
    added: ["lidar", "deskew", "match", "paint", "grid", "export"], also: ["ekf", "ros"], uris: [],
    hide: { Ekf: ["last"], nav_ros_out: ["cmd"] },
    topics: ["pose", "status", "map"],
    at: { lidar: [300, 0], ekf: [300, 330], deskew: [640, 190], match: [980, 190], paint: [980, 330], export: [980, 470], grid: [640, 470], ros: [1320, 400] },
  },
  "07-pose-graph": {
    file: "ui-canvas-stage7.png",
    added: ["kfr", "pg", "opt", "tfm", "graph", "tf"], also: ["ekf"], uris: [],
    hide: { nav_ros_out: ["cmd"] },
    topics: ["pose", "status", "map"],
    at: { ekf: [0, 0], kfr: [330, 0], tfm: [330, 170], graph: [330, 330], pg: [660, 0], opt: [660, 250], tf: [1120, 170] },
  },
  "08-mission": {
    file: "ui-canvas-stage8.png",
    added: ["mission", "bat"], also: ["ekf", "ros"], uris: [],
    hide: {},
    topics: ["pose", "status", "map", "cmd"],
    at: { ekf: [0, 0], mission: [380, 40], bat: [380, 250], ros: [720, 40] },
  },
  // The control loop (step 11): the group drive_loop folded into one node, its ports the ones joined outside it
  "11-control-loop": {
    file: "ui-canvas-stage11.png",
    added: ["encoder", "speed", "motors", "estop", "motor_bus"], also: ["mission"], uris: [],
    hide: {},
    topics: ["stop"],
    // The group's node is where its blocks' corner is; what it is joined to, to its left
    at: { mission: [0, 20], motor_bus: [420, 200], estop: [420, 400], encoder: [760, 220], speed: [1080, 60], motors: [1400, 60] },
  },
  // The same in the group's own tab (double-click its node): its blocks, the lines between them, and on the outline's
  // sides the ports its node shows
  "11-group-tab": {
    file: "ui-canvas-stage11-group.png", group: "drive_loop", autoLayout: true,
    added: ["encoder", "speed", "motors", "estop", "motor_bus"], also: ["mission"], uris: [],
    hide: {},
    topics: ["stop"],
    at: { mission: [0, 20], encoder: [380, 200], speed: [700, 60], motors: [1020, 60], motor_bus: [380, 430], estop: [1020, 400] },
  },
};

const source = YAML.parse(fs.readFileSync(graphFile, "utf8"));
const parseEnds = (s) => (/^\[(.*)\]$/.exec(s.trim())?.[1] ?? s).split(",").map((x) => x.trim());
const edges = source.edges.map((e) => {
  const [from, to] = e.split("->");
  return { from: from.trim(), to: parseEnds(to) };
});

function stageGraph(stage) {
  const { added, also, hide, uris, topics } = STAGES[stage];
  const keep = [...added, ...also];
  const hidden = new Set(Object.entries(hide).flatMap(([type, ports]) => {
    const names = Object.entries(source.boxes).flatMap(([, b]) => Object.entries(b.blocks ?? {})).filter(([n, s]) => (s.algorithm ?? s.ros) === type).map(([n]) => n);
    return names.flatMap((n) => ports.map((p) => `${n}.${p}`));
  }));
  const wanted = (end) => (end.includes("://") ? uris.includes(end) : keep.includes(end.split(".")[0]) && !hidden.has(end));
  const boxes = {};
  for (const [box, spec] of Object.entries(source.boxes)) {
    const blocks = Object.fromEntries(Object.entries(spec.blocks ?? {}).filter(([n]) => keep.includes(n)).map(([n, b]) =>
      [n, b.ros && b.topics ? { ...b, topics: Object.fromEntries(Object.entries(b.topics).filter(([k]) => topics.includes(k))) } : { ...b }]));
    const resources = Object.fromEntries(Object.entries(spec.resources ?? {}).filter(([n]) => keep.includes(n)));
    if (Object.keys(blocks).length === 0 && Object.keys(resources).length === 0) continue;
    boxes[box] = { blocks, ...(Object.keys(resources).length ? { resources } : {}) };
  }
  const lines = [];
  for (const e of edges) {
    if (!wanted(e.from)) continue;
    // An edge is part of the step when one of its ends is new
    const isNew = (end) => added.includes(end.split(".")[0]) || (end.includes("://") && uris.includes(end));
    const to = e.to.filter((t) => wanted(t) && (isNew(e.from) || isNew(t)));
    if (to.length > 0) lines.push(`${e.from} -> ${to.length === 1 ? to[0] : `[${to.join(", ")}]`}`);
  }
  // Groups (§4.3 groups): with the blocks of the figure only
  const groups = Object.fromEntries(Object.entries(source.groups ?? {})
    .map(([n, g]) => [n, { ...g, blocks: (g.blocks ?? []).filter((b) => keep.includes(b)) }]).filter(([, g]) => g.blocks.length > 0));
  return YAML.stringify({ version: 1, boxes, edges: lines, ...(Object.keys(groups).length ? { groups } : {}) });
}

const manifestOf = (stage) => {
  const m = readManifest(fs.readFileSync(manifestFile, "utf8"));
  if (typeof m === "string") throw new Error(m);
  const hide = STAGES[stage].hide;
  for (const [type, ports] of Object.entries(hide)) {
    const b = m.blocks.get(type);
    b.inputs = b.inputs.filter((p) => !ports.includes(p.name));
  }
  return m;
};
for (const name of only) if (!(name in STAGES)) throw new Error(`no figure ${name}; there are ${Object.keys(STAGES).join(", ")}`);
const trees = JSON.parse(fs.readFileSync(checkFile, "utf8")).trees;

// Both ends in one group: the graph's tab folds the line into the group's node
const folded = (graph, e) => graph.groups.some((g) => g.blocks.includes(e.source) && g.blocks.includes(e.target));

// VS Code hands a webview its theme as CSS variables; these are the ones of Light Modern, the theme of the tutorial's screenshots
const THEME = `:root{--vscode-font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;--vscode-font-size:13px;
--vscode-editor-font-family:Menlo,Monaco,"Courier New",monospace;--vscode-foreground:#3b3b3b;--vscode-editor-foreground:#3b3b3b;
--vscode-editor-background:#ffffff;--vscode-descriptionForeground:#717171;--vscode-editorWidget-border:#c8c8c8;
--vscode-editorWidget-background:#f8f8f8;--vscode-editorWidget-foreground:#3b3b3b;--vscode-focusBorder:#005fb8;
--vscode-errorForeground:#f85149;--vscode-editorWarning-foreground:#bf8803;--vscode-button-secondaryBackground:#e5e5e5;
--vscode-button-secondaryForeground:#3b3b3b;--vscode-button-secondaryHoverBackground:#cccccc;--vscode-list-hoverBackground:#f2f2f2;
--vscode-input-background:#ffffff;--vscode-input-foreground:#3b3b3b;--vscode-disabledForeground:#8b949e}
html,body{margin:0;height:100%;background:var(--vscode-editor-background);color:var(--vscode-foreground);font:13px var(--vscode-font-family)}
#root{height:100%}
/* The figure is the canvas: no palette, buttons or zoom controls */
.palette,.toolbar,.react-flow__controls,.react-flow__attribution,.side{display:none!important}`;

// The canvas fits what it draws into the page and puts it off the middle: the page has to be much larger than the figure
const VIEW_W = 4200, VIEW_H = 3200;
const browser = await chromium.launch();
try {
  for (const stage of Object.keys(STAGES)) {
    if (only.length && !only.includes(stage)) continue;
    const parsed = parseGraph(stageGraph(stage), manifestOf(stage), Object.fromEntries(Object.entries(STAGES[stage].at).map(([k, [x, y]]) => [k, { x, y }])), trees);
    if (parsed.error) throw new Error(`${stage}: ${parsed.error}`);
    const html = `<!doctype html><html><head><meta charset="utf-8"><style>${THEME}</style><link rel="stylesheet" href="webview.css"></head>
<body${STAGES[stage].group ? ` data-group="${STAGES[stage].group}"` : ""}><div id="root"></div><script>
const GRAPH = ${JSON.stringify(parsed.graph)};
// Auto layout's places, as the extension takes them: the graph again, with its nodes there
const send = (routes) => window.postMessage({ type: "graph", graph: GRAPH, parseError: null, routes, exposed: {} }, "*");
window.acquireVsCodeApi = () => ({ postMessage(m) {
  if (m.type === "ready") setTimeout(() => send({}), 0);
  if (m.type === "autoLayout") {
    for (const n of m.nodes) for (const b of [...GRAPH.blocks, ...GRAPH.resources]) if (b.id === n.id) Object.assign(b, { x: n.x, y: n.y });
    send(m.routes);
  }
} });
</script><script src="webview.js"></script></body></html>`;
    fs.writeFileSync(path.join(work, `${stage}.html`), html);
    const page = await browser.newPage({ viewport: { width: VIEW_W, height: VIEW_H }, deviceScaleFactor: 2 });
    page.on("pageerror", (e) => console.error("pageerror", e.message));
    await page.goto(pathToFileURL(path.join(work, `${stage}.html`)).href);
    await page.waitForSelector(".react-flow__node");
    // A group's lines inside it are in its tab, not on the graph's
    const shownEdges = STAGES[stage].group ? 1 : parsed.graph.edges.filter((e) => !folded(parsed.graph, e)).length;
    await page.waitForFunction((n) => document.querySelectorAll(".react-flow__edge").length >= n, shownEdges);
    await page.waitForTimeout(800);
    if (STAGES[stage].autoLayout) {  // the figure is what Auto layout makes of it
      await page.evaluate(() => document.querySelector("#auto-layout").click());
      await page.waitForTimeout(1500);
    }
    // The box of everything drawn, with a margin
    const clip = await page.evaluate(() => {
      const rects = [...document.querySelectorAll(".react-flow__node, .react-flow__edge-path, .group-pin-name")].map((e) => e.getBoundingClientRect());
      const left = Math.min(...rects.map((r) => r.left)), top = Math.min(...rects.map((r) => r.top));
      const right = Math.max(...rects.map((r) => r.right)), bottom = Math.max(...rects.map((r) => r.bottom));
      return { x: Math.max(0, left - 20), y: Math.max(0, top - 20), width: right - left + 40, height: bottom - top + 40 };
    });
    const file = path.join(outDir, STAGES[stage].file);
    if (clip.x + clip.width > VIEW_W || clip.y + clip.height > VIEW_H) throw new Error(`${stage}: the figure does not fit the page (${JSON.stringify(clip)})`);
    await page.screenshot({ path: file, clip });
    console.log(stage, "->", file, Math.round(clip.width), "x", Math.round(clip.height), `(${parsed.graph.blocks.length} blocks, ${parsed.graph.edges.length} edges)`);
    await page.close();
  }
} finally {
  await browser.close();
  fs.rmSync(work, { recursive: true, force: true });
}
