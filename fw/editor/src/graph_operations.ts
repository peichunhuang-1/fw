// The operations of fw graph edit the canvas asks for, as they go to it in JSON. What each does and takes is said by
// fw graph operations; test/unit_operations.ts compares the two lists. null takes a value out, left out it stays.
import type { Target } from "../shared/protocol";
import type { QueuePolicy } from "../shared/queues";
import type { BlockKey, BoxKey, InputKey } from "../shared/settings";

type Text = string | null;

export type OnError = "report" | "restart" | "stop_box";

export type GraphOperation =
  | {
      op: "add_block";
      name: string;
      kind: string;
      type: string;
      box?: Text;
      new_box?: boolean;
      files?: string[];
      topics?: Record<string, string>;
      service?: Text;
      timeout?: Text;
    }
  | { op: "add_resource"; name: string; type?: string; plugin?: string; box?: Text; new_box?: boolean }
  | { op: "replace_block"; block: string; kind: string; type: string }
  | { op: "rename"; from: string; to: string }
  | { op: "remove"; nodes?: string[]; edges?: { from: string; to: string }[]; boxes?: string[]; groups?: string[] }
  | { op: "connect"; from: string; to: string }
  | { op: "set_edge_qos"; from: string; to: string; reliability?: Text; depth?: number | null }
  | { op: "set_edge_link"; from: string; to: string; link: Text }
  | { op: "set_edge_queue"; from: string; to: string; depth?: number | null; policy?: QueuePolicy | null }
  | { op: "set_queue"; block: string; port: string; depth?: number | null; policy?: QueuePolicy | null }
  | { op: "set_on_error"; block: string; value: OnError; backoff?: Text }
  | { op: "set_block"; block: string; key: BlockKey; value: Text }
  | { op: "set_input"; block: string; port: string; key: InputKey; value: Text }
  | { op: "set_targets"; block: string; targets: Target[] | null }
  | { op: "set_files"; block: string; files: string[] }
  | { op: "set_ros"; block: string; map: "topics" | "service"; key: string; value: string }
  | {
      op: "set_topic_options";
      block: string;
      port: string;
      stamp?: Text;
      static?: boolean | null;
      reliability?: Text;
      depth?: number | null;
      durability?: Text;
    }
  | { op: "set_service_option"; block: string; key: string; value: Text }
  | { op: "set_resource"; resource: string; key: string; value: Text }
  | { op: "set_tap"; kind: string; ref: string; switch: string; on: boolean; period?: Text }
  | { op: "set_tap_option"; kind: "resource" | "trace"; ref: string; key: "period" | "checkpoint"; value: Text }
  | { op: "add_box"; name: string }
  | { op: "rename_box"; from: string; to: string }
  | { op: "set_box"; box: string; key: BoxKey; value: Text }
  | { op: "set_on_crash"; box: string; value: "report" | "restart"; backoff?: Text }
  | {
      op: "set_priority";
      box: string;
      nice?: number | null;
      realtime?: number | null;
      cpus?: string[];
      lock_memory?: boolean | null;
    }
  | { op: "move_to_box"; nodes: string[]; box: string }
  | {
      op: "add_group";
      name: string;
      blocks: string[];
      period: string;
      jitter_warn?: Text;
      rt_priority?: number | null;
      cpu?: number | null;
    }
  | { op: "rename_group"; from: string; to: string }
  | { op: "set_group_blocks"; group: string; blocks: string[] }
  | { op: "set_group"; group: string; key: string; value: Text }
  | { op: "set_sim_time"; on: boolean }
  | { op: "set_graph"; key: "mode" | "cores" | "ros_distro"; value: Text }
  | { op: "set_description"; value: Text }
  | { op: "set_sim"; key: "mode" | "step_timeout"; value: Text }
  | { op: "add_robot"; kind: string; name?: string; path?: Text; instance?: Text; sim_mode?: Text }
  | { op: "replace_robot"; kind: string; path?: Text; instance?: Text }
  | { op: "rename_robot"; name: string }
  | { op: "set_instance"; instance: Text }
  | { op: "bind_sim"; block: string; port: string; resource: Text }
  | { op: "add_sim_block"; name: string; port: string; resource: string; box?: Text }
  | { op: "map_hardware"; block: string; field: string; entry: Text }
  | { op: "add_port"; side: string; name: string; end: string }
  | { op: "rename_port"; from: string; to: string }
  | { op: "add_probe"; probe: string; entries: string[] }
  | { op: "drop_probe"; probe: string; entry?: Text }
  | { op: "rename_probe"; from: string; to: string };
