// The pictures of step 8's three trees (ui-tree-<tree>-control.png, ui-tree-<tree>-data.png): the editor's tree tab,
// headless, as canvas.mjs does the graph's canvas. Each tree file of examples/ekf_nav/graphs/trees in Control and Data.
//   node trees.mjs <editor dir> <manifest.json> <check.json> <trees dir> <out dir> [prefix]
// manifest.json: `fw manifest` of the built ekf_nav; check.json: `fw check --json` of a graph that uses its trees (their
// ports and key types). For the guide: node trees.mjs ../../editor m.json c.json ../../examples/ekf_nav/graphs/trees ../img ui-tree
import { createRequire } from "node:module";
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const [editor, manifestFile, checkFile, treesDir, outDir, prefix = "tree"] = process.argv.slice(2);
const here = fs.mkdtempSync(path.join((await import("node:os")).tmpdir(), "fw-trees-"));
const req = createRequire(path.join(editor, "package.json"));
const esbuild = req("esbuild");
const { chromium } = createRequire(import.meta.url)("playwright");
const work = fs.mkdtempSync(path.join(here, "tw-"));
await esbuild.build({
  entryPoints: [path.join(editor, "webview/tree.tsx")], outfile: path.join(work, "tree.js"),
  bundle: true, platform: "browser", format: "iife", target: "es2022", jsx: "automatic", minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
});
await esbuild.build({
  stdin: { contents: 'export { parseTree, treePalette } from "./src/tree_model"; export { readManifest } from "./src/manifest";', resolveDir: editor, loader: "ts" },
  outfile: path.join(work, "model.cjs"), bundle: true, platform: "node", format: "cjs", target: "node18", external: ["vscode"],
});
const { parseTree, readManifest } = createRequire(import.meta.url)(path.join(work, "model.cjs"));
const manifest = readManifest(fs.readFileSync(manifestFile, "utf8"));
const infos = JSON.parse(fs.readFileSync(checkFile, "utf8")).trees ?? [];
const THEME = `:root{--vscode-font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;--vscode-font-size:13px;
--vscode-editor-font-family:Menlo,Monaco,"Courier New",monospace;--vscode-foreground:#3b3b3b;--vscode-editor-foreground:#3b3b3b;
--vscode-editor-background:#ffffff;--vscode-descriptionForeground:#717171;--vscode-editorWidget-border:#c8c8c8;
--vscode-editorWidget-background:#f8f8f8;--vscode-editorWidget-foreground:#3b3b3b;--vscode-focusBorder:#005fb8;
--vscode-errorForeground:#f85149;--vscode-button-secondaryBackground:#e5e5e5;--vscode-button-secondaryForeground:#3b3b3b;
--vscode-input-background:#ffffff;--vscode-input-foreground:#3b3b3b}
html,body{margin:0;height:100%;background:#fff;color:#3b3b3b;font:13px var(--vscode-font-family)}#root{height:100%}`;
const browser = await chromium.launch();
for (const file of fs.readdirSync(treesDir).filter((f) => f.endsWith(".tree.yaml"))) {
  const rel = `trees/${file}`;
  const layoutFile = path.join(treesDir, file.replace(/\.yaml$/, ".layout.json"));
  const layout = fs.existsSync(layoutFile) ? JSON.parse(fs.readFileSync(layoutFile, "utf8")) : { nodes: {}, edges: {} };
  const parsed = parseTree(fs.readFileSync(path.join(treesDir, file), "utf8"), infos.find((t) => t.path === rel) ?? null, infos, manifest, layout.nodes ?? {});
  if (!parsed.tree) { console.error(file, parsed.error); continue; }
  const msg = { type: "tree", tree: parsed.tree, parseError: null, file: rel, routes: layout.edges ?? {} };
  fs.writeFileSync(path.join(work, "p.html"), `<!doctype html><html><head><meta charset="utf-8"><style>${THEME}</style><link rel="stylesheet" href="tree.css"></head>
<body><div id="root"></div><script>window.acquireVsCodeApi = () => ({ getState() { return window.__st; }, setState(s) { window.__st = s; }, postMessage(m) { if (m.type === "ready") setTimeout(() => window.postMessage(${JSON.stringify(msg)}, "*"), 0); } });</script><script src="tree.js"></script></body></html>`);
  for (const view of ["control", "data"]) {
    const page = await browser.newPage({ viewport: { width: 1400, height: 800 }, deviceScaleFactor: 2 });
    page.on("pageerror", (e) => console.error("pageerror", e.message));
    await page.goto(pathToFileURL(path.join(work, "p.html")).href);
    await page.waitForTimeout(1500);
    await page.waitForSelector(".react-flow__node");
    if (view === "data") { await page.click("#view-data"); await page.waitForTimeout(400); await page.waitForSelector(".react-flow__node"); }
    await page.waitForTimeout(800);
    const fit = await page.$(".react-flow__controls-fitview, .react-flow__controls button:nth-child(3)");
    if (fit) { await fit.click(); await page.waitForTimeout(600); }
    const out = path.join(outDir, `${prefix}-${file.replace(".tree.yaml", "")}-${view}.png`);
    await page.screenshot({ path: out });
    console.log(out);
    await page.close();
  }
}
await browser.close();
