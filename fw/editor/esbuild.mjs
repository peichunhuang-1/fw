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
await esbuild.build({
  ...node,
  entryPoints: ["test/run.ts", "test/unit.ts", ...globSync("test/suite/*.ts"), ...globSync("test/e2e/*.ts")],
  outdir: "dist/test",
  outbase: "test",
});
