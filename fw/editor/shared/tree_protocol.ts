// What the extension host and the tree editor's page say to each other
import type { TapSwitch } from "./live_stats";
import type { CanvasToPage, Problem } from "./protocol";
import type { TreeLive } from "./tree_live";

export const TREE_VIEW_TYPE = "fw.tree";

export type NodeClass = "control" | "decorator" | "leaf" | "subtree";

// A port of a leaf (from the manifest) or of a SubTree (from its tree file's interface), with what the node writes for it
export interface TreeNodePort {
  name: string;
  dir: "in" | "out" | "inout" | "resource";
  type: string;
  value: string | null; // as written ("{goal}", 0.5); null: not written
}

export interface TreeNodeView {
  id: string; // its path: child indices from the root joined by '.', "" for the root
  path: number[];
  kind: string;
  cls: NodeClass;
  builtin: boolean;
  name: string | null; // its instance name; null when fw check has not named it yet (not written, file just changed)
  nameWritten: boolean;
  parent: string | null;
  children: string[];
  settings: { key: string; text: string }[]; // everything but name / child / children, as written, in file order
  ports: TreeNodePort[]; // empty when not known (not in the manifest)
  tree: string | null; // a SubTree's file, relative to graphs/
  source: boolean; // a leaf whose source file is known: a double-click opens it
  line: number;
}

export interface TreeView {
  nodes: TreeNodeView[]; // preorder; nodes[0] is the root, if any
  hasRoot: boolean;
  data: DataView;
  settings: TreeSettings;
}

// ---- The data view ----

export type KeyOrigin = "inputs" | "outputs" | "blackboard" | "implicit";
// What the panel of a tree input sets, beside its init
export type PortField = "mode" | "depth" | "policy";

// A blackboard key: declared in the file's header, or named only by what is connected to it
export interface DataKey {
  id: string; // key:<name>
  name: string;
  origin: KeyOrigin;
  type: string | null; // declared, else what fw check inferred; null: not known
  inferred: boolean;
  init: string | null; // as written (blackboard keys, latest inputs)
  line: number; // its declaration; 0 for an implicit key
  mode?: string | null; // an input's, as written (null: not written, which is latest)
  queue?: QueueText | null;
}

// A trigger or wake input's queue as written (queue: 4 is a depth)
export interface QueueText {
  depth: string | null;
  policy: string | null; // null: not written (drop_oldest)
}

// The tree's own settings in its header, as written; null: not written
export interface TreeSettings {
  tickPeriod: string | null;
  tickLine: number;
  syncSlop: string | null;
  syncExact: string | null;
  syncLine: number;
}

export interface DataResource {
  id: string; // resource:<name>
  name: string;
  type: string;
  line: number;
}

// A port of a card. Built-in nodes' key parameters are ports too: form says how a key is written for them.
export interface DataPort {
  name: string;
  dir: "in" | "out" | "inout" | "resource";
  type: string | null;
  key: string | null; // the key (or resource) it is connected to
  literal: string | null; // a value written instead, as written
  form: "key" | "key_ref" | "value" | null; // a built-in node's parameter; null for a leaf's or SubTree's port
  required: boolean; // a built-in node's parameter that must stay connected
}

export interface DataCard {
  id: string; // the node's id (its path), shared with the control view
  kind: string;
  ports: DataPort[];
  x: number;
  y: number;
}

export interface DataEdge {
  id: string;
  source: string;
  sourceHandle: string;
  target: string;
  targetHandle: string;
  card: string; // the card's id, and its port: what a Delete takes away
  port: string;
  implied: boolean; // a resource port with nothing written: the resource of its name
}

export interface DataView {
  cards: DataCard[];
  keys: (DataKey & { x: number; y: number })[];
  resources: (DataResource & { x: number; y: number })[];
  edges: DataEdge[];
}

export interface TreePaletteItem {
  group: string; // built-in, or a package
  section: string; // control, decorator, leaf, subtree; action, stateful, condition
  kind: string;
}

// A built-in node's parameters, for the property panel
export interface BuiltinView {
  kind: string;
  cls: NodeClass;
  children: { min: number; max: number };
  params: { name: string; form: string; required: boolean; default: string }[];
}

// An instance of an open graph that runs this file, or a block of a replay in the fw viewer
export interface BindingOption {
  graph: string; // the graph file; "" for a replay
  instance: string; // nav, nav/approach
  label: string;
  missing: boolean; // the bound instance, no longer in that graph (or the graph closed)
  replay?: string; // the replay's id, and the block's in it (box/block, #2 ...)
  block?: string;
  disabled?: string; // why it cannot be chosen
}

export type BindTarget = { graph: string; instance: string; replay?: string; block?: string };

// A replay's controls on the tab, and why the recording's tree is not shown here
export interface ReplayBar {
  label: string;
  time: string; // from the start of the replay
  playing: boolean;
  speed: number;
  rootOff: string | null; // why there are no root completions to go to
  mismatch: { message: string; canOpen: boolean } | null;
}

export type ReplayOp =
  | { op: "step" | "root"; dir: 1 | -1 }
  | { op: "change"; dir: 1 | -1; node: string } // the node's id
  | { op: "play"; speed: number }
  | { op: "pause" }
  | { op: "openRecorded" };

export type ToTreeWebview =
  | CanvasToPage
  // routes: the data view's lines from its last automatic layout, by edge id, ends included
  | {
      type: "tree";
      tree: TreeView | null;
      parseError: string | null;
      file: string;
      routes: Record<string, [number, number][]>;
    }
  | { type: "problems"; problems: Problem[] }
  | {
      type: "palette";
      items: TreePaletteItem[];
      builtins: BuiltinView[];
      enums: Record<string, string[]>; // each FW_ENUM type's names
      failure: string | null;
    }
  // What runs: the instances to bind to and the one bound (index into options), its numbers
  | { type: "binding"; options: BindingOption[]; current: number | null }
  | { type: "live"; live: TreeLive | null }
  | { type: "tapDone"; slot: string; ok: boolean }
  // The bound graph's key taps (taps: - { key: ... }) of the bound block, by slot; null: none can be written (not bound)
  | { type: "fileKeyTaps"; taps: { slot: string; record: boolean; publish: boolean }[] | null }
  // A replay bound, and whether the tab takes edits
  | { type: "replay"; bar: ReplayBar | null; readOnly: boolean };

export type FromTreeWebview =
  | { type: "ready" }
  | { type: "csp"; directive: string; blocked: string }
  | { type: "pageError"; message: string; stack: string } // drawing failed, or a handler threw (fw/shared/page_guard.tsx)
  | { type: "add"; kind: string; parent: number[] | null; index: number }
  | { type: "move"; from: number[]; parent: number[]; index: number }
  | { type: "remove"; paths: number[][] }
  | { type: "set"; path: number[]; key: string; value: string | null }
  | { type: "open"; path: number[] }
  | { type: "newBlock" }
  // The data view
  | { type: "connect"; path: number[]; port: string; key: string }
  | { type: "disconnect"; path: number[]; port: string }
  // at: where the port was let go (the key is named as the port); null: from its menu, and the name is asked
  | { type: "newKey"; path: number[]; port: string; at: { x: number; y: number } | null }
  | { type: "renameKey"; from: string; to: string }
  | { type: "removeKey"; name: string }
  | { type: "removeResource"; name: string }
  | { type: "keyType"; name: string } // choose the type of a key that is declared
  | { type: "setInit"; name: string; value: string | null } // a blackboard key's, or a latest input's
  // The tree's interface
  | { type: "addPort"; section: "inputs" | "outputs" | "blackboard" }
  // A card's output dragged to another card's input: both on one key (the output's, or a new key of the tree)
  | { type: "connectThrough"; from: { path: number[]; port: string }; to: { path: number[]; port: string } }
  | { type: "setPort"; name: string; field: PortField; value: string | null }
  | { type: "changeRole"; name: string; to: KeyOrigin }
  | { type: "setTree"; field: "tick" | "slop" | "exact"; value: string | null }
  | { type: "moved"; nodes: { id: string; x: number; y: number }[] }
  // The data view placed again, and its lines as the layout drew them
  | { type: "autoLayout"; nodes: { id: string; x: number; y: number }[]; routes: Record<string, [number, number][]> }
  // What runs
  | { type: "bind"; to: BindTarget | null }
  | { type: "replayOp"; op: ReplayOp }
  | { type: "tap"; slot: string; which: TapSwitch; record: boolean; publish: boolean }
  // A key's tap written in the bound graph's taps:, so every run has it
  | { type: "fileKeyTap"; slot: string; which: TapSwitch; on: boolean }
  | { type: "answer"; id: number; value: unknown }; // tests only
