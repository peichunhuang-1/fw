// The questions about a tree file's interface: an input's or output's type, an input's mode and queue, the sync
// group's setting, and what kind of key a port let go over empty space gets. Asked as New block's are (new_block.ts): a
// cancel of any of them writes nothing. The answers are what the operations take (tree_operations.ts).
import type { QueuePolicy } from "../shared/queues";
import { POLICIES } from "../shared/queues";
import { INPUT_MODES, queued } from "../shared/tree_inputs";
import type { Asker, Choice } from "./new_block";
import type { InputFields, TreeOperation } from "./tree_operations";

// What fw reads as a duration (parse_duration), greater than 0
export function durationProblem(v: string): string | null {
  const m = /^(\d+(?:\.\d*)?|\.\d+)(ns|us|ms|s|m|h)$/.exec(v.trim());
  if (!m) return "a duration with a unit (ns, us, ms, s, m, h), e.g. 100ms";
  return Number(m[1]) > 0 ? null : "a duration greater than 0";
}

export function depthProblem(v: string): string | null {
  return /^[1-9][0-9]*$/.test(v.trim()) ? null : "a whole number, 1 or more: how many items may wait for their tick";
}

// A trigger or wake input's queue
export async function askQueue(
  name: string,
  asker: Asker,
): Promise<{ depth: number; policy: QueuePolicy | null } | undefined> {
  const depth = (
    await asker.ask(`How many of ${name}'s items may wait for their tick (its queue's depth)`, "4", depthProblem)
  )?.trim();
  if (!depth) return undefined;
  const policy = await asker.pick(`When ${name}'s queue is full`, POLICIES);
  return policy ? { depth: Number(depth), policy } : undefined;
}

// What an input's or output's declaration says: the type when not known, and for an input its mode, a trigger or wake
// input's queue, a latest input's init (asked, unless the key has one already: it stays)
export async function askPortFields(
  section: "inputs" | "outputs",
  name: string,
  type: string | null,
  asker: Asker,
  init: string | null = null,
): Promise<({ type: string } & InputFields) | undefined> {
  const t = type ?? (await asker.pickType(`The type of ${name}`));
  if (!t) return undefined;
  if (section === "outputs") return { type: t };
  // A tree used as a SubTree is ticked by its parent: a mode would have no effect there (fw check notes one), so its
  // inputs are written without one
  const mode = await asker.pick(`What ${name} arriving does`, [
    ...INPUT_MODES,
    {
      value: "none",
      label: "none: a SubTree's input",
      description: "this tree is used as a SubTree: its parent ticks it, so no mode is written",
    },
  ]);
  if (!mode) return undefined;
  if (mode === "none") return { type: t, init: null };
  if (queued(mode)) {
    const queue = await askQueue(name, asker);
    return queue && { type: t, mode, ...queue };
  }
  if (mode !== "latest" || init !== null) return { type: t, mode };
  const v = await asker.ask(`${name}'s value until something arrives (init); empty: none`, "none", () => null);
  return v === undefined ? undefined : { type: t, mode, init: v.trim() || null };
}

// The tree's sync:: how close a set's stamps must be
export async function askSync(asker: Asker): Promise<Extract<TreeOperation, { op: "set_sync" }> | undefined> {
  const how = await asker.pick("How close the stamps of the sync inputs must be (sync:)", [
    { value: "slop", label: "within a slop", description: "stamps at most this far apart make a set" },
    { value: "exact", label: "exact", description: "only the same stamp makes a set" },
  ]);
  if (how === "exact") return { op: "set_sync", exact: true };
  if (how !== "slop") return undefined;
  const slop = (
    await asker.ask("The slop: how far apart the stamps of one set may be", "10ms", durationProblem)
  )?.trim();
  return slop ? { op: "set_sync", slop } : undefined;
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
