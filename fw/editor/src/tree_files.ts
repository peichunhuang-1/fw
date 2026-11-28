// The tree files of a project, for the graph's palette and Replace (§4.13 S6e, E1, E2). No vscode: the tests use it.
import * as fs from "node:fs";
import * as path from "node:path";
import type { PaletteItem } from "../shared/protocol";

export const TREE_SUFFIX = ".tree.yaml";
const NAME = /^[A-Za-z_][A-Za-z0-9_]*$/;  // a block's name, as graph_edits takes it

// Every *.tree.yaml under graphs/, relative to it with / between folders, sorted; a SubTree's file too, since any tree
// can be a root. Folders starting with a dot are not looked in.
export function listTreeFiles(graphsDir: string): string[] {
  const out: string[] = [];
  const walk = (dir: string, rel: string) => {
    let entries: fs.Dirent[];
    try {
      entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
      return;
    }
    for (const e of entries) {
      if (e.name.startsWith(".")) continue;
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) walk(path.join(dir, e.name), r);
      else if (e.isFile() && e.name.endsWith(TREE_SUFFIX)) out.push(r);
    }
  };
  walk(graphsDir, "");
  return out.sort();
}

export function treePaletteItems(files: string[]): PaletteItem[] {
  return files.map((name) => ({ group: "tree", section: "tree", key: "tree", name }));
}

// The file's name without .tree.yaml when it can be a block's name and is free; otherwise null, and freshName decides
export function treeBlockName(file: string, taken: Set<string>): string | null {
  const stem = path.posix.basename(file, TREE_SUFFIX);
  return NAME.test(stem) && !taken.has(stem) ? stem : null;
}
