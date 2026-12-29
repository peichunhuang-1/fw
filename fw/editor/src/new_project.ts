// fw: New project
import * as vscode from "vscode";
import { packageNameProblem } from "../../shared/new_project";
import { baseImage, createProject } from "./project_create";

export class NewProject {
  // Tests answer in place of the dialogs
  pickParent = async () =>
    (
      await vscode.window.showOpenDialog({
        canSelectFolders: true,
        canSelectFiles: false,
        title: "Where to create the project",
        openLabel: "Create here",
      })
    )?.[0]?.fsPath;
  askName = () =>
    vscode.window.showInputBox({ prompt: "Project name (a ROS package name)", validateInput: packageNameProblem });
  tell = (message: string): void => void vscode.window.showErrorMessage(message);
  openFolder = (folder: string) => vscode.commands.executeCommand("vscode.openFolder", vscode.Uri.file(folder));

  constructor(private version: string) {}

  async run(): Promise<void> {
    const parent = await this.pickParent();
    if (!parent) return;
    const name = await this.askName();
    if (!name) return;
    const image = baseImage(vscode.workspace.getConfiguration("fw").get<string>("baseImage", ""), this.version);
    const made = await createProject(name, parent, image);
    if ("error" in made) return this.tell(`New project: ${made.error}`);
    await this.openFolder(made.folder);
  }
}
