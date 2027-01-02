// Shared protocol and schema types between the extension host and the spec editor webview.
// Pure TypeScript: no Node or VS Code imports so both extension host and browser webview can share it.
import type { FilePlugin } from "./input_source";
import type { PortList } from "./spec_model";

export const SPEC_MAJOR = 1;
export const SPEC_MINOR = 4;
export const SPEC_VERSION = `${SPEC_MAJOR}.${SPEC_MINOR}`;

export const BLOCK_KINDS = [
  "algorithm",
  "bt_action",
  "bt_stateful",
  "bt_condition",
  "device",
  "driver",
  "mcap_driver",
  "fs_plugin",
  "ros_input",
  "ros_output",
  "tf_output",
  "ros_service_in",
  "ros_service_out",
] as const;

const TYPE_KINDS = ["type", "enum", "msg", "service", "file_validator"] as const;

export type BlockKind = (typeof BLOCK_KINDS)[number];

// How a list offers the kinds of blocks
export const BLOCK_KIND_GROUPS: readonly { label: string; kinds: readonly BlockKind[] }[] = [
  { label: "Core", kinds: ["algorithm", "device", "driver", "mcap_driver", "fs_plugin"] },
  { label: "Behavior Tree", kinds: ["bt_action", "bt_stateful", "bt_condition"] },
  { label: "ROS Boundary", kinds: ["ros_input", "ros_output", "tf_output", "ros_service_in", "ros_service_out"] },
];
export type TypeKind = (typeof TYPE_KINDS)[number];
export type SpecKind = BlockKind | TypeKind | "params" | "hardware";
export type LibraryGroupId = "blocks" | "types" | "params" | "hardware";

const BLOCK_KIND_SET = new Set<string>(BLOCK_KINDS);
const TYPE_KIND_SET = new Set<string>(TYPE_KINDS);

export function isBlockKind(kind: string): kind is BlockKind {
  return BLOCK_KIND_SET.has(kind);
}

function isTypeKind(kind: string): kind is TypeKind {
  return TYPE_KIND_SET.has(kind);
}

export function groupOfKind(kind: string): LibraryGroupId {
  if (kind === "params") return "params";
  if (kind === "hardware") return "hardware";
  if (isTypeKind(kind)) return "types";
  return "blocks";
}

// ---- JSON Schema from `fw spec schema --json` ----

// Where a key or a value applies: by the value of another key of the object, or of a path of the spec ("/inputs/*/role",
// "/derived/actuator"). Every condition holds; "not": any other value.
export type SchemaWhen = Record<string, unknown[] | { not: unknown[] }>;

export interface SchemaValue {
  description?: string;
  "x-fw-kinds"?: string[];
  "x-fw-when"?: SchemaWhen;
  "x-fw-why"?: Record<string, string>; // why it does not apply where that condition of x-fw-when does not hold
}

export interface SchemaProperty {
  type?: string | string[];
  enum?: string[];
  const?: unknown;
  $ref?: string;
  items?: SchemaProperty;
  oneOf?: SchemaProperty[];
  minimum?: number;
  default?: unknown; // what fw takes when none is given
  description?: string;
  "x-fw-clause"?: string;
  "x-fw-kinds"?: string[];
  "x-fw-when"?: SchemaWhen;
  "x-fw-why"?: Record<string, string>;
  "x-fw-values"?: Record<string, SchemaValue>; // of an enum; of a type: those it takes that fw types does not list
  "x-fw-types"?: Record<string, string[]>; // by kind, or "*": message, wire, srv, service, params, or type IDs
}

export interface SchemaObject {
  type?: string;
  additionalProperties?: boolean;
  minProperties?: number;
  properties?: Record<string, SchemaProperty>;
  required?: string[];
  description?: string;
  oneOf?: SchemaProperty[];
}

export interface SpecSchema {
  $schema: string;
  $id?: string;
  title?: string;
  description?: string;
  "x-fw-version": string;
  "x-fw-kinds": string[];
  $ref?: string;
  $defs: Record<string, SchemaObject>;
}

export type VersionCheck =
  { ok: true; major: number; minor: number; newerMinor: boolean } | { ok: false; message: string };

export function parseSpecVersion(version: string): { major: number; minor: number } | null {
  const m = /^(\d+)\.(\d+)$/.exec(version.trim());
  if (!m) return null;
  return { major: Number(m[1]), minor: Number(m[2]) };
}

// Different major version disables the spec editor; newer minor version stays usable (unknown optional keys preserved)
export function checkSpecVersion(version: string): VersionCheck {
  const parsed = parseSpecVersion(version);
  if (!parsed) {
    return {
      ok: false,
      message: `fw reported an invalid fw_spec version ${JSON.stringify(version)}; update the extension or fw.`,
    };
  }
  if (parsed.major !== SPEC_MAJOR) {
    return {
      ok: false,
      message: `This editor speaks fw_spec ${SPEC_MAJOR}.x, but fw speaks ${version}. Update the extension or fw.`,
    };
  }
  return {
    ok: true,
    major: parsed.major,
    minor: parsed.minor,
    newerMinor: parsed.minor > SPEC_MINOR,
  };
}

// Keep only keys declared in the schema for this spec's kind (never send derived or unrecognized keys),
// while preserving newer-minor optional keys that the schema lists.
export function filterSpecBySchema(spec: Record<string, unknown>, schema: SpecSchema): Record<string, unknown> {
  const props = schema.$defs?.spec?.properties;
  if (!props) return { ...spec };
  const kind = typeof spec.kind === "string" ? spec.kind : "";
  const out: Record<string, unknown> = {};
  for (const [k, v] of Object.entries(spec)) {
    if (k === "derived") continue;
    const def = props[k];
    if (!def) continue;
    const kinds = def["x-fw-kinds"];
    if (kind && Array.isArray(kinds) && !kinds.includes(kind)) continue;
    out[k] = v;
  }
  return out;
}

// ---- `fw spec check / list / show`, `fw scaffold --spec --json`, `fw types --json` ----

export interface SpecProblem {
  severity: "error" | "warning" | "note";
  path: string;
  message: string;
}

export interface SpecFormDerived {
  value: "function" | "class";
  forced_by: string | null;
}

export interface SpecUseItem {
  port: string;
  optional?: boolean;
}

export interface SpecHandlerItem {
  kind: string;
  method?: string;
  triggers?: string[];
  period?: unknown;
  catchup?: boolean;
  timeout?: unknown;
  uses?: SpecUseItem[];
  emits?: string[];
  max_wait?: unknown;
  call?: string;
  serve?: string;
  [k: string]: unknown;
}

export interface SpecDerived {
  actuator: boolean;
  form?: SpecFormDerived;
  signatures?: Record<string, string>;
  // The rows of the Handlers table. always: a port, the period or the tree brings it, so it is there given or not
  handlers?: (SpecHandlerItem & { always: boolean })[];
  can_add?: string[]; // the kinds of handler that can be added
  matrix?: Record<string, Record<string, string[]>>; // by method, by port: trigger, uses, optional, emits
  manifest?: Record<string, unknown>;
  writes: string[];
  files: Record<string, string>;
  build: string[];
}

export type SpecEditLevel = "auto" | "listed" | "refused";

export interface SpecApplyTodo {
  file: string;
  line: number;
  message: string;
}

export interface SpecCheckResult {
  fw_spec_check: number;
  problems: SpecProblem[];
  spec: Record<string, unknown> | null;
  derived: SpecDerived | null;
  level?: SpecEditLevel;
  todo?: SpecApplyTodo[];
}

export interface SourcePos {
  line: number;
  col: number;
}

export interface SpecTextEdit {
  file: string;
  start: SourcePos;
  end: SourcePos;
  text: string;
}

export interface SpecCreateFile {
  file: string;
  text: string;
}

export interface SpecRenamePair {
  from: string;
  to: string;
}

export interface SpecApplyResult {
  fw_spec_apply: number;
  level: SpecEditLevel;
  edits: SpecTextEdit[];
  creates: SpecCreateFile[];
  renames: {
    ports: SpecRenamePair[];
    fields: SpecRenamePair[];
    instances?: Record<string, string[]>;
    prefix?: string;
  };
  todo: SpecApplyTodo[];
  added: string[];
  unmodified_notes: string[];
  problems: SpecProblem[];
}

export interface SpecListItem {
  kind: string;
  name: string;
  file: string;
  line: number;
  col: number;
  readable: boolean;
  why: string | null;
  built?: boolean;
}

export interface SpecListResult {
  fw_spec_list: number;
  items: SpecListItem[];
}

export interface SpecShowItem extends SpecListItem {
  spec: Record<string, unknown> | null;
  where: Record<string, SourcePos>;
}

export interface SpecShowResult {
  fw_spec_show: number;
  file: string;
  items: SpecShowItem[];
}

export interface SpecScaffoldResult {
  wrote: string[];
  added: string[];
  left: string[];
}

export interface SpecTypeRow {
  id: string;
  source: string;
  group: string;
  wire: string | null;
  cpp: string | null;
  header: string | null;
  enum: string[] | null;
  struct?: "params" | "hardware"; // a built package's FW_PARAMS or FW_HARDWARE
  // What kind of type it is, for the editor to colour it only (shared/type_tags.ts): the extension adds it, fw types
  // does not say it, and a port takes every kind alike
  tag?: TypeTag;
  file?: string; // its header, relative to the project, when it is there to open (the extension adds it)
}

export type TypeTag = "hardware" | "params" | "message" | "type" | "enum" | "value";

export interface SpecServiceRow {
  id: string | null;
  source: string;
  group: string;
  cpp: string | null;
  header: string | null;
  request: string | null;
  response: string | null;
}

export interface SpecTypesResult {
  fw_types: number;
  types: SpecTypeRow[];
  services: SpecServiceRow[];
  errors: string[];
}

// ---- Extension <-> Spec Editor Webview protocol (used in 2a.3 / 2a.4 / 2b.5) ----

export interface RobotHardwareCandidate {
  key: string;
  value: string;
  unit?: string;
  isList?: boolean;
}

export type SpecEditorMode = "symbol" | "type";

// What the inline "New type…" page makes a type for
export type SubViewTarget = { label: string; kinds: SpecKind[] } & (
  { list: PortList; index: number; key: "type" | "srv" } | { list: null; key: "params" }
);

// What a tab holds and no file has: of a new block all of it once it is changed, of an edit the block as it is to be
// (its ports with the names they came with, spec_edit_model.ts)
export interface SpecDraft {
  spec: Record<string, unknown>;
  newType?: { target: SubViewTarget; spec: Record<string, unknown> }; // the "New type…" page that is open over it
}

export type SpecProbe =
  | { action: "count"; selector: string }
  | { action: "text"; selector: string }
  | { action: "texts"; selector: string }
  | { action: "attr"; selector: string; name: string }
  | { action: "attrs"; selector: string; name: string }
  | { action: "value"; selector: string }
  | { action: "checked"; selector: string }
  | { action: "disabled"; selector: string }
  | { action: "focused"; selector: string } // whether the keys go to it, or to something in it
  | { action: "width"; selector: string }
  | { action: "height"; selector: string }
  | { action: "overflow"; selector: string } // by how many pixels its content is wider than it
  | { action: "click"; selector: string }
  | { action: "input"; selector: string; value: string }
  | { action: "leave"; selector: string } // the box that was typed in
  | { action: "select"; selector: string; value: string }
  | { action: "breakPolicy" };

export interface FileDiffLine {
  kind: "ctx" | "add" | "del" | "hunk";
  text: string;
}

export interface FileDiffPreviewMsg {
  file: string;
  kind: "edit" | "create";
  added: number;
  removed: number;
  lines: FileDiffLine[];
}

export type ToSpecWebview =
  | {
      type: "init";
      mode: SpecEditorMode;
      schema: SpecSchema;
      spec: Record<string, unknown>;
      types: SpecTypeRow[];
      services: SpecServiceRow[];
      packageName: string;
      newerMinor: boolean;
      robotHardware?: RobotHardwareCandidate[];
      editMode?: boolean;
      editTarget?: string | null;
      sourceFile?: string | null;
      sourceLine?: number;
      where?: Record<string, SourcePos>;
      readOnly?: boolean;
      readOnlyReason?: string | null;
      fromManifest?: boolean;
      draft?: SpecDraft | null; // the tab is opened again: what it held
    }
  | {
      type: "reloaded";
      spec: Record<string, unknown>;
      where: Record<string, SourcePos>;
      readOnly: boolean;
      readOnlyReason: string | null;
      fromManifest?: boolean;
    }
  | {
      type: "externalChange";
      file: string;
    }
  | {
      type: "checked";
      seq: number;
      result: SpecCheckResult | null;
      error: string | null;
    }
  | {
      type: "applyPreview";
      seq: number;
      plan: SpecApplyResult | null;
      diffs: FileDiffPreviewMsg[];
      error: string | null;
    }
  | {
      type: "applied";
      edited: string[];
      created: string[];
      plan: SpecApplyResult;
      spec: Record<string, unknown>;
      where: Record<string, SourcePos>;
    }
  | {
      type: "types";
      types: SpecTypeRow[];
      services: SpecServiceRow[];
    }
  | { type: "plugins"; plugins: FilePlugin[] }
  | {
      type: "created";
      result: SpecScaffoldResult;
      spec: Record<string, unknown>;
      subView: boolean;
    }
  | {
      type: "paramsYamlCreated";
      file: string;
    }
  | {
      type: "error";
      message: string;
    }
  | {
      type: "probe";
      id: number;
      probe: SpecProbe;
    };

export type FromSpecWebview =
  | { type: "ready" }
  | { type: "check"; seq: number; spec: Record<string, unknown>; renames?: SpecRenamePair[]; subView?: boolean }
  | { type: "previewApply"; seq: number; spec: Record<string, unknown>; renames?: SpecRenamePair[] }
  | { type: "apply"; spec: Record<string, unknown>; renames?: SpecRenamePair[]; buildAfter: boolean }
  | { type: "reloadFromSource" }
  | { type: "draft"; draft: SpecDraft | null } // after every change; null: nothing that is not in a file
  | { type: "create"; spec: Record<string, unknown>; buildAfter: boolean; subView?: boolean }
  | { type: "createParamsYaml"; spec: Record<string, unknown> }
  | { type: "refreshTypes" }
  | { type: "openFile"; file: string; line?: number; col?: number }
  | { type: "openSource" }
  | { type: "answer"; id: number; value: unknown }
  | { type: "pageError"; message: string; stack: string } // drawing failed, or a handler threw (fw/shared/page_guard.tsx)
  | { type: "cspViolation"; detail: string };
