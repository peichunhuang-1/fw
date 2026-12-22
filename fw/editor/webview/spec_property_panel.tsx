// Schema-driven Property Panel for Symbol Editor & Type Editor.
// Security: 100% React JSX auto-escaping; zero unsafe DOM sinks; zero native popups.
import { cloneJson, materializeHandlers, problemsAtPath, schemaFieldsFor } from "../shared/spec_model";
import type { SpecHandlerItem, SpecSelection } from "../shared/spec_model";
import type {
  SourcePos,
  SpecEditorMode,
  SpecKind,
  SpecProblem,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
} from "../shared/spec_protocol";
import { Icon } from "./icons";
import { SchemaFieldControl } from "./spec_widgets";

// Target on the Symbol Editor spec to backfill when the inline "New type…" sub-view completes.
export type SubViewTarget =
  | {
      scope: "array";
      arrayKey: "inputs" | "outputs" | "resources" | "calls" | "serves";
      index: number;
      propKey: "type" | "srv";
      label: string;
    }
  | { scope: "block"; propKey: "params" | "srv"; label: string };

const BLOCK_TOP_HANDLED_KEYS = new Set([
  "fw_spec",
  "kind",
  "name",
  "file",
  "form",
  "inputs",
  "outputs",
  "resources",
  "calls",
  "serves",
  "handlers",
  "derived",
]);

const TYPE_TOP_HANDLED_KEYS = new Set([
  "fw_spec",
  "kind",
  "name",
  "file",
  "fields",
  "groups",
  "values",
  "constants",
  "request",
  "response",
  "function",
  "derived",
]);

type PinArrayKey = "inputs" | "outputs" | "resources" | "calls" | "serves";

const SELECTION_ARRAY_META: Record<
  "input" | "output" | "resource" | "call" | "serve" | "group" | "constant",
  { arrayKey: string; defName: string; titlePrefix: string; pinArrayKey?: PinArrayKey }
> = {
  input: { arrayKey: "inputs", defName: "input", titlePrefix: "Input", pinArrayKey: "inputs" },
  output: { arrayKey: "outputs", defName: "output", titlePrefix: "Output", pinArrayKey: "outputs" },
  resource: { arrayKey: "resources", defName: "resource", titlePrefix: "Resource", pinArrayKey: "resources" },
  call: { arrayKey: "calls", defName: "call", titlePrefix: "Call", pinArrayKey: "calls" },
  serve: { arrayKey: "serves", defName: "serve", titlePrefix: "Serve", pinArrayKey: "serves" },
  group: { arrayKey: "groups", defName: "group", titlePrefix: "Group" },
  constant: { arrayKey: "constants", defName: "constant", titlePrefix: "Constant" },
};

export interface SpecPropertyPanelProps {
  activeMode: SpecEditorMode;
  activeSpec: Record<string, unknown>;
  activeSelection: SpecSelection;
  kind: SpecKind;
  schema: SpecSchema;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  problems: readonly SpecProblem[];
  effectiveHandlers: readonly SpecHandlerItem[];
  checkedSpec: Record<string, unknown> | null;
  inSubView: boolean;
  readOnly?: boolean;
  wherePos?: SourcePos | null;
  onJumpToSource?: (pos: SourcePos) => void;
  onSelect: (sel: SpecSelection) => void;
  onUpdateSpec: (updater: (prev: Record<string, unknown>) => Record<string, unknown>) => void;
  onUpdateArrayItem: (
    key: string,
    index: number,
    updater: (item: Record<string, unknown>) => Record<string, unknown>,
  ) => void;
  onOpenSubViewForPin: (target: SubViewTarget, initialTypeKind: SpecKind) => void;
}

export function SpecPropertyPanel({
  activeMode,
  activeSpec,
  activeSelection,
  kind,
  schema,
  types,
  services,
  problems,
  effectiveHandlers,
  checkedSpec,
  inSubView,
  readOnly = false,
  wherePos = null,
  onJumpToSource,
  onSelect,
  onUpdateSpec,
  onUpdateArrayItem,
  onOpenSubViewForPin,
}: SpecPropertyPanelProps) {
  const jumpBtn =
    wherePos && onJumpToSource ? (
      <button
        type="button"
        className="se-btn se-btn-xs"
        data-testid="btn-jump-where"
        title={`Jump to source line ${wherePos.line}`}
        onClick={() => onJumpToSource(wherePos)}
      >
        <span>Line {wherePos.line}</span>
        <Icon name="externalLink" size={12} />
      </button>
    ) : null;
  const bodyClass = `se-props-body${readOnly ? " se-readonly-body" : ""}`;

  // 1) Array-item selections for Block pins (input / output / resource / call / serve) and Type entries (group / constant)
  if (activeSelection.kind !== "block" && activeSelection.kind in SELECTION_ARRAY_META) {
    const selKind = activeSelection.kind as keyof typeof SELECTION_ARRAY_META;
    const selIndex = activeSelection.index;
    const meta = SELECTION_ARRAY_META[selKind];
    const list = (Array.isArray(activeSpec[meta.arrayKey]) ? activeSpec[meta.arrayKey] : []) as Record<
      string,
      unknown
    >[];
    const item = list[selIndex];
    if (!item) return <div className="se-props-empty">Select an element to edit its properties</div>;
    const fields = schemaFieldsFor(schema, meta.defName, kind);
    const basePath = `/${meta.arrayKey}/${selIndex}`;
    const backLabel = meta.pinArrayKey ? "Block" : kind;
    return (
      <>
        <div className="se-props-head">
          <span>
            {meta.titlePrefix}: {String(item.name ?? "")}
          </span>
          <div className="se-banner-actions">
            {jumpBtn}
            <button type="button" className="se-btn se-btn-xs" onClick={() => onSelect({ kind: "block" })}>
              {backLabel}
            </button>
          </div>
        </div>
        <div className={bodyClass}>
          {fields.map((f) => (
            <SchemaFieldControl
              key={`${basePath}/${f.name}`}
              field={f}
              value={item[f.name]}
              onChange={(v) =>
                onUpdateArrayItem(meta.arrayKey, selIndex, (cur) => {
                  const next = { ...cur };
                  if (v === undefined) delete next[f.name];
                  else next[f.name] = v;
                  return next;
                })
              }
              schema={schema}
              kind={kind}
              types={types}
              services={services}
              problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
              onNewType={
                meta.pinArrayKey && (f.name === "type" || f.name === "srv") && !inSubView
                  ? () =>
                      onOpenSubViewForPin(
                        {
                          scope: "array",
                          arrayKey: meta.pinArrayKey!,
                          index: selIndex,
                          propKey: f.name as "type" | "srv",
                          label: `${selKind} "${String(item.name ?? "")}"`,
                        },
                        f.name === "srv" ? "service" : "type",
                      )
                  : undefined
              }
              testId={`prop-${selKind}-${f.name}`}
            />
          ))}
        </div>
      </>
    );
  }

  // 2) Handler selection (materializes derived handlers before mutating)
  if (activeSelection.kind === "handler") {
    const item = effectiveHandlers[activeSelection.index];
    if (!item) return <div className="se-props-empty">Select a handler to edit its properties</div>;
    const fields = schemaFieldsFor(schema, "handler", kind).filter((f) => f.name !== "uses" && f.name !== "emits");
    const basePath = `/handlers/${activeSelection.index}`;
    return (
      <>
        <div className="se-props-head">
          <span>Handler: {String(item.method ?? item.kind)}</span>
          <div className="se-banner-actions">
            {jumpBtn}
            <button type="button" className="se-btn se-btn-xs" onClick={() => onSelect({ kind: "block" })}>
              Block
            </button>
          </div>
        </div>
        <div className={bodyClass}>
          {fields.map((f) => (
            <SchemaFieldControl
              key={`${basePath}/${f.name}`}
              field={f}
              value={item[f.name]}
              onChange={(v) =>
                onUpdateSpec((prev) => {
                  const materialized = materializeHandlers(prev, checkedSpec);
                  if (!materialized[activeSelection.index]) return prev;
                  const nextH = { ...materialized[activeSelection.index] };
                  if (v === undefined) delete nextH[f.name];
                  else nextH[f.name] = v;
                  materialized[activeSelection.index] = nextH;
                  return { ...prev, handlers: materialized };
                })
              }
              schema={schema}
              kind={kind}
              types={types}
              services={services}
              problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
              testId={`prop-handler-${f.name}`}
            />
          ))}
        </div>
      </>
    );
  }

  // 3) Struct field selections (fields / request / response), driven 100% by `$defs.field` `x-fw-kinds`
  if (activeSelection.kind === "field" || activeSelection.kind === "request" || activeSelection.kind === "response") {
    const listKey = activeSelection.kind === "field" ? "fields" : activeSelection.kind;
    const list = (Array.isArray(activeSpec[listKey]) ? activeSpec[listKey] : []) as Record<string, unknown>[];
    const item = list[activeSelection.index];
    if (!item) return <div className="se-props-empty">Select a field to edit its properties</div>;
    const visibleFields = schemaFieldsFor(schema, "field", kind);
    const basePath = `/${listKey}/${activeSelection.index}`;
    return (
      <>
        <div className="se-props-head">
          <span>Field: {String(item.name ?? "")}</span>
          <div className="se-banner-actions">
            {jumpBtn}
            {!readOnly && (
              <button
                type="button"
                className="se-btn se-btn-xs"
                data-testid="prop-field-remove"
                onClick={() => {
                  const idx = activeSelection.index;
                  onUpdateSpec((prev) => {
                    const cur = Array.isArray(prev[listKey]) ? cloneJson(prev[listKey] as unknown[]) : [];
                    cur.splice(idx, 1);
                    return { ...prev, [listKey]: cur };
                  });
                  onSelect({ kind: "block" });
                }}
              >
                Remove
              </button>
            )}
            <button type="button" className="se-btn se-btn-xs" onClick={() => onSelect({ kind: "block" })}>
              {kind}
            </button>
          </div>
        </div>
        <div className={bodyClass}>
          {visibleFields.map((f) => (
            <SchemaFieldControl
              key={`${basePath}/${f.name}`}
              field={f}
              value={item[f.name]}
              onChange={(v) =>
                onUpdateArrayItem(listKey, activeSelection.index, (cur) => {
                  const next = { ...cur };
                  if (v === undefined) delete next[f.name];
                  else next[f.name] = v;
                  return next;
                })
              }
              schema={schema}
              kind={kind}
              types={types}
              services={services}
              problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
              testId={`prop-field-${f.name}`}
            />
          ))}
        </div>
      </>
    );
  }

  // 4) Default: Block or Type body properties (all from the schema, so a newer fw's optional keys show too)
  const skip = activeMode === "symbol" ? BLOCK_TOP_HANDLED_KEYS : TYPE_TOP_HANDLED_KEYS;
  const bodyFields = schemaFieldsFor(schema, "spec", kind).filter((f) => !skip.has(f.name));
  return (
    <>
      <div className="se-props-head">
        <span>{activeMode === "symbol" ? `Block Properties (${kind})` : `Type Properties (${kind})`}</span>
        {jumpBtn}
      </div>
      <div className={bodyClass}>
        {bodyFields.map((f) => (
          <SchemaFieldControl
            key={`block/${kind}/${f.name}`}
            field={f}
            value={activeSpec[f.name]}
            onChange={(v) =>
              onUpdateSpec((prev) => {
                const next = { ...prev };
                if (v === undefined) delete next[f.name];
                else next[f.name] = v;
                return next;
              })
            }
            schema={schema}
            kind={kind}
            types={types}
            services={services}
            problems={problemsAtPath(problems, `/${f.name}`)}
            onNewType={
              activeMode === "symbol" && (f.name === "params" || f.name === "srv")
                ? () =>
                    onOpenSubViewForPin(
                      { scope: "block", propKey: f.name as "params" | "srv", label: `${kind}.${f.name}` },
                      f.name === "srv" ? "service" : "params",
                    )
                : undefined
            }
            testId={`prop-block-${f.name}`}
          />
        ))}
      </div>
    </>
  );
}
