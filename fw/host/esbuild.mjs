// Builds the ultra-light host launcher extension (extensionKind: ["ui"], zero runtime dependencies).
import * as esbuild from "esbuild";
import { writeNotices } from "../shared/notices.mjs";

const node = { bundle: true, platform: "node", format: "cjs", target: "node22", external: ["vscode"], sourcemap: true };

const ext = await esbuild.build({ ...node, metafile: true, entryPoints: ["src/extension.ts"], outfile: "dist/extension.js" });
await esbuild.build({ ...node, entryPoints: ["test/unit.ts"], outfile: "dist/test/unit.js" });
writeNotices([ext.metafile], "dist/THIRD_PARTY_NOTICES.txt");
