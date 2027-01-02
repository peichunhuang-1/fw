// fw: Show Type Doc: a type's wiki card, from `fw docs show <id> --json --expand`, in VS Code's Markdown
// preview. The card is a read-only document of the fw-type: scheme (fw-type:/<id>.md?<project root>), so the preview
// reads it again when it is reopened: what fw says now, not what it said when the card was first shown.
import * as path from "node:path";
import * as vscode from "vscode";
import { fwRunProblem, runFw } from "./fw_process";
import { discoverProjectRoots } from "./library_model";
import type { ProjectEnv } from "./project_env";
import { readTypeList, typeDocMarkdown } from "./type_doc_model";

export const TYPE_DOC_SCHEME = "fw-type";

export interface TypeDocHost {
  readonly env: ProjectEnv;
  setupScript(uri: vscode.Uri): string | null;
}

// The environment the project is built in, or the window's before it is
export async function projectEnv(host: TypeDocHost, root: string): Promise<NodeJS.ProcessEnv> {
  const setup = host.setupScript(vscode.Uri.file(path.join(root, "package.xml")));
  if (setup) {
    const res = await host.env.get(setup);
    if (res.env) return res.env;
  }
  return process.env;
}

export class TypeDocProvider implements vscode.TextDocumentContentProvider {
  constructor(private readonly host: TypeDocHost) {}

  async provideTextDocumentContent(uri: vscode.Uri, token: vscode.CancellationToken): Promise<string> {
    const id = decodeURIComponent(uri.path.replace(/^\//, "").replace(/\.md$/, ""));
    const root = decodeURIComponent(uri.query);
    const ac = new AbortController();
    token.onCancellationRequested(() => ac.abort());
    const args = ["docs", "show", id, "--json", "--expand"];
    const run = await runFw(args, {
      cwd: root || process.cwd(),
      env: await projectEnv(this.host, root),
      signal: ac.signal,
    });
    // A type it does not know exits 1 with the reason in the JSON
    if (run.kind !== "ended" || !run.stdout.trim())
      return `# ${id}\n\n${fwRunProblem(args, run) ?? "fw docs show gave no result"}\n`;
    const card = typeDocMarkdown(run.stdout);
    return "error" in card ? `# ${id}\n\n${card.error}\n` : card.markdown;
  }
}

function typeDocUri(id: string, root: string): vscode.Uri {
  return vscode.Uri.from({
    scheme: TYPE_DOC_SCHEME,
    path: `/${encodeURIComponent(id)}.md`,
    query: encodeURIComponent(root),
  });
}

function projectRoot(): string | null {
  return discoverProjectRoots((vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath))[0]?.root ?? null;
}

// The card of `id` (a type id, C++ name or short name; fw docs show finds it), or of one picked from every type fw
// knows here: the project's and those of the installed packages
export async function showTypeDoc(host: TypeDocHost, id?: string, root?: string): Promise<void> {
  const where = root ?? projectRoot();
  if (!where) {
    void vscode.window.showWarningMessage("Open a ROS package folder (package.xml) to read its types.");
    return;
  }
  let chosen = id;
  if (!chosen) {
    const ac = new AbortController();
    const args = ["docs", "list", "--types", "--json"];
    const run = await runFw(args, { cwd: where, env: await projectEnv(host, where), signal: ac.signal });
    const list =
      run.kind === "ended" && run.code === 0
        ? readTypeList(run.stdout)
        : (fwRunProblem(args, run) ?? "fw docs list gave no result");
    if (typeof list === "string") {
      void vscode.window.showErrorMessage(list);
      return;
    }
    const pick = await vscode.window.showQuickPick(
      list.map((t) => ({
        label: t.id,
        description: [t.kind, t.wire ?? ""].filter(Boolean).join(" · "),
        detail: t.description || undefined,
      })),
      { placeHolder: "The type to read", matchOnDescription: true, matchOnDetail: true },
    );
    if (!pick) return;
    chosen = pick.label;
  }
  await vscode.commands.executeCommand("markdown.showPreviewToSide", typeDocUri(chosen, where));
}
