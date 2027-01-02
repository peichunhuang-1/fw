// fw: Export Package (.deb): fw pack for a project of the workspace, in a terminal of its own,
// so that its build and the package's checks are in front of the user. The .deb lands in <project>/dist/.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { packCommand } from "./library_model";
import { pickProject } from "./project_commands";

export async function exportPackage(setupScript: (uri: vscode.Uri) => string | null, root?: string): Promise<void> {
  const chosen = root ?? (await pickProject("The project to export as a .deb"));
  if (chosen === null)
    void vscode.window.showWarningMessage("Open a ROS package folder (package.xml) to export it as a package.");
  if (!chosen) return;
  const setup = setupScript(vscode.Uri.file(path.join(chosen, "package.xml")));
  const terminal = vscode.window.createTerminal({ name: `fw pack: ${path.basename(chosen)}`, cwd: chosen });
  terminal.show();
  terminal.sendText(packCommand(chosen, setup, setup !== null && fs.existsSync(setup)));
}
