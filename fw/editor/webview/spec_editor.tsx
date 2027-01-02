// Symbol Editor & Type Editor Webview.
// Pure React JSX auto-escaping, strict CSP, zero unsafe DOM sinks, zero native browser popups.
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { Icon } from "../../shared/icons";
import { PageGuard, tellPageErrors } from "../../shared/page_guard";
import type { FilePlugin } from "../shared/input_source";
import { computeExplicitRenames, stampOriginalNames } from "../shared/spec_edit_model";
import type { HandlerRow, HandlerTable } from "../shared/spec_handlers";
import {
  addHandler,
  asFunction,
  backToOperator,
  bringsHandler,
  changeHandler,
  fitHandlers,
  handlerKeyAt,
  handlerRows,
  handlersToAdd,
  handlerTable,
  operatorHint,
  optionalToUses,
  periodOf,
  removeHandler,
  renameInHandlers,
  renameInTable,
  toggleCell,
  toSyncGroup,
  withFileHandlers,
} from "../shared/spec_handlers";
import { forgetKinds, leftByKind, switchSpecKind } from "../shared/spec_kind_change";
import type { PortList, SpecSelection } from "../shared/spec_model";
import {
  cleanupSpecForSend,
  createdTypeRef,
  defaultSpecForKind,
  formatDurationValue,
  highestSeverity,
  moveItem,
  nearestPath,
  newPort,
  nextPortName,
  portNames,
  portSource,
  problemsAtPath,
  selectionFromPointer,
  TYPE_EDITOR_KINDS,
  typeRowOf,
  withName,
} from "../shared/spec_model";
import type {
  FileDiffPreviewMsg,
  FromSpecWebview,
  RobotHardwareCandidate,
  SourcePos,
  SpecApplyResult,
  SpecCheckResult,
  SpecDerived,
  SpecEditorMode,
  SpecKind,
  SpecProbe,
  SpecProblem,
  SpecScaffoldResult,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
  SubViewTarget,
  ToSpecWebview,
} from "../shared/spec_protocol";
import { BLOCK_KIND_GROUPS } from "../shared/spec_protocol";
import type { SpecContext } from "../shared/spec_schema";
import { canInclude, handlerKinds, kindApplies, kindNote, ownFirst, valueNote } from "../shared/spec_schema";
import { syncGroups } from "../shared/spec_sync";
import { TYPE_TAG_LABEL } from "../shared/type_tags";
import { SourceMark } from "./source_mark";
import type { TableColumn } from "./spec_handlers_table";
import { HandlersTable } from "./spec_handlers_table";
import { blockFields, PORT_LIST_OF, SpecPropertyPanel } from "./spec_property_panel";
import { TypeEditorStage } from "./spec_type_view";
import { InputPinIcon, OutputPinIcon, RereadTypes, SearchableSelect } from "./spec_widgets";
import "./spec_editor.css";

interface VsCodeApi {
  postMessage(msg: FromSpecWebview): void;
  setState(state: { tab?: string }): void;
}
declare function acquireVsCodeApi(): VsCodeApi;
const vscodeApi: VsCodeApi = acquireVsCodeApi();
// Which tab this is, for VS Code to say when it gives the tab back with the window. What the tab holds the extension
// keeps (the draft messages).
vscodeApi.setState({ tab: document.body.dataset.tab });

// ---- Test probe executor (active only where body has data-probe: src/testing.ts) ----

async function runSpecProbe(probe: SpecProbe): Promise<unknown> {
  if (probe.action === "breakPolicy") {
    const style = document.createElement("style");
    style.textContent = "body { margin: 0; }";
    document.head.appendChild(style);
    return true;
  }
  const all = document.querySelectorAll<HTMLElement>(probe.selector);
  const first = all[0];
  switch (probe.action) {
    case "count":
      return all.length;
    case "text":
      return first?.textContent ?? null;
    case "texts":
      return Array.from(all, (e) => e.textContent ?? "");
    case "attr":
      return first?.getAttribute(probe.name) ?? null;
    case "attrs":
      return Array.from(all, (e) => e.getAttribute(probe.name));
    case "value":
      if (first?.hasAttribute("data-searchable-select")) return first.getAttribute("data-value") ?? "";
      return first && "value" in first ? (first as HTMLInputElement).value : null;
    case "checked":
      return first && "checked" in first ? (first as HTMLInputElement).checked : null;
    case "disabled":
      return first && "disabled" in first ? (first as HTMLButtonElement).disabled : null;
    case "focused":
      return first?.contains(document.activeElement) ?? null;
    case "width":
      return first?.offsetWidth ?? null;
    case "height":
      return first?.offsetHeight ?? null;
    case "overflow":
      return first ? first.scrollWidth - first.clientWidth : null;
    case "click": {
      if (!first) return false;
      first.click();
      return true;
    }
    case "input": {
      if (!first) return false;
      const proto = first instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
      const setter = Object.getOwnPropertyDescriptor(proto, "value")?.set;
      if (!setter) return false;
      setter.call(first, probe.value);
      first.dispatchEvent(new Event("input", { bubbles: true }));
      return true;
    }
    case "leave": {
      // As React hears it: a page without the window's focus gets no event of its own
      first?.dispatchEvent(new FocusEvent("focusout", { bubbles: true }));
      return Boolean(first);
    }
    case "select": {
      if (!first) return false;
      if (first.hasAttribute("data-searchable-select")) {
        first.dispatchEvent(new CustomEvent("fw-probe-select", { detail: { value: probe.value } }));
        return true;
      }
      const sel = first as HTMLSelectElement;
      const setter = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value")?.set;
      if (!setter) return false;
      setter.call(sel, probe.value);
      sel.dispatchEvent(new Event("change", { bubbles: true }));
      return true;
    }
  }
}

type Item = Record<string, unknown>;

function portsOf(spec: Item, list: PortList): Item[] {
  return Array.isArray(spec[list]) ? (spec[list] as Item[]) : [];
}
function withPort(spec: Item, list: PortList, index: number, change: Item): Item {
  return { ...spec, [list]: portsOf(spec, list).map((p, i) => (i === index ? { ...p, ...change } : p)) };
}

function applySubViewRef(parent: Item, target: SubViewTarget, ref: { id?: string; cpp?: string }): Item {
  return target.list ? withPort(parent, target.list, target.index, { [target.key]: ref }) : { ...parent, params: ref };
}

// A pin's mark of what its type is (hardware, params, message...): quiet dot + mono label instead of loud bordered chip.
function TypeTagChip({ row }: { row: SpecTypeRow | undefined }) {
  if (!row?.tag) return null;
  const l = TYPE_TAG_LABEL[row.tag];
  return (
    <span className={`se-tag-label se-tag-${row.tag}`} title={l.title}>
      <span className="se-tag-dot" />
      <span>{l.short}</span>
    </span>
  );
}
function tagClass(row: SpecTypeRow | undefined): string {
  return row?.tag ? ` se-tagged se-tag-${row.tag}` : "";
}

// One of the block's settings in the middle of the symbol. One whose type is in the project opens its header on a
// double-click, as a file on the canvas does.
function CoreCard({
  label,
  value,
  row,
  onOpen,
}: {
  label: string;
  value: string;
  row?: SpecTypeRow;
  onOpen?: () => void;
}) {
  return (
    <div
      className={`se-core-item${tagClass(row)}${onOpen ? " se-core-link" : ""}`}
      title={onOpen ? `${value}\nDouble-click to open ${row?.file ?? "its file"}` : value}
      onDoubleClick={
        onOpen
          ? (e) => {
              e.stopPropagation();
              onOpen();
            }
          : undefined
      }
    >
      <span className="se-core-key">{label}</span>
      <span className="se-core-value">{value}</span>
      {onOpen && (
        <span className="se-core-open">
          <Icon name="externalLink" size={12} />
        </span>
      )}
    </div>
  );
}

function shortTypeLabel(t: unknown): string {
  const obj = (t ?? {}) as { id?: string; cpp?: string };
  return obj.id || obj.cpp || "—";
}

// What the block itself is told: chosen in the right panel
function Core({ ctx, types }: { ctx: SpecContext; types: readonly SpecTypeRow[] }) {
  const { spec } = ctx;
  const period = periodOf(spec);
  const params = typeRowOf(spec.params, types);
  const file = params?.file;
  const cards = [
    period && <CoreCard key="period" label="period" value={formatDurationValue(period.period)} />,
    spec.params !== undefined && (
      <CoreCard
        key="params"
        label="params"
        value={shortTypeLabel(spec.params)}
        row={params}
        onOpen={file ? () => vscodeApi.postMessage({ type: "openFile", file }) : undefined}
      />
    ),
    Boolean(spec.prefix) && <CoreCard key="prefix" label="prefix" value={`${String(spec.prefix)}://`} />,
    Boolean(spec.one_instance) && <CoreCard key="one" label="instance" value="ONE_INSTANCE" />,
    spec.srv !== undefined && <CoreCard key="srv" label="srv" value={shortTypeLabel(spec.srv)} />,
    Boolean(spec.on_error) && <CoreCard key="on_error" label="on_error" value={String(spec.on_error)} />,
  ].filter(Boolean);
  if (cards.length > 0 || blockFields(ctx).length === 0) return <>{cards}</>;
  return <span className="se-core-empty">Click to edit block properties</span>;
}

const SELECTION_OF = {
  inputs: "input",
  outputs: "output",
  resources: "resource",
  calls: "call",
  serves: "serve",
} as const;
const NEW_PORT = { inputs: "in", outputs: "out", resources: "res", calls: "call", serves: "serve" } as const;
const COLUMNS: { list: PortList; group: TableColumn["group"] }[] = [
  { list: "inputs", group: "in" },
  { list: "resources", group: "res" },
  { list: "calls", group: "call" },
  { list: "serves", group: "srv" },
  { list: "outputs", group: "out" },
];

// Where each part of the spec is in the source. A handler goes by what starts it: its place in the list changes with the
// others'.
function whereByKey(spec: Item, where: Record<string, SourcePos>): Record<string, SourcePos> {
  return Object.fromEntries(
    Object.entries(where).map(([path, pos]) => {
      const at = /^\/handlers\/(\d+)$/.exec(path);
      const key = at && handlerKeyAt(spec, Number(at[1]));
      return [key ? `handler:${key}` : path, pos];
    }),
  );
}
function whereOf(sel: SpecSelection, where: Record<string, SourcePos>): SourcePos | null {
  const list: Record<string, string> = { ...PORT_LIST_OF, field: "fields", group: "groups", constant: "constants" };
  const at = "index" in sel ? `/${list[sel.kind] ?? sel.kind}/${sel.index}` : "key" in sel ? `handler:${sel.key}` : "";
  return where[at] ?? where[""] ?? null;
}

// The keys go to the control that a problem is of (data-path: FieldShell, FieldCell), and it comes into sight
function focusControl(problem: string) {
  const fields = Array.from(document.querySelectorAll<HTMLElement>("[data-path]"));
  const at = nearestPath(
    fields.map((e) => e.dataset.path ?? ""),
    problem,
  );
  const field = at === undefined ? undefined : fields.find((e) => e.dataset.path === at);
  field?.scrollIntoView({ block: "nearest" });
  field?.querySelector<HTMLElement>("input, select, textarea, button")?.focus({ preventScroll: true });
}
const askForTypes = () => vscodeApi.postMessage({ type: "refreshTypes" });
// What is as it was stays the same object: nothing that is drawn of it is drawn again
function unlessSame<T>(now: T): (was: T) => T {
  return (was) => (JSON.stringify(was) === JSON.stringify(now) ? was : now);
}

// ---- The symbol: the block's ports around it ----

interface PortActions {
  selection: SpecSelection;
  problems: readonly SpecProblem[];
  onAdd: (list: PortList) => void;
  onMove: (list: PortList, index: number, delta: -1 | 1) => void;
  onRemove: (list: PortList, index: number) => void;
  onSelect: (sel: SpecSelection) => void;
}

function Severity({ problems, path }: { problems: readonly SpecProblem[]; path: string }) {
  const sev = highestSeverity(problemsAtPath(problems, path));
  return sev && <span className={`se-dot se-dot-${sev}`} />;
}

const SIDES = {
  inputs: { title: "Inputs", word: "input", testId: "in" },
  outputs: { title: "Outputs", word: "output", testId: "out" },
} as const;

// group: the inputs of its sync group, where the block has several
function marksOf(port: Item, group?: readonly string[]): string {
  const others = group?.filter((name) => name !== port.name) ?? [];
  return [
    typeof port.role === "string" ? port.role : "",
    others.length > 0 ? `with ${others.join(", ")}` : "",
    port.watchdog !== undefined ? "wd" : "",
    port.queue !== undefined ? "q" : "",
    port.init !== undefined ? "init" : "",
    port.optional ? "opt" : "",
    port.coalesce ? "coal" : "",
    port.device ? "dev" : "",
    port.stream !== undefined ? `stream:${String(port.stream)}` : "",
    port.guaranteed ? "guar" : "",
  ]
    .filter(Boolean)
    .map((mark) => ` · ${mark}`)
    .join("");
}

function Pins({
  list,
  ports,
  types,
  selection,
  problems,
  onAdd,
  onMove,
  onRemove,
  onSelect,
  groups,
}: PortActions & {
  list: "inputs" | "outputs";
  ports: readonly Item[];
  types: readonly SpecTypeRow[];
  groups?: readonly string[][]; // the block's sync groups, where there are several
}) {
  const { title, word, testId } = SIDES[list];
  const button = (
    label: string,
    icon: "arrowUp" | "arrowDown" | "x",
    onClick: () => void,
    off = false,
    id?: string,
  ) => (
    <button
      type="button"
      className="se-btn se-btn-icon se-btn-ghost"
      disabled={off}
      title={label}
      aria-label={label}
      data-testid={id}
      onClick={onClick}
    >
      <Icon name={icon} size={12} />
    </button>
  );
  return (
    <div className={`se-pin-col se-pin-col-${testId}`}>
      <div className="se-col-title">
        <span>
          {title} ({ports.length})
        </span>
        <button type="button" className="se-btn se-btn-xs" data-testid={`add-${word}`} onClick={() => onAdd(list)}>
          + {word === "input" ? "Input" : "Output"}
        </button>
      </div>
      {ports.length === 0 && <div className="se-muted">No {title.toLowerCase()}</div>}
      {ports.map((port, index) => {
        const row = typeRowOf(port.type, types);
        const source = list === "inputs" ? portSource(port, types) : null;
        const isSel = selection.kind === word && selection.index === index;
        return (
          <div
            key={index}
            className={`se-pin-row se-pin-row-${testId} ${isSel ? "selected" : ""}${tagClass(row)}`}
            data-testid={`pin-${testId}-${index}`}
            onClick={() => onSelect({ kind: word, index })}
          >
            {list === "inputs" ? (
              <InputPinIcon role={typeof port.role === "string" ? port.role : undefined} />
            ) : (
              <OutputPinIcon device={Boolean(port.device)} />
            )}
            <div className="se-pin-info">
              <div className="se-pin-name-line">
                <Severity problems={problems} path={`/${list}/${index}`} />
                <span>{String(port.name ?? "")}</span>
                {source ? <SourceMark source={source} /> : <TypeTagChip row={row} />}
              </div>
              <div className="se-pin-type">
                {shortTypeLabel(port.type)}
                {marksOf(port, port.role === "sync" ? groups?.find((g) => g.includes(String(port.name))) : undefined)}
              </div>
            </div>
            <div className="se-pin-controls" onClick={(e) => e.stopPropagation()}>
              {button("Move up", "arrowUp", () => onMove(list, index, -1), index === 0)}
              {button("Move down", "arrowDown", () => onMove(list, index, 1), index === ports.length - 1)}
              {button(`Remove ${word}`, "x", () => onRemove(list, index), false, `remove-${word}-${index}`)}
            </div>
          </div>
        );
      })}
    </div>
  );
}

const STRIP_LISTS = ["resources", "calls", "serves"] as const;
const STRIP = {
  resources: { title: "Resources", word: "resource", testId: "res" },
  calls: { title: "Calls", word: "call", testId: "call" },
  serves: { title: "Serves", word: "serve", testId: "serve" },
} as const;

function StripGroup({
  list,
  ports,
  selection,
  problems,
  onAdd,
  onRemove,
  onSelect,
}: PortActions & { list: keyof typeof STRIP; ports: readonly Item[] }) {
  const { title, word, testId } = STRIP[list];
  return (
    <div className="se-periph-group">
      <span className="se-periph-label">{title}</span>
      {ports.map((port, index) => (
        <span
          key={index}
          className={`se-periph-chip ${selection.kind === word && selection.index === index ? "selected" : ""}`}
          data-testid={`periph-${testId}-${index}`}
          onClick={() => onSelect({ kind: word, index })}
        >
          <Severity problems={problems} path={`/${list}/${index}`} />
          <span>{String(port.name ?? "")}</span>
          {typeof port.access === "string" && <span className="se-chip">{port.access}</span>}
          {Boolean(port.nonblocking) && <span className="se-chip">NB</span>}
          <button
            type="button"
            className="se-btn se-btn-icon se-btn-ghost"
            aria-label={`Remove ${word}`}
            onClick={(e) => {
              e.stopPropagation();
              onRemove(list, index);
            }}
          >
            <Icon name="x" size={12} />
          </button>
        </span>
      ))}
      <button type="button" className="se-btn se-btn-xs" data-testid={`add-${word}`} onClick={() => onAdd(list)}>
        + {title.slice(0, -1)}
      </button>
    </div>
  );
}

function App() {
  const [mode, setMode] = useState<SpecEditorMode>("symbol");
  const [schema, setSchema] = useState<SpecSchema | null>(null);
  const [spec, setSpec] = useState<Record<string, unknown> | null>(null);
  const [saved, setSaved] = useState<Record<string, unknown> | null>(null); // as it was given or created: another is in no file
  const [allTypes, setTypes] = useState<SpecTypeRow[]>([]);
  const [allServices, setServices] = useState<SpecServiceRow[]>([]);
  const [plugins, setPlugins] = useState<FilePlugin[]>([]);
  const [packageName, setPackageName] = useState("");
  const [newerMinor, setNewerMinor] = useState(false);
  const [robotHardware, setRobotHardware] = useState<RobotHardwareCandidate[]>([]);
  const [fatalError, setFatalError] = useState<string | null>(null);
  const [actionError, setActionError] = useState<string | null>(null);

  // Edit mode & read-only fallback state
  const [editMode, setEditMode] = useState(false);
  const [editTarget, setEditTarget] = useState<string | null>(null);
  const [sourceFile, setSourceFile] = useState<string | null>(null);
  const [sourceLine, setSourceLine] = useState<number>(1);
  const [whereMap, setWhereMap] = useState<Record<string, SourcePos>>({});
  const [readOnly, setReadOnly] = useState(false);
  const [readOnlyReason, setReadOnlyReason] = useState<string | null>(null);
  const [fromManifest, setFromManifest] = useState(false);
  const [externalChangeFile, setExternalChangeFile] = useState<string | null>(null);
  const [applyPlan, setApplyPlan] = useState<SpecApplyResult | null>(null);
  const [applyDiffs, setApplyDiffs] = useState<FileDiffPreviewMsg[]>([]);
  const [applyPreviewError, setApplyPreviewError] = useState<string | null>(null);
  const [applying, setApplying] = useState(false);
  const [appliedInfo, setAppliedInfo] = useState<{ edited: string[]; created: string[]; plan: SpecApplyResult } | null>(
    null,
  );
  const [activeDiffFile, setActiveDiffFile] = useState<string>("");

  // Inline "New type…" sub-view pushed from a Symbol Editor pin
  const [subViewTarget, setSubViewTarget] = useState<SubViewTarget | null>(null);
  const [subViewSpec, setSubViewSpec] = useState<Record<string, unknown> | null>(null);
  const [subViewStart, setSubViewStart] = useState<Record<string, unknown> | null>(null);
  const [subViewSelection, setSubViewSelection] = useState<SpecSelection>({ kind: "block" });

  const [checkResult, setCheckResult] = useState<SpecCheckResult | null>(null);
  // Of fw's last answer that had them: what it says of the block stays there while a check finds an error
  const [known, setKnown] = useState<{ table: HandlerTable; derived: SpecDerived } | null>(null);
  const [checkError, setCheckError] = useState<string | null>(null);
  const [checking, setChecking] = useState(false);
  const [creating, setCreating] = useState(false);
  const [created, setCreated] = useState<SpecScaffoldResult | null>(null);
  const [paramsYamlCreated, setParamsYamlCreated] = useState<string | null>(null);

  const [selection, setSelection] = useState<SpecSelection>({ kind: "block" });
  const [goTo, setGoTo] = useState<{ problem: string } | null>(null); // the path of the one that was clicked last
  const [leftSeen, setLeftSeen] = useState(false); // what the last change of kind left out: dismissed
  const [bottomTab, setBottomTab] = useState<"problems" | "preview" | "diff" | "build">("preview");
  const [activePreviewFile, setActivePreviewFile] = useState<string>("");

  const seqRef = useRef(0); // of the last check asked for: 0 is the one that comes with a spec from the extension
  const debounceRef = useRef<number | undefined>(undefined);
  const initializedRef = useRef(false);
  const schemaRef = useRef<SpecSchema | null>(null);
  const specRef = useRef<Record<string, unknown> | null>(null);
  const sentRef = useRef<Record<string, unknown> | null>(null); // the spec that Create sent
  const packageNameRef = useRef("");
  const subViewTargetRef = useRef<SubViewTarget | null>(null);
  const editModeRef = useRef(false);
  const readOnlyRef = useRef(false);

  useEffect(() => {
    schemaRef.current = schema;
  }, [schema]);
  useEffect(() => {
    specRef.current = spec;
  }, [spec]);
  useEffect(() => {
    packageNameRef.current = packageName;
  }, [packageName]);
  useEffect(() => {
    subViewTargetRef.current = subViewTarget;
  }, [subViewTarget]);
  useEffect(() => {
    editModeRef.current = editMode;
  }, [editMode]);
  useEffect(() => {
    readOnlyRef.current = readOnly;
  }, [readOnly]);

  // Once what it is of is selected, and drawn
  useEffect(() => {
    if (goTo) focusControl(goTo.problem);
  }, [goTo]);

  // What is here and in no file goes with this page: the extension keeps it
  useEffect(() => {
    if (!saved || !spec) return;
    const newType =
      subViewTarget && subViewSpec !== subViewStart ? { target: subViewTarget, spec: subViewSpec! } : null;
    const draft = spec !== saved || newType ? { spec, ...(newType && { newType }) } : null;
    vscodeApi.postMessage({ type: "draft", draft });
  }, [saved, spec, subViewTarget, subViewSpec, subViewStart]);

  // The extension has given another spec, and checks it itself
  const startOver = useCallback(() => {
    if (debounceRef.current !== undefined) window.clearTimeout(debounceRef.current);
    seqRef.current = 0;
  }, []);

  const scheduleCheck = useCallback(
    (nextSpec: Record<string, unknown>, currentSchema: SpecSchema | null, isSubView = false) => {
      if (!currentSchema) return;
      if (readOnlyRef.current && !isSubView) return;
      if (debounceRef.current !== undefined) window.clearTimeout(debounceRef.current);
      setChecking(true);
      setActionError(null);
      const seq = ++seqRef.current;
      const cleaned = cleanupSpecForSend(nextSpec, currentSchema);
      const renames = editModeRef.current && !isSubView ? computeExplicitRenames(nextSpec) : [];
      debounceRef.current = window.setTimeout(() => {
        vscodeApi.postMessage({ type: "check", seq, spec: cleaned, renames, subView: isSubView });
        if (editModeRef.current && !isSubView) {
          vscodeApi.postMessage({ type: "previewApply", seq, spec: cleaned, renames });
        }
      }, 90);
    },
    [],
  );

  useEffect(() => {
    const probing = document.body.hasAttribute("data-probe");
    const onCsp = (e: SecurityPolicyViolationEvent) => {
      vscodeApi.postMessage({
        type: "cspViolation",
        detail: `${e.violatedDirective}: ${e.blockedURI || "inline"}`,
      });
    };
    if (probing) {
      document.addEventListener("securitypolicyviolation", onCsp);
    }
    const onMessage = ({ data }: MessageEvent<ToSpecWebview>) => {
      if (data.type === "init") {
        const isEdit = Boolean(data.editMode);
        const isRo = Boolean(data.readOnly);
        const start = isEdit && !isRo ? stampOriginalNames(data.spec) : data.spec;
        const newType = data.draft?.newType;
        startOver();
        setKnown(null);
        setMode(data.mode);
        setSchema(data.schema);
        setSaved(start);
        setSpec(data.draft?.spec ?? start);
        setTypes(data.types);
        setServices(data.services);
        setPackageName(data.packageName);
        setNewerMinor(data.newerMinor);
        setRobotHardware(data.robotHardware ?? []);
        setEditMode(isEdit);
        setEditTarget(data.editTarget ?? null);
        setSourceFile(data.sourceFile ?? null);
        setSourceLine(data.sourceLine ?? 1);
        setWhereMap(whereByKey(data.spec, data.where ?? {}));
        setReadOnly(isRo);
        setReadOnlyReason(data.readOnlyReason ?? null);
        setFromManifest(Boolean(data.fromManifest));
        setExternalChangeFile(null);
        setApplyPlan(null);
        setApplyDiffs([]);
        setApplyPreviewError(null);
        setAppliedInfo(null);
        setFatalError(null);
        setSelection({ kind: "block" });
        setSubViewTarget(newType?.target ?? null);
        setSubViewSpec(newType?.spec ?? null);
        setSubViewStart(null);
        if (isEdit && !isRo) setBottomTab("diff");
        initializedRef.current = true;
        editModeRef.current = isEdit; // the check below goes by them
        readOnlyRef.current = isRo;
        if (data.draft) scheduleCheck(newType?.spec ?? data.draft.spec, data.schema, Boolean(newType));
      } else if (data.type === "reloaded") {
        const start = data.readOnly ? data.spec : stampOriginalNames(data.spec);
        startOver();
        setSaved(start);
        setSpec(start);
        setWhereMap(whereByKey(data.spec, data.where));
        setReadOnly(data.readOnly);
        setReadOnlyReason(data.readOnlyReason);
        setFromManifest(Boolean(data.fromManifest));
        setExternalChangeFile(null);
        setApplyPlan(null);
        setApplyDiffs([]);
        setApplyPreviewError(null);
        setAppliedInfo(null);
      } else if (data.type === "externalChange") {
        setExternalChangeFile(data.file);
      } else if (data.type === "checked") {
        if (data.seq !== seqRef.current) return; // the spec has changed since: the answer for that comes
        const { derived, spec: checked } = data.result ?? { derived: null, spec: null };
        const addable = schemaRef.current ? handlerKinds(schemaRef.current, String(checked?.kind)) : [];
        const table = handlerTable(derived, checked, addable);
        if (derived && table) setKnown({ table, derived });
        const moved = table && specRef.current && !subViewTargetRef.current && optionalToUses(specRef.current, table);
        if (moved) {
          const before = specRef.current;
          setSaved((was) => (was === before ? moved : was)); // no change of the user's
          setSpec(moved);
          scheduleCheck(moved, schemaRef.current);
          return; // what fw says of the spec as it was is not shown
        }
        setChecking(false);
        setCheckResult(data.result);
        setCheckError(data.error);
      } else if (data.type === "applyPreview") {
        if (data.seq !== seqRef.current) return;
        setApplyPlan(data.plan);
        setApplyDiffs(data.diffs);
        setApplyPreviewError(data.error);
      } else if (data.type === "applied") {
        setApplying(false);
        setActionError(null);
        setExternalChangeFile(null);
        const start = stampOriginalNames(data.spec);
        startOver();
        setSaved(start);
        setSpec(start);
        setWhereMap(whereByKey(data.spec, data.where));
        setApplyPlan(null);
        setApplyDiffs([]);
        setAppliedInfo({ edited: data.edited, created: data.created, plan: data.plan });
      } else if (data.type === "types") {
        setTypes(unlessSame(data.types));
        setServices(unlessSame(data.services));
      } else if (data.type === "plugins") {
        setPlugins(data.plugins);
      } else if (data.type === "created") {
        setCreating(false);
        setActionError(null);
        if (data.subView && subViewTargetRef.current) {
          const target = subViewTargetRef.current;
          const ref = createdTypeRef(data.spec, packageNameRef.current);
          setSubViewTarget(null);
          setSubViewSpec(null);
          setSubViewSelection({ kind: "block" });
          setCheckResult(null);
          setSpec((prev) => {
            if (!prev) return prev;
            const updated = ref ? applySubViewRef(prev, target, ref) : prev;
            scheduleCheck(updated, schemaRef.current, false);
            return updated;
          });
        } else {
          const sent = sentRef.current;
          const made = sent && forgetKinds(sent);
          setSaved(made);
          setSpec((now) => (now === sent ? made : now));
          setCreated(data.result);
          setParamsYamlCreated(null);
        }
      } else if (data.type === "paramsYamlCreated") {
        setParamsYamlCreated(data.file);
      } else if (data.type === "error") {
        setCreating(false);
        setApplying(false);
        setChecking(false);
        if (!initializedRef.current) setFatalError(data.message);
        else setActionError(data.message);
      } else if (data.type === "probe" && probing) {
        void runSpecProbe(data.probe).then((value) => {
          vscodeApi.postMessage({ type: "answer", id: data.id, value });
        });
      }
    };
    window.addEventListener("message", onMessage);
    vscodeApi.postMessage({ type: "ready" });
    return () => {
      window.removeEventListener("message", onMessage);
      if (probing) document.removeEventListener("securitypolicyviolation", onCsp);
      if (debounceRef.current !== undefined) window.clearTimeout(debounceRef.current);
    };
  }, [scheduleCheck, startOver]);

  // For the menus
  const types = useMemo(() => ownFirst(allTypes.filter(canInclude), packageName), [allTypes, packageName]);
  const services = useMemo(() => ownFirst(allServices, packageName), [allServices, packageName]);
  const inSubView = subViewTarget !== null && subViewSpec !== null;
  const activeMode: SpecEditorMode = inSubView ? "type" : mode;
  const activeSpec = inSubView ? subViewSpec : spec;
  const activeSelection = inSubView ? subViewSelection : selection;
  const setActiveSelection = inSubView ? setSubViewSelection : setSelection;
  const isReadOnlyActive = readOnly && !inSubView;

  const updateActiveSpec = useCallback(
    (updater: (prev: Record<string, unknown>) => Record<string, unknown>) => {
      if (readOnly && !inSubView) return;
      if (inSubView) {
        setSubViewSpec((prev) => {
          if (!prev) return prev;
          const next = updater(prev);
          scheduleCheck(next, schema, true);
          return next;
        });
      } else {
        setAppliedInfo(null);
        setSpec((prev) => {
          if (!prev) return prev;
          const changed = updater(prev);
          // The handlers of a file are its own: only a new block's go back to fw
          const next = editMode && saved ? withFileHandlers(changed, saved) : backToOperator(prev, changed);
          scheduleCheck(next, schema, false);
          return next;
        });
      }
    },
    [inSubView, readOnly, editMode, saved, schema, scheduleCheck],
  );

  const openSubView = (target: SubViewTarget) => {
    const [kind] = target.kinds;
    if (kind === undefined) return; // offered only with a kind to make
    const starter = defaultSpecForKind(kind);
    setSubViewTarget(target);
    setSubViewSpec(starter);
    setSubViewStart(starter);
    setSubViewSelection({ kind: "block" });
    setCheckResult(null);
    scheduleCheck(starter, schema, true);
  };
  const cancelSubView = () => {
    setSubViewTarget(null);
    setSubViewSpec(null);
    setSubViewSelection({ kind: "block" });
    setCheckResult(null);
    if (spec) scheduleCheck(spec, schema, false);
  };

  const problems: SpecProblem[] = useMemo(() => {
    const base = checkResult?.problems ?? [];
    if (!editMode || inSubView || !applyPlan?.problems.length) return base;
    const seen = new Set(base.map((p) => `${p.severity}|${p.path}|${p.message}`));
    const merged = [...base];
    for (const p of applyPlan.problems) {
      const k = `${p.severity}|${p.path}|${p.message}`;
      if (!seen.has(k)) {
        seen.add(k);
        merged.push(p);
      }
    }
    return merged;
  }, [checkResult, applyPlan, editMode, inSubView]);

  const derived = checkResult?.derived ?? null;
  const errors = useMemo(() => problems.filter((p) => p.severity === "error"), [problems]);
  const warnings = useMemo(() => problems.filter((p) => p.severity === "warning"), [problems]);
  const effectiveLevel = !inSubView && editMode ? (applyPlan?.level ?? checkResult?.level ?? "auto") : "auto";
  const effectiveTodos = useMemo(() => {
    if (!editMode || inSubView) return [];
    if (applyPlan && applyPlan.todo.length > 0) return applyPlan.todo;
    return checkResult?.todo ?? [];
  }, [editMode, inSubView, applyPlan, checkResult]);
  const pendingRenames = useMemo(
    () => (editMode && !inSubView && spec ? computeExplicitRenames(spec) : []),
    [editMode, inSubView, spec],
  );
  const hasErrors = errors.length > 0 || checkError !== null || effectiveLevel === "refused";
  const hasEditChanges =
    applyDiffs.length > 0 || (applyPlan ? applyPlan.edits.length + applyPlan.creates.length > 0 : false);

  const previewFiles = useMemo(() => Object.entries(derived?.files ?? {}), [derived]);
  useEffect(() => {
    const [first] = previewFiles;
    if (first && !previewFiles.some(([f]) => f === activePreviewFile)) {
      setActivePreviewFile(first[0]);
    }
  }, [previewFiles, activePreviewFile]);
  useEffect(() => {
    const [first] = applyDiffs;
    if (first && !applyDiffs.some((d) => d.file === activeDiffFile)) {
      setActiveDiffFile(first.file);
    }
  }, [applyDiffs, activeDiffFile]);

  if (fatalError) {
    return (
      <div className="se-root">
        <div className="se-banner se-banner-error" data-testid="fatal-error">
          <span>{fatalError}</span>
        </div>
      </div>
    );
  }

  if (!schema || !activeSpec) {
    return (
      <div className="se-root">
        <div className="se-banner se-banner-info">Loading fw spec schema…</div>
      </div>
    );
  }

  const kind = String(activeSpec.kind ?? (activeMode === "symbol" ? "algorithm" : "type")) as SpecKind;
  const name = String(activeSpec.name ?? "");
  const isBlock = activeMode === "symbol";
  const ctx: SpecContext = { schema, kind, spec: activeSpec, derived: isBlock ? (known?.derived ?? null) : derived };
  const has = (key: string) => kindApplies(schema, key, kind);

  const form = activeSpec.form === "class" ? "class" : (ctx.derived?.form?.value ?? "function");
  const forcedBy = ctx.derived?.form?.forced_by ?? null;
  const rows = isBlock && has("handlers") ? handlerRows(activeSpec, known?.table ?? null) : [];
  const groups = syncGroups(activeSpec);
  const hintOf = (row: HandlerRow) => (editMode ? null : operatorHint(activeSpec, row));
  const signatures = Object.values(derived?.signatures ?? {});
  const answered = known !== null || (checkResult !== null && !checking); // until then, no rows is not that there are none
  const columns: TableColumn[] = COLUMNS.flatMap(({ list, group }) =>
    portsOf(activeSpec, list).map((p, i) => ({ name: String(p.name ?? ""), path: `/${list}/${i}`, group })),
  );

  // ---- Changes of the block ----
  const addPort = (list: PortList) => {
    const port = newPort(kind, list, nextPortName(NEW_PORT[list], portNames(activeSpec)), services);
    updateActiveSpec((prev) => fitHandlers({ ...prev, [list]: [...portsOf(prev, list), port] }));
    setActiveSelection({ kind: SELECTION_OF[list], index: portsOf(activeSpec, list).length });
  };
  const removePort = (list: PortList, index: number) => {
    updateActiveSpec((prev) => fitHandlers({ ...prev, [list]: portsOf(prev, list).filter((_, i) => i !== index) }));
    setActiveSelection({ kind: "block" });
  };
  const movePort = (list: PortList, index: number, delta: -1 | 1) => {
    updateActiveSpec((prev) => fitHandlers({ ...prev, [list]: moveItem(portsOf(prev, list), index, delta) }));
    setActiveSelection({ kind: SELECTION_OF[list], index: index + delta });
  };
  const renamePort = (list: PortList, index: number, to: string) => {
    const from = String(portsOf(activeSpec, list)[index]?.name ?? "");
    updateActiveSpec((prev) => renameInHandlers(withPort(prev, list, index, { name: to }), from, to));
    setKnown((prev) => prev && { ...prev, table: renameInTable(prev.table, from, to) });
  };
  // Handlers of its own are a class's
  const changeHandlers = (change: (prev: Item, table: HandlerTable | null) => Item) =>
    updateActiveSpec((prev) => {
      const next = change(prev, known?.table ?? null);
      return Array.isArray(next.handlers) && has("form") ? { ...next, form: "class" } : next;
    });
  const portActions = {
    selection: activeSelection,
    problems,
    onAdd: addPort,
    onMove: movePort,
    onRemove: removePort,
    onSelect: setActiveSelection,
  };

  const triggerCreate = (buildAfter: boolean) => {
    if (hasErrors || checking || creating) return;
    setCreating(true);
    setActionError(null);
    sentRef.current = spec;
    const cleaned = cleanupSpecForSend(activeSpec, schema);
    vscodeApi.postMessage({ type: "create", spec: cleaned, buildAfter, subView: inSubView });
  };

  const triggerApply = (buildAfter: boolean) => {
    if (!editMode || isReadOnlyActive || hasErrors || checking || applying || !hasEditChanges) return;
    setApplying(true);
    setActionError(null);
    const cleaned = cleanupSpecForSend(activeSpec, schema);
    vscodeApi.postMessage({ type: "apply", spec: cleaned, renames: pendingRenames, buildAfter });
  };

  // "Open source" opens the block itself
  const selectedWherePos =
    editMode && !inSubView && sourceFile && activeSelection.kind !== "block"
      ? whereOf(activeSelection, whereMap)
      : null;

  const jumpToSourcePos = (pos: SourcePos) => {
    if (!sourceFile) return;
    vscodeApi.postMessage({ type: "openFile", file: sourceFile, line: pos.line, col: pos.col });
  };

  const nameProblems = problemsAtPath(problems, "/name");
  const nameSev = highestSeverity(nameProblems);
  const inEdit = editMode && !inSubView; // fw spec apply changes neither the kind, the name nor the form
  const leftOut = leftSeen ? [] : leftByKind(activeSpec);
  const kindMenu: readonly SpecKind[] = subViewTarget?.kinds ?? (isBlock ? [] : TYPE_EDITOR_KINDS);
  const kindOptions = (kinds: readonly SpecKind[]) =>
    kinds.map((k) => ({ value: k, label: k, note: kindNote(schema, k) }));

  return (
    <div
      className="se-root"
      data-mode={activeMode}
      data-subview={inSubView ? "true" : "false"}
      data-editmode={editMode && !inSubView ? "true" : "false"}
      data-readonly={isReadOnlyActive ? "true" : "false"}
      data-level={effectiveLevel}
    >
      {inSubView && subViewTarget && (
        <div className="se-subview-bar" data-testid="subview-bar">
          <button type="button" className="se-btn se-btn-xs" data-testid="btn-subview-back" onClick={cancelSubView}>
            <Icon name="arrowLeft" size={13} />
            <span>Back to {String(spec?.name ?? "Block")}</span>
          </button>
          <span>New type for {subViewTarget.label}</span>
        </div>
      )}
      {isReadOnlyActive && (
        <div className="se-banner se-banner-warn" data-testid="readonly-banner">
          <span>
            <span className="se-banner-title">Read-only{fromManifest ? " (from manifest)" : ""}:</span>{" "}
            {readOnlyReason || "This registration cannot be edited automatically"}
          </span>
        </div>
      )}
      {!inSubView && editMode && externalChangeFile && (
        <div className="se-banner se-banner-warn" data-testid="external-change-banner">
          <span>{externalChangeFile} changed externally. Reload to pick up source edits?</span>
          <div className="se-banner-actions">
            <button
              type="button"
              className="se-btn se-btn-xs se-btn-primary"
              data-testid="btn-reload-source"
              onClick={() => vscodeApi.postMessage({ type: "reloadFromSource" })}
            >
              Reload from source
            </button>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setExternalChangeFile(null)}>
              Keep edits
            </button>
          </div>
        </div>
      )}
      {!inSubView && editMode && !isReadOnlyActive && effectiveLevel === "refused" && (
        <div className="se-banner se-banner-error" data-testid="level-refused-banner">
          <span>
            <span className="se-banner-title">Cannot apply automatically:</span>{" "}
            {errors.map((e) => e.message).join("; ") || "This structural change must be performed manually"}
          </span>
        </div>
      )}
      {!inSubView && editMode && !isReadOnlyActive && effectiveLevel === "listed" && effectiveTodos.length > 0 && (
        <div className="se-banner se-banner-warn se-banner-stack" data-testid="level-listed-banner">
          <div className="se-banner-head">
            <span className="se-banner-title">Manual updates required (method bodies preserved):</span>
          </div>
          <div className="se-todo-list">
            {effectiveTodos.map((t, i) => (
              <div key={i} className="se-todo-item" data-testid={`todo-item-${i}`}>
                <button
                  type="button"
                  className="se-link-btn"
                  data-testid={`todo-jump-${i}`}
                  onClick={() =>
                    vscodeApi.postMessage({ type: "openFile", file: t.file, line: Math.max(1, t.line), col: 1 })
                  }
                >
                  {t.file}:{Math.max(1, t.line)}
                </button>
                <span>{t.message}</span>
              </div>
            ))}
          </div>
        </div>
      )}
      {!inSubView && appliedInfo && (
        <div className="se-banner se-banner-success se-banner-stack" data-testid="applied-banner">
          <div className="se-banner-head">
            <span>
              Applied changes ({appliedInfo.edited.length} edited
              {appliedInfo.created.length > 0 ? `, ${appliedInfo.created.length} created` : ""}).
            </span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setAppliedInfo(null)}>
              Dismiss
            </button>
          </div>
          {appliedInfo.plan.todo.length > 0 && (
            <div className="se-todo-list">
              {appliedInfo.plan.todo.map((t, i) => (
                <div key={i} className="se-todo-item" data-testid={`applied-todo-${i}`}>
                  <button
                    type="button"
                    className="se-link-btn"
                    onClick={() =>
                      vscodeApi.postMessage({ type: "openFile", file: t.file, line: Math.max(1, t.line), col: 1 })
                    }
                  >
                    {t.file}:{Math.max(1, t.line)}
                  </button>
                  <span>{t.message}</span>
                </div>
              ))}
            </div>
          )}
        </div>
      )}
      {leftOut.length > 0 && (
        <div className="se-banner se-banner-info se-banner-stack" data-testid="left-by-kind">
          <div className="se-banner-head">
            <span>
              Left out: a <b>{kind}</b> cannot have it. Choose the old kind again, and it is back.
            </span>
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="left-by-kind-dismiss"
              onClick={() => setLeftSeen(true)}
            >
              Dismiss
            </button>
          </div>
          <div className="se-todo-list">
            {leftOut.map((line) => (
              <span key={line} className="se-todo-item">
                {line}
              </span>
            ))}
          </div>
        </div>
      )}
      {newerMinor && (
        <div className="se-banner se-banner-info" data-testid="newer-minor-banner">
          <span>
            fw speaks fw_spec {schema["x-fw-version"]} (newer minor): extra optional fields are editable in the property
            panel.
          </span>
        </div>
      )}
      {actionError && (
        <div className="se-banner se-banner-error" data-testid="action-error">
          <span>{actionError}</span>
          <button type="button" className="se-btn se-btn-xs" onClick={() => setActionError(null)}>
            Dismiss
          </button>
        </div>
      )}
      {checkError && (
        <div className="se-banner se-banner-error" data-testid="check-error">
          <span>{checkError}</span>
        </div>
      )}
      {!inSubView && created && (
        <div className="se-banner se-banner-success" data-testid="created-banner">
          <span>Created {created.wrote.join(", ")}</span>
          <div className="se-banner-actions">
            {created.wrote.map((f) => (
              <button
                key={f}
                type="button"
                className="se-btn se-btn-xs"
                onClick={() => vscodeApi.postMessage({ type: "openFile", file: f })}
              >
                Open {f}
              </button>
            ))}
          </div>
        </div>
      )}

      {/* ---- Top Bar ---- */}
      <div className="se-topbar">
        <div className="se-top-group" data-path="/kind">
          <span className="se-top-label">Kind</span>
          {inEdit || kindMenu.length === 1 ? (
            <span className="se-top-fact" data-testid="kind-text" title={kindNote(schema, kind)}>
              {kind}
            </span>
          ) : (
            <SearchableSelect
              testId="kind-select"
              value={kind}
              includeEmptyOption={false}
              searchPlaceholder="Search kinds"
              minMenuWidth={420}
              groups={
                isBlock ? BLOCK_KIND_GROUPS.map((g) => ({ label: g.label, options: kindOptions(g.kinds) })) : undefined
              }
              options={isBlock ? undefined : kindOptions(kindMenu)}
              onChange={(next) => {
                setActiveSelection({ kind: "block" });
                setLeftSeen(false);
                if (!inSubView) {
                  setCreated(null);
                  setParamsYamlCreated(null);
                  setKnown(null);
                }
                updateActiveSpec((prev) => switchSpecKind(prev, next as SpecKind, schema));
              }}
            />
          )}
        </div>

        <div className="se-top-group" data-path="/name">
          <span className="se-top-label">Name</span>
          {inEdit ? (
            <span className="se-top-fact" data-testid="name-text">
              {name}
            </span>
          ) : (
            <input
              type="text"
              className={`se-input se-input-mono ${nameSev === "error" ? "se-input-error" : nameSev === "warning" ? "se-input-warn" : ""}`}
              data-testid="name-input"
              value={name}
              placeholder={isBlock ? "BlockName" : "TypeName"}
              onChange={(e) => updateActiveSpec((prev) => withName(prev, e.target.value))}
            />
          )}
        </div>

        {has("form") && (
          <div className="se-top-group">
            <span className="se-top-label">Form</span>
            {inEdit ? (
              <span className="se-top-fact" data-testid="form-text">
                {form}
              </span>
            ) : (
              <div className="se-seg" data-testid="form-toggle">
                <button
                  type="button"
                  data-testid="form-function"
                  className={form === "function" ? "active" : ""}
                  disabled={Boolean(forcedBy)}
                  title={forcedBy ?? valueNote(schema, "spec", "form", "function")}
                  onClick={() => updateActiveSpec((prev) => asFunction(prev, known?.table ?? null))}
                >
                  function
                </button>
                <button
                  type="button"
                  data-testid="form-class"
                  className={form === "class" ? "active" : ""}
                  title={valueNote(schema, "spec", "form", "class")}
                  onClick={() => updateActiveSpec((prev) => ({ ...prev, form: "class" }))}
                >
                  class
                </button>
              </div>
            )}
            {!inEdit && forcedBy && (
              <span className="se-muted" data-testid="forced-by-badge">
                {forcedBy}
              </span>
            )}
          </div>
        )}

        {isBlock && ctx.derived?.actuator && (
          <span className="se-pill se-pill-actuator" data-testid="actuator-badge">
            actuator · SAFE_STOP
          </span>
        )}

        <div className="se-top-actions">
          {!inSubView && editMode && editTarget ? (
            <span className="se-target-path" data-testid="target-path" title={editTarget}>
              {editTarget}
            </span>
          ) : derived?.writes && derived.writes.length > 0 ? (
            <span className="se-target-path" data-testid="target-path" title={derived.writes.join(", ")}>
              {derived.writes.join(", ")}
            </span>
          ) : null}

          {!inSubView && editMode && sourceFile && (
            <button
              type="button"
              className="se-btn"
              data-testid="btn-open-source"
              title={`Open ${sourceFile}:${sourceLine}`}
              onClick={() => vscodeApi.postMessage({ type: "openSource" })}
            >
              Open source
            </button>
          )}

          {inSubView ? (
            <button
              type="button"
              className="se-btn se-btn-primary"
              data-testid="btn-subview-create"
              disabled={hasErrors || checking || creating}
              onClick={() => triggerCreate(false)}
            >
              {creating ? "Creating…" : "Create & Use"}
            </button>
          ) : editMode ? (
            !isReadOnlyActive && (
              <>
                <button
                  type="button"
                  className="se-btn"
                  data-testid="btn-apply"
                  disabled={hasErrors || checking || applying || !hasEditChanges}
                  onClick={() => triggerApply(false)}
                >
                  {applying ? "Applying…" : hasEditChanges ? `Apply (${applyDiffs.length})` : "No changes"}
                </button>
                <button
                  type="button"
                  className="se-btn se-btn-primary"
                  data-testid="btn-apply-build"
                  disabled={hasErrors || checking || applying || !hasEditChanges}
                  onClick={() => triggerApply(true)}
                >
                  Apply &amp; Build
                </button>
              </>
            )
          ) : (
            <>
              <button
                type="button"
                className="se-btn"
                data-testid="btn-create"
                disabled={hasErrors || checking || creating}
                onClick={() => triggerCreate(false)}
              >
                {creating ? "Creating…" : "Create"}
              </button>
              <button
                type="button"
                className="se-btn se-btn-primary"
                data-testid="btn-create-build"
                disabled={hasErrors || checking || creating}
                onClick={() => triggerCreate(true)}
              >
                Create &amp; Build
              </button>
            </>
          )}
        </div>
      </div>

      {/* ---- Main: the stage, the drawer and the properties, placed by the page's width ---- */}
      <div className={`se-main${isBlock ? "" : " se-main-type"}`}>
        <div className={`se-stage${isReadOnlyActive ? " se-readonly-stage" : ""}`}>
          {!isBlock ? (
            <TypeEditorStage
              ctx={ctx}
              isNew={!inEdit && (inSubView || !created)}
              derived={derived}
              problems={problems}
              packageName={packageName}
              types={types}
              services={services}
              selection={activeSelection}
              robotHardware={robotHardware}
              paramsYaml={
                !inSubView && created && kind === "params"
                  ? {
                      created: paramsYamlCreated,
                      onCreate: () =>
                        vscodeApi.postMessage({
                          type: "createParamsYaml",
                          spec: cleanupSpecForSend(activeSpec, schema),
                        }),
                    }
                  : null
              }
              onSelect={setActiveSelection}
              onUpdateSpec={updateActiveSpec}
            />
          ) : (
            <>
              {/* ---- KiCad-style Symbol Box ---- */}
              <div className={`se-symbol-box ${activeSelection.kind === "block" ? "selected" : ""}`}>
                <div
                  className="se-symbol-header"
                  data-testid="symbol-header"
                  onClick={() => setActiveSelection({ kind: "block" })}
                >
                  <span className="se-symbol-title">{name || "<unnamed>"}</span>
                  <div className="se-symbol-meta">
                    {checking && <span className="se-muted se-late">checking…</span>}
                    <span className="se-pill">{kind}</span>
                  </div>
                </div>

                <div className="se-symbol-body">
                  {has("inputs") && (
                    <Pins
                      {...portActions}
                      list="inputs"
                      ports={portsOf(activeSpec, "inputs")}
                      types={allTypes}
                      groups={groups.length > 1 ? groups : undefined}
                    />
                  )}
                  <div className="se-symbol-core" onClick={() => setActiveSelection({ kind: "block" })}>
                    <Core ctx={ctx} types={allTypes} />
                  </div>
                  {has("outputs") && (
                    <Pins {...portActions} list="outputs" ports={portsOf(activeSpec, "outputs")} types={allTypes} />
                  )}
                </div>

                {STRIP_LISTS.some(has) && (
                  <div className="se-peripherals">
                    {STRIP_LISTS.filter(has).map((list) => (
                      <StripGroup key={list} {...portActions} list={list} ports={portsOf(activeSpec, list)} />
                    ))}
                  </div>
                )}
              </div>

              {rows.length === 0 && signatures.length > 0 ? (
                <div className="se-section" data-testid="signatures-box">
                  <div className="se-section-head">
                    <span>Its function</span>
                  </div>
                  <div className="se-sig-list">
                    {signatures.map((sig) => (
                      <div key={sig} className="se-sig-line">
                        {sig}
                      </div>
                    ))}
                  </div>
                </div>
              ) : has("handlers") && (rows.length > 0 || answered) ? (
                <HandlersTable
                  kind={kind}
                  rows={rows}
                  brought={bringsHandler(activeSpec)}
                  hintOf={hintOf}
                  canAdd={handlersToAdd(activeSpec, known?.table.canAdd ?? [])}
                  columns={columns}
                  problems={problems}
                  schema={schema}
                  selected={activeSelection.kind === "handler" ? activeSelection.key : null}
                  readOnly={isReadOnlyActive}
                  onSelect={(key) => setActiveSelection({ kind: "handler", key })}
                  onToggle={(row, port, mark) =>
                    changeHandlers((prev, table) => toggleCell(prev, table, row, port, mark))
                  }
                  onAdd={(key) => {
                    changeHandlers((prev, table) => addHandler(prev, table, key));
                    setActiveSelection({ kind: "handler", key });
                  }}
                  onRemove={(row) => {
                    changeHandlers((prev, table) => removeHandler(prev, table, row));
                    setActiveSelection({ kind: "block" });
                  }}
                />
              ) : null}
            </>
          )}
        </div>

        {/* ---- Drawer: Problems / Diff / Preview / Build ---- */}
        <div className="se-bottom">
          <div className="se-tabs">
            <button
              type="button"
              className={`se-tab ${bottomTab === "problems" ? "active" : ""}`}
              data-testid="tab-problems"
              onClick={() => setBottomTab("problems")}
            >
              <span>Problems</span>
              <span
                className={`se-tab-count${errors.length > 0 ? " se-tab-count-err" : ""}`}
                data-testid="problems-count"
              >
                {errors.length}E / {warnings.length}W
              </span>
            </button>
            {editMode && !inSubView && !isReadOnlyActive && (
              <button
                type="button"
                className={`se-tab ${bottomTab === "diff" ? "active" : ""}`}
                data-testid="tab-diff"
                onClick={() => setBottomTab("diff")}
              >
                <span>Diff</span>
                <span className="se-tab-count" data-testid="diff-count">
                  {applyDiffs.length}
                </span>
              </button>
            )}
            <button
              type="button"
              className={`se-tab ${bottomTab === "preview" ? "active" : ""}`}
              data-testid="tab-preview"
              onClick={() => setBottomTab("preview")}
            >
              <span>Preview</span>
              <span className="se-tab-count">{previewFiles.length}</span>
            </button>
            <button
              type="button"
              className={`se-tab ${bottomTab === "build" ? "active" : ""}`}
              data-testid="tab-build"
              onClick={() => setBottomTab("build")}
            >
              <span>Build</span>
              <span className="se-tab-count">{derived?.build.length ?? 0}</span>
            </button>
          </div>

          <div className="se-bottom-body">
            {bottomTab === "problems" && (
              <div className="se-problem-list" data-testid="problems-list">
                {problems.length === 0 ? (
                  <div className="se-muted">No problems</div>
                ) : (
                  problems.map((p, i) => (
                    <div
                      key={i}
                      className={`se-problem-item se-problem-item-${p.severity}`}
                      data-testid={`problem-item-${i}`}
                      onClick={() => {
                        setActiveSelection(selectionFromPointer(p.path, activeSpec));
                        setGoTo({ problem: p.path });
                      }}
                    >
                      <span className={`se-problem-sev se-problem-sev-${p.severity}`}>{p.severity}</span>
                      <span className="se-problem-path">{p.path || "/"}</span>
                      <span>{p.message}</span>
                    </div>
                  ))
                )}
              </div>
            )}

            {bottomTab === "diff" && editMode && !inSubView && !isReadOnlyActive && (
              <div data-testid="diff-pane">
                {pendingRenames.length > 0 && (
                  <div className="se-rename-strip" data-testid="rename-strip">
                    <span className="se-field-label">Explicit renames:</span>
                    {pendingRenames.map((rn) => (
                      <span key={`${rn.from}->${rn.to}`} className="se-pill">
                        {rn.from} → {rn.to}
                      </span>
                    ))}
                  </div>
                )}
                {applyPreviewError ? (
                  <div className="se-muted">{applyPreviewError}</div>
                ) : applyDiffs.length === 0 ? (
                  <div className="se-muted">
                    {effectiveLevel === "refused"
                      ? "Cannot apply automatically — no files will be modified"
                      : hasErrors
                        ? "Fix the errors in Problems to preview the changes"
                        : "No pending edits (matches source)"}
                  </div>
                ) : (
                  <>
                    <div className="se-preview-tabs">
                      {applyDiffs.map((d) => (
                        <button
                          key={d.file}
                          type="button"
                          className={`se-btn se-btn-xs ${activeDiffFile === d.file ? "se-btn-primary" : ""}`}
                          data-testid={`diff-file-tab-${d.file}`}
                          onClick={() => setActiveDiffFile(d.file)}
                        >
                          {d.file} {d.kind === "create" ? "(new)" : `(+${d.added} -${d.removed})`}
                        </button>
                      ))}
                    </div>
                    <pre className="se-code se-diff-code" data-testid="diff-code">
                      {(applyDiffs.find((d) => d.file === activeDiffFile) ?? applyDiffs[0])?.lines.map((ln, idx) => (
                        <div key={idx} className={`se-diff-line se-diff-${ln.kind}`}>
                          {ln.kind === "add"
                            ? `+ ${ln.text}`
                            : ln.kind === "del"
                              ? `- ${ln.text}`
                              : ln.kind === "hunk"
                                ? ln.text
                                : `  ${ln.text}`}
                        </div>
                      ))}
                    </pre>
                  </>
                )}
                {applyPlan && applyPlan.unmodified_notes.length > 0 && (
                  <div className="se-notes-box" data-testid="unmodified-notes">
                    <span className="se-field-label">Not modified automatically:</span>
                    {applyPlan.unmodified_notes.map((n, i) => (
                      <div key={i} className="se-muted">
                        • {n}
                      </div>
                    ))}
                  </div>
                )}
              </div>
            )}

            {bottomTab === "preview" && (
              <div data-testid="preview-pane">
                {previewFiles.length === 0 ? (
                  <div className="se-muted">
                    {hasErrors ? "Fix the errors in Problems to preview the files" : "No file preview available"}
                  </div>
                ) : (
                  <>
                    <div className="se-preview-tabs">
                      {previewFiles.map(([file]) => (
                        <button
                          key={file}
                          type="button"
                          className={`se-btn se-btn-xs ${activePreviewFile === file ? "se-btn-primary" : ""}`}
                          onClick={() => setActivePreviewFile(file)}
                        >
                          {file}
                        </button>
                      ))}
                    </div>
                    <pre className="se-code" data-testid="preview-code">
                      <code>{previewFiles.find(([f]) => f === activePreviewFile)?.[1] ?? ""}</code>
                    </pre>
                  </>
                )}
              </div>
            )}

            {bottomTab === "build" && (
              <div data-testid="build-pane">
                <div className="se-field">
                  <span className="se-field-label">Files to write</span>
                  {derived?.writes.length ? (
                    derived.writes.map((w) => (
                      <div key={w} className="se-sig-line">
                        {w}
                      </div>
                    ))
                  ) : (
                    <div className="se-muted">—</div>
                  )}
                </div>
                <div className="se-field">
                  <span className="se-field-label">Packages added to CMakeLists.txt / package.xml</span>
                  {derived?.build.length ? (
                    derived.build.map((pkg) => (
                      <div key={pkg} className="se-sig-line">
                        {pkg}
                      </div>
                    ))
                  ) : (
                    <div className="se-muted">None</div>
                  )}
                </div>
              </div>
            )}
          </div>
        </div>

        {/* ---- Schema-driven Property Panel ---- */}
        <aside className="se-props" data-testid="property-panel">
          <SpecPropertyPanel
            ctx={ctx}
            block={isBlock}
            selection={activeSelection}
            rows={rows}
            hintOf={hintOf}
            checked={checkResult}
            packageName={packageName}
            types={types}
            services={services}
            plugins={plugins}
            problems={problems}
            readOnly={isReadOnlyActive}
            wherePos={selectedWherePos}
            onJumpToSource={jumpToSourcePos}
            onSelect={setActiveSelection}
            onUpdateSpec={updateActiveSpec}
            onRenamePort={renamePort}
            onChangeHandler={(row: HandlerRow, change) =>
              changeHandlers((prev, table) => changeHandler(prev, table, row, change))
            }
            onSyncGroup={(port, group) => changeHandlers((prev, table) => toSyncGroup(prev, table, port, group))}
            onNewType={openSubView}
          />
        </aside>
      </div>
    </div>
  );
}

const tellError = (message: string, stack: string) => vscodeApi.postMessage({ type: "pageError", message, stack });
tellPageErrors(tellError);
// The tests' questions while the page says it could not be drawn: App, which answers them, is gone then
if (document.body.hasAttribute("data-probe"))
  window.addEventListener("message", ({ data }: MessageEvent<ToSpecWebview>) => {
    if (data.type === "probe" && document.getElementById("page-error"))
      void runSpecProbe(data.probe).then((value) => vscodeApi.postMessage({ type: "answer", id: data.id, value }));
  });
createRoot(document.getElementById("root")!).render(
  <PageGuard tell={tellError} safe="No file was changed" log="fw">
    <RereadTypes.Provider value={askForTypes}>
      <App />
    </RereadTypes.Provider>
  </PageGuard>,
);
