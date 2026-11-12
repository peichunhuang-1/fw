// The extension host, the page in the webview, and the tests; the wasm decoders go next to the bundles that load them
import * as esbuild from "esbuild";
import { copyFileSync, globSync, mkdirSync } from "node:fs";

const node = { bundle: true, platform: "node", format: "cjs", target: "node18", external: ["vscode", "mocha", "*.wasm"], sourcemap: true };

await esbuild.build({ ...node, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" });
await esbuild.build({
  entryPoints: ["webview/main.tsx"],
  outfile: "dist/webview.js",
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
for (const dir of ["dist", "dist/test", "dist/test/suite", "dist/test/e2e"]) {
  mkdirSync(dir, { recursive: true });
  copyFileSync("node_modules/@foxglove/wasm-zstd/dist/wasm-zstd.wasm", `${dir}/wasm-zstd.wasm`);
  copyFileSync("node_modules/@foxglove/wasm-lz4/dist/wasm-lz4.wasm", `${dir}/wasm-lz4.wasm`);
}
