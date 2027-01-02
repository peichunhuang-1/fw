// The queue of an input that waits in one, trigger or sync (no React, no Node or VS Code imports). Which one it has is
// fw's rule, queues() in src/resolve.cpp: the cases of tests/fixtures/rules/queues.yaml hold this to it.

export type QueuePolicy = "drop_oldest" | "drop_newest";
export const POLICIES: { value: QueuePolicy; label: string; description: string }[] = [
  { value: "drop_oldest", label: "drop_oldest", description: "a full queue drops its oldest item" },
  { value: "drop_newest", label: "drop_newest", description: "a full queue drops the item that arrives" },
];

export interface Queue {
  depth: number;
  policy: QueuePolicy;
}

// What waits to be written into a URI whose writer is fw's own, by its prefix (src/ros/fs_writers.cpp,
// src/config_plugin.cpp): of state:// and config:// only the newest is written
export const WRITTEN_BY_FW: Readonly<Record<string, Queue>> = {
  out: { depth: 1024, policy: "drop_newest" },
  state: { depth: 1, policy: "drop_oldest" },
  config: { depth: 1, policy: "drop_oldest" },
};

// What one starts with where the user gives one: a size to go on from, not what fw gives
export const FIRST_QUEUE: Queue = { depth: 16, policy: "drop_oldest" };

export function defaultQueue(role: string | null | undefined): Queue {
  return { depth: role === "sync" ? 10 : 1, policy: "drop_oldest" };
}

// What the graph may say of an input's queue, in the block's queue: a depth, with the block's own policy or another
export interface QueueOverride {
  depth: number;
  policy?: QueuePolicy;
}

// What an instance's input has, and what gives it: the graph's queue:, else the block's QUEUE, else the STREAM(n) of the
// output connected to it (of), else fw's default. Fed by a port of the sub-graph it is in (of), only the graph that
// places the sub-graph can tell a STREAM(n). without: what it has with no queue: in the graph.
type OwnQueue = Queue & { from: "block" | "stream" | "port" | "default"; of?: string };
export type InputQueue = Queue & { from: "graph" | OwnQueue["from"]; without: OwnQueue };

export interface QueueSources {
  graph?: QueueOverride;
  block?: Queue | null;
  stream?: { depth: number; of: string } | null;
  port?: string | null;
  fw?: Queue; // fw's default where it is not an input's: WRITTEN_BY_FW
}

export function inputQueue(role: string | null, said: QueueSources): InputQueue {
  const fallback = said.fw ?? defaultQueue(role);
  const without: OwnQueue = said.block
    ? { ...said.block, from: "block" }
    : said.stream
      ? { ...fallback, depth: said.stream.depth, from: "stream", of: said.stream.of }
      : said.port
        ? { ...fallback, from: "port", of: said.port }
        : { ...fallback, from: "default" };
  return said.graph
    ? { depth: said.graph.depth, policy: said.graph.policy ?? without.policy, from: "graph", without }
    : { ...without, without };
}

export function queueOrigin({ from, depth, of }: OwnQueue): string {
  if (from === "block") return "from its QUEUE";
  if (from === "stream") return `from STREAM(${depth}) of ${of}`;
  return from === "port" ? `fw's default, unless a STREAM(n) feeds ${of}` : "fw's default";
}

// As the docs say it (concepts/algorithm-function.md)
export function queueInWords({ depth, policy }: Queue): string {
  if (depth === 1 && policy === "drop_oldest") return "depth 1, only the newest value is kept";
  return `depth ${depth}, ${policy}`;
}
