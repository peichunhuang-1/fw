// The operations of fw tree edit the tree canvas asks for, as they go to it in JSON. What each does and takes is said
// by fw tree operations; test/unit_operations.ts compares the two lists. null takes a value out, left out it stays.
import type { QueuePolicy } from "../shared/queues";
import type { InputMode } from "../shared/tree_inputs";

type Text = string | null;

// What an input's declaration can say beside its type
export type InputFields = {
  mode?: InputMode;
  depth?: number | null;
  policy?: QueuePolicy | null;
  init?: Text;
};

export type TreeOperation =
  | { op: "add_node"; kind: string; name?: string; parent?: Text; index?: number; tree?: string }
  | { op: "remove_nodes"; nodes: string[] }
  | { op: "move_node"; node: string; parent: string; index?: number }
  | { op: "set_node"; node: string; key: string; value: Text }
  | { op: "connect"; node: string; port: string; key: string }
  | ({
      op: "add_key";
      section: "inputs" | "outputs" | "blackboard" | "resources";
      name: string;
      type: string;
    } & InputFields)
  | { op: "set_key"; key: string; field: "type" | "init"; value: Text }
  | { op: "set_mode"; key: string; mode: InputMode; depth?: number | null; policy?: QueuePolicy | null }
  | { op: "set_queue"; key: string; depth?: number | null; policy?: QueuePolicy | null }
  | ({ op: "move_key"; key: string; to: "inputs" | "outputs" | "blackboard" | "none"; type?: string } & InputFields)
  | { op: "rename_key"; from: string; to: string }
  | { op: "remove_key"; key: string }
  | { op: "remove_resource"; resource: string }
  | { op: "set_tick"; period: Text }
  | { op: "set_sync"; slop?: Text; exact?: boolean };

// A node as fw names one by where it is: "." the root, "0.2" the third child of its first
export const nodeAt = (path: readonly number[]): string => (path.length > 0 ? path.join(".") : ".");
