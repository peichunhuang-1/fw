// Decoding a channel's messages from the schema the file carries (ros2msg + cdr, §6 M9 V3; mcap's json, S4-8)
import { parse } from "@foxglove/rosmsg";
import { MessageReader } from "@foxglove/rosmsg2-serialization";
import { BUILTIN_DEFINITIONS } from "./builtin_msgs";
import type { ChannelInfo } from "./mcap";

export type Decoder = (data: Uint8Array) => unknown;

const cache = new WeakMap<ChannelInfo, Decoder>();

// A decoder for the channel, or an error saying why there is none
export function decoderFor(channel: ChannelInfo): Decoder {
  const hit = cache.get(channel);
  if (hit) return hit;
  if (channel.messageEncoding === "json") {
    const text = new TextDecoder();
    const d: Decoder = (data) => JSON.parse(text.decode(data));
    cache.set(channel, d);
    return d;
  }
  if (channel.messageEncoding !== "cdr") throw new Error(`${channel.topic}: message encoding '${channel.messageEncoding}' is not supported (only cdr and json)`);
  if (channel.schemaEncoding !== "ros2msg") throw new Error(`${channel.topic}: schema encoding '${channel.schemaEncoding}' is not supported (only ros2msg)`);
  const text = channel.schemaData.trim() ? channel.schemaData : BUILTIN_DEFINITIONS[channel.schemaName];
  if (!text) throw new Error(`${channel.topic}: the recording has no definition of ${channel.schemaName}`);
  const reader = new MessageReader(parse(text, { ros2: true }));
  const d: Decoder = (data) => reader.readMessage(data);
  cache.set(channel, d);
  return d;
}

// Whether the schema has a top-level field (an older BtTrace has no ticked, §6 M9 定案 6)
export function hasField(channel: ChannelInfo, field: string): boolean {
  const text = channel.schemaData.trim() ? channel.schemaData : BUILTIN_DEFINITIONS[channel.schemaName] ?? "";
  const main = text.split(/^={10,}$/m)[0];
  return parse(main, { ros2: true })[0]?.definitions.some((d) => d.name === field && !d.isConstant) ?? false;
}
