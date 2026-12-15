// The canvas's nodes and frames, their ids, and the sizes the frames are laid out with
import type { Node } from "@xyflow/react";
import type { GraphBlock, GraphGroup, GraphResource, GraphUri, GraphWorld } from "../../shared/protocol";
import type { Pin } from "../group_view";

export type Routes = Record<string, [number, number][]>;

export const PALETTE_DATA = "application/x-fw-palette";

export type BlockNode = Node<{ block: GraphBlock }, "block">;
export type ResourceNode = Node<{ resource: GraphResource }, "resource">;
export type UriNode = Node<{ uri: GraphUri }, "uri">;
export type LoopNode = Node<{ block: GraphBlock }, "loop">;  // a group folded into one node (§4.3 groups)
export type WorldNode = Node<{ world: GraphWorld }, "world">;  // the simulated world, under the sim target (plan isaac-sim D9)
export type AnyNode = BlockNode | ResourceNode | UriNode | LoopNode | WorldNode;
type BoxFrame = { box: string; threads: number | null; empty: boolean; target: boolean };
export type BoxNode = Node<BoxFrame, "box">;
// A control-loop group's outline (§4.3 groups): around its blocks, inside their box's frame
// pins: in the group's tab, the ports its folded node shows, on the outline's sides
type GroupFrame = { group: GraphGroup; box: string | null; target: boolean; pins: { inputs: Pin[]; outputs: Pin[] } | null };
export const PIN_STEP = 24;
export const PIN_H = 20;  // a pin's height: .group-pin
// In a group's tab the outline's sides carry pins: room for their lines to turn into the blocks' ports
export const PIN_ROOM = 56;
export type GroupNode = Node<GroupFrame, "group">;
export type ShownNode = AnyNode | BoxNode | GroupNode;

export const BOX_ID = "box:";  // nothing else has a colon in its id but URIs, which have ://
export const isBoxId = (id: string) => id.startsWith(BOX_ID) && !id.includes("://");
export const GROUP_ID = "group:";
export const isGroupId = (id: string) => id.startsWith(GROUP_ID) && !id.includes("://");
export const isFrameId = (id: string) => isBoxId(id) || isGroupId(id);
export const GROUP_MARGIN = 12;
export const GROUP_TITLE = 24;
export const MARGIN = 20;
export const TITLE = 32;
export const EMPTY_BOX = { width: 220, height: 90 };
