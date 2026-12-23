// The extension host, the page in the webview, and the tests; the wasm decoders go next to the bundles that load them;
// and the licenses of what the .vsix ships (dist/THIRD_PARTY_NOTICES.txt, ../shared/notices.mjs)
import { copyFileSync, globSync, mkdirSync } from "node:fs";
import * as esbuild from "esbuild";
import { node, page } from "../shared/esbuild_options.mjs";
import { writeNotices } from "../shared/notices.mjs";

const host = node("node18", ["mocha", "*.wasm"]);

const shipped = [
  await esbuild.build({ ...host, metafile: true, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" }),
  await esbuild.build(page("webview/main.tsx", "dist/webview.js")),
];
await esbuild.build({
  ...host,
  entryPoints: [
    "test/run.ts",
    ...globSync("test/unit*.ts"),
    ...globSync("test/suite/*.ts"),
    ...globSync("test/e2e/*.ts"),
  ],
  outdir: "dist/test",
  outbase: "test",
});
for (const dir of ["dist", "dist/test", "dist/test/suite", "dist/test/e2e"]) {
  mkdirSync(dir, { recursive: true });
  copyFileSync("node_modules/@foxglove/wasm-zstd/dist/wasm-zstd.wasm", `${dir}/wasm-zstd.wasm`);
  copyFileSync("node_modules/@foxglove/wasm-lz4/dist/wasm-lz4.wasm", `${dir}/wasm-lz4.wasm`);
}
writeNotices(
  shipped.map((r) => r.metafile),
  "dist/THIRD_PARTY_NOTICES.txt",
  ["node_modules/@foxglove/wasm-zstd", "node_modules/@foxglove/wasm-lz4"],
);
