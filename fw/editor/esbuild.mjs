// The extension host, the pages in the webviews, and the tests; and the licenses of what the shipped bundles hold
// (dist/THIRD_PARTY_NOTICES.txt, ../shared/notices.mjs)
import * as esbuild from "esbuild";
import { globSync } from "node:fs";
import { writeNotices } from "../shared/notices.mjs";

const node = { bundle: true, platform: "node", format: "cjs", target: "node18", external: ["vscode", "mocha"], sourcemap: true };

const shipped = [];
shipped.push(await esbuild.build({ ...node, metafile: true, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" }));
shipped.push(await esbuild.build({
  metafile: true,
  entryPoints: ["webview/main.tsx"],
  outfile: "dist/webview.js",  // the CSS it imports lands next to it, as webview.css
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
}));
shipped.push(await esbuild.build({  // the tree editor's page (§4.13): tree.js and tree.css
  metafile: true,
  entryPoints: ["webview/tree.tsx"],
  outfile: "dist/tree.js",
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
}));
shipped.push(await esbuild.build({  // the block & type spec editor's page (block editor plan 2a.3 / 2a.4): spec_editor.js and spec_editor.css
  metafile: true,
  entryPoints: ["webview/spec_editor.tsx"],
  outfile: "dist/spec_editor.js",
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
}));
await esbuild.build({
  ...node,
  entryPoints: ["test/run.ts", "test/unit.ts", "test/unit_tree.ts", "test/unit_rules.ts", "test/unit_spec.ts", ...globSync("test/suite/*.ts"), ...globSync("test/e2e/*.ts")],
  outdir: "dist/test",
  outbase: "test",
});
writeNotices(shipped.map((r) => r.metafile), "dist/THIRD_PARTY_NOTICES.txt");
