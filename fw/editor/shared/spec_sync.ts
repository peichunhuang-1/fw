// The sync groups of a block in the editor (no React, no VS Code imports). A sync handler pairs the inputs that its
// triggers name; a sync_timeout handler waits for the group with the same triggers. The spec has a handler for each
// group, or for none while there is one group and its handler is as fw writes it.
import type { SpecHandlerItem } from "./spec_protocol";

type Spec = Record<string, unknown>;

export function isSyncKind(kind: string): boolean {
  return kind === "sync" || kind === "sync_timeout";
}

export function syncInputs(spec: Spec): string[] {
  const inputs = Array.isArray(spec.inputs) ? (spec.inputs as { name?: string; role?: string }[]) : [];
  return inputs.flatMap((p) => (p.role === "sync" ? [String(p.name ?? "")] : []));
}

function syncHandlers(handlers: readonly SpecHandlerItem[]): SpecHandlerItem[] {
  return handlers.filter((h) => h.kind === "sync");
}
function sameInputs(a: readonly string[] = [], b: readonly string[] = []): boolean {
  return a.length === b.length && a.every((name, i) => name === b[i]);
}

// The inputs of each group, in the order of their handlers
export function syncGroups(spec: Spec): string[][] {
  const own = syncHandlers(Array.isArray(spec.handlers) ? (spec.handlers as SpecHandlerItem[]) : []);
  if (own.length > 0) return own.map((h) => h.triggers ?? []);
  const all = syncInputs(spec);
  return all.length > 0 ? [all] : [];
}

// The groups that no sync_timeout handler waits for
export function groupsWithoutTimeout(spec: Spec): string[][] {
  const groups = syncGroups(spec);
  const handlers = Array.isArray(spec.handlers) ? (spec.handlers as SpecHandlerItem[]) : [];
  const waited = handlers.filter((h) => h.kind === "sync_timeout").map((h) => h.triggers ?? groups[0]);
  return groups.filter((g) => !waited.some((w) => sameInputs(w, g)));
}

// The handlers with these inputs in each group, by the sync handler that pairs them, in the order of the block's
// inputs. A group that has none left goes, and its sync_timeout with it.
export function withGroups(
  handlers: readonly SpecHandlerItem[],
  inputs: readonly string[],
  groups: ReadonlyMap<SpecHandlerItem, readonly string[]>,
): SpecHandlerItem[] {
  const sync = syncHandlers(handlers);
  const inputsOf = (h: SpecHandlerItem): readonly string[] => {
    if (sync.length === 0) return inputs; // the group is fw's own handler's
    const of = h.kind === "sync" ? h : (sync.find((g) => sameInputs(g.triggers, h.triggers)) ?? lone(sync));
    return (of && groups.get(of)) ?? [];
  };
  return handlers.flatMap((h) => {
    if (!isSyncKind(h.kind)) return [h];
    const mine = inputsOf(h);
    const triggers = inputs.filter((name) => mine.includes(name));
    return triggers.length > 0 ? [{ ...h, triggers }] : [];
  });
}
function lone<T>(list: readonly T[]): T | undefined {
  return list.length === 1 ? list[0] : undefined;
}

// The handlers after the block's inputs have changed. A sync input that is in no group yet joins one that has a single
// input, which waits for another; else the last one.
export function fitGroups(handlers: readonly SpecHandlerItem[], spec: Spec): SpecHandlerItem[] {
  const inputs = syncInputs(spec);
  const groups = new Map(
    syncHandlers(handlers).map((h) => [h, inputs.filter((name) => h.triggers?.includes(name))] as const),
  );
  const lists = [...groups.values()];
  for (const name of inputs) {
    if (lists.some((g) => g.includes(name))) continue;
    const to = lists.find((g) => g.length === 1) ?? lists.filter((g) => g.length > 0).at(-1) ?? lists.at(-1);
    to?.push(name);
  }
  return withGroups(handlers, inputs, groups);
}
