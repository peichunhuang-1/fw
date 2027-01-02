// The options of a ROS boundary block's topic (no React, no Node or VS Code imports). Which stamps a port can have is
// fw's rule (check_ros_boundary in src/validate.cpp): the cases of tests/fixtures/rules/stamps.yaml hold this to it. What
// it has where nothing says is ros_endpoint's (src/resolve.cpp).

export type Reliability = "reliable" | "best_effort";
export type Durability = "volatile" | "transient_local";
export type RosStamp = "header" | "header_or_receive" | "receive" | "envelope" | "message";

export const STAMPS: Record<RosStamp, string> = {
  header: "the time in its header; a message whose header.stamp is 0 is dropped",
  header_or_receive: "the time in its header, or when that is 0 the time it arrived",
  receive: "the time it arrived",
  envelope: "the time of the data is written into its header",
  message: "its header stays as the block that made it wrote it",
};

// What a port can have, the default first. stamped: its type has a header at the top; null: not known, so neither is this
export function stampsOf(dir: "in" | "out", stamped: boolean | null): RosStamp[] {
  if (stamped === null) return [];
  if (!stamped) return [dir === "in" ? "receive" : "message"];
  return dir === "in" ? ["header", "header_or_receive", "receive"] : ["envelope", "message"];
}

export interface TopicQos {
  reliability: Reliability;
  depth: number;
  durability: Durability;
}
export const TOPIC_QOS: TopicQos = { reliability: "reliable", depth: 10, durability: "volatile" }; // as rclcpp's

export interface RosTopic {
  dir: "in" | "out";
  stamps: RosStamp[]; // stampsOf
  // As the graph writes them: null where it says nothing. A value fw does not know stays, for the panel to show it
  written: { stamp: string | null; reliability: string | null; depth: number | null; durability: string | null };
  without: TopicQos & { topic: string | null }; // where it says nothing: its block's own, as the built-in tf_in has
}

// A change of them: one left out stays as written, null takes it out
export interface TopicChange {
  stamp?: RosStamp | null;
  static?: true | null; // a TF output's: on /tf_static
  reliability?: Reliability | null;
  depth?: number | null;
  durability?: Durability | null;
}
