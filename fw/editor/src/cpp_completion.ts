// Completion of C++ in a project whose dev container was written before fw new listed clangd's extension in it. Asked
// once in a workspace, as a C++ file is first shown, unless an extension that completes C++ is there; a yes adds clangd's
// to the project's .devcontainer/devcontainer.json, beside fw's own two, and installs it in this window.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";

const CLANGD = "llvm-vs-code-extensions.vscode-clangd";
const COMPLETES_CPP = [CLANGD, "ms-vscode.cpptools"];
const ASKED = "fw.clangdAsked";
const ADD = "Add clangd";

// The list of extensions as fw new writes it, with clangd's after fw's own; null: it is there, or the list is another's
export function withClangd(devcontainer: string): string | null {
  const own = /("\/usr\/local\/share\/fw\/fw-editor\.vsix")(\s*,\s*)("\/usr\/local\/share\/fw\/fw-viewer\.vsix")/;
  if (devcontainer.includes(CLANGD) || !own.test(devcontainer)) return null;
  return devcontainer.replace(own, `$1$2$3$2"${CLANGD}"`);
}

export class CppCompletion implements vscode.Disposable {
  // Tests answer in place of the notifications, and say what is installed
  say = (message: string, ...actions: string[]) => vscode.window.showInformationMessage(message, ...actions);
  installed = (id: string) => vscode.extensions.getExtension(id) !== undefined;
  install = (id: string) => vscode.commands.executeCommand("workbench.extensions.installExtension", id);
  private readonly listening: vscode.Disposable;
  private asking = false;

  constructor(private readonly state: vscode.Memento) {
    this.listening = vscode.window.onDidChangeActiveTextEditor((e) => void this.shown(e?.document));
    void this.shown(vscode.window.activeTextEditor?.document);
  }

  dispose() {
    this.listening.dispose();
  }

  // A document that is in front now
  private async shown(doc: vscode.TextDocument | undefined): Promise<void> {
    if (doc?.languageId !== "cpp" || this.asking || this.state.get(ASKED)) return;
    const folder = vscode.workspace.getWorkspaceFolder(doc.uri);
    const file = folder && path.join(folder.uri.fsPath, ".devcontainer", "devcontainer.json");
    if (!file || !fs.existsSync(file) || withClangd(fs.readFileSync(file, "utf8")) === null) return;
    if (COMPLETES_CPP.some(this.installed)) return;
    this.asking = true;
    const answer = await this.say(
      "fw: C++ completion (what ctx. has, with its parameters) comes from clangd, and this project's dev container does " +
        "not install its extension. Add it to .devcontainer/devcontainer.json and install it here?",
      ADD,
      "No",
    );
    this.asking = false;
    await this.state.update(ASKED, true); // also closed without an answer: it is asked once
    if (answer === ADD) await this.add(vscode.Uri.file(file));
  }

  private async add(file: vscode.Uri) {
    const doc = await vscode.workspace.openTextDocument(file);
    const text = withClangd(doc.getText());
    if (text !== null) {
      const edit = new vscode.WorkspaceEdit();
      edit.replace(file, new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)), text);
      if (!(await vscode.workspace.applyEdit(edit)) || !(await doc.save()))
        return void this.say("fw: .devcontainer/devcontainer.json was not changed: it could not be written.");
    }
    try {
      await this.install(CLANGD);
      void this.say("fw: clangd's extension is installed. It reads how each file is compiled from the next Build on.");
    } catch (e) {
      void this.say(
        `fw: clangd's extension is in .devcontainer/devcontainer.json now, but was not installed here (${String(e)}): ` +
          "Dev Containers: Rebuild Container installs it.",
      );
    }
  }
}
