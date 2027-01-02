// A sub-graph file on the graph canvas: the canvas knows a graph, whose blocks are in boxes; a *.subgraph.yaml has its
// blocks and resources at the top, as the one box that places it will run them. So the canvas is given the file with
// those two sections moved, text and all, under one box. fw graph edit does the same with a sub-graph's file, and gives
// it back as it was. No VS Code imports, so unit tests run in Node.

// The box the canvas shows the sub-graph's blocks in
export const SUBGRAPH_BOX = "subgraph";
const MOVED = ["blocks", "resources"];
const INDENT = "    ";

type Section = { key: string | null; lines: string[] }; // key null: what comes before the first top-level key

// The file's lines by top-level section: a line at column 0 that is a key starts one; the lines after it (comments and
// blank lines too) are in it till the next
function sections(text: string): Section[] {
  const before: Section = { key: null, lines: [] };
  const out = [before];
  let now = before;
  for (const line of text.split("\n")) {
    const m = /^([A-Za-z_][A-Za-z0-9_-]*)\s*:(\s|$)/.exec(line);
    if (m) out.push((now = { key: m[1]!, lines: [line] }));
    else now.lines.push(line);
  }
  if (before.lines.length === 0) out.shift();
  return out;
}

const join = (ss: Section[]) => ss.flatMap((s) => s.lines).join("\n");
const moved = (s: Section) => s.key !== null && MOVED.includes(s.key);

// The file as the canvas reads it: blocks and resources under boxes.subgraph, where the first of them was (a file with
// neither gets an empty box at its end). A file that has boxes is not a sub-graph's: it is given as it is.
export function subgraphToGraph(text: string): string {
  const ss = sections(text);
  if (ss.some((s) => s.key === "boxes")) return text;
  const inner = ss.filter(moved).flatMap((s) => s.lines.map((l) => (l.trim() === "" ? l : INDENT + l)));
  const box: Section = {
    key: "boxes",
    lines: ["boxes:", `  ${SUBGRAPH_BOX}:`, ...(inner.length ? inner : [`${INDENT}blocks: {}`])],
  };
  const at = ss.findIndex(moved);
  if (at < 0) {
    const body = text.endsWith("\n") || text === "" ? text : text + "\n";
    return body + join([box]) + "\n";
  }
  return join([...ss.slice(0, at), box, ...ss.slice(at).filter((s) => !moved(s))]);
}

export const isSubgraphFile = (file: string) => file.endsWith(".subgraph.yaml");
