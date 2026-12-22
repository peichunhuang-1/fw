// Symbol Editor & Type Editor Webview.
// Pure React JSX auto-escaping, strict CSP, zero unsafe DOM sinks, zero native browser popups.
import "./spec_editor.css";
import { Component, useCallback, useEffect, useMemo, useRef, useState } from "react";
import type { ErrorInfo, ReactNode } from "react";
import { createRoot } from "react-dom/client";
import {
  computeExplicitRenames,
  pruneHandlersOnPortRemove,
  stampOriginalNames,
  syncHandlersOnPortRename,
} from "../shared/spec_edit_model";
import {
  cleanupSpecForSend,
  cloneJson,
  createdTypeRef,
  defaultSpecForKind,
  formatDurationValue,
  handlerEmitsPort,
  handlerUsesPort,
  highestSeverity,
  kindApplies,
  materializeHandlers,
  moveItem,
  nextPortName,
  problemsAtPath,
  selectionFromPointer,
  switchSpecKind,
  toggleHandlerMatrix,
  TYPE_EDITOR_KINDS,
} from "../shared/spec_model";
import type { SpecHandlerItem, SpecSelection } from "../shared/spec_model";
import type {
  FileDiffPreviewMsg,
  FromSpecWebview,
  RobotHardwareCandidate,
  SourcePos,
  SpecApplyResult,
  SpecCheckResult,
  SpecEditorMode,
  SpecKind,
  SpecProbe,
  SpecProblem,
  SpecScaffoldResult,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
  ToSpecWebview,
} from "../shared/spec_protocol";
import { TYPE_TAG_LABEL } from "../shared/type_tags";
import { Icon } from "./icons";
import { SpecPropertyPanel } from "./spec_property_panel";
import type { SubViewTarget } from "./spec_property_panel";
import { TypeEditorStage } from "./spec_type_view";
import { InputPinIcon, OutputPinIcon, SearchableSelect } from "./spec_widgets";

interface VsCodeApi {
  postMessage(msg: FromSpecWebview): void;
}
declare function acquireVsCodeApi(): VsCodeApi;
const vscodeApi: VsCodeApi = acquireVsCodeApi();

// ---- Test probe executor (active ONLY when body has data-probe in ExtensionMode.Test) ----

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

const BLOCK_KIND_GROUPS: { label: string; kinds: SpecKind[] }[] = [
  { label: "Core", kinds: ["algorithm", "device", "driver", "mcap_driver", "fs_plugin"] },
  { label: "Behavior Tree", kinds: ["bt_action", "bt_stateful", "bt_condition"] },
  { label: "ROS Boundary", kinds: ["ros_input", "ros_output", "tf_output", "ros_service_in", "ros_service_out"] },
];

function applySubViewRef(
  parentSpec: Record<string, unknown>,
  target: SubViewTarget,
  typeRef: { id?: string; cpp?: string },
): Record<string, unknown> {
  if (target.scope === "block") {
    return { ...parentSpec, [target.propKey]: typeRef };
  }
  const list = Array.isArray(parentSpec[target.arrayKey])
    ? cloneJson(parentSpec[target.arrayKey] as Record<string, unknown>[])
    : [];
  if (!list[target.index]) return parentSpec;
  list[target.index] = { ...list[target.index], [target.propKey]: typeRef };
  return { ...parentSpec, [target.arrayKey]: list };
}

// The row of fw types a type reference names, for its tag and its file: none for a {cpp} spelling or an ID not listed
function typeRowOf(t: unknown, types: readonly SpecTypeRow[]): SpecTypeRow | undefined {
  const id = t && typeof t === "object" ? (t as { id?: string }).id : undefined;
  return id ? types.find((r) => r.id === id) : undefined;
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
  if (!t || typeof t !== "object") return "—";
  const obj = t as { id?: string; cpp?: string };
  if (obj.id) return obj.id;
  if (obj.cpp) return `{cpp} ${obj.cpp}`;
  return "—";
}

function defaultHandlerMethod(kind: string, specKind: string): string {
  if (specKind === "device" && kind === "configure") return "open";
  if (specKind === "device" && kind === "cleanup") return "close";
  if (
    kind === "safe_stop" ||
    kind === "read" ||
    kind === "tick" ||
    kind === "start" ||
    kind === "running" ||
    kind === "halted"
  ) {
    return kind;
  }
  return `on_${kind}`;
}

function selectionToPointer(sel: SpecSelection): string {
  switch (sel.kind) {
    case "block":
      return "";
    case "input":
      return `/inputs/${sel.index}`;
    case "output":
      return `/outputs/${sel.index}`;
    case "resource":
      return `/resources/${sel.index}`;
    case "call":
      return `/calls/${sel.index}`;
    case "serve":
      return `/serves/${sel.index}`;
    case "handler":
      return `/handlers/${sel.index}`;
    case "field":
      return `/fields/${sel.index}`;
    case "request":
      return `/request/${sel.index}`;
    case "response":
      return `/response/${sel.index}`;
    case "group":
      return `/groups/${sel.index}`;
    case "constant":
      return `/constants/${sel.index}`;
  }
}

function App() {
  const [mode, setMode] = useState<SpecEditorMode>("symbol");
  const [schema, setSchema] = useState<SpecSchema | null>(null);
  const [spec, setSpec] = useState<Record<string, unknown> | null>(null);
  const [types, setTypes] = useState<SpecTypeRow[]>([]);
  const [services, setServices] = useState<SpecServiceRow[]>([]);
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
  const [subViewSelection, setSubViewSelection] = useState<SpecSelection>({ kind: "block" });

  const [checkResult, setCheckResult] = useState<SpecCheckResult | null>(null);
  const [checkError, setCheckError] = useState<string | null>(null);
  const [checking, setChecking] = useState(false);
  const [creating, setCreating] = useState(false);
  const [created, setCreated] = useState<SpecScaffoldResult | null>(null);
  const [paramsYamlCreated, setParamsYamlCreated] = useState<string | null>(null);

  const [selection, setSelection] = useState<SpecSelection>({ kind: "block" });
  const [bottomTab, setBottomTab] = useState<"problems" | "preview" | "diff" | "build">("preview");
  const [activePreviewFile, setActivePreviewFile] = useState<string>("");
  const [addHandlerKind, setAddHandlerKind] = useState<string>("eos");

  const seqRef = useRef(0);
  const latestAppliedSeq = useRef(-1);
  const latestPreviewSeq = useRef(-1);
  const debounceRef = useRef<number | undefined>(undefined);
  const initializedRef = useRef(false);
  const schemaRef = useRef<SpecSchema | null>(null);
  const packageNameRef = useRef("");
  const subViewTargetRef = useRef<SubViewTarget | null>(null);
  const editModeRef = useRef(false);
  const readOnlyRef = useRef(false);

  useEffect(() => {
    schemaRef.current = schema;
  }, [schema]);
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
        setMode(data.mode);
        setSchema(data.schema);
        setSpec(isEdit && !isRo ? stampOriginalNames(data.spec) : data.spec);
        setTypes(data.types);
        setServices(data.services);
        setPackageName(data.packageName);
        setNewerMinor(data.newerMinor);
        setRobotHardware(data.robotHardware ?? []);
        setEditMode(isEdit);
        setEditTarget(data.editTarget ?? null);
        setSourceFile(data.sourceFile ?? null);
        setSourceLine(data.sourceLine ?? 1);
        setWhereMap(data.where ?? {});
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
        setSubViewTarget(null);
        setSubViewSpec(null);
        if (isEdit && !isRo) setBottomTab("diff");
        initializedRef.current = true;
      } else if (data.type === "reloaded") {
        setSpec(data.readOnly ? data.spec : stampOriginalNames(data.spec));
        setWhereMap(data.where);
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
        if (data.seq < latestAppliedSeq.current) return;
        latestAppliedSeq.current = data.seq;
        setChecking(false);
        setCheckResult(data.result);
        setCheckError(data.error);
      } else if (data.type === "applyPreview") {
        if (data.seq < latestPreviewSeq.current) return;
        latestPreviewSeq.current = data.seq;
        setApplyPlan(data.plan);
        setApplyDiffs(data.diffs);
        setApplyPreviewError(data.error);
      } else if (data.type === "applied") {
        setApplying(false);
        setActionError(null);
        setExternalChangeFile(null);
        setSpec(stampOriginalNames(data.spec));
        setWhereMap(data.where);
        setApplyPlan(null);
        setApplyDiffs([]);
        setAppliedInfo({ edited: data.edited, created: data.created, plan: data.plan });
      } else if (data.type === "types") {
        setTypes(data.types);
        setServices(data.services);
      } else if (data.type === "created") {
        setCreating(false);
        setActionError(null);
        if (data.subView && subViewTargetRef.current) {
          const target = subViewTargetRef.current;
          const ref = createdTypeRef(data.spec, packageNameRef.current);
          setSubViewTarget(null);
          setSubViewSpec(null);
          setSubViewSelection({ kind: "block" });
          if (ref) {
            setSpec((prev) => {
              if (!prev) return prev;
              const updated = applySubViewRef(prev, target, ref);
              scheduleCheck(updated, schemaRef.current, false);
              return updated;
            });
          } else {
            setSpec((prev) => {
              if (prev) scheduleCheck(prev, schemaRef.current, false);
              return prev;
            });
          }
        } else {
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
  }, [scheduleCheck]);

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
        if (editMode) vscodeApi.postMessage({ type: "dirtyState", dirty: true });
        setSpec((prev) => {
          if (!prev) return prev;
          const next = updater(prev);
          scheduleCheck(next, schema, false);
          return next;
        });
      }
    },
    [inSubView, readOnly, editMode, schema, scheduleCheck],
  );

  const openSubViewForPin = useCallback(
    (target: SubViewTarget, initialKind: SpecKind) => {
      if (readOnly) return;
      const starter = defaultSpecForKind(initialKind, packageName);
      setSubViewTarget(target);
      setSubViewSpec(starter);
      setSubViewSelection({ kind: "block" });
      setActionError(null);
      scheduleCheck(starter, schema, true);
    },
    [packageName, readOnly, schema, scheduleCheck],
  );

  const cancelSubView = useCallback(() => {
    setSubViewTarget(null);
    setSubViewSpec(null);
    setSubViewSelection({ kind: "block" });
    setActionError(null);
    if (spec) scheduleCheck(spec, schema, false);
  }, [spec, schema, scheduleCheck]);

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
  const checkedSpec = checkResult?.spec ?? null;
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
    if (previewFiles.length > 0 && !previewFiles.some(([f]) => f === activePreviewFile)) {
      setActivePreviewFile(previewFiles[0][0]);
    }
  }, [previewFiles, activePreviewFile]);
  useEffect(() => {
    if (applyDiffs.length > 0 && !applyDiffs.some((d) => d.file === activeDiffFile)) {
      setActiveDiffFile(applyDiffs[0].file);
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
  const inputs = (Array.isArray(activeSpec.inputs) ? activeSpec.inputs : []) as Record<string, unknown>[];
  const outputs = (Array.isArray(activeSpec.outputs) ? activeSpec.outputs : []) as Record<string, unknown>[];
  const resources = (Array.isArray(activeSpec.resources) ? activeSpec.resources : []) as Record<string, unknown>[];
  const calls = (Array.isArray(activeSpec.calls) ? activeSpec.calls : []) as Record<string, unknown>[];
  const serves = (Array.isArray(activeSpec.serves) ? activeSpec.serves : []) as Record<string, unknown>[];

  const showInputs = kindApplies(schema, "inputs", kind);
  const showOutputs = kindApplies(schema, "outputs", kind);
  const showResources = kindApplies(schema, "resources", kind);
  const showCalls = kindApplies(schema, "calls", kind);
  const showServes = kindApplies(schema, "serves", kind);
  const showFormToggle = activeMode === "symbol" && (kindApplies(schema, "form", kind) || Boolean(derived?.form));
  const effectiveForm = derived?.form?.value ?? (activeSpec.form === "class" ? "class" : "function");
  const forcedBy = derived?.form?.forced_by ?? null;

  const effectiveHandlers: SpecHandlerItem[] = Array.isArray(activeSpec.handlers)
    ? (activeSpec.handlers as SpecHandlerItem[])
    : Array.isArray(checkedSpec?.handlers)
      ? (checkedSpec.handlers as SpecHandlerItem[])
      : [];

  const matrix = derived?.matrix ?? null;
  const showMatrix =
    activeMode === "symbol" &&
    kindApplies(schema, "handlers", kind) &&
    (effectiveForm === "class" || Boolean(matrix && Object.keys(matrix).length > 0) || effectiveHandlers.length > 0);

  const matrixPorts: { name: string; group: string }[] = [
    ...inputs.map((p) => ({ name: String(p.name ?? ""), group: "in" })),
    ...resources.map((p) => ({ name: String(p.name ?? ""), group: "res" })),
    ...calls.map((p) => ({ name: String(p.name ?? ""), group: "call" })),
    ...serves.map((p) => ({ name: String(p.name ?? ""), group: "srv" })),
    ...outputs.map((p) => ({ name: String(p.name ?? ""), group: "out" })),
  ].filter((p) => p.name.length > 0);

  const handlerKindEnum = schema.$defs?.handler?.properties?.kind?.enum ?? [];

  // ---- List mutators ----
  const updateArrayItem = (
    key: string,
    index: number,
    mutator: (item: Record<string, unknown>) => Record<string, unknown>,
  ) => {
    updateActiveSpec((prev) => {
      const list = Array.isArray(prev[key]) ? cloneJson(prev[key] as Record<string, unknown>[]) : [];
      if (!list[index]) return prev;
      const oldName = typeof list[index].name === "string" ? list[index].name : "";
      list[index] = mutator(list[index]);
      const newName = typeof list[index].name === "string" ? list[index].name : "";
      let next: Record<string, unknown> = { ...prev, [key]: list };
      if (
        oldName &&
        newName &&
        oldName !== newName &&
        (key === "inputs" || key === "outputs" || key === "resources" || key === "calls" || key === "serves")
      ) {
        next = syncHandlersOnPortRename(next, oldName, newName);
      }
      return next;
    });
  };

  const addInput = () => {
    const existing = inputs.map((p) => String(p.name ?? ""));
    const newName = nextPortName("in", existing);
    const defaultRole = kind.startsWith("bt_")
      ? "latest"
      : kind === "ros_output" || kind === "tf_output"
        ? undefined
        : "trigger";
    const entry: Record<string, unknown> = {
      name: newName,
      type: { id: "fw/float64" },
      ...(defaultRole ? { role: defaultRole } : {}),
    };
    const nextIdx = inputs.length;
    updateActiveSpec((prev) => ({
      ...prev,
      inputs: [...(Array.isArray(prev.inputs) ? prev.inputs : []), entry],
    }));
    setActiveSelection({ kind: "input", index: nextIdx });
  };

  const addOutput = () => {
    const existing = outputs.map((p) => String(p.name ?? ""));
    const newName = nextPortName("out", existing);
    const entry: Record<string, unknown> = {
      name: newName,
      type: { id: "fw/float64" },
    };
    const nextIdx = outputs.length;
    updateActiveSpec((prev) => ({
      ...prev,
      outputs: [...(Array.isArray(prev.outputs) ? prev.outputs : []), entry],
    }));
    setActiveSelection({ kind: "output", index: nextIdx });
  };

  const addResource = () => {
    const existing = resources.map((p) => String(p.name ?? ""));
    const newName = nextPortName("res", existing);
    const nextIdx = resources.length;
    updateActiveSpec((prev) => ({
      ...prev,
      resources: [
        ...(Array.isArray(prev.resources) ? prev.resources : []),
        { name: newName, type: { id: "fw/float64" }, access: "read" },
      ],
    }));
    setActiveSelection({ kind: "resource", index: nextIdx });
  };

  const addCall = () => {
    const existing = calls.map((p) => String(p.name ?? ""));
    const newName = nextPortName("call", existing);
    const firstSrv = services[0]?.id ?? services[0]?.cpp ?? "std_srvs/srv/Trigger";
    const nextIdx = calls.length;
    updateActiveSpec((prev) => ({
      ...prev,
      calls: [...(Array.isArray(prev.calls) ? prev.calls : []), { name: newName, srv: { id: firstSrv } }],
    }));
    setActiveSelection({ kind: "call", index: nextIdx });
  };

  const addServe = () => {
    const existing = serves.map((p) => String(p.name ?? ""));
    const newName = nextPortName("serve", existing);
    const firstSrv = services[0]?.id ?? services[0]?.cpp ?? "std_srvs/srv/Trigger";
    const nextIdx = serves.length;
    updateActiveSpec((prev) => ({
      ...prev,
      serves: [...(Array.isArray(prev.serves) ? prev.serves : []), { name: newName, srv: { id: firstSrv } }],
    }));
    setActiveSelection({ kind: "serve", index: nextIdx });
  };

  const removeFromArray = (key: string, index: number) => {
    updateActiveSpec((prev) => {
      const list = Array.isArray(prev[key]) ? [...(prev[key] as unknown[])] : [];
      const [removed] = list.splice(index, 1);
      let next: Record<string, unknown> = { ...prev, [key]: list };
      if (list.length === 0) delete next[key];
      if (
        (key === "inputs" || key === "outputs" || key === "resources" || key === "calls" || key === "serves") &&
        removed &&
        typeof removed === "object"
      ) {
        const removedName =
          typeof (removed as Record<string, unknown>).name === "string"
            ? ((removed as Record<string, unknown>).name as string)
            : "";
        if (removedName) next = pruneHandlersOnPortRemove(next, removedName);
      }
      return next;
    });
    setActiveSelection({ kind: "block" });
  };

  const reorderInArray = (key: string, index: number, delta: -1 | 1, selKind: "input" | "output") => {
    updateActiveSpec((prev) => {
      const list = Array.isArray(prev[key]) ? (prev[key] as unknown[]) : [];
      return { ...prev, [key]: moveItem(list, index, delta) };
    });
    const target = index + delta;
    if (activeSelection.kind === selKind && activeSelection.index === index && target >= 0) {
      setActiveSelection({ kind: selKind, index: target });
    }
  };

  const onMatrixToggle = (handlerIndex: number, portName: string, cap: "uses" | "optional" | "emits") => {
    updateActiveSpec((prev) => {
      const materialized = materializeHandlers(prev, checkedSpec);
      const updated = toggleHandlerMatrix(materialized, handlerIndex, portName, cap);
      return { ...prev, handlers: updated };
    });
  };

  const addHandler = () => {
    const hKind = addHandlerKind || "eos";
    const newHandler: SpecHandlerItem = {
      kind: hKind,
      method: defaultHandlerMethod(hKind, kind),
    };
    if (hKind === "period") newHandler.period = 100_000_000;
    if (hKind === "sync_timeout") newHandler.timeout = 100_000_000;
    if (hKind === "reply" && calls.length > 0) {
      const bound = new Set(effectiveHandlers.filter((h) => h.kind === "reply" && h.call).map((h) => h.call));
      const target =
        calls.map((c) => String(c.name ?? "")).find((n) => n && !bound.has(n)) ?? String(calls[0].name ?? "");
      if (target) {
        newHandler.call = target;
        newHandler.method = `on_${target}_reply`;
      }
    }
    if (hKind === "serve" && serves.length > 0) {
      const bound = new Set(effectiveHandlers.filter((h) => h.kind === "serve" && h.serve).map((h) => h.serve));
      const target =
        serves.map((s) => String(s.name ?? "")).find((n) => n && !bound.has(n)) ?? String(serves[0].name ?? "");
      if (target) {
        newHandler.serve = target;
        newHandler.method = `on_${target}`;
      }
    }
    const nextIdx = effectiveHandlers.length;
    updateActiveSpec((prev) => {
      const materialized = materializeHandlers(prev, checkedSpec);
      materialized.push(newHandler);
      const next: Record<string, unknown> = { ...prev, handlers: materialized };
      if (kindApplies(schema, "form", kind)) next.form = "class";
      return next;
    });
    setActiveSelection({ kind: "handler", index: nextIdx });
  };

  const removeHandler = (index: number) => {
    updateActiveSpec((prev) => {
      const materialized = materializeHandlers(prev, checkedSpec);
      materialized.splice(index, 1);
      const next = { ...prev };
      if (materialized.length > 0) next.handlers = materialized;
      else delete next.handlers;
      return next;
    });
    setActiveSelection({ kind: "block" });
  };

  const triggerCreate = (buildAfter: boolean) => {
    if (hasErrors || checking || creating) return;
    setCreating(true);
    setActionError(null);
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

  const selectedWherePos: SourcePos | null =
    editMode && !inSubView && sourceFile
      ? (whereMap[selectionToPointer(activeSelection)] ?? whereMap[""] ?? null)
      : null;

  const jumpToSourcePos = (pos: SourcePos) => {
    if (!sourceFile) return;
    vscodeApi.postMessage({ type: "openFile", file: sourceFile, line: pos.line, col: pos.col });
  };

  const nameProblems = problemsAtPath(problems, "/name");
  const nameSev = highestSeverity(nameProblems);
  const sigEntries = Object.entries(derived?.signatures ?? {});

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
          {sourceFile && (
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="btn-readonly-open-source"
              onClick={() => vscodeApi.postMessage({ type: "openSource" })}
            >
              Open source
            </button>
          )}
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
        <div className={`se-top-group${isReadOnlyActive ? " se-readonly-body" : ""}`}>
          <span className="se-top-label">Kind</span>
          <SearchableSelect
            testId="kind-select"
            value={kind}
            includeEmptyOption={false}
            searchPlaceholder="Search kinds"
            minMenuWidth={200}
            groups={
              activeMode === "symbol"
                ? BLOCK_KIND_GROUPS.map((g) => ({
                    label: g.label,
                    options: g.kinds.map((k) => ({ value: k, label: k })),
                  }))
                : undefined
            }
            options={activeMode === "type" ? TYPE_EDITOR_KINDS.map((k) => ({ value: k, label: k })) : undefined}
            onChange={(nextVal) => {
              const nextKind = nextVal as SpecKind;
              setActiveSelection({ kind: "block" });
              if (!inSubView) {
                setCreated(null);
                setParamsYamlCreated(null);
              }
              updateActiveSpec((prev) => switchSpecKind(prev, nextKind, schema, packageName));
            }}
          />
        </div>

        <div className="se-top-group">
          <span className="se-top-label">Name</span>
          <input
            type="text"
            className={`se-input se-input-mono ${nameSev === "error" ? "se-input-error" : nameSev === "warning" ? "se-input-warn" : ""}`}
            data-testid="name-input"
            value={name}
            disabled={isReadOnlyActive}
            placeholder={activeMode === "symbol" ? "BlockName" : "TypeName"}
            onChange={(e) => updateActiveSpec((prev) => ({ ...prev, name: e.target.value }))}
          />
        </div>

        {showFormToggle && (
          <div className="se-top-group">
            <span className="se-top-label">Form</span>
            <div className="se-seg" data-testid="form-toggle">
              <button
                type="button"
                data-testid="form-function"
                className={effectiveForm === "function" ? "active" : ""}
                disabled={isReadOnlyActive || Boolean(forcedBy) || !kindApplies(schema, "form", kind)}
                onClick={() =>
                  updateActiveSpec((prev) => {
                    const next: Record<string, unknown> = { ...prev };
                    delete next.form;
                    delete next.handlers;
                    return next;
                  })
                }
              >
                function
              </button>
              <button
                type="button"
                data-testid="form-class"
                className={effectiveForm === "class" ? "active" : ""}
                disabled={isReadOnlyActive || (!kindApplies(schema, "form", kind) && effectiveForm !== "class")}
                onClick={() => updateActiveSpec((prev) => ({ ...prev, form: "class" }))}
              >
                class
              </button>
            </div>
            {forcedBy && (
              <span className="se-pill se-pill-forced" data-testid="forced-by-badge">
                forced: {forcedBy}
              </span>
            )}
          </div>
        )}

        {activeMode === "symbol" && derived?.actuator && (
          <span className="se-pill se-pill-actuator" data-testid="actuator-badge">
            actuator · SAFE_STOP
          </span>
        )}

        <div className="se-top-spacer" />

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

      {/* ---- Main Workspace ---- */}
      <div className="se-main">
        <div className="se-left">
          <div className={`se-stage${isReadOnlyActive ? " se-readonly-stage" : ""}`}>
            {activeMode === "type" ? (
              <TypeEditorStage
                spec={activeSpec}
                derived={derived}
                problems={problems}
                types={types}
                services={services}
                selection={activeSelection}
                robotHardware={robotHardware}
                subView={inSubView}
                paramsYamlCreated={paramsYamlCreated}
                canCreateParamsYaml={Boolean(created) && kind === "params"}
                onSelect={setActiveSelection}
                onUpdateSpec={updateActiveSpec}
                onCreateParamsYaml={() =>
                  vscodeApi.postMessage({ type: "createParamsYaml", spec: cleanupSpecForSend(activeSpec, schema) })
                }
              />
            ) : (
              <>
                {/* ---- KiCad-style Symbol Box ---- */}
                <div className="se-symbol-wrap">
                  <div className={`se-symbol-box ${activeSelection.kind === "block" ? "selected" : ""}`}>
                    <div
                      className="se-symbol-header"
                      data-testid="symbol-header"
                      onClick={() => setActiveSelection({ kind: "block" })}
                    >
                      <span className="se-symbol-title">{name || "<unnamed>"}</span>
                      <div className="se-symbol-meta">
                        <span className="se-pill">{kind}</span>
                        {derived?.form && <span className="se-pill">{derived.form.value}</span>}
                        {checking && <span className="se-muted">checking…</span>}
                      </div>
                    </div>

                    <div className="se-symbol-body">
                      {/* Left: Inputs */}
                      <div className="se-pin-col se-pin-col-in">
                        <div className="se-col-title">
                          <span>Inputs ({inputs.length})</span>
                          {showInputs && (
                            <button
                              type="button"
                              className="se-btn se-btn-xs"
                              data-testid="add-input"
                              onClick={addInput}
                            >
                              + Input
                            </button>
                          )}
                        </div>
                        {!showInputs ? (
                          <div className="se-muted">Not applicable to {kind}</div>
                        ) : inputs.length === 0 ? (
                          <div className="se-muted">No inputs</div>
                        ) : (
                          inputs.map((inp, idx) => {
                            const sev = highestSeverity(problemsAtPath(problems, `/inputs/${idx}`));
                            const isSel = activeSelection.kind === "input" && activeSelection.index === idx;
                            const row = typeRowOf(inp.type, types);
                            const mods = [
                              typeof inp.role === "string" ? inp.role : "",
                              inp.watchdog !== undefined ? "wd" : "",
                              inp.queue !== undefined ? "q" : "",
                              inp.init !== undefined ? "init" : "",
                              Boolean(inp.optional) ? "opt" : "",
                              Boolean(inp.coalesce) ? "coal" : "",
                            ].filter(Boolean);
                            return (
                              <div
                                key={idx}
                                className={`se-pin-row ${isSel ? "selected" : ""}${tagClass(row)}`}
                                data-testid={`pin-in-${idx}`}
                                onClick={() => setActiveSelection({ kind: "input", index: idx })}
                              >
                                <InputPinIcon role={typeof inp.role === "string" ? inp.role : undefined} />
                                <div className="se-pin-info">
                                  <div className="se-pin-name-line">
                                    {sev && <span className={`se-dot se-dot-${sev}`} />}
                                    <span>{String(inp.name ?? "")}</span>
                                    <TypeTagChip row={row} />
                                  </div>
                                  <div className="se-pin-type">
                                    {shortTypeLabel(inp.type)}
                                    {mods.length > 0 ? ` · ${mods.join(" · ")}` : ""}
                                  </div>
                                </div>
                                <div className="se-pin-controls" onClick={(e) => e.stopPropagation()}>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    disabled={idx === 0}
                                    title="Move up"
                                    aria-label="Move up"
                                    onClick={() => reorderInArray("inputs", idx, -1, "input")}
                                  >
                                    <Icon name="arrowUp" size={12} />
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    disabled={idx === inputs.length - 1}
                                    title="Move down"
                                    aria-label="Move down"
                                    onClick={() => reorderInArray("inputs", idx, 1, "input")}
                                  >
                                    <Icon name="arrowDown" size={12} />
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    data-testid={`remove-input-${idx}`}
                                    title="Remove input"
                                    aria-label="Remove input"
                                    onClick={() => removeFromArray("inputs", idx)}
                                  >
                                    <Icon name="x" size={12} />
                                  </button>
                                </div>
                              </div>
                            );
                          })
                        )}
                      </div>

                      {/* Center Core */}
                      <div className="se-symbol-core" onClick={() => setActiveSelection({ kind: "block" })}>
                        {typeof activeSpec.period === "object" && activeSpec.period !== null && (
                          <CoreCard
                            label="period"
                            value={formatDurationValue((activeSpec.period as Record<string, unknown>).period)}
                          />
                        )}
                        {activeSpec.params !== undefined &&
                          (() => {
                            const row = typeRowOf(activeSpec.params, types);
                            const file = row?.file;
                            return (
                              <CoreCard
                                label="params"
                                value={shortTypeLabel(activeSpec.params)}
                                row={row}
                                onOpen={file ? () => vscodeApi.postMessage({ type: "openFile", file }) : undefined}
                              />
                            );
                          })()}
                        {typeof activeSpec.prefix === "string" && activeSpec.prefix && (
                          <CoreCard label="prefix" value={`${activeSpec.prefix}://`} />
                        )}
                        {Boolean(activeSpec.one_instance) && <CoreCard label="instance" value="ONE_INSTANCE" />}
                        {activeSpec.srv !== undefined && (
                          <CoreCard label="srv" value={shortTypeLabel(activeSpec.srv)} />
                        )}
                        {typeof activeSpec.on_error === "string" && activeSpec.on_error && (
                          <CoreCard label="on_error" value={activeSpec.on_error} />
                        )}
                        {!activeSpec.period && !activeSpec.params && !activeSpec.prefix && !activeSpec.srv && (
                          <span className="se-core-empty">Click to edit block properties</span>
                        )}
                      </div>

                      {/* Right: Outputs */}
                      <div className="se-pin-col se-pin-col-out">
                        <div className="se-col-title">
                          <span>Outputs ({outputs.length})</span>
                          {showOutputs && (
                            <button
                              type="button"
                              className="se-btn se-btn-xs"
                              data-testid="add-output"
                              onClick={addOutput}
                            >
                              + Output
                            </button>
                          )}
                        </div>
                        {!showOutputs ? (
                          <div className="se-muted">Not applicable to {kind}</div>
                        ) : outputs.length === 0 ? (
                          <div className="se-muted">No outputs</div>
                        ) : (
                          outputs.map((out, idx) => {
                            const sev = highestSeverity(problemsAtPath(problems, `/outputs/${idx}`));
                            const isSel = activeSelection.kind === "output" && activeSelection.index === idx;
                            const row = typeRowOf(out.type, types);
                            const mods = [
                              Boolean(out.device) ? "dev" : "",
                              out.stream !== undefined ? `stream:${String(out.stream)}` : "",
                              Boolean(out.guaranteed) ? "guar" : "",
                            ].filter(Boolean);
                            return (
                              <div
                                key={idx}
                                className={`se-pin-row se-pin-row-out ${isSel ? "selected" : ""}${tagClass(row)}`}
                                data-testid={`pin-out-${idx}`}
                                onClick={() => setActiveSelection({ kind: "output", index: idx })}
                              >
                                <div className="se-pin-controls" onClick={(e) => e.stopPropagation()}>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    disabled={idx === 0}
                                    title="Move up"
                                    aria-label="Move up"
                                    onClick={() => reorderInArray("outputs", idx, -1, "output")}
                                  >
                                    <Icon name="arrowUp" size={12} />
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    disabled={idx === outputs.length - 1}
                                    title="Move down"
                                    aria-label="Move down"
                                    onClick={() => reorderInArray("outputs", idx, 1, "output")}
                                  >
                                    <Icon name="arrowDown" size={12} />
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    data-testid={`remove-output-${idx}`}
                                    title="Remove output"
                                    aria-label="Remove output"
                                    onClick={() => removeFromArray("outputs", idx)}
                                  >
                                    <Icon name="x" size={12} />
                                  </button>
                                </div>
                                <div className="se-pin-info">
                                  <div className="se-pin-name-line">
                                    <TypeTagChip row={row} />
                                    <span>{String(out.name ?? "")}</span>
                                    {sev && <span className={`se-dot se-dot-${sev}`} />}
                                  </div>
                                  <div className="se-pin-type">
                                    {shortTypeLabel(out.type)}
                                    {mods.length > 0 ? ` · ${mods.join(" · ")}` : ""}
                                  </div>
                                </div>
                                <OutputPinIcon device={Boolean(out.device)} />
                              </div>
                            );
                          })
                        )}
                      </div>
                    </div>

                    {/* Bottom Peripheral Strip (resources, calls, serves) */}
                    {(showResources || showCalls || showServes) && (
                      <div className="se-peripherals">
                        {showResources && (
                          <div className="se-periph-group">
                            <span className="se-periph-label">Resources</span>
                            {resources.map((r, idx) => {
                              const sev = highestSeverity(problemsAtPath(problems, `/resources/${idx}`));
                              const isSel = activeSelection.kind === "resource" && activeSelection.index === idx;
                              return (
                                <span
                                  key={idx}
                                  className={`se-periph-chip ${isSel ? "selected" : ""}`}
                                  data-testid={`periph-res-${idx}`}
                                  onClick={() => setActiveSelection({ kind: "resource", index: idx })}
                                >
                                  {sev && <span className={`se-dot se-dot-${sev}`} />}
                                  <span>{String(r.name ?? "")}</span>
                                  {typeof r.access === "string" && <span className="se-chip">{r.access}</span>}
                                  {Boolean(r.nonblocking) && <span className="se-chip">NB</span>}
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    aria-label="Remove resource"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("resources", idx);
                                    }}
                                  >
                                    <Icon name="x" size={12} />
                                  </button>
                                </span>
                              );
                            })}
                            <button
                              type="button"
                              className="se-btn se-btn-xs"
                              data-testid="add-resource"
                              onClick={addResource}
                            >
                              + Resource
                            </button>
                          </div>
                        )}

                        {showCalls && (
                          <div className="se-periph-group">
                            <span className="se-periph-label">Calls</span>
                            {calls.map((c, idx) => {
                              const sev = highestSeverity(problemsAtPath(problems, `/calls/${idx}`));
                              const isSel = activeSelection.kind === "call" && activeSelection.index === idx;
                              return (
                                <span
                                  key={idx}
                                  className={`se-periph-chip ${isSel ? "selected" : ""}`}
                                  data-testid={`periph-call-${idx}`}
                                  onClick={() => setActiveSelection({ kind: "call", index: idx })}
                                >
                                  {sev && <span className={`se-dot se-dot-${sev}`} />}
                                  <span>{String(c.name ?? "")}</span>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    aria-label="Remove call"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("calls", idx);
                                    }}
                                  >
                                    <Icon name="x" size={12} />
                                  </button>
                                </span>
                              );
                            })}
                            <button type="button" className="se-btn se-btn-xs" data-testid="add-call" onClick={addCall}>
                              + Call
                            </button>
                          </div>
                        )}

                        {showServes && (
                          <div className="se-periph-group">
                            <span className="se-periph-label">Serves</span>
                            {serves.map((s, idx) => {
                              const sev = highestSeverity(problemsAtPath(problems, `/serves/${idx}`));
                              const isSel = activeSelection.kind === "serve" && activeSelection.index === idx;
                              return (
                                <span
                                  key={idx}
                                  className={`se-periph-chip ${isSel ? "selected" : ""}`}
                                  data-testid={`periph-serve-${idx}`}
                                  onClick={() => setActiveSelection({ kind: "serve", index: idx })}
                                >
                                  {sev && <span className={`se-dot se-dot-${sev}`} />}
                                  <span>{String(s.name ?? "")}</span>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-icon se-btn-ghost"
                                    aria-label="Remove serve"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("serves", idx);
                                    }}
                                  >
                                    <Icon name="x" size={12} />
                                  </button>
                                </span>
                              );
                            })}
                            <button
                              type="button"
                              className="se-btn se-btn-xs"
                              data-testid="add-serve"
                              onClick={addServe}
                            >
                              + Serve
                            </button>
                          </div>
                        )}
                      </div>
                    )}
                  </div>
                </div>

                {/* ---- Function Signatures (when function form) ---- */}
                {!showMatrix && sigEntries.length > 0 && (
                  <div className="se-section" data-testid="signatures-box">
                    <div className="se-section-head">
                      <span>Derived Signature</span>
                    </div>
                    <div className="se-sig-list">
                      {sigEntries.map(([fn, sig]) => (
                        <div key={fn} className="se-sig-line">
                          {sig}
                        </div>
                      ))}
                    </div>
                  </div>
                )}

                {/* ---- Class Handler Matrix (100% driven by derived.matrix) ---- */}
                {showMatrix && (
                  <div className="se-section" data-testid="handler-matrix">
                    <div className="se-section-head">
                      <span>Handler Matrix ({effectiveHandlers.length})</span>
                      <div className="se-field-row">
                        <select
                          className="se-select"
                          data-testid="add-handler-kind"
                          value={addHandlerKind}
                          onChange={(e) => setAddHandlerKind(e.target.value)}
                        >
                          {handlerKindEnum.map((hk) => (
                            <option key={hk} value={hk}>
                              {hk}
                            </option>
                          ))}
                        </select>
                        <button
                          type="button"
                          className="se-btn se-btn-xs"
                          data-testid="add-handler-btn"
                          onClick={addHandler}
                        >
                          + Handler
                        </button>
                      </div>
                    </div>
                    <div className="se-matrix-scroll">
                      <table className="se-matrix">
                        <thead>
                          <tr>
                            <th>Handler / Signature</th>
                            {matrixPorts.map((p) => (
                              <th key={`${p.group}:${p.name}`}>
                                <div>{p.name}</div>
                                <div className="se-matrix-port-group">{p.group}</div>
                              </th>
                            ))}
                          </tr>
                        </thead>
                        <tbody>
                          {effectiveHandlers.map((h, hIdx) => {
                            const method = h.method || defaultHandlerMethod(h.kind, kind);
                            const rowMatrix = matrix?.[method] ?? {};
                            const sig = derived?.signatures?.[method];
                            const hSev = highestSeverity(problemsAtPath(problems, `/handlers/${hIdx}`));
                            const isSel = activeSelection.kind === "handler" && activeSelection.index === hIdx;
                            return (
                              <tr key={`${method}:${hIdx}`} className={isSel ? "selected" : ""}>
                                <td
                                  className="se-matrix-handler-cell"
                                  data-testid={`handler-row-${hIdx}`}
                                  onClick={() => setActiveSelection({ kind: "handler", index: hIdx })}
                                >
                                  <div className="se-handler-row-head">
                                    <span className="se-handler-head-left">
                                      {hSev && <span className={`se-dot se-dot-${hSev}`} />}
                                      <span className="se-chip">{h.kind}</span>
                                      <span className="se-handler-method">{method}</span>
                                    </span>
                                    <button
                                      type="button"
                                      className="se-btn se-btn-icon se-btn-ghost"
                                      title="Remove handler"
                                      aria-label="Remove handler"
                                      onClick={(e) => {
                                        e.stopPropagation();
                                        removeHandler(hIdx);
                                      }}
                                    >
                                      <Icon name="x" size={12} />
                                    </button>
                                  </div>
                                  {sig && <div className="se-handler-sig">{sig}</div>}
                                </td>
                                {matrixPorts.map((p) => {
                                  const allowed = rowMatrix[p.name] ?? [];
                                  if (allowed.length === 0) {
                                    return (
                                      <td key={`${p.group}:${p.name}`}>
                                        <span className="se-matrix-empty">·</span>
                                      </td>
                                    );
                                  }
                                  const uState = handlerUsesPort(h, p.name);
                                  const emits = handlerEmitsPort(h, p.name);
                                  return (
                                    <td key={`${p.group}:${p.name}`} data-testid={`matrix-${method}-${p.name}`}>
                                      <div className="se-matrix-cell-controls">
                                        {allowed.includes("trigger") && <span className="se-matrix-trig">trig</span>}
                                        {allowed.includes("uses") && (
                                          <label className="se-matrix-check" title={`USES("${p.name}")`}>
                                            <input
                                              type="checkbox"
                                              data-testid={`cell-${method}-${p.name}-uses`}
                                              checked={uState.used}
                                              onChange={() => onMatrixToggle(hIdx, p.name, "uses")}
                                            />
                                            <span>U</span>
                                          </label>
                                        )}
                                        {allowed.includes("optional") && (
                                          <label className="se-matrix-check" title={`Optional USES("${p.name}")`}>
                                            <input
                                              type="checkbox"
                                              data-testid={`cell-${method}-${p.name}-optional`}
                                              checked={uState.optional}
                                              onChange={() => onMatrixToggle(hIdx, p.name, "optional")}
                                            />
                                            <span>?</span>
                                          </label>
                                        )}
                                        {allowed.includes("emits") && (
                                          <label className="se-matrix-check" title={`EMITS("${p.name}")`}>
                                            <input
                                              type="checkbox"
                                              data-testid={`cell-${method}-${p.name}-emits`}
                                              checked={emits}
                                              onChange={() => onMatrixToggle(hIdx, p.name, "emits")}
                                            />
                                            <span>E</span>
                                          </label>
                                        )}
                                      </div>
                                    </td>
                                  );
                                })}
                              </tr>
                            );
                          })}
                        </tbody>
                      </table>
                    </div>
                  </div>
                )}
              </>
            )}
          </div>

          {/* ---- Bottom Drawer: Problems / Preview / Build ---- */}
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
                        onClick={() => setActiveSelection(selectionFromPointer(p.path))}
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
                          ? "Fix errors above to preview cross-file diff"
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
                      {hasErrors ? "Fix errors above to preview generated files" : "No file preview available"}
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
                    <span className="se-field-label">ROS packages added to CMakeLists.txt / package.xml</span>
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
        </div>

        {/* ---- Right Sidebar: Schema-driven Property Panel ---- */}
        <aside className="se-props" data-testid="property-panel">
          <SpecPropertyPanel
            activeMode={activeMode}
            activeSpec={activeSpec}
            activeSelection={activeSelection}
            kind={kind}
            schema={schema}
            types={types}
            services={services}
            problems={problems}
            effectiveHandlers={effectiveHandlers}
            checkedSpec={checkedSpec}
            inSubView={inSubView}
            readOnly={isReadOnlyActive}
            wherePos={selectedWherePos}
            onJumpToSource={jumpToSourcePos}
            onSelect={setActiveSelection}
            onUpdateSpec={updateActiveSpec}
            onUpdateArrayItem={updateArrayItem}
            onOpenSubViewForPin={openSubViewForPin}
          />
        </aside>
      </div>
    </div>
  );
}

class SpecErrorBoundary extends Component<{ children: ReactNode }, { error: Error | null }> {
  state: { error: Error | null } = { error: null };

  static getDerivedStateFromError(error: Error) {
    return { error };
  }

  componentDidCatch(_error: Error, _info: ErrorInfo) {
    // Error is rendered in the fallback banner below.
  }

  render() {
    if (this.state.error) {
      return (
        <div className="se-root">
          <div className="se-banner se-banner-error" data-testid="render-error">
            <span>Spec Editor crashed: {this.state.error.message || String(this.state.error)}</span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => this.setState({ error: null })}>
              Retry
            </button>
          </div>
        </div>
      );
    }
    return this.props.children;
  }
}

createRoot(document.getElementById("root")!).render(
  <SpecErrorBoundary>
    <App />
  </SpecErrorBoundary>,
);
