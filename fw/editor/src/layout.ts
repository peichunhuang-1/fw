// Where the nodes are on the canvas. It is kept out of the graph file; a file missing or not matching just means the
// nodes it does not place are placed automatically (§4.9).
import * as fs from "node:fs";

export type Positions = Record<string, { x: number; y: number }>;

export const layoutPath = (graphFile: string) => graphFile.replace(/\.yaml$/, "") + ".layout.json";

// Sorted and whole numbers, so that a move is one line in a diff
export function writeLayoutText(nodes: Positions): string {
  const sorted: Positions = {};
  for (const id of Object.keys(nodes).sort()) sorted[id] = { x: Math.round(nodes[id].x), y: Math.round(nodes[id].y) };
  return JSON.stringify({ version: 1, nodes: sorted }, null, 2) + "\n";
}

export function readLayoutText(text: string): Positions {
  let doc: unknown;
  try {
    doc = JSON.parse(text);
  } catch {
    return {};
  }
  const nodes = (doc as { version?: unknown; nodes?: unknown } | null)?.nodes;
  if ((doc as { version?: unknown } | null)?.version !== 1 || typeof nodes !== "object" || nodes === null) return {};
  const out: Positions = {};
  for (const [id, p] of Object.entries(nodes)) {
    const { x, y } = (p ?? {}) as { x?: unknown; y?: unknown };
    if (typeof x === "number" && typeof y === "number" && Number.isFinite(x) && Number.isFinite(y)) out[id] = { x, y };
  }
  return out;
}

export function readLayoutFile(file: string): { text: string; nodes: Positions } {
  let text = "";
  try {
    text = fs.readFileSync(file, "utf8");
  } catch {
    return { text, nodes: {} };
  }
  return { text, nodes: readLayoutText(text) };
}

// One write at a time, the last one wins; a rename makes it whole for anyone reading
export class LayoutWriter {
  private writing: Promise<void> = Promise.resolve();

  constructor(private file: string, private onError: (message: string) => void) {}

  write(text: string): Promise<void> {
    this.writing = this.writing.then(async () => {
      const temp = `${this.file}.${process.pid}.tmp`;
      try {
        await fs.promises.writeFile(temp, text);
        await fs.promises.rename(temp, this.file);
      } catch (e) {
        this.onError(`could not write ${this.file}: ${String(e)}`);
        await fs.promises.rm(temp, { force: true }).catch(() => {});
      }
    });
    return this.writing;
  }
}
