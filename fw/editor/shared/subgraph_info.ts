// A placed sub-graph's interface (UX plan §2.2, §2.4), as the extension read its *.subgraph.yaml: what the canvas
// draws on the instance's folded node. The extension and the pages both read it.

export interface SubgraphPortInfo {
  name: string;
  type: string | null;  // from the inner port it names (the manifest); null when that cannot be told
  inner: string[];      // the inner block.port(s) it names, as the file writes them
  generic?: boolean;    // every inner port with a type is generic: the instance's T, which fits any type (fw check decides)
}

export interface SubgraphInfo {
  ref: string;              // as the instance writes it: a path relative to graphs/ (or the placing sub-graph), or pkg://
  file: string | null;      // the file it resolved to; null when there is none
  package: string | null;   // the installed package it comes from; null for the project's own
  description: string;
  blocks: number;           // inner blocks (a nested sub-graph counts as one)
  inputs: SubgraphPortInfo[];
  outputs: SubgraphPortInfo[];
  resources: SubgraphPortInfo[];
  calls: SubgraphPortInfo[];
  serves: SubgraphPortInfo[];
  sim: string[];            // ports the parent binds to the world (instance sim:)
  problem: string | null;   // why the file could not be read; fw check says the rest
}
