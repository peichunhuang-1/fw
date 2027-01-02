// Which parameter structure reads each config:// URI of a graph, and each file that a sub-graph's overrides file stands
// over
import * as fs from "node:fs";
import * as path from "node:path";
import type { GraphView } from "../shared/protocol";
import type { Schemas } from "./config_view";
import { parseGraph } from "./graph_model";
import type { Manifest } from "./manifest";
import { configTarget, scopePath } from "./params_template";
import { graphSubgraphs } from "./subgraph_files";
import { subgraphToGraph } from "./subgraph_view";

// The structures of the ports that this URI feeds; of those that write it, where it feeds none
export function structuresOf(graph: GraphView, uri: string, schemas: Schemas): string[] {
  const block = (id: string) => graph.blocks.find((b) => b.id === id);
  const reads = graph.edges
    .filter((e) => e.source === uri)
    .map((e) => block(e.target)?.inputs.find((p) => p.name === e.targetPort)?.type);
  const writes = graph.edges
    .filter((e) => e.target === uri)
    .map((e) => block(e.source)?.outputs.find((p) => p.name === e.sourcePort)?.type);
  const known = (types: (string | null | undefined)[]) => [
    ...new Set(types.filter((t): t is string => !!t && schemas.has(t) && !schemas.get(t)!.hardware)),
  ];
  const read = known(reads);
  return read.length > 0 ? read : known(writes);
}

export interface SubgraphConfig {
  key: string; // the file as the overrides file names it: <file>, or <instance>/<file> in a sub-graph of the sub-graph
  path: string[]; // where in that file
  type: string;
}

// seen: the files that lead here; one that places itself is fw check's to tell
export function subgraphConfigs(
  file: string,
  graphsDir: string,
  prefixes: readonly string[],
  manifest: Manifest,
  seen: readonly string[] = [],
): SubgraphConfig[] {
  if (seen.includes(file)) return [];
  let text: string;
  try {
    text = subgraphToGraph(fs.readFileSync(file, "utf8"));
  } catch {
    return [];
  }
  const placed = graphSubgraphs(text, graphsDir, prefixes, manifest, path.dirname(file));
  const { graph } = parseGraph(text, manifest, {}, [], null, [], [], placed, true);
  if (!graph) return [];
  const own = graph.uris.flatMap((u) => {
    const at = configTarget(u.id);
    return at
      ? structuresOf(graph, u.id, manifest.params).map((type) => ({ key: at.file, path: scopePath(at.scope), type }))
      : [];
  });
  const inner = graph.blocks.flatMap((b) => {
    const nested = placed.find((p) => b.kind === "subgraph" && p.ref === b.type)?.file;
    return nested
      ? subgraphConfigs(nested, graphsDir, prefixes, manifest, [...seen, file]).map((c) => ({
          ...c,
          key: `${b.id}/${c.key}`,
        }))
      : [];
  });
  return [...own, ...inner];
}
