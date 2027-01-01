// The questions that write a tree file's interface: an input's or output's
// fields, an input's mode and queue, the sync group's setting, and what kind of key a port let go over empty space
// gets. Asked as New block's are (new_block.ts): a cancel of any of them writes nothing.
import { POLICIES } from "../shared/queues";
import type { InputMode } from "../shared/tree_inputs";
import { INPUT_MODES, queued } from "../shared/tree_inputs";
import type { Asker, Choice } from "./new_block";
import { valueText } from "./tree_edits";

// What fw reads as a duration (parse_duration), greater than 0
export function durationProblem(v: string): string | null {
  const m = /^(\d+(?:\.\d*)?|\.\d+)(ns|us|ms|s|m|h)$/.exec(v.trim());
  if (!m) return "a duration with a unit (ns, us, ms, s, m, h), e.g. 100ms";
  return Number(m[1]) > 0 ? null : "a duration greater than 0";
}

export function depthProblem(v: string): string | null {
  return /^[1-9][0-9]*$/.test(v.trim()) ? null : "a whole number, 1 or more: how many items may wait for their tick";
}

export const queueText = (depth: string, policy: string | null) =>
  `{ depth: ${depth.trim()}${policy ? `, policy: ${policy}` : ""} }`;

// A trigger or wake input's queue, as written
export async function askQueue(name: string, asker: Asker): Promise<string | undefined> {
  const depth = (
    await asker.ask(`How many of ${name}'s items may wait for their tick (its queue's depth)`, "4", depthProblem)
  )?.trim();
  if (!depth) return undefined;
  const policy = await asker.pick(`When ${name}'s queue is full`, POLICIES);
  return policy ? queueText(depth, policy) : undefined;
}

// An input's or output's fields as written ({ type: ..., mode: ..., queue: ... }): the type when not known, and for an
// input its mode, a trigger or wake input's queue, a latest input's init (asked, unless one is given: a key's own)
export async function askPortFields(
  section: "inputs" | "outputs",
  name: string,
  type: string | null,
  asker: Asker,
  init: string | null = null,
): Promise<{ fields: string; mode: InputMode | null } | undefined> {
  const t = type ?? (await asker.pickType(`The type of ${name}`));
  if (!t) return undefined;
  if (section === "outputs") return { fields: `{ type: ${t} }`, mode: null };
  // A tree used as a SubTree is ticked by its parent: a mode would have no effect there (fw check notes one), so its
  // inputs are written without one
  const chosen = await asker.pick(`What ${name} arriving does`, [
    ...INPUT_MODES,
    {
      value: "none",
      label: "none: a SubTree's input",
      description: "this tree is used as a SubTree: its parent ticks it, so no mode is written",
    },
  ]);
  if (!chosen) return undefined;
  if (chosen === "none") return { fields: `{ type: ${t} }`, mode: null };
  const mode = chosen;
  const parts = [`type: ${t}`, `mode: ${mode}`];
  if (queued(mode)) {
    const q = await askQueue(name, asker);
    if (!q) return undefined;
    parts.push(`queue: ${q}`);
  } else if (mode === "latest") {
    if (init !== null) {
      parts.push(`init: ${init}`);
    } else {
      const v = await asker.ask(`${name}'s value until something arrives (init); empty: none`, "none", () => null);
      if (v === undefined) return undefined;
      if (v.trim()) parts.push(`init: ${valueText(v)}`);
    }
  }
  return { fields: `{ ${parts.join(", ")} }`, mode };
}

// The tree's sync:: how close a set's stamps must be. The field and the text to write.
export async function askSync(asker: Asker): Promise<[string, string] | undefined> {
  const how = await asker.pick("How close the stamps of the sync inputs must be (sync:)", [
    { value: "slop", label: "within a slop", description: "stamps at most this far apart make a set" },
    { value: "exact", label: "exact", description: "only the same stamp makes a set" },
  ]);
  if (how === "exact") return ["exact", "true"];
  if (how !== "slop") return undefined;
  const slop = (
    await asker.ask("The slop: how far apart the stamps of one set may be", "10ms", durationProblem)
  )?.trim();
  return slop ? ["slop", slop] : undefined;
}

// What a port let go over empty space gets; an input reads a tree input, an output writes a tree output
export type KeyKind = "implicit" | "blackboard" | "inputs" | "outputs";
export function keyKinds(dir: "in" | "out" | "inout"): Choice<KeyKind>[] {
  const all: Choice<KeyKind>[] = [
    { value: "implicit", label: "a key of this tree", description: "its type the port's; no declaration" },
    { value: "blackboard", label: "a blackboard key", description: "declared in blackboard: (type, init)" },
    { value: "inputs", label: "a tree input", description: "the tree's interface: what the graph connects into it" },
    { value: "outputs", label: "a tree output", description: "the tree's interface: what it sends on the graph" },
  ];
  return all.filter((c) => (c.value === "inputs" ? dir !== "out" : c.value === "outputs" ? dir !== "in" : true));
}
