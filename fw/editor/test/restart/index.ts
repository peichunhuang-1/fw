// An extension that works the fw editor in windows that end: one reloads, the next is killed (test/run.ts), and the
// third comes after both. Each does its part of windows.ts and writes what came of it to a file, which is also how the
// next one knows its turn.
import * as fs from "node:fs";
import * as path from "node:path";
import * as vscode from "vscode";
import { extensionUnderTest } from "../extension";
import { parts } from "./windows";

export function activate() {
  const report = (n: number) => path.join(process.env.FW_TEST_SCRATCH!, `window${n}`);
  const turn = parts.findIndex((_, i) => !fs.existsSync(report(i + 1)));
  if (turn < 0) return;
  const tell = (problem: string) => {
    fs.writeFileSync(`${report(turn + 1)}.part`, problem);
    fs.renameSync(`${report(turn + 1)}.part`, report(turn + 1));
  };
  extensionUnderTest()
    .then((editor) => parts[turn]!(editor.specEditor!))
    .then(
      () => {
        tell("");
        if (turn === 0) void vscode.commands.executeCommand("workbench.action.reloadWindow");
      },
      (e) => tell(e instanceof Error ? (e.stack ?? e.message) : String(e)),
    );
}
