// The tree files of a project, for the graph's palette and Replace. No vscode: the tests use it.
import * as fs from "node:fs";
import * as path from "node:path";
import type { PaletteItem } from "../shared/protocol";
import { filesUnder, installedFiles } from "./package_files";

export const TREE_SUFFIX = ".tree.yaml";
const NAME = /^[A-Za-z_][A-Za-z0-9_]*$/; // a block's name, as graph_edits takes it

// Every tree file under graphs/, relative to it; a SubTree's file too, since any tree can be a root
export const listTreeFiles = (graphsDir: string): string[] => filesUnder(graphsDir, TREE_SUFFIX);

export function treePaletteItems(files: string[]): PaletteItem[] {
  return files.map((name) =>
    name.startsWith("pkg://")
      ? { group: name.slice(6, name.indexOf("/", 6)), section: "tree", key: "tree", name } // an installed one, under its package
      : { group: "tree", section: "tree", key: "tree", name },
  );
}

// The trees installed packages offer, as pkg://<pkg>/<rel>.tree.yaml
export const listInstalledTrees = (prefixes: readonly string[], ownPackage: string): string[] =>
  installedFiles(prefixes, ownPackage, "trees", TREE_SUFFIX).map((f) => f.ref);

// An installed tree (pkg://<pkg>/<rel>) in the first prefix that has the package, as fw resolves it; null when none does
export function installedTreePath(prefixes: readonly string[], tree: string): string | null {
  const [pkg = "", ...rel] = tree.slice("pkg://".length).split("/");
  const prefix = prefixes.find((p) => fs.existsSync(path.join(p, "share", pkg)));
  return prefix ? path.join(prefix, "share", pkg, "trees", ...rel) : null;
}

// The file's name without .tree.yaml when it can be a block's name and is free; otherwise null, and freshName decides
export function treeBlockName(file: string, taken: Set<string>): string | null {
  const stem = path.posix.basename(file, TREE_SUFFIX);
  return NAME.test(stem) && !taken.has(stem) ? stem : null;
}
