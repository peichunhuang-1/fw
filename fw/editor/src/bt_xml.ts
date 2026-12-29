// BehaviorTree.CPP XML in and out of tree files: fw bt import / export --json, with what they
// say in a notification and the details in the fw Output channel.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { TREE_VIEW_TYPE } from "../shared/tree_protocol";
import type { BtReport } from "./bt_report";
import { graphsFolders, readBtReport, reportLines } from "./bt_report";
import { runFw } from "./fw_process";
import type { GraphEditor } from "./graph_editor";
import { projectRoot } from "./graph_run";

export class BtXml {
  // Tests answer in place of the dialogs
  pickXml = async () =>
    (
      await vscode.window.showOpenDialog({
        canSelectMany: false,
        filters: { "BehaviorTree.CPP XML": ["xml"] },
        title: "The BehaviorTree.CPP XML to import",
      })
    )?.[0]?.fsPath;
  pickFolder = (folders: string[]) => vscode.window.showQuickPick(folders, { title: "Where the tree files go" });
  pickProject = async () =>
    (await vscode.window.showWorkspaceFolderPick({ placeHolder: "The project to import into" }))?.uri.fsPath;
  pickSave = async (defaultPath: string) =>
    (
      await vscode.window.showSaveDialog({
        defaultUri: vscode.Uri.file(defaultPath),
        filters: { "BehaviorTree.CPP XML": ["xml"] },
      })
    )?.fsPath;
  confirm = async (message: string, action: string) =>
    (await vscode.window.showWarningMessage(message, { modal: true }, action)) === action;
  notify = (message: string, ...actions: string[]) => vscode.window.showInformationMessage(message, ...actions);
  fail = async (message: string) => {
    if ((await vscode.window.showErrorMessage(message, "Show Output")) === "Show Output") this.editor.log.show(true);
  };

  constructor(private editor: GraphEditor) {}

  // The project of the fw tab in front, or of the workspace folder; a folder that is no project gives no graphs/ to use
  private async project(): Promise<string | undefined> {
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    if (tab instanceof vscode.TabInputCustom && (tab.viewType === TREE_VIEW_TYPE || tab.viewType === "fw.graph"))
      return projectRoot(tab.uri.fsPath);
    const folders = vscode.workspace.workspaceFolders ?? [];
    const folder =
      folders.length === 1 ? folders[0]!.uri.fsPath : folders.length > 1 ? await this.pickProject() : undefined;
    if (!folder) return undefined;
    const root = projectRoot(path.join(folder, "graphs", "x"));
    return fs.existsSync(path.join(root, "package.xml")) ? root : undefined;
  }

  // fw bt with the project's setup script; the report, or why there is none
  private async run(args: string[], where: string): Promise<BtReport | string> {
    const script = this.editor.setupScript(vscode.Uri.file(where));
    if (script === null) return "fw.setupScript is relative and this file is outside the workspace folders";
    const env = await this.editor.env.get(script);
    if (env.env === null) return env.failure;
    const run = await runFw(["bt", ...args, "--json"], {
      cwd: where,
      env: env.env,
      signal: new AbortController().signal,
    });
    switch (run.kind) {
      case "timeout":
        return "fw bt did not finish in time";
      case "not_found":
        return "fw is not on the PATH after sourcing the setup script";
      case "failed":
        return `could not run fw bt: ${run.message}`;
    }
    const read = readBtReport(run.stdout);
    return typeof read === "string" ? `${read}: ${run.stderr.trim().split("\n").pop() ?? ""}` : read;
  }

  private log(title: string, r: BtReport) {
    this.editor.log.appendLine(title);
    for (const l of reportLines(r)) this.editor.log.appendLine(`  ${l}`);
  }

  async importXml() {
    const root = await this.project();
    if (!root) return void this.fail("Open an fw project (a folder with package.xml) to import into.");
    const xml = await this.pickXml();
    if (!xml) return;
    const graphs = path.join(root, "graphs");
    const folder = await this.pickFolder(graphsFolders(graphs));
    if (!folder) return;
    const dir = path.join(root, folder);
    fs.mkdirSync(dir, { recursive: true });
    let r = await this.run(["import", xml, dir], root);
    if (typeof r !== "string" && r.exist.length > 0) {
      this.log(`fw bt import ${xml}: tree files in the way`, r);
      const list = r.exist.join(", ");
      if (
        !(await this.confirm(
          `Overwrite ${r.exist.length === 1 ? "this tree file" : `these ${r.exist.length} tree files`}? ${list}`,
          "Overwrite",
        ))
      )
        return;
      r = await this.run(["import", xml, dir, "--force"], root);
    }
    if (typeof r === "string") {
      this.editor.log.appendLine(`fw bt import ${xml}: ${r}`);
      return void this.fail(`The XML was not imported: ${r}`);
    }
    this.log(`fw bt import ${xml} into ${folder}:`, r);
    if (!r.ok)
      return void this.fail(
        `The XML was not imported: ${r.errors[0]?.message ?? "fw bt failed"}${r.errors.length > 1 ? ` (and ${r.errors.length - 1} more: see Output)` : ""}`,
      );
    const more =
      r.warnings.length + r.dropped.length + r.scaffold.length > 0 ? " Some of it needs a look: see Output." : "";
    const n = r.written.length;
    const chosen = await this.notify(`Imported ${n} tree file${n === 1 ? "" : "s"} into ${folder}.${more}`, "Open");
    if (chosen === "Open" && n > 0)
      await vscode.commands.executeCommand(
        "vscode.openWith",
        vscode.Uri.file(path.join(graphs, r.written[0]!)), // n > 0 files written
        TREE_VIEW_TYPE,
      );
  }

  // The tree tab in front, or the file given; fw reads the file on disk, so unsaved changes are saved first
  async exportXml(uri?: vscode.Uri) {
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    const target =
      uri ?? (tab instanceof vscode.TabInputCustom && tab.viewType === TREE_VIEW_TYPE ? tab.uri : undefined);
    if (!target) return;
    const doc = vscode.workspace.textDocuments.find((d) => d.uri.toString() === target.toString());
    if (doc?.isDirty) {
      if (
        !(await this.confirm("This tree has unsaved changes, and fw bt export reads the file.", "Save and export")) ||
        !(await doc.save())
      )
        return;
    }
    const tree = target.fsPath;
    const out = await this.pickSave(path.join(path.dirname(tree), `${path.basename(tree, ".tree.yaml")}.xml`));
    if (!out) return;
    const r = await this.run(["export", tree, "-o", out], path.dirname(tree));
    if (typeof r === "string") {
      this.editor.log.appendLine(`fw bt export ${tree}: ${r}`);
      return void this.fail(`The XML was not written: ${r}`);
    }
    this.log(`fw bt export ${tree}:`, r);
    if (!r.ok)
      return void this.fail(
        `The XML was not written: ${r.errors[0]?.message ?? "fw bt failed"}${r.errors.length > 1 ? ` (and ${r.errors.length - 1} more: see Output)` : ""}`,
      );
    const more = r.warnings.length + r.dropped.length > 0 ? " Some of it was not carried over: see Output." : "";
    void this.notify(`Wrote ${out}.${more}`);
  }
}
