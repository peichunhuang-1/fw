// Sub-graph files as the graph editor needs them: where a placed sub-graph's file is, and what its
// ports are, so that an instance is drawn as one folded node with its ports. No VS Code imports, so unit tests run in
// Node. Not a second checker: fw check reads the same files and says what is wrong with them.
import * as fs from "node:fs";
import * as path from "node:path";
import { parse } from "yaml";
import type { PaletteItem } from "../shared/protocol";
import type { SubgraphInfo, SubgraphPortInfo } from "../shared/subgraph_info";
import type { Manifest } from "./manifest";
import { filesUnder, installedFiles } from "./package_files";

export type { SubgraphInfo, SubgraphPortInfo };

const KINDS = ["algorithm", "driver", "device", "ros", "transport", "tree", "subgraph"];
const EXT = ".subgraph.yaml";

function isMap(v: unknown): v is Record<string, unknown> {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}

// The sub-graph references a graph's (or a sub-graph's) blocks make: { block, ref } in file order
export function blockSubgraphs(text: string): { block: string; ref: string }[] {
  let root: unknown;
  try {
    root = parse(text);
  } catch {
    return [];
  }
  if (!isMap(root)) return [];
  const out: { block: string; ref: string }[] = [];
  const read = (blocks: unknown) => {
    for (const [name, b] of Object.entries(isMap(blocks) ? blocks : {}))
      if (isMap(b) && typeof b.subgraph === "string") out.push({ block: name, ref: b.subgraph });
  };
  for (const box of Object.values(isMap(root.boxes) ? root.boxes : {})) if (isMap(box)) read(box.blocks);
  read(root.blocks); // a sub-graph file's own
  return out;
}

// The file a reference names, as fw resolves it (fw/subgraph_file.hpp resolve_subgraph_path): pkg://<pkg>/<rel> in
// share/<pkg>/subgraphs/ of the first prefix that has the package; a relative one next to the sub-graph that places it
// (includingDir), then under graphs/, then graphs/subgraphs/. null when there is none, or the reference is malformed.
export function resolveSubgraphRef(
  ref: string,
  graphsDir: string,
  includingDir: string | null,
  prefixes: readonly string[],
): { file: string; package: string | null } | null {
  if (!ref.endsWith(EXT)) return null;
  const parts = (rel: string) => rel.split("/");
  if (ref.startsWith("pkg://")) {
    const rest = ref.slice("pkg://".length);
    const slash = rest.indexOf("/");
    if (slash <= 0) return null;
    const pkg = rest.slice(0, slash);
    const rel = rest.slice(slash + 1);
    if (!rel || parts(rel).includes("..")) return null;
    for (const prefix of prefixes) {
      if (!fs.existsSync(path.join(prefix, "share", pkg))) continue; // the first prefix with the package wins
      const file = path.join(prefix, "share", pkg, "subgraphs", ...parts(rel));
      return fs.existsSync(file) ? { file, package: pkg } : null;
    }
    return null;
  }
  if (ref.startsWith("/") || parts(ref).includes("..")) return null;
  const dirs = [...(includingDir ? [includingDir] : []), graphsDir, path.join(graphsDir, "subgraphs")];
  for (const dir of dirs) {
    const file = path.join(dir, ...parts(ref));
    if (fs.existsSync(file)) return { file, package: null };
  }
  return null;
}

const list = (v: unknown): string[] =>
  typeof v === "string" ? [v] : Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];

const empty = (ref: string, file: string | null, pkg: string | null, problem: string): SubgraphInfo => ({
  ref,
  file,
  package: pkg,
  description: "",
  blocks: 0,
  inputs: [],
  outputs: [],
  resources: [],
  calls: [],
  serves: [],
  sim: [],
  problem,
});

// What a sub-graph file offers its parent: its ports, each with the type of the inner port it names. Inner blocks
// are looked up in the manifest by the type their kind names; a nested sub-graph by reading its own file (a cycle
// stops there: fw check reports it).
export function readSubgraphInfo(
  ref: string,
  graphsDir: string,
  includingDir: string | null,
  prefixes: readonly string[],
  manifest: Manifest | null,
  seen: ReadonlySet<string> = new Set(),
): SubgraphInfo {
  const where = resolveSubgraphRef(ref, graphsDir, includingDir, prefixes);
  if (!where) return empty(ref, null, null, `sub-graph file not found: ${ref}`);
  if (seen.has(where.file)) return empty(ref, where.file, where.package, `${ref} places itself`);
  let root: unknown;
  try {
    root = parse(fs.readFileSync(where.file, "utf8"));
  } catch (e) {
    return empty(
      ref,
      where.file,
      where.package,
      `${ref} cannot be read: ${e instanceof Error ? e.message : String(e)}`,
    );
  }
  if (!isMap(root)) return empty(ref, where.file, where.package, `${ref} is not a sub-graph file`);
  const inner = new Map<string, { kind: string; type: string }>();
  for (const [name, b] of Object.entries(isMap(root.blocks) ? root.blocks : {})) {
    const kind = isMap(b) ? KINDS.find((k) => typeof b[k] === "string") : undefined;
    if (kind && isMap(b)) inner.set(name, { kind, type: String(b[kind]) });
  }
  const nested = new Map<string, SubgraphInfo>();
  const nestedOf = (block: string): SubgraphInfo | null => {
    const b = inner.get(block);
    if (!b || b.kind !== "subgraph") return null;
    if (!nested.has(block))
      nested.set(
        block,
        readSubgraphInfo(
          b.type,
          graphsDir,
          path.dirname(where.file),
          prefixes,
          manifest,
          new Set([...seen, where.file]),
        ),
      );
    return nested.get(block)!;
  };
  // The type of an inner block.port, by what kind of port it is
  type Side = "inputs" | "outputs" | "resources" | "calls" | "serves";
  // generic: the inner port's type is its block's T, which fits anything until the graph settles it
  type Typed = { type: string; generic: boolean; stream?: number };
  const typeOf = (end: string, side: Side): Typed | null => {
    const dot = end.indexOf(".");
    if (dot <= 0) return null;
    const block = end.slice(0, dot);
    const port = end.slice(dot + 1);
    const typed = (p: { type: string | null; generic?: boolean; stream?: number | null } | undefined): Typed | null =>
      p?.type ? { type: p.type, generic: p.generic === true, ...(p.stream ? { stream: p.stream } : {}) } : null;
    const sub = nestedOf(block);
    if (sub) return typed(sub[side].find((p) => p.name === port));
    const b = inner.get(block);
    const m = b ? manifest?.blocks.get(b.type) : undefined;
    if (!m) return null;
    const call = (c: { request: string; response: string } | undefined) =>
      c ? typed({ type: `${c.request} -> ${c.response}` }) : null;
    switch (side) {
      case "inputs":
        return typed(m.inputs.find((p) => p.name === port));
      case "outputs":
        return typed(m.outputs.find((p) => p.name === port));
      case "resources":
        return typed(m.resources.find((p) => p.name === port));
      case "calls":
        return call(m.calls.find((p) => p.name === port));
      case "serves":
        return call(m.serves.find((p) => p.name === port));
    }
  };
  const ports = isMap(root.ports) ? root.ports : {};
  const read = (side: Side, key: "to" | "from"): SubgraphPortInfo[] =>
    Object.entries(isMap(ports[side]) ? ports[side] : {}).map(([name, spec]) => {
      const ends = isMap(spec) ? list(spec[key]) : list(spec);
      // The first inner port that has a type, a concrete one before a generic one: the others of one input are
      // connected to the same data
      const typed = ends.map((e) => typeOf(e, side)).filter((t): t is Typed => t !== null);
      const t = typed.find((x) => !x.generic) ?? typed[0];
      return {
        name,
        type: t?.type ?? null,
        inner: ends,
        ...(t?.generic ? { generic: true } : {}),
        ...(t?.stream ? { stream: t.stream } : {}),
      };
    });
  return {
    ref,
    file: where.file,
    package: where.package,
    description: typeof root.description === "string" ? root.description : "",
    blocks: inner.size,
    inputs: read("inputs", "to"),
    outputs: read("outputs", "from"),
    resources: read("resources", "to"),
    calls: read("calls", "from"),
    serves: read("serves", "to"),
    sim: Object.keys(isMap(ports.sim) ? ports.sim : {}),
    problem: null,
  };
}

// Every sub-graph a graph places, read once per reference. includingDir: the folder of the sub-graph file whose blocks
// these are (a relative reference is looked for there first); null for a graph
export function graphSubgraphs(
  graphText: string,
  graphsDir: string,
  prefixes: readonly string[],
  manifest: Manifest | null,
  includingDir: string | null = null,
): SubgraphInfo[] {
  const refs = [...new Set(blockSubgraphs(graphText).map((s) => s.ref))];
  return refs.map((ref) => readSubgraphInfo(ref, graphsDir, includingDir, prefixes, manifest));
}

// The project's graphs and sub-graphs (relative to graphs/) that place this sub-graph file and name this port of it
export function placesNaming(file: string, port: string, graphsDir: string, prefixes: readonly string[]): string[] {
  return filesUnder(graphsDir, ".yaml").filter((rel) => {
    const at = path.join(graphsDir, ...rel.split("/"));
    let text: string;
    try {
      text = fs.readFileSync(at, "utf8");
    } catch {
      return false;
    }
    const from = at.endsWith(EXT) ? path.dirname(at) : null;
    const placed = blockSubgraphs(text).filter(
      (s) => resolveSubgraphRef(s.ref, graphsDir, from, prefixes)?.file === file,
    );
    return placed.some(({ block }) => namesPort(text, block, port));
  });
}

// An instance's port in a graph: at an end of a connection, in a tap, or in the instance's own sim:
function namesPort(text: string, instance: string, port: string): boolean {
  if (new RegExp(`(^|[^\\w./])${instance}\\.${port}(?![\\w.])`, "m").test(text)) return true;
  const root = parse(text) as unknown;
  const blocks = (b: unknown): unknown => (isMap(b) && isMap(b.blocks) ? b.blocks[instance] : undefined);
  const boxes = isMap(root) && isMap(root.boxes) ? Object.values(root.boxes) : [];
  return [...boxes, root].some((b) => {
    const one = blocks(b);
    return isMap(one) && isMap(one.sim) && port in one.sim;
  });
}

// Every sub-graph a graph can place: the project's own under graphs/ (written relative to it), then those of the
// installed packages (pkg://<pkg>/<rel>)
export function listSubgraphRefs(
  graphsDir: string,
  prefixes: readonly string[],
  ownPackage: string,
): { ref: string; package: string | null }[] {
  return [
    ...filesUnder(graphsDir, EXT).map((ref) => ({ ref, package: null })),
    ...installedFiles(prefixes, ownPackage, "subgraphs", EXT),
  ];
}

// The palette's sub-graphs: the project's under "sub-graphs", an installed package's under its name
export function subgraphPaletteItems(refs: readonly { ref: string; package: string | null }[]): PaletteItem[] {
  return refs.map(({ ref, package: pkg }) => ({
    group: pkg ?? "sub-graphs",
    section: "subgraph",
    key: "subgraph",
    name: ref,
  }));
}

const NAME = /^[a-z_][a-z0-9_]*$/;

// A new instance's name: the file's name when it is free (drive_loop), then drive_loop_2, _3, ...
export function subgraphInstanceName(ref: string, taken: ReadonlySet<string>): string {
  const stem = ref
    .split("/")
    .pop()!
    .slice(0, -EXT.length)
    .replace(/[^A-Za-z0-9_]/g, "_")
    .toLowerCase();
  const base = NAME.test(stem) ? stem : `sub_${stem}`;
  if (!taken.has(base)) return base;
  for (let i = 2; ; i++) if (!taken.has(`${base}_${i}`)) return `${base}_${i}`;
}

// The installed package a sub-graph file belongs to (share/<package>/subgraphs/..., with the package's fw_manifest.json
// and no CMakeLists.txt, as fw's is_installed_package_root), or null: a project's own file
export function installedPackageOf(file: string): string | null {
  for (let dir = path.dirname(file); path.dirname(dir) !== dir; dir = path.dirname(dir)) {
    if (path.basename(dir) !== "subgraphs") continue;
    const share = path.dirname(dir);
    if (
      path.basename(path.dirname(share)) === "share" &&
      fs.existsSync(path.join(share, "fw_manifest.json")) &&
      !fs.existsSync(path.join(share, "CMakeLists.txt"))
    )
      return path.basename(share);
  }
  return null;
}
