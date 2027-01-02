// What the graph's and the tree's New block share once the questions are answered:
// the type picker, and the build that brings the new block into the palette.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import type { FwRun } from "./fw_process";
import { fwRunProblem, readBuildProgress, runFw } from "./fw_process";
import { exampleHint } from "./input_hint";
import type { TypeRow } from "./new_block";
import { buildNeeds, packageName, typeIdProblem, typeLabel } from "./new_block";

export const BUILD_TIMEOUT_MS = 30 * 60_000;
const BUILT_WAIT_MS = 20_000; // after a build, for its manifest to show the new block

// fw types' rows by where they come from, searchable by C++ name too, from the one there is now (now); the last row
// takes a type ID it does not list, which fw check then judges
const OTHER_TYPE = "Other…";
export async function pickTypeRow(title: string, types: TypeRow[], now?: string | null): Promise<string | undefined> {
  const items: vscode.QuickPickItem[] = [];
  let group: string | null = null;
  for (const t of types) {
    if (t.group !== group) items.push({ label: (group = t.group), kind: vscode.QuickPickItemKind.Separator });
    items.push(typeLabel(t));
  }
  items.push(
    { label: "", kind: vscode.QuickPickItemKind.Separator },
    { label: OTHER_TYPE, description: "a type ID not listed: one no built block uses yet, say", alwaysShow: true },
  );
  // What was typed and matched no row is kept for the last one: it is always shown, and starts from that text
  const { label, typed: filter } = await new Promise<{ label: string | undefined; typed: string }>((resolve) => {
    const pick = vscode.window.createQuickPick();
    pick.title = title;
    pick.matchOnDescription = true;
    pick.items = items;
    pick.activeItems = items.filter((i) => i.label === now);
    let chosen: string | undefined;
    pick.onDidAccept(() => {
      chosen = pick.selectedItems[0]?.label;
      if (chosen !== undefined) pick.hide();
    });
    pick.onDidHide(() => {
      const typed = pick.value;
      pick.dispose();
      resolve({ label: chosen, typed });
    });
    pick.show();
  });
  if (label !== OTHER_TYPE) return label;
  const typed = await vscode.window.showInputBox({
    title,
    prompt: "The type ID",
    placeHolder: exampleHint("my_pkg/Grid, or my_pkg::Params"),
    value: filter.trim() === OTHER_TYPE ? "" : filter.trim(),
    validateInput: (v) => typeIdProblem(v.trim()) ?? undefined,
  });
  return typed?.trim() || undefined;
}

export interface BuildSteps {
  root: string; // the project: its package.xml names the package
  setupScript: string | null; // <workspace>/install/setup.bash: the build runs in <workspace>
  env: () => Promise<NodeJS.ProcessEnv | string>;
  firstEnv?: () => Promise<NodeJS.ProcessEnv | string>; // of a project never built: there is no setup script yet
  output: vscode.OutputChannel;
  confirmBuild: (message: string, actions: string[]) => Thenable<string | undefined>;
  build: (root: string, workspace: string, env: NodeJS.ProcessEnv, signal: AbortSignal) => Promise<FwRun>;
  tell: (message: string) => void;
  openFile: (file: string) => Promise<void>;
  fail: (error: string) => void; // shown as the edit error
}

const buildArgs = (root: string, workspace: string) => ["build", "--root", root, "--workspace", workspace];

export const runBuild: BuildSteps["build"] = (root, workspace, env, signal) =>
  runFw(buildArgs(root, workspace), { cwd: workspace, env, signal, timeoutMs: BUILD_TIMEOUT_MS });

// Only a file with nothing left to fill in, and only when asked: a build takes a while. True once it built.
// added: what fw scaffold put in CMakeLists.txt and package.xml for it, said with the question
export async function offerBuild(name: string, file: string, s: BuildSteps, added: string[] = []): Promise<boolean> {
  let text = "";
  try {
    text = fs.readFileSync(file, "utf8");
  } catch {
    return false;
  }
  const needs = buildNeeds(text);
  if (needs.todo) {
    s.tell(`${name}: fill in its TODO_ names, then build its package: it shows in the palette once built.`);
    return false;
  }
  const pkg = packageOf(s.root);
  if (!pkg) {
    s.tell(`${name} is written; ${s.root}/package.xml names no package to build.`);
    return false;
  }
  const BUILD = "Build now",
    CMAKE = "Open CMakeLists.txt";
  const answer = needs.cmake
    ? await s.confirmBuild(`${name} is written. ${needs.cmake}; package.xml needs its <depend>.`, [BUILD, CMAKE])
    : await s.confirmBuild(`${name} is written${added.length > 0 ? ` (${added.join("; ")})` : ""}. Build ${pkg} now?`, [
        BUILD,
      ]);
  if (answer === CMAKE) {
    await s.openFile(path.join(s.root, "CMakeLists.txt"));
    return false;
  }
  if (answer !== BUILD) return false;
  return buildPackage(pkg, s);
}

function packageOf(root: string): string | null {
  try {
    return packageName(fs.readFileSync(path.join(root, "package.xml"), "utf8"));
  } catch {
    return null;
  }
}

// The toolbar's Build: the project's package, as New block's build does it. True once it built.
export async function buildProject(s: BuildSteps): Promise<boolean> {
  const pkg = packageOf(s.root);
  if (!pkg) {
    s.fail(`Nothing was built: ${s.root}/package.xml names no package`);
    return false;
  }
  return buildPackage(pkg, s);
}

// fw build of the project in the setup script's workspace, its output in "fw build"; true once it built
async function buildPackage(pkg: string, s: BuildSteps): Promise<boolean> {
  // The first build makes the setup script, so it cannot start from it: ROS's own, when the window says which
  const first = s.setupScript !== null && s.firstEnv !== undefined && !fs.existsSync(s.setupScript);
  const env = first ? await s.firstEnv!() : await s.env();
  if (s.setupScript === null || typeof env === "string") {
    s.fail(`${pkg} was not built: ${typeof env === "string" ? env : "no setup script"}`);
    return false;
  }
  const workspace = path.dirname(path.dirname(s.setupScript)); // <workspace>/install/setup.bash
  s.output.appendLine(`$ fw ${buildArgs(s.root, workspace).join(" ")}`);
  const started = Date.now();
  const seconds = () => Math.round((Date.now() - started) / 1000);
  const run = await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: `Building ${pkg}`, cancellable: true },
    (progress, token) => {
      const stop = new AbortController();
      token.onCancellationRequested(() => stop.abort());
      // colcon says nothing until the package is done: what it does meanwhile is in its log. Every second, the time
      // and the log's last step, so that a build of a minute does not look stuck (the bar fills with make's percent)
      let filled = 0;
      const tick = setInterval(() => {
        const now = readBuildProgress(workspace, pkg, started);
        const more = now?.percent != null && now.percent > filled ? now.percent - filled : undefined;
        if (more !== undefined) filled += more;
        progress.report({ message: `${seconds()} s${now ? ` · ${now.line}` : ""}`, increment: more });
      }, 1000);
      return s.build(s.root, workspace, env, stop.signal).finally(() => clearInterval(tick));
    },
  );
  if (run.kind === "ended") s.output.append(run.stdout + run.stderr);
  const why = fwRunProblem(["build"], run);
  if (why !== null) {
    s.output.show(true);
    s.fail(`${pkg} did not build: ${why} (Output: fw build)`);
    return false;
  }
  // A build that went well says so until it is closed: a status-bar message of 5 s was gone before a user who looked
  // away saw it, and the build seemed to end with nothing. A notification with a button stays up.
  const took = seconds();
  s.output.appendLine(`built in ${took} s`);
  void vscode.window.showInformationMessage(`${pkg} built in ${took} s`, "Show Output").then((chosen) => {
    if (chosen) s.output.show(true);
  });
  return true;
}

// After a build: until the manifest has the block (the build is noticed by polling too; this does not wait for that)
export async function waitFor(has: () => boolean, ms = BUILT_WAIT_MS): Promise<boolean> {
  const end = Date.now() + ms;
  while (!has() && Date.now() < end) await new Promise((r) => setTimeout(r, 100));
  return has();
}
