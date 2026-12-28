// Runs test/suite in a real VS Code with a workspace holding a session of the fixture recordings. --e2e runs
// test/e2e instead, against the real fw in FW_BIN_DIR (docker/test_editor.sh); --vsix <file> runs the
// extension as packed, not this source tree
import { execFileSync } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { runTests } from "@vscode/test-electron";

async function main() {
  const viewer = path.resolve(__dirname, "../..");
  const e2e = process.argv.includes("--e2e");
  const vsix = process.argv.includes("--vsix")
    ? path.resolve(process.argv[process.argv.indexOf("--vsix") + 1]!)
    : undefined;
  const fixtures = path.join(viewer, "test/fixtures");
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "fw-viewer-"));
  const workspace = path.join(scratch, "workspace");
  const session = path.join(workspace, "out/runs/20251111-120000_demo");
  fs.mkdirSync(session, { recursive: true });
  fs.writeFileSync(path.join(workspace, "package.xml"), "<package/>");
  fs.copyFileSync(path.join(fixtures, "front.mcap"), path.join(session, "front-0a1b2c3d.mcap"));
  fs.copyFileSync(path.join(fixtures, "front.mcap.partial"), path.join(session, "back-11111111.mcap.partial"));
  fs.writeFileSync(path.join(session, "notes.md"), "- 2025-11-11 12:05 first try\n");
  // The panels' recording, of a graph of this project (its layout file goes next to the graph); outside out/,
  // so that the recordings view lists the demo session only
  const sensors = path.join(workspace, "data");
  fs.mkdirSync(sensors, { recursive: true });
  fs.copyFileSync(path.join(fixtures, "sensors.mcap"), path.join(sensors, "sense-12345678.mcap"));
  fs.mkdirSync(path.join(workspace, "graphs"), { recursive: true });
  fs.writeFileSync(
    path.join(workspace, "graphs/sensors.graph.yaml"),
    "version: 1\nboxes:\n  sense: { blocks: [cam, lidar] }\n",
  );
  // The fake fw_agent of the live test, or the real one of the e2e (a socket's path has a short limit)
  const runtime = e2e ? fs.mkdtempSync(path.join("/tmp", "fw-rt-")) : path.join(scratch, "run");
  // It must exist: VS Code itself gets it too, and on Linux one that is not there stops it at start (no window ever)
  fs.mkdirSync(runtime, { recursive: true, mode: 0o700 });
  const env: Record<string, string> = {
    FW_TEST_WORKSPACE: workspace,
    FW_TEST_GREP: process.env.FW_TEST_GREP ?? "",
    FW_TEST_REMOTE: process.env.FW_TEST_REMOTE ?? "",
    XDG_RUNTIME_DIR: runtime,
  };
  if (e2e) {
    const bin = path.resolve(process.env.FW_BIN_DIR ?? path.join(viewer, "../build"));
    if (!fs.existsSync(path.join(bin, "fw_container")))
      throw new Error(`no fw_container in ${bin}: build fw with ROS, or set FW_BIN_DIR`);
    const sample = path.join(scratch, "sample"); // the sample package's blocks (pose_drip, pose_ok)
    execFileSync("cmake", ["--install", bin, "--component", "fw_sample_ros", "--prefix", sample], { stdio: "ignore" });
    env.PATH = `${bin}:${process.env.PATH}`;
    env.AMENT_PREFIX_PATH = `${sample}:${process.env.AMENT_PREFIX_PATH ?? ""}`;
    env.FW_AGENT_IDLE = "3";
  }
  let extension = viewer;
  if (vsix) {
    extension = path.join(scratch, "vsix");
    execFileSync("python3", ["-m", "zipfile", "-e", vsix, extension]);
    extension = path.join(extension, "extension");
  }
  try {
    await runTests({
      extensionDevelopmentPath: extension,
      extensionTestsPath: path.join(viewer, `dist/test/${e2e ? "e2e" : "suite"}/index.js`),
      extensionTestsEnv: env,
      launchArgs: [
        workspace,
        ...(process.getuid?.() === 0 ? ["--no-sandbox"] : []),
        "--disable-extensions",
        "--user-data-dir",
        path.join(scratch, "ud"),
        "--disable-renderer-backgrounding",
        "--disable-backgrounding-occluded-windows",
        "--disable-background-timer-throttling",
      ],
    });
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
    if (e2e) fs.rmSync(runtime, { recursive: true, force: true });
  }
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
