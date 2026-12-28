// fw: Export Package (.deb): fw pack for a project of the workspace, in a terminal of its own,
// so that its build and the package's checks are in front of the user. The .deb lands in <project>/dist/.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { discoverProjectRoots, packCommand } from "./library_model";

export async function exportPackage(setupScript: (uri: vscode.Uri) => string | null, root?: string): Promise<void> {
  const projects = discoverProjectRoots((vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath));
  let chosen = root;
  if (!chosen) {
    if (projects.length === 0) {
      void vscode.window.showWarningMessage("Open a ROS package folder (package.xml) to export it as a package.");
      return;
    }
    chosen =
      projects.length === 1
        ? projects[0]!.root
        : (
            await vscode.window.showQuickPick(
              projects.map((p) => ({ label: p.name, description: p.root, root: p.root })),
              { placeHolder: "The project to export as a .deb" },
            )
          )?.root;
    if (!chosen) return;
  }
  const setup = setupScript(vscode.Uri.file(path.join(chosen, "package.xml")));
  const terminal = vscode.window.createTerminal({ name: `fw pack: ${path.basename(chosen)}`, cwd: chosen });
  terminal.show();
  terminal.sendText(packCommand(chosen, setup, setup !== null && fs.existsSync(setup)));
}
