// The host launcher (extensionKind: ["ui"], no runtime dependencies), and its tests
import * as esbuild from "esbuild";
import { node } from "../shared/esbuild_options.mjs";
import { writeNotices } from "../shared/notices.mjs";

const host = node("node22");

const ext = await esbuild.build({
  ...host,
  metafile: true,
  entryPoints: ["src/extension.ts"],
  outfile: "dist/extension.js",
});
await esbuild.build({ ...host, entryPoints: ["test/unit.ts"], outfile: "dist/test/unit.js" });
writeNotices([ext.metafile], "dist/THIRD_PARTY_NOTICES.txt");
