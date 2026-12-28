// What the tree editor draws: the structure as the text is now, the instance names as fw check gave them.
// Names are never derived here: an unwritten name is shown once fw check has named the node.
import type { Pair, YAMLMap } from "yaml";
import { isMap, isScalar, isSeq, parseDocument } from "yaml";
import type { Positions } from "../shared/protocol";
import { dataModel, layoutData, readHeader } from "../shared/tree_data";
import type { TreeInfo } from "../shared/tree_info";
import type {
  BuiltinView,
  NodeClass,
  TreeNodePort,
  TreeNodeView,
  TreePaletteItem,
  TreeView,
} from "../shared/tree_protocol";
import type { Manifest } from "./manifest";

type R = [number, number, number];
const keyOf = (p: Pair) => (isScalar(p.key) ? String(p.key.value) : "");

export function treeClasses(manifest: Manifest | null): Map<string, NodeClass> {
  return new Map((manifest?.btBuiltins ?? []).map((b) => [b.kind, b.class]));
}

export function treePalette(manifest: Manifest | null): TreePaletteItem[] {
  const items: TreePaletteItem[] = (manifest?.btBuiltins ?? []).map((b) => ({
    group: "built-in",
    section: b.class,
    kind: b.kind,
  }));
  for (const b of manifest?.btBlocks ?? [])
    items.push({ group: b.package ?? "", section: b.bt_kind ?? "action", kind: b.name });
  return items;
}

export function builtinViews(manifest: Manifest | null): BuiltinView[] {
  return (manifest?.btBuiltins ?? []).map((b) => ({
    kind: b.kind,
    cls: b.class,
    children: b.children,
    params: b.params,
  }));
}

export type TreeParse = { tree: TreeView | null; error: string | null };

// info: fw check's view of this file (null: none yet); others: every tree file it read, for SubTrees' interfaces
// layout: the data view's layout file
export function parseTree(
  text: string,
  info: TreeInfo | null,
  others: TreeInfo[],
  manifest: Manifest | null,
  layout: Positions = {},
): TreeParse {
  const doc = parseDocument(text);
  const [error] = doc.errors;
  if (error) return { tree: null, error: error.message };
  if (doc.contents !== null && !isMap(doc.contents)) return { tree: null, error: "the top of a tree file is a map" };
  const root = doc.contents as YAMLMap | null;
  const classes = treeClasses(manifest);
  const nodes: TreeNodeView[] = [];
  const valueText = (v: unknown) => {
    const r = (v as { range?: R } | null)?.range;
    return r ? text.slice(r[0], r[1]).trim() : "";
  };
  const walk = (item: unknown, path: number[], parent: string | null): void => {
    const head = isMap(item) && item.items.length === 1 ? item.items[0] : undefined;
    if (!head) return;
    const kind = keyOf(head);
    const body = head.value;
    const id = path.join(".");
    const settings: { key: string; text: string }[] = [];
    let name: string | null = null;
    let tree: string | null = null;
    const kids: unknown[] = [];
    for (const p of isMap(body) ? body.items : []) {
      const k = keyOf(p);
      if (k === "children" && isSeq(p.value)) kids.push(...p.value.items);
      else if (k === "child") kids.push(p.value);
      else if (k === "name" && isScalar(p.value)) name = String(p.value.value);
      else {
        if (k === "tree" && isScalar(p.value)) tree = String(p.value.value);
        settings.push({ key: k, text: valueText(p.value) });
      }
    }
    const fromCheck = classes.get(kind);
    const builtin = fromCheck !== undefined;
    const cls: NodeClass = fromCheck ?? "leaf";
    const block = builtin ? undefined : manifest?.blocks.get(kind);
    const node: TreeNodeView = {
      id,
      path,
      kind,
      cls,
      builtin,
      name,
      nameWritten: name !== null,
      parent,
      children: [],
      settings,
      ports: [],
      tree,
      source: !!block?.source?.file,
      line: (item as unknown as { range: R }).range ? lineOf(text, (item as unknown as { range: R }).range[0]) : 0,
    };
    nodes.push(node);
    kids.forEach((c, i) => {
      const before = nodes.length;
      walk(c, [...path, i], id);
      const child = nodes[before];
      if (child) node.children.push(child.id);
    });
  };
  const rootPair = root?.items.find((p) => keyOf(p) === "root");
  if (rootPair) walk(rootPair.value, [], null);

  // Names from fw check, when it read the same structure (the same kinds in preorder)
  const named = info && info.nodes.length === nodes.length && info.nodes.every((n, i) => n.kind === nodes[i]!.kind);
  for (const [i, n] of nodes.entries()) {
    const checked = named ? info.nodes[i] : undefined;
    if (checked) {
      n.name = checked.name;
      if (!classes.has(n.kind)) n.cls = checked.class;
    }
    n.ports = portsOf(n, manifest, others);
  }
  const builtins = new Map(builtinViews(manifest).map((b) => [b.kind, b]));
  const header = readHeader(root, text);
  const model = dataModel(nodes, header, info?.keys ?? null, builtins);
  const names = new Map(nodes.map((n) => [n.id, n.name]));
  const data = layoutData(model, layout, (id) => names.get(id) ?? null);
  return { tree: { nodes, hasRoot: !!rootPair && nodes.length > 0, data, settings: header.settings }, error: null };
}

function lineOf(text: string, at: number): number {
  let line = 1;
  for (let i = 0; i < at; i++) if (text.charCodeAt(i) === 10) line++;
  return line;
}

function portsOf(n: TreeNodeView, manifest: Manifest | null, others: TreeInfo[]): TreeNodePort[] {
  const written = new Map(n.settings.map((s) => [s.key, s.text]));
  const value = (name: string) => written.get(name) ?? null;
  if (n.cls === "subtree") {
    const sub = others.find((t) => t.path === n.tree);
    if (!sub) return [];
    return [
      ...sub.inputs.map((p) => ({ name: p.name, dir: "in" as const, type: p.type, value: value(p.name) })),
      ...sub.outputs.map((p) => ({ name: p.name, dir: "out" as const, type: p.type, value: value(p.name) })),
      ...sub.resources.map((p) => ({ name: p.name, dir: "resource" as const, type: p.type, value: value(p.name) })),
    ];
  }
  if (n.builtin) return [];
  const b = manifest?.blocks.get(n.kind);
  if (!b) return [];
  return [
    ...b.inputs.map((p) => ({
      name: p.name,
      dir: p.inout ? ("inout" as const) : ("in" as const),
      type: p.type,
      value: value(p.name),
    })),
    ...b.outputs
      .filter((p) => !p.inout && !b.inputs.some((i) => i.name === p.name))
      .map((p) => ({ name: p.name, dir: "out" as const, type: p.type, value: value(p.name) })),
    ...b.resources.map((p) => ({ name: p.name, dir: "resource" as const, type: p.type, value: value(p.name) })),
  ];
}

// The names taken in this file, for a new node's: written ones and the ones fw check gave
export function takenNames(tree: TreeView | null): Set<string> {
  return new Set((tree?.nodes ?? []).flatMap((n) => (n.name ? [n.name] : [])));
}
