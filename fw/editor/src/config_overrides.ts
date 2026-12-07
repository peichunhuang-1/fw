// A sub-graph instance's config overrides file (plan 2026-12-07 §1.3 B), as Create Config Overrides… writes it: every
// config file the instance reads is a top-level key, with its defaults below it, all commented out. Uncommenting a
// value (and its key) overrides it; what stays commented keeps the default. Still a valid, empty overrides file.

export interface OverridesSource {
  key: string;           // in the overrides file: orb_tracking.yaml, d/drive.yaml
  defaultPath: string;   // where its defaults are
  text: string | null;   // their text; null when it could not be read
}

export function overridesTemplate(instance: string, subgraph: string, files: OverridesSource[]): string {
  const lines = [
    `# Config overrides of sub-graph instance '${instance}'${subgraph ? ` (${subgraph})` : ""}.`,
    "# Each top-level key is a config file the sub-graph reads. Uncomment a key and the values under it to change them;",
    "# whatever is left out keeps its default. Maps are merged key by key; a list or a value is replaced whole.",
  ];
  if (files.length === 0) lines.push("#", "# The sub-graph reads no config file.");
  for (const f of files) {
    lines.push("#", `# ${f.key}:   # defaults: ${f.defaultPath}`);
    if (f.text === null) {
      lines.push("#   (the defaults could not be read)");
      continue;
    }
    for (const l of f.text.replace(/\r\n/g, "\n").replace(/\n+$/, "").split("\n")) lines.push(l.trim() === "" ? "#" : `#   ${l}`);
  }
  return lines.join("\n") + "\n";
}
