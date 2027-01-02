// An edit the canvas makes, made by fw: fw graph edit --json, which reads the text on its stdin and writes the changed one. So
// the canvas and a terminal change a file in the same way, by the same code.
import * as path from "node:path";
import { fwRunProblem, lastLine, runFw } from "./fw_process";

export type EditResult = { text: string } | { error: string };
// An operation by name and what it takes (graph_operations.ts)
export type Operation = { op: string };
// Operations, or what says what becomes of the text: the operations for it, or the new text itself
export type Change<Op extends Operation> = Op[] | ((text: string) => Op[] | EditResult);

// A number that is none would be null in JSON, which takes the value out
const number = (_: string, v: unknown) => (typeof v === "number" && !Number.isFinite(v) ? String(v) : v);

// What `fw <args> --json` answers to this on its stdin, or why it does not
export async function askFw<Answer extends object>(
  args: string[],
  cwd: string,
  stdin: object,
  env: NodeJS.ProcessEnv | string,
): Promise<Answer | { error: string }> {
  if (typeof env === "string") return { error: env };
  const all = [...args, "--json"];
  const run = await runFw(all, { cwd, env, stdin: JSON.stringify(stdin, number) });
  const why = fwRunProblem(all, run);
  if (why !== null || run.kind !== "ended") return { error: why ?? "" };
  try {
    return JSON.parse(run.stdout) as Answer | { error: string };
  } catch {
    return { error: `fw ${args.join(" ")} answered what is not JSON: ${lastLine(run.stdout)}` };
  }
}

export const runEdit = (
  command: "graph" | "tree",
  file: string,
  text: string,
  ops: Operation[],
  env: NodeJS.ProcessEnv | string,
): Promise<EditResult> =>
  askFw<{ text: string }>([command, "edit", path.basename(file)], path.dirname(file), { text, ops }, env);

// The smallest single change from one text to the other, so undo and the rest of the file stay as they were
export function minimalChange(before: string, after: string): { start: number; end: number; text: string } | null {
  if (before === after) return null;
  let start = 0;
  const shorter = Math.min(before.length, after.length);
  while (start < shorter && before[start] === after[start]) start++;
  let tail = 0;
  while (tail < shorter - start && before[before.length - 1 - tail] === after[after.length - 1 - tail]) tail++;
  return { start, end: before.length - tail, text: after.slice(start, after.length - tail) };
}
