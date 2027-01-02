// The right panel. For a block: the keys of the port, the handler or the block that is selected on the left. A struct is
// built on the left: here are the few keys that its tables leave out, and what fw makes of it.
// Security: 100% React JSX auto-escaping; zero unsafe DOM sinks; zero native popups.
import { Icon } from "../../shared/icons";
import type { FilePlugin } from "../shared/input_source";
import { filesInWords, prefixesFor } from "../shared/input_source";
import type { HandlerRow } from "../shared/spec_handlers";
import { fitHandlers, handlerPath, periodOf, triggerNames, withPeriod } from "../shared/spec_handlers";
import type { PortList, SpecSelection } from "../shared/spec_model";
import {
  createdTypeRef,
  formatDurationValue,
  PORT_LISTS,
  portNames,
  portSource,
  withErrorFunction,
} from "../shared/spec_model";
import type {
  SourcePos,
  SpecCheckResult,
  SpecHandlerItem,
  SpecProblem,
  SpecServiceRow,
  SpecTypeRow,
  SubViewTarget,
} from "../shared/spec_protocol";
import type { SchemaFieldDescriptor, SpecContext } from "../shared/spec_schema";
import { fitItem, itemFields, kindNote, kindsToMake, schemaFieldsFor, valueNote, withKey } from "../shared/spec_schema";
import { isSyncKind, syncGroups } from "../shared/spec_sync";
import { FieldShell, NameInput, SchemaFieldControl, SearchableSelect } from "./spec_widgets";

type Spec = Record<string, unknown>;

const PORT_TITLES: Record<PortList, string> = {
  inputs: "Input",
  outputs: "Output",
  resources: "Resource",
  calls: "Call",
  serves: "Serve",
};
export const PORT_LIST_OF = {
  input: "inputs",
  output: "outputs",
  resource: "resources",
  call: "calls",
  serve: "serves",
} as const;

// Drawn elsewhere: in the symbol, in the Handlers table, in the bar at the top
const BLOCK_ELSEWHERE = new Set(["fw_spec", "kind", "name", "file", "form", "handlers", ...Object.keys(PORT_LISTS)]);
const HANDLER_ELSEWHERE = new Set(["kind", "triggers", "period", "catchup", "uses", "emits", "call", "serve"]);
// On the left of a struct's page. A field's others (its unit, what it is, its key) are here.
const STRUCT_ELSEWHERE = new Set([
  "fw_spec",
  "kind",
  "name",
  "file",
  "namespace",
  "id",
  "fields",
  "groups",
  "wire",
  "adapter",
  "view",
  "cow",
  "tile",
  "store",
  "values",
  "constants",
  "request",
  "response",
  "function",
]);
const FIELD_ELSEWHERE = new Set(["name", "type", "default", "init", "min", "max", "group"]);

export interface SpecPropertyPanelProps {
  ctx: SpecContext;
  block: boolean; // or a struct
  selection: SpecSelection;
  rows: readonly HandlerRow[]; // of the Handlers table
  hintOf: (row: HandlerRow) => string | null;
  checked: SpecCheckResult | null;
  packageName: string;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  plugins: readonly FilePlugin[];
  problems: readonly SpecProblem[];
  readOnly: boolean;
  wherePos: SourcePos | null;
  onJumpToSource: (pos: SourcePos) => void;
  onSelect: (sel: SpecSelection) => void;
  onUpdateSpec: (updater: (prev: Spec) => Spec) => void;
  onRenamePort: (list: PortList, index: number, name: string) => void;
  onChangeHandler: (row: HandlerRow, change: (h: SpecHandlerItem) => SpecHandlerItem) => void;
  onSyncGroup: (port: string, group: number | null) => void; // its place in syncGroups; null: a new one
  onNewType: (target: SubViewTarget) => void;
}

// ---- What cannot be changed: as text ----

function Facts({ facts }: { facts: [string, string | undefined][] }) {
  return (
    <dl className="se-facts" data-testid="facts">
      {facts.map(
        ([key, value]) =>
          value && (
            <div key={key}>
              <dt>{key}</dt>
              <dd title={value}>{value}</dd>
            </div>
          ),
      )}
    </dl>
  );
}

function Panel({
  title,
  note,
  props,
  children,
}: {
  title: string;
  note?: string;
  props: SpecPropertyPanelProps;
  children?: React.ReactNode;
}) {
  const { selection, wherePos, readOnly, onJumpToSource, onSelect } = props;
  return (
    <>
      <div className="se-props-head">
        <span>{title}</span>
        <div className="se-banner-actions">
          {wherePos && (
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
          )}
          {selection.kind !== "block" && (
            <button type="button" className="se-btn se-btn-xs" onClick={() => onSelect({ kind: "block" })}>
              {props.block ? "Block" : props.ctx.kind}
            </button>
          )}
        </div>
      </div>
      <div className={`se-props-body${readOnly ? " se-readonly-body" : ""}`}>
        {note && <div className="se-props-note">{note}</div>}
        {children}
      </div>
    </>
  );
}

// ---- A block ----

// What gives an input its value: where that is no block, or a file as well as a block
function givenBy(port: Spec, types: readonly SpecTypeRow[], plugins: readonly FilePlugin[]): string | undefined {
  const source = portSource(port, types);
  if (source) return source.note;
  const files = port.role === "latest" ? prefixesFor((port.type as { id?: string } | undefined)?.id, plugins) : [];
  return files.length > 0 ? filesInWords(files) : undefined;
}

// Which group a sync input is in, by the handler that pairs it
function SyncGroupField({ port, path, props }: { port: string; path: string; props: SpecPropertyPanelProps }) {
  const { ctx, rows, problems, onSyncGroup } = props;
  const groups = syncGroups(ctx.spec);
  const at = groups.findIndex((g) => g.includes(port));
  const handlers = rows.filter((r) => r.handler.kind === "sync");
  const alone = groups[at]?.length === 1;
  return (
    <FieldShell
      label="sync group"
      clause="ON_SYNC"
      description="The inputs of a group are paired with each other. Each group has a handler of its own"
      path={`${path}/group`}
      problems={problems}
    >
      <SearchableSelect
        testId="prop-input-sync-group"
        value={String(at)}
        options={[
          ...groups.map((g, i) => ({
            value: String(i),
            label: g.join(", "),
            note: handlers.find((r) => r.handler.triggers?.join() === g.join())?.method,
          })),
          {
            value: "new",
            label: "A new group",
            note: "with a handler of its own; put the inputs it is paired with in it too",
            off: alone
              ? "It is the only input of its group already"
              : ctx.spec.form === "function"
                ? "A function has one sync group: several are a class's"
                : undefined,
          },
        ]}
        onChange={(v) => onSyncGroup(port, v === "new" ? null : Number(v))}
      />
    </FieldShell>
  );
}

function PortPanel({ list, index, props }: { list: PortList; index: number; props: SpecPropertyPanelProps }) {
  const { ctx, types, services, plugins, problems, onUpdateSpec, onRenamePort, onNewType } = props;
  const object = PORT_LISTS[list];
  const port = (ctx.spec[list] as Spec[] | undefined)?.[index];
  if (!port) return <BlockPanel {...props} />;
  const path = `/${list}/${index}`;
  const name = String(port.name ?? "");
  const change = (f: SchemaFieldDescriptor, value: unknown) =>
    onUpdateSpec((prev) => {
      const ports = [...(prev[list] as Spec[])];
      ports[index] = fitItem({ ...ctx, spec: prev }, object, withKey(ports[index]!, f.name, value)); // port is there
      return fitHandlers({ ...prev, [list]: ports });
    });
  // Which handlers may run without it is in their table
  const fields = itemFields(ctx, object, port).filter((f) => f.name !== "optional");
  const note = list === "inputs" ? givenBy(port, types, plugins) : undefined;
  return (
    <Panel title={`${PORT_TITLES[list]}: ${name}`} note={note} props={props}>
      {fields.map((f) => {
        const at = `${path}/${f.name}`;
        const testId = `prop-${object}-${f.name}`;
        if (f.name === "name")
          return (
            <FieldShell key={path} label="name" clause={f.clause} path={at} problems={problems}>
              <NameInput
                value={name}
                taken={portNames(ctx.spec).filter((n) => n !== name)}
                onChange={(next) => onRenamePort(list, index, next)}
                testId={testId}
              />
            </FieldShell>
          );
        const kinds = kindsToMake(f.takes);
        const target = { list, index, key: f.name as "type" | "srv", label: `${object} "${name}"`, kinds };
        return (
          <SchemaFieldControl
            key={at}
            ctx={ctx}
            field={f}
            item={port}
            value={port[f.name]}
            onChange={(v) => change(f, v)}
            types={types}
            services={services}
            path={at}
            problems={problems}
            onNewType={f.widget === "type" && kinds.length > 0 ? () => onNewType(target) : undefined}
            testId={testId}
          />
        );
      })}
      {list === "inputs" && port.role === "sync" && <SyncGroupField port={name} path={path} props={props} />}
    </Panel>
  );
}

// How a group pairs: with one group it is the block's options that say it, unless its handler does already
const MATCH = ["sync_exact", "sync_slop"];
function matchesByOptions(spec: Spec, h: SpecHandlerItem): boolean {
  return h.kind === "sync" && syncGroups(spec).length < 2 && MATCH.every((key) => h[key] === undefined);
}

function HandlerPanel({ row, props }: { row: HandlerRow; props: SpecPropertyPanelProps }) {
  const { ctx, types, services, problems, hintOf, onSelect, onChangeHandler } = props;
  const h = row.handler;
  const path = handlerPath(row);
  const at = (key: string) => (path ? `${path}/${key}` : undefined);
  const own = row.own >= 0 ? h.method : undefined; // the name the spec gives it
  const change = (key: string, value: unknown) => onChangeHandler(row, (cur) => withKey(cur, key, value));
  const byOptions = matchesByOptions(ctx.spec, h);
  const fields = itemFields(ctx, "handler", h)
    .filter((f) => !HANDLER_ELSEWHERE.has(f.name) && !(byOptions && MATCH.includes(f.name)))
    // A function and operator() have no name of their own; a data handler's MAX_WAIT is its input's
    .filter(
      (f) => !(f.name === "method" && row.single) && !(f.name === "max_wait" && h.kind === "data" && !h.max_wait),
    );
  return (
    <Panel title={`Handler: ${row.method}`} note={valueNote(ctx.schema, "handler", "kind", h.kind)} props={props}>
      <Facts
        facts={[
          [
            "runs on",
            [h.kind, h.call ?? h.serve ?? (h.kind === "data" ? h.triggers?.[0] : "")].filter(Boolean).join(" "),
          ],
          ["period", h.kind === "period" ? formatDurationValue(periodOf(ctx.spec)?.period) : ""],
        ]}
      />
      {h.kind === "period" && (
        <button type="button" className="se-link-btn" onClick={() => onSelect({ kind: "block" })}>
          The period is the block&apos;s
        </button>
      )}
      {byOptions && (
        <button type="button" className="se-link-btn" onClick={() => onSelect({ kind: "block" })}>
          How it pairs is in the block&apos;s options
        </button>
      )}
      {isSyncKind(h.kind) && (
        <FieldShell
          label="inputs"
          description="Each of them says which group it is in"
          path={at("triggers")}
          problems={problems}
        >
          <span data-testid="prop-handler-inputs">{h.triggers?.join(", ")}</span>
        </FieldShell>
      )}
      {h.kind === "emergency" && (
        <FieldShell label="trigger" path={at("triggers")} problems={problems}>
          <SearchableSelect
            testId="prop-handler-trigger"
            value={h.triggers?.[0] ?? ""}
            options={triggerNames(ctx.spec).map((n) => ({ value: n, label: n }))}
            placeholder="— choose —"
            onChange={(v) => change("triggers", [v])}
          />
        </FieldShell>
      )}
      {fields.map((f) =>
        f.name === "method" ? (
          <FieldShell
            key={`${row.key}/method`}
            label="method"
            description={hintOf(row) ?? undefined}
            path={at("method")}
            problems={problems}
          >
            <NameInput
              value={own ?? ""}
              onChange={(name) => change("method", name)}
              onClear={() => change("method", undefined)}
              placeholder={own ? "left empty, fw names it" : row.method}
              testId="prop-handler-method"
            />
          </FieldShell>
        ) : (
          <SchemaFieldControl
            key={`${row.key}/${f.name}`}
            ctx={ctx}
            field={f}
            value={h[f.name]}
            onChange={(v) => change(f.name, v)}
            types={types}
            services={services}
            path={at(f.name)}
            problems={problems}
            testId={`prop-handler-${f.name}`}
          />
        ),
      )}
    </Panel>
  );
}

// What a kind has to be told outside the block editor
const TOPICS_IN_GRAPH = "The topic of each port is chosen on the block in a graph.";
const SERVICE_IN_GRAPH = "The service's name is chosen on the block in a graph.";
const KIND_HINTS: Record<string, string> = {
  mcap_driver: "Its recording and the topic of each output are chosen on the block in a graph.",
  ros_input: TOPICS_IN_GRAPH,
  ros_output: TOPICS_IN_GRAPH,
  ros_service_in: SERVICE_IN_GRAPH,
  ros_service_out: SERVICE_IN_GRAPH,
};

// Of the block itself: none for a kind that is all in its ports
export function blockFields(ctx: SpecContext): SchemaFieldDescriptor[] {
  return itemFields(ctx, "spec", ctx.spec).filter((f) => !BLOCK_ELSEWHERE.has(f.name));
}

function BlockPanel(props: SpecPropertyPanelProps) {
  const { ctx, types, services, problems, onUpdateSpec, onNewType } = props;
  const { spec, kind } = ctx;
  return (
    <Panel title={kind} note={kindNote(ctx.schema, kind)} props={props}>
      {KIND_HINTS[kind] && <div className="se-props-note">{KIND_HINTS[kind]}</div>}
      {blockFields(ctx).map((f) => {
        const testId = `prop-block-${f.name}`;
        if (f.name === "on_error")
          return (
            <FieldShell key={f.name} label={f.name} clause={f.clause} path="/on_error" problems={problems}>
              <label className="se-check-label">
                <input
                  type="checkbox"
                  data-testid={testId}
                  checked={Boolean(spec.on_error)}
                  onChange={(e) => onUpdateSpec((prev) => withErrorFunction(prev, e.target.checked))}
                />
                <span>{f.description}</span>
              </label>
            </FieldShell>
          );
        const period = f.name === "period";
        const target: SubViewTarget = {
          list: null,
          key: "params",
          label: `${kind}.params`,
          kinds: kindsToMake(f.takes),
        };
        return (
          <SchemaFieldControl
            key={`${kind}/${f.name}`}
            ctx={ctx}
            field={f}
            value={period ? periodOf(spec) : spec[f.name]}
            onChange={(v) =>
              onUpdateSpec((prev) => (period ? withPeriod(prev, v as Spec | undefined) : withKey(prev, f.name, v)))
            }
            types={types}
            services={services}
            path={`/${f.name}`}
            problems={problems}
            onNewType={f.name === "params" ? () => onNewType(target) : undefined}
            testId={testId}
          />
        );
      })}
    </Panel>
  );
}

// ---- A struct ----

const FIELD_LISTS = { field: "fields", request: "request", response: "response" } as const;

function StructPanel(props: SpecPropertyPanelProps) {
  const { ctx, selection, checked, packageName, types, services, problems, onUpdateSpec } = props;
  const { spec, kind, schema } = ctx;
  const list = selection.kind in FIELD_LISTS ? FIELD_LISTS[selection.kind as keyof typeof FIELD_LISTS] : null;
  const index = "index" in selection ? selection.index : -1;
  const field = list ? (spec[list] as Spec[] | undefined)?.[index] : undefined;
  // A FW_HARDWARE field always has a unit: it is a column of the table
  const more = schemaFieldsFor(schema, "field", kind).filter(
    (f) => !FIELD_ELSEWHERE.has(f.name) && !(kind === "hardware" && f.name === "unit"),
  );
  const control = (f: SchemaFieldDescriptor, item: Spec, path: string, what: string, change: (v: unknown) => void) => (
    <SchemaFieldControl
      key={`${path}/${f.name}`}
      ctx={ctx}
      field={f}
      value={item[f.name]}
      onChange={change}
      types={types}
      services={services}
      path={`${path}/${f.name}`}
      problems={problems}
      testId={`prop-${what}-${f.name}`}
    />
  );
  if (list && field && more.length > 0)
    return (
      <Panel title={`Field: ${String(field.name)}`} props={props}>
        {more.map((f) =>
          control(f, field, `/${list}/${index}`, "field", (v) =>
            onUpdateSpec((prev) => ({
              ...prev,
              [list]: (prev[list] as Spec[]).map((x, i) => (i === index ? withKey(x, f.name, v) : x)),
            })),
          ),
        )}
      </Panel>
    );
  const ref = createdTypeRef(spec, packageName);
  const cpp = (ref?.cpp ?? ref?.id)?.replaceAll("/", "::");
  return (
    <Panel title={kind} note={kindNote(schema, kind)} props={props}>
      <Facts
        facts={[
          ["type ID", ref?.id],
          ["C++", cpp === ref?.id ? undefined : cpp],
          ["file", checked?.spec?.file as string | undefined],
        ]}
      />
      {schemaFieldsFor(schema, "spec", kind)
        .filter((f) => !STRUCT_ELSEWHERE.has(f.name))
        .map((f) => control(f, spec, "", "block", (v) => onUpdateSpec((prev) => withKey(prev, f.name, v))))}
    </Panel>
  );
}

export function SpecPropertyPanel(props: SpecPropertyPanelProps) {
  const { selection, rows } = props;
  if (!props.block) return <StructPanel {...props} />;
  if (selection.kind in PORT_LIST_OF && "index" in selection)
    return (
      <PortPanel
        list={PORT_LIST_OF[selection.kind as keyof typeof PORT_LIST_OF]}
        index={selection.index}
        props={props}
      />
    );
  const row = selection.kind === "handler" && rows.find((r) => r.key === selection.key);
  return row ? <HandlerPanel row={row} props={props} /> : <BlockPanel {...props} />;
}
