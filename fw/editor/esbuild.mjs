// The extension host, the pages in the webviews, and the tests; and the licenses of what the shipped bundles hold
// (dist/THIRD_PARTY_NOTICES.txt, ../shared/notices.mjs)
import { copyFileSync, globSync, rmSync } from "node:fs";
import * as esbuild from "esbuild";
import { node, page } from "../shared/esbuild_options.mjs";
import { writeNotices } from "../shared/notices.mjs";

const host = node("node18", ["mocha"]);

const shipped = [
  await esbuild.build({ ...host, metafile: true, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" }),
  await esbuild.build(page("webview/main.tsx", "dist/webview.js")), // the graph editor's
  await esbuild.build(page("webview/tree.tsx", "dist/tree.js")),
  await esbuild.build(page("webview/spec_editor.tsx", "dist/spec_editor.js")),
];
rmSync("dist/test", { recursive: true, force: true }); // a test file that is gone does not run again
await esbuild.build({
  ...host,
  entryPoints: [
    "test/run.ts",
    ...globSync("test/unit*.ts"),
    ...globSync("test/suite/*.ts"),
    ...globSync("test/e2e/*.ts"),
    ...globSync("test/restart/*.ts"),
  ],
  outdir: "dist/test",
  outbase: "test",
});
copyFileSync("test/restart/package.json", "dist/test/restart/package.json"); // an extension too
// The explorer's host is the extension without a VS Code round it
await esbuild.build({
  ...host,
  external: [],
  alias: { vscode: "./test/explore/vscode_standin.ts" },
  entryPoints: ["test/explore/host.ts"],
  outfile: "dist/test/explore/host.js",
});
writeNotices(
  shipped.map((r) => r.metafile),
  "dist/THIRD_PARTY_NOTICES.txt",
);
