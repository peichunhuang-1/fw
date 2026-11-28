// fw check --json's trees: (§4.13, K5), which the extension and the pages both read

// A tree file as fw check read it (§4.13, K5): the editor takes names and key types from here, never derives them
export interface TreePortInfo {
  name: string;
  type: string;
  mode?: "latest" | "trigger" | "sync" | "wake";  // inputs
  line: number;
  column: number;
}
export interface TreeNodeInfo {
  name: string;
  kind: string;
  class: "control" | "decorator" | "leaf" | "subtree";
  builtin: boolean;
  parent: number;  // its index in nodes (preorder); -1 for the root
  line: number;
  column: number;
  tree: string;  // a SubTree's file, relative to graphs/
}
export interface TreeInfo {
  path: string;  // relative to graphs/
  sha256: string;
  inputs: TreePortInfo[];
  outputs: TreePortInfo[];
  resources: TreePortInfo[];
  blackboard: TreePortInfo[];
  nodes: TreeNodeInfo[];
  keys: Record<string, string> | null;  // null: the load-time checks did not run
}
