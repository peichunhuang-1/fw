// Runs the tests in a real VS Code, against the fw built next to this folder (or FW_BIN_DIR): test/suite, then
// test/restart. --e2e: test/e2e; --restart: test/restart alone. FW_TEST_GREP: only the tests of the suite (or of e2e)
// that it matches.
import type { ChildProcess } from "node:child_process";
import { execFileSync, spawn } from "node:child_process";
import { once } from "node:events";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { downloadAndUnzipVSCode, runTests } from "@vscode/test-electron";

const WINDOW_MS = 180_000;
const editor = path.resolve(__dirname, "../..");

interface Place {
  scratch: string;
  env: Record<string, string>;
  launchArgs: string[];
  install(component: string): void;
}

async function main() {
  const has = (flag: string) => process.argv.includes(flag);
  if (has("--e2e")) return inPlace(e2e);
  if (!has("--restart")) await inPlace(suite);
  if (has("--restart") || !process.env.FW_TEST_GREP) await inPlace(restart);
}

// A workspace, a VS Code profile and an fw_agent of its own, gone afterwards
async function inPlace(run: (place: Place) => Promise<unknown>) {
  const binDir = path.resolve(process.env.FW_BIN_DIR ?? path.join(editor, "../build"));
  if (!fs.existsSync(path.join(binDir, "fw"))) throw new Error(`no fw in ${binDir}: build it, or set FW_BIN_DIR`);
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "fw-editor-"));
  const workspace = path.join(scratch, "workspace");
  fs.mkdirSync(path.join(workspace, "graphs"), { recursive: true });
  fs.writeFileSync(path.join(workspace, "package.xml"), "<package/>");
  const runtime = fs.mkdtempSync(path.join("/tmp", "fw-rt-")); // a socket's path has a short limit
  const sample = path.join(scratch, "sample"); // real blocks of a package, as a build leaves them
  const install = (component: string) =>
    execFileSync("cmake", ["--install", binDir, "--component", component, "--prefix", sample], { stdio: "ignore" });
  install("fw_sample");
  // The fw_agent is not the one of whoever runs the tests; it ends soon after the last test
  const env = {
    XDG_RUNTIME_DIR: runtime,
    FW_AGENT_IDLE: "3",
    FW_BIN_DIR: binDir,
    FW_TEST_SCRATCH: scratch,
    FW_TEST_SAMPLE: sample,
    FW_TEST_GREP: process.env.FW_TEST_GREP ?? "",
  };
  // A window behind others stops drawing, and React Flow draws no edge until it has measured the nodes
  const launchArgs = [
    workspace,
    ...(process.getuid?.() === 0 ? ["--no-sandbox"] : []),
    "--disable-extensions",
    "--user-data-dir",
    path.join(scratch, "ud"),
    "--disable-renderer-backgrounding",
    "--disable-backgrounding-occluded-windows",
    "--disable-background-timer-throttling",
    "--disable-features=CalculateNativeWinOcclusion",
  ];
  try {
    await run({ scratch, env, launchArgs, install });
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
    fs.rmSync(runtime, { recursive: true, force: true });
  }
}

function suite({ env, launchArgs }: Place) {
  // The fw viewer next to it, for the tree tab's replay: built here, its tests skipped without it
  const viewer = path.resolve(editor, "../viewer");
  const withViewer = fs.existsSync(path.join(viewer, "node_modules"));
  if (withViewer) execFileSync("node", ["esbuild.mjs"], { cwd: viewer, stdio: "ignore" });
  return runTests({
    extensionDevelopmentPath: withViewer ? [editor, viewer] : editor,
    extensionTestsPath: path.join(__dirname, "suite/index.js"),
    extensionTestsEnv: { ...env, FW_TEST_VIEWER: withViewer ? path.join(viewer, "test/fixtures") : "" },
    launchArgs,
  });
}

// The real fw launch, on a build with ROS (docker/test_editor.sh)
function e2e({ env, launchArgs, install }: Place) {
  install("fw_sample_ros"); // what a tap can publish
  return runTests({
    extensionDevelopmentPath: editor,
    extensionTestsPath: path.join(__dirname, "e2e/index.js"),
    extensionTestsEnv: env,
    launchArgs,
  });
}

// VS Code as a user has it: in its test mode it writes no state down, and ends when its window reloads. An extension of
// the tests does each window's part and leaves in a file what came of it.
async function restart({ scratch, env, launchArgs }: Place) {
  const code = await downloadAndUnzipVSCode();
  const args = [
    ...launchArgs,
    "--extensions-dir",
    path.join(scratch, "extensions"),
    "--disable-workspace-trust",
    "--disable-updates",
    "--disable-gpu-sandbox",
    "--skip-welcome",
    "--skip-release-notes",
    ...[editor, path.join(__dirname, "restart")].map((p) => `--extensionDevelopmentPath=${p}`),
  ];
  // A process group of its own, which is killed whole
  const start = () => spawn(code, args, { env: { ...process.env, ...env }, detached: true, stdio: "inherit" });
  const kill = async (vscode: ChildProcess) => {
    if (!vscode.pid || vscode.exitCode !== null || vscode.signalCode !== null) return;
    const exit = once(vscode, "exit");
    process.kill(-vscode.pid, "SIGKILL");
    await exit;
  };
  const passes = async (window: number, what: string) => {
    const report = path.join(scratch, `window${window}`);
    for (const end = Date.now() + WINDOW_MS; !fs.existsSync(report); await new Promise((r) => setTimeout(r, 200)))
      if (Date.now() > end) throw new Error(`${what}: nothing came of it in ${WINDOW_MS / 1_000} s`);
    const problem = fs.readFileSync(report, "utf8");
    if (problem) throw new Error(`${what}: ${problem}`);
    console.log(`  ✔ ${what}`);
  };
  let vscode = start();
  try {
    await passes(1, "tabs of the block editor are left open");
    await passes(2, "they are as they were once the window has reloaded");
    await kill(vscode);
    vscode = start();
    await passes(3, "and once VS Code was killed and has started again");
  } finally {
    await kill(vscode);
  }
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
