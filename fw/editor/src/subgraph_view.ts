// A sub-graph file on the graph canvas: the canvas and every edit it makes know a graph, whose blocks
// are in boxes; a *.subgraph.yaml has its blocks and resources at the top, as the one box that places it will run them.
// So the canvas is given the file with those two sections moved, text and all, under one box, and an edit made there
// is given back to the file by moving them out again. Only indentation changes, both ways (four spaces in, the same
// four out): comments and the way each line is written stay the user's. No VS Code imports, so unit tests run in Node.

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

// An edit made on the canvas, given back to the sub-graph file: boxes.subgraph's blocks and resources at the top again,
// where boxes was. Anything else the edit put in the box, or another box, is refused: a sub-graph cannot say it.
export function graphToSubgraph(text: string): string | { error: string } {
  const ss = sections(text);
  const i = ss.findIndex((s) => s.key === "boxes");
  if (i < 0) return text;
  const [head = "", ...lines] = ss[i]!.lines; // a section starts with its key's line
  if (!/^boxes\s*:\s*(#.*)?$/.test(head))
    return { error: "a sub-graph keeps its blocks at its top, not in a box written in one line" };
  const out: string[] = [];
  let boxes = 0;
  for (const line of lines) {
    const indent = line.length - line.trimStart().length;
    const comment = /^\s*#/.test(line);
    if (line.trim() !== "" && !comment && indent <= 2) {
      const name = /^ {1,2}([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(#.*)?$/.exec(line)?.[1];
      if (name !== SUBGRAPH_BOX || ++boxes > 1)
        return { error: `a sub-graph runs in the one box that places it: '${line.trim()}' cannot be added` };
      continue;
    }
    if (line.trim() !== "" && !comment && indent === 4) {
      const key = /^ {4}([A-Za-z_][A-Za-z0-9_]*)\s*:/.exec(line)?.[1];
      if (!key || !MOVED.includes(key))
        return { error: `a sub-graph's box has only blocks and resources: '${line.trim()}' cannot be in it` };
    }
    out.push(line.replace(/^ {1,4}/, ""));
  }
  return join([...ss.slice(0, i), { key: null, lines: out }, ...ss.slice(i + 1)]);
}

export const isSubgraphFile = (file: string) => file.endsWith(".subgraph.yaml");
