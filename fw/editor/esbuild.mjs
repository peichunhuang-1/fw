// Three bundles: the extension host, the page in the webview, and the tests
import * as esbuild from "esbuild";
import { globSync } from "node:fs";

const node = { bundle: true, platform: "node", format: "cjs", target: "node18", external: ["vscode", "mocha"], sourcemap: true };

await esbuild.build({ ...node, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" });
await esbuild.build({
  entryPoints: ["webview/main.tsx"],
  outfile: "dist/webview.js",  // the CSS it imports lands next to it, as webview.css
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
});
await esbuild.build({  // the tree editor's page (§4.13): tree.js and tree.css
  entryPoints: ["webview/tree.tsx"],
  outfile: "dist/tree.js",
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
});
await esbuild.build({  // the block & type spec editor's page (block editor plan 2a.3 / 2a.4): spec_editor.js and spec_editor.css
  entryPoints: ["webview/spec_editor.tsx"],
  outfile: "dist/spec_editor.js",
  bundle: true,
  platform: "browser",
  format: "iife",
  target: "es2022",
  jsx: "automatic",
  minify: true,
  define: { "process.env.NODE_ENV": '"production"' },
});
await esbuild.build({
  ...node,
  entryPoints: ["test/run.ts", "test/unit.ts", "test/unit_tree.ts", "test/unit_rules.ts", "test/unit_spec.ts", ...globSync("test/suite/*.ts"), ...globSync("test/e2e/*.ts")],
  outdir: "dist/test",
  outbase: "test",
});
