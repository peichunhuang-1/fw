// Files by their suffix: a project's own, and what installed packages offer as pkg://<package>/<file>. No vscode: the
// tests use it.
import * as fs from "node:fs";
import * as path from "node:path";

// Every file under the folder whose name ends so, relative to it with / between folders, sorted. What starts with a dot
// is not looked at.
export function filesUnder(folder: string, suffix: string): string[] {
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
      else if (e.isFile() && e.name.endsWith(suffix)) out.push(r);
    }
  };
  walk(folder, "");
  return out.sort();
}

// share/<package>/<folder>/ of each prefix, of packages with an fw manifest: the first prefix with a package wins, as fw
// resolves it; not the project's own package
export function installedFiles(
  prefixes: readonly string[],
  ownPackage: string,
  folder: string,
  suffix: string,
): { ref: string; package: string }[] {
  const out: { ref: string; package: string }[] = [];
  const seen = new Set<string>([ownPackage]);
  for (const prefix of prefixes) {
    let pkgs: string[];
    try {
      pkgs = fs.readdirSync(path.join(prefix, "share"));
    } catch {
      continue;
    }
    for (const pkg of pkgs.sort()) {
      const share = path.join(prefix, "share", pkg);
      if (seen.has(pkg) || !fs.existsSync(path.join(share, "fw_manifest.json"))) continue;
      seen.add(pkg);
      for (const rel of filesUnder(path.join(share, folder), suffix))
        out.push({ ref: `pkg://${pkg}/${rel}`, package: pkg });
    }
  }
  return out;
}
