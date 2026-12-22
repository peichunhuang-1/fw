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
  return files.map((name) => (name.startsWith("pkg://")
    ? { group: name.slice(6, name.indexOf("/", 6)), section: "tree", key: "tree", name }  // an installed one, under its package
    : { group: "tree", section: "tree", key: "tree", name }));
}

// The trees installed packages offer (UX plan §4.4), as pkg://<pkg>/<rel>.tree.yaml: share/<pkg>/trees/ of each prefix
// that has an fw package, the first prefix with a package winning as fw resolves it; not the project's own package
export function listInstalledTrees(prefixes: readonly string[], ownPackage: string): string[] {
  const out: string[] = [];
  const seen = new Set<string>([ownPackage]);
  for (const prefix of prefixes) {
    let pkgs: string[];
    try {
      pkgs = fs.readdirSync(path.join(prefix, "share"));
    } catch {
      continue;
    }
    for (const pkg of pkgs.sort()) {
      if (seen.has(pkg) || !fs.existsSync(path.join(prefix, "share", pkg, "fw_manifest.json"))) continue;
      seen.add(pkg);
      for (const rel of listTreeFiles(path.join(prefix, "share", pkg, "trees"))) out.push(`pkg://${pkg}/${rel}`);
    }
  }
  return out;
}

// An installed tree (pkg://<pkg>/<rel>) in the first prefix that has the package, as fw resolves it; null when none does
export function installedTreePath(prefixes: readonly string[], tree: string): string | null {
  const [pkg, ...rel] = tree.slice("pkg://".length).split("/");
  const prefix = prefixes.find((p) => fs.existsSync(path.join(p, "share", pkg)));
  return prefix ? path.join(prefix, "share", pkg, "trees", ...rel) : null;
}

// The file's name without .tree.yaml when it can be a block's name and is free; otherwise null, and freshName decides
export function treeBlockName(file: string, taken: Set<string>): string | null {
  const stem = path.posix.basename(file, TREE_SUFFIX);
  return NAME.test(stem) && !taken.has(stem) ? stem : null;
}
