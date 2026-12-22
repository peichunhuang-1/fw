// Runs test/suite in a real VS Code, against the fw built next to this folder (or FW_BIN_DIR)
import { runTests } from "@vscode/test-electron";
import { execFileSync } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";

async function main() {
  const e2e = process.argv.includes("--e2e"); // the real fw launch, on a build with ROS (docker/test_editor.sh)
  const editor = path.resolve(__dirname, "../..");
  const binDir = path.resolve(process.env.FW_BIN_DIR ?? path.join(editor, "../build"));
  if (!fs.existsSync(path.join(binDir, "fw"))) throw new Error(`no fw in ${binDir}: build it, or set FW_BIN_DIR`);
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "fw-editor-"));
  const workspace = path.join(scratch, "workspace");
  fs.mkdirSync(path.join(workspace, "graphs"), { recursive: true });
  fs.writeFileSync(path.join(workspace, "package.xml"), "<package/>");
  const runtime = fs.mkdtempSync(path.join("/tmp", "fw-rt-")); // a socket's path has a short limit
  const sample = path.join(scratch, "sample"); // real blocks of a package, as a build leaves them
  execFileSync("cmake", ["--install", binDir, "--component", "fw_sample", "--prefix", sample], { stdio: "ignore" });
  if (e2e)
    execFileSync("cmake", ["--install", binDir, "--component", "fw_sample_ros", "--prefix", sample], {
      stdio: "ignore",
    }); // what a tap can publish
  // The fw viewer next to it, for the tree tab's replay: built here, its tests skipped without it
  const viewer = path.resolve(editor, "../viewer");
  const withViewer = !e2e && fs.existsSync(path.join(viewer, "node_modules"));
  if (withViewer) execFileSync("node", ["esbuild.mjs"], { cwd: viewer, stdio: "ignore" });
  try {
    await runTests({
      extensionDevelopmentPath: withViewer ? [editor, viewer] : editor,
      extensionTestsPath: path.join(editor, `dist/test/${e2e ? "e2e" : "suite"}/index.js`),
      // An fw_agent of its own, not the one of whoever runs the tests; it ends soon after the last test
      extensionTestsEnv: {
        XDG_RUNTIME_DIR: runtime,
        FW_AGENT_IDLE: "3",
        FW_BIN_DIR: binDir,
        FW_TEST_SCRATCH: scratch,
        FW_TEST_SAMPLE: sample,
        FW_TEST_GREP: process.env.FW_TEST_GREP ?? "",
        FW_TEST_VIEWER: withViewer ? path.join(viewer, "test/fixtures") : "",
      },
      // A window behind others stops drawing, and React Flow draws no edge until it has measured the nodes
      launchArgs: [
        workspace,
        ...(process.getuid?.() === 0 ? ["--no-sandbox"] : []),
        "--disable-extensions",
        "--user-data-dir",
        path.join(scratch, "ud"),
        "--disable-renderer-backgrounding",
        "--disable-backgrounding-occluded-windows",
        "--disable-background-timer-throttling",
        "--disable-features=CalculateNativeWinOcclusion",
      ],
    });
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
    fs.rmSync(runtime, { recursive: true, force: true });
  }
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
