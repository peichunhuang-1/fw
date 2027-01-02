// What fw does for a whole project and that is asked for by name: fw doctor (is this machine and project set up),
// fw skill --update (the project's Claude Code skill, as this fw version writes it), fw docs (this version's own pages)
// and fw docs generate (pages of the project's types and blocks)
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import { doctorSummary } from "./doctor_summary";
import { fwRunProblem, lastLine, runFw } from "./fw_process";
import { discoverProjectRoots } from "./library_model";
import { projectEnv, type TypeDocHost } from "./type_doc";

// The project a command is for: the one there is, or asked. null: no project is open; undefined: none chosen
export async function pickProject(placeHolder: string): Promise<string | null | undefined> {
  const projects = discoverProjectRoots((vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath));
  if (projects.length < 2) return projects[0]?.root ?? null;
  return (
    await vscode.window.showQuickPick(
      projects.map((p) => ({ label: p.name, description: p.root, root: p.root })),
      { placeHolder },
    )
  )?.root;
}

// The whole report goes to the log, its first problem into the message
export async function checkEnvironment(
  host: TypeDocHost,
  log: vscode.OutputChannel,
  at?: string,
): Promise<string | undefined> {
  const root = at ?? (await pickProject("The project to check the environment of"));
  if (root === undefined) return;
  const cwd = root ?? os.homedir(); // the machine can be checked with no project open
  const env = root ? await projectEnv(host, root) : process.env;
  const args = ["doctor", ...(root ? ["--root", root] : [])];
  const signal = new AbortController().signal;
  const [report, json] = await Promise.all([
    runFw(args, { cwd, env, signal }),
    runFw([...args, "--json"], { cwd, env, signal }),
  ]);
  if (report.kind === "ended") log.appendLine(report.stdout.trimEnd());
  const said = json.kind === "ended" ? doctorSummary(json.stdout) : null;
  const text = `fw doctor: ${said?.text ?? fwRunProblem(args, json) ?? "it gave no result"}`;
  const show = "Show the report";
  const tell =
    said?.level === "ok"
      ? vscode.window.showInformationMessage
      : said?.level === "warning"
        ? vscode.window.showWarningMessage
        : vscode.window.showErrorMessage;
  void tell(text, ...(said ? [show] : [])).then((a) => a === show && log.show(true));
  return text;
}

// fw run in a project, and the last line it prints; null: it failed, which is told
async function told(
  host: TypeDocHost,
  root: string | null,
  args: string[],
  timeoutMs?: number,
): Promise<string | null> {
  const env = root ? await projectEnv(host, root) : process.env;
  const run = await runFw(args, {
    cwd: root ?? os.homedir(),
    env,
    signal: new AbortController().signal,
    timeoutMs,
  });
  const why = fwRunProblem(args, run);
  if (why !== null) void vscode.window.showErrorMessage(`fw ${args[0]}: ${why.replace(/^fw [a-z ]+: /, "")}`);
  return why === null && run.kind === "ended" ? lastLine(run.stdout) : null;
}

const OPEN_ONE = "Open a ROS package folder (package.xml) first: this is done for a project.";

export async function updateSkill(host: TypeDocHost, at?: string): Promise<string | undefined> {
  const root = at ?? (await pickProject("The project whose Claude Code skill is written"));
  if (root === null) void vscode.window.showWarningMessage(OPEN_ONE);
  if (!root) return;
  const text = await told(host, root, ["skill", "--update", "--root", root]);
  if (text === null) return;
  void vscode.window.showInformationMessage(text);
  return text;
}

const preview = (file: string) => vscode.commands.executeCommand("markdown.showPreview", vscode.Uri.file(file));

// The documentation of the fw that the project builds with, in VS Code's language where fw has it. The page it opened
export async function openDocs(host: TypeDocHost, at?: string): Promise<string | undefined> {
  const root = at ?? (await pickProject("The documentation of the fw of which project"));
  if (root === undefined) return;
  const folder = await told(host, root, ["docs", "--path"]);
  if (folder === null) return;
  const page = path.join(folder, ...(vscode.env.language.startsWith("zh") ? [] : ["en"]), "README.md");
  await preview(page);
  return page;
}

const GENERATE_MS = 5 * 60_000; // doxygen reads the whole project

// Pages of the project's own types and blocks, in .fw/docs. The page it opened
export async function generateDocs(host: TypeDocHost, at?: string): Promise<string | undefined> {
  const root = at ?? (await pickProject("The project to write the documentation of"));
  if (root === null) void vscode.window.showWarningMessage(OPEN_ONE);
  if (!root) return;
  const out = path.join(root, ".fw", "docs");
  const done = await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: `Writing the documentation of ${path.basename(root)}…` },
    () => told(host, root, ["docs", "generate", "--root", root, "--out", out], GENERATE_MS),
  );
  if (done === null) return;
  const page = path.join(out, "index.md");
  await preview(page);
  return page;
}
