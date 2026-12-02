// Symbol Editor & Type Editor Webview (block editor plan 2a.3 / 2a.4).
// Pure React JSX auto-escaping, strict CSP, zero unsafe DOM sinks, zero native browser popups.
import "./spec_editor.css";
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { createRoot } from "react-dom/client";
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
  schemaFieldsFor,
  selectionFromPointer,
  switchSpecKind,
  toggleHandlerMatrix,
  TYPE_EDITOR_KINDS,
} from "../shared/spec_model";
import type { SpecHandlerItem, SpecSelection } from "../shared/spec_model";
import type {
  FromSpecWebview,
  RobotHardwareCandidate,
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
import { TypeEditorStage } from "./spec_type_view";
import {
  InputPinIcon,
  OutputPinIcon,
  SchemaFieldControl,
  SearchableSelect,
} from "./spec_widgets";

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

// Target on the Symbol Editor spec to backfill when the inline "New type…" sub-view completes (D3).
type SubViewTarget =
  | { scope: "array"; arrayKey: "inputs" | "outputs" | "resources" | "calls" | "serves"; index: number; propKey: "type" | "srv"; label: string }
  | { scope: "block"; propKey: "params" | "srv"; label: string };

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
  if (kind === "safe_stop" || kind === "read" || kind === "tick" || kind === "start" || kind === "running" || kind === "halted") {
    return kind;
  }
  return `on_${kind}`;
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

  // Inline "New type…" sub-view pushed from a Symbol Editor pin (D3)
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
  const [bottomTab, setBottomTab] = useState<"problems" | "preview" | "build">("preview");
  const [activePreviewFile, setActivePreviewFile] = useState<string>("");
  const [addHandlerKind, setAddHandlerKind] = useState<string>("eos");

  const seqRef = useRef(0);
  const latestAppliedSeq = useRef(-1);
  const debounceRef = useRef<number | undefined>(undefined);
  const initializedRef = useRef(false);
  const schemaRef = useRef<SpecSchema | null>(null);
  const packageNameRef = useRef("");
  const subViewTargetRef = useRef<SubViewTarget | null>(null);

  useEffect(() => {
    schemaRef.current = schema;
  }, [schema]);
  useEffect(() => {
    packageNameRef.current = packageName;
  }, [packageName]);
  useEffect(() => {
    subViewTargetRef.current = subViewTarget;
  }, [subViewTarget]);

  const scheduleCheck = useCallback((nextSpec: Record<string, unknown>, currentSchema: SpecSchema | null) => {
    if (!currentSchema) return;
    if (debounceRef.current !== undefined) window.clearTimeout(debounceRef.current);
    setChecking(true);
    setActionError(null);
    const seq = ++seqRef.current;
    const cleaned = cleanupSpecForSend(nextSpec, currentSchema);
    debounceRef.current = window.setTimeout(() => {
      vscodeApi.postMessage({ type: "check", seq, spec: cleaned });
    }, 90);
  }, []);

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
        setMode(data.mode);
        setSchema(data.schema);
        setSpec(data.spec);
        setTypes(data.types);
        setServices(data.services);
        setPackageName(data.packageName);
        setNewerMinor(data.newerMinor);
        setRobotHardware(data.robotHardware ?? []);
        setFatalError(null);
        setSelection({ kind: "block" });
        setSubViewTarget(null);
        setSubViewSpec(null);
        initializedRef.current = true;
      } else if (data.type === "checked") {
        if (data.seq < latestAppliedSeq.current) return;
        latestAppliedSeq.current = data.seq;
        setChecking(false);
        setCheckResult(data.result);
        setCheckError(data.error);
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
              scheduleCheck(updated, schemaRef.current);
              return updated;
            });
          } else {
            setSpec((prev) => {
              if (prev) scheduleCheck(prev, schemaRef.current);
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

  const updateActiveSpec = useCallback(
    (updater: (prev: Record<string, unknown>) => Record<string, unknown>) => {
      if (inSubView) {
        setSubViewSpec((prev) => {
          if (!prev) return prev;
          const next = updater(prev);
          scheduleCheck(next, schema);
          return next;
        });
      } else {
        setSpec((prev) => {
          if (!prev) return prev;
          const next = updater(prev);
          scheduleCheck(next, schema);
          return next;
        });
      }
    },
    [inSubView, schema, scheduleCheck],
  );

  const openSubViewForPin = useCallback(
    (target: SubViewTarget, initialKind: SpecKind) => {
      const starter = defaultSpecForKind(initialKind, packageName);
      setSubViewTarget(target);
      setSubViewSpec(starter);
      setSubViewSelection({ kind: "block" });
      setActionError(null);
      scheduleCheck(starter, schema);
    },
    [packageName, schema, scheduleCheck],
  );

  const cancelSubView = useCallback(() => {
    setSubViewTarget(null);
    setSubViewSpec(null);
    setSubViewSelection({ kind: "block" });
    setActionError(null);
    if (spec) scheduleCheck(spec, schema);
  }, [spec, schema, scheduleCheck]);

  const problems: SpecProblem[] = checkResult?.problems ?? [];
  const derived = checkResult?.derived ?? null;
  const checkedSpec = checkResult?.spec ?? null;
  const errors = useMemo(() => problems.filter((p) => p.severity === "error"), [problems]);
  const warnings = useMemo(() => problems.filter((p) => p.severity === "warning"), [problems]);
  const hasErrors = errors.length > 0 || checkError !== null;

  const previewFiles = useMemo(() => Object.entries(derived?.files ?? {}), [derived]);
  useEffect(() => {
    if (previewFiles.length > 0 && !previewFiles.some(([f]) => f === activePreviewFile)) {
      setActivePreviewFile(previewFiles[0][0]);
    }
  }, [previewFiles, activePreviewFile]);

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
  const updateArrayItem = (key: string, index: number, mutator: (item: Record<string, unknown>) => Record<string, unknown>) => {
    updateActiveSpec((prev) => {
      const list = Array.isArray(prev[key]) ? cloneJson(prev[key] as Record<string, unknown>[]) : [];
      if (!list[index]) return prev;
      list[index] = mutator(list[index]);
      return { ...prev, [key]: list };
    });
  };

  const addInput = () => {
    const existing = inputs.map((p) => String(p.name ?? ""));
    const newName = nextPortName("in", existing);
    const defaultRole = kind.startsWith("bt_") ? "latest" : kind === "ros_output" || kind === "tf_output" ? undefined : "trigger";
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
      resources: [...(Array.isArray(prev.resources) ? prev.resources : []), { name: newName, type: { id: "fw/float64" }, access: "read" }],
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
      list.splice(index, 1);
      const next = { ...prev, [key]: list };
      if (list.length === 0) delete next[key];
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
      const target = calls.map((c) => String(c.name ?? "")).find((n) => n && !bound.has(n)) ?? String(calls[0].name ?? "");
      if (target) {
        newHandler.call = target;
        newHandler.method = `on_${target}_reply`;
      }
    }
    if (hKind === "serve" && serves.length > 0) {
      const bound = new Set(effectiveHandlers.filter((h) => h.kind === "serve" && h.serve).map((h) => h.serve));
      const target = serves.map((s) => String(s.name ?? "")).find((n) => n && !bound.has(n)) ?? String(serves[0].name ?? "");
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

  // ---- Property Panel rendering ----
  const renderPropertyPanel = () => {
    if (activeSelection.kind === "input") {
      const item = inputs[activeSelection.index];
      if (!item) return <div className="se-muted">Select an element to edit its properties.</div>;
      const fields = schemaFieldsFor(schema, "input", kind);
      const basePath = `/inputs/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>Input: {String(item.name ?? "")}</span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
              Block
            </button>
          </div>
          <div className="se-props-body">
            {fields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateArrayItem("inputs", activeSelection.index, (cur) => {
                    const next = { ...cur };
                    if (v === undefined) delete next[f.name];
                    else next[f.name] = v;
                    return next;
                  })
                }
                schema={schema}
                types={types}
                services={services}
                problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
                onNewType={
                  f.name === "type" && !inSubView
                    ? () =>
                        openSubViewForPin(
                          { scope: "array", arrayKey: "inputs", index: activeSelection.index, propKey: "type", label: `input "${String(item.name ?? "")}"` },
                          "type",
                        )
                    : undefined
                }
                testId={`prop-input-${f.name}`}
              />
            ))}
          </div>
        </>
      );
    }

    if (activeSelection.kind === "output") {
      const item = outputs[activeSelection.index];
      if (!item) return <div className="se-muted">Select an element to edit its properties.</div>;
      const fields = schemaFieldsFor(schema, "output", kind);
      const basePath = `/outputs/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>Output: {String(item.name ?? "")}</span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
              Block
            </button>
          </div>
          <div className="se-props-body">
            {fields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateArrayItem("outputs", activeSelection.index, (cur) => {
                    const next = { ...cur };
                    if (v === undefined) delete next[f.name];
                    else next[f.name] = v;
                    return next;
                  })
                }
                schema={schema}
                types={types}
                services={services}
                problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
                onNewType={
                  f.name === "type" && !inSubView
                    ? () =>
                        openSubViewForPin(
                          { scope: "array", arrayKey: "outputs", index: activeSelection.index, propKey: "type", label: `output "${String(item.name ?? "")}"` },
                          "type",
                        )
                    : undefined
                }
                testId={`prop-output-${f.name}`}
              />
            ))}
          </div>
        </>
      );
    }

    if (activeSelection.kind === "resource" || activeSelection.kind === "call" || activeSelection.kind === "serve") {
      const key = activeSelection.kind === "resource" ? "resources" : activeSelection.kind === "call" ? "calls" : "serves";
      const list = activeSelection.kind === "resource" ? resources : activeSelection.kind === "call" ? calls : serves;
      const item = list[activeSelection.index];
      if (!item) return <div className="se-muted">Select an element to edit its properties.</div>;
      const fields = schemaFieldsFor(schema, activeSelection.kind, kind);
      const basePath = `/${key}/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>
              {activeSelection.kind}: {String(item.name ?? "")}
            </span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
              Block
            </button>
          </div>
          <div className="se-props-body">
            {fields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateArrayItem(key, activeSelection.index, (cur) => {
                    const next = { ...cur };
                    if (v === undefined) delete next[f.name];
                    else next[f.name] = v;
                    return next;
                  })
                }
                schema={schema}
                types={types}
                services={services}
                problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
                onNewType={
                  (f.name === "type" || f.name === "srv") && !inSubView
                    ? () =>
                        openSubViewForPin(
                          {
                            scope: "array",
                            arrayKey: key,
                            index: activeSelection.index,
                            propKey: f.name as "type" | "srv",
                            label: `${activeSelection.kind} "${String(item.name ?? "")}"`,
                          },
                          f.name === "srv" ? "service" : "type",
                        )
                    : undefined
                }
                testId={`prop-${activeSelection.kind}-${f.name}`}
              />
            ))}
          </div>
        </>
      );
    }

    if (activeSelection.kind === "handler") {
      const item = effectiveHandlers[activeSelection.index];
      if (!item) return <div className="se-muted">Select a handler to edit its properties.</div>;
      const fields = schemaFieldsFor(schema, "handler", kind).filter((f) => f.name !== "uses" && f.name !== "emits");
      const basePath = `/handlers/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>Handler: {String(item.method ?? item.kind)}</span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
              Block
            </button>
          </div>
          <div className="se-props-body">
            {fields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateActiveSpec((prev) => {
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

    // Type Editor item selections (field / request / response / group / constant)
    if (activeSelection.kind === "field" || activeSelection.kind === "request" || activeSelection.kind === "response") {
      const listKey = activeSelection.kind === "field" ? "fields" : activeSelection.kind;
      const list = (Array.isArray(activeSpec[listKey]) ? activeSpec[listKey] : []) as Record<string, unknown>[];
      const item = list[activeSelection.index];
      if (!item) return <div className="se-muted">Select a field to edit its properties.</div>;
      const allFields = schemaFieldsFor(schema, "field");
      const visibleFields = allFields.filter((f) => {
        if (kind === "msg") return f.name === "name" || f.name === "type";
        if (kind === "hardware") return f.name === "name" || f.name === "type" || f.name === "unit";
        if (kind === "type" || kind === "service") return f.name === "name" || f.name === "type" || f.name === "init";
        if (kind === "params") return f.name !== "init";
        return true;
      });
      const basePath = `/${listKey}/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>Field: {String(item.name ?? "")}</span>
            <div className="se-banner-actions">
              <button
                type="button"
                className="se-btn se-btn-xs"
                data-testid="prop-field-remove"
                onClick={() => {
                  const idx = activeSelection.index;
                  updateActiveSpec((prev) => {
                    const cur = Array.isArray(prev[listKey]) ? cloneJson(prev[listKey] as unknown[]) : [];
                    cur.splice(idx, 1);
                    return { ...prev, [listKey]: cur };
                  });
                  setActiveSelection({ kind: "block" });
                }}
              >
                Remove
              </button>
              <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
                {kind}
              </button>
            </div>
          </div>
          <div className="se-props-body">
            {visibleFields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateArrayItem(listKey, activeSelection.index, (cur) => {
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

    if (activeSelection.kind === "group" || activeSelection.kind === "constant") {
      const listKey = activeSelection.kind === "group" ? "groups" : "constants";
      const list = (Array.isArray(activeSpec[listKey]) ? activeSpec[listKey] : []) as Record<string, unknown>[];
      const item = list[activeSelection.index];
      if (!item) return <div className="se-muted">Select an entry to edit its properties.</div>;
      const fields = schemaFieldsFor(schema, activeSelection.kind, kind);
      const basePath = `/${listKey}/${activeSelection.index}`;
      return (
        <>
          <div className="se-props-head">
            <span>
              {activeSelection.kind}: {String(item.name ?? "")}
            </span>
            <button type="button" className="se-btn se-btn-xs" onClick={() => setActiveSelection({ kind: "block" })}>
              {kind}
            </button>
          </div>
          <div className="se-props-body">
            {fields.map((f) => (
              <SchemaFieldControl
                key={f.name}
                field={f}
                value={item[f.name]}
                onChange={(v) =>
                  updateArrayItem(listKey, activeSelection.index, (cur) => {
                    const next = { ...cur };
                    if (v === undefined) delete next[f.name];
                    else next[f.name] = v;
                    return next;
                  })
                }
                schema={schema}
                types={types}
                services={services}
                problems={problemsAtPath(problems, `${basePath}/${f.name}`)}
                testId={`prop-${activeSelection.kind}-${f.name}`}
              />
            ))}
          </div>
        </>
      );
    }

    // Default: Block or Type body properties (driven 100% by schema, automatically includes BE11 newer-minor optional keys!)
    const skip = activeMode === "symbol" ? BLOCK_TOP_HANDLED_KEYS : TYPE_TOP_HANDLED_KEYS;
    const bodyFields = schemaFieldsFor(schema, "spec", kind).filter((f) => !skip.has(f.name));
    return (
      <>
        <div className="se-props-head">
          <span>{activeMode === "symbol" ? `Block Properties (${kind})` : `Type Properties (${kind})`}</span>
        </div>
        <div className="se-props-body">
          {bodyFields.map((f) => (
            <SchemaFieldControl
              key={f.name}
              field={f}
              value={activeSpec[f.name]}
              onChange={(v) =>
                updateActiveSpec((prev) => {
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
                      openSubViewForPin(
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
  };

  const nameProblems = problemsAtPath(problems, "/name");
  const nameSev = highestSeverity(nameProblems);
  const sigEntries = Object.entries(derived?.signatures ?? {});

  return (
    <div className="se-root" data-mode={activeMode} data-subview={inSubView ? "true" : "false"}>
      {inSubView && subViewTarget && (
        <div className="se-subview-bar" data-testid="subview-bar">
          <button
            type="button"
            className="se-btn se-btn-xs"
            data-testid="btn-subview-back"
            onClick={cancelSubView}
          >
            ← Back to {String(spec?.name ?? "Block")}
          </button>
          <span>New type for {subViewTarget.label}</span>
        </div>
      )}
      {newerMinor && (
        <div className="se-banner se-banner-info" data-testid="newer-minor-banner">
          <span>
            fw speaks fw_spec {schema["x-fw-version"]} (newer minor): extra optional fields are editable in the property panel.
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
        <div className="se-top-group">
          <span className="se-top-label">Kind</span>
          <SearchableSelect
            testId="kind-select"
            value={kind}
            includeEmptyOption={false}
            searchPlaceholder="Search kinds…"
            minMenuWidth={200}
            groups={
              activeMode === "symbol"
                ? BLOCK_KIND_GROUPS.map((g) => ({
                    label: g.label,
                    options: g.kinds.map((k) => ({ value: k, label: k })),
                  }))
                : undefined
            }
            options={
              activeMode === "type"
                ? TYPE_EDITOR_KINDS.map((k) => ({ value: k, label: k }))
                : undefined
            }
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
                disabled={Boolean(forcedBy) || !kindApplies(schema, "form", kind)}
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
                disabled={!kindApplies(schema, "form", kind) && effectiveForm !== "class"}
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

        {derived?.writes && derived.writes.length > 0 && (
          <span className="se-target-path" data-testid="target-path" title={derived.writes.join(", ")}>
            {derived.writes.join(", ")}
          </span>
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
          <div className="se-stage">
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
                            return (
                              <div
                                key={idx}
                                className={`se-pin-row ${isSel ? "selected" : ""}`}
                                data-testid={`pin-in-${idx}`}
                                onClick={() => setActiveSelection({ kind: "input", index: idx })}
                              >
                                <InputPinIcon role={typeof inp.role === "string" ? inp.role : undefined} />
                                <div className="se-pin-info">
                                  <div className="se-pin-name-line">
                                    {sev && <span className={`se-dot se-dot-${sev}`} />}
                                    <span>{String(inp.name ?? "")}</span>
                                    {typeof inp.role === "string" && <span className="se-chip">{inp.role}</span>}
                                    {inp.watchdog !== undefined && <span className="se-chip">wd</span>}
                                    {inp.queue !== undefined && <span className="se-chip">q</span>}
                                    {inp.init !== undefined && <span className="se-chip">init</span>}
                                    {Boolean(inp.optional) && <span className="se-chip">opt</span>}
                                    {Boolean(inp.coalesce) && <span className="se-chip">coal</span>}
                                  </div>
                                  <div className="se-pin-type">{shortTypeLabel(inp.type)}</div>
                                </div>
                                <div className="se-pin-controls" onClick={(e) => e.stopPropagation()}>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    disabled={idx === 0}
                                    title="Move up"
                                    onClick={() => reorderInArray("inputs", idx, -1, "input")}
                                  >
                                    ↑
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    disabled={idx === inputs.length - 1}
                                    title="Move down"
                                    onClick={() => reorderInArray("inputs", idx, 1, "input")}
                                  >
                                    ↓
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    title="Remove input"
                                    onClick={() => removeFromArray("inputs", idx)}
                                  >
                                    ×
                                  </button>
                                </div>
                              </div>
                            );
                          })
                        )}
                      </div>

                      {/* Center Core */}
                      <div className="se-symbol-core" onClick={() => setActiveSelection({ kind: "block" })}>
                        {activeSpec.period !== undefined && (
                          <div className="se-core-item">
                            period: {formatDurationValue((activeSpec.period as Record<string, unknown>).period)}
                          </div>
                        )}
                        {activeSpec.params !== undefined && (
                          <div className="se-core-item">params: {shortTypeLabel(activeSpec.params)}</div>
                        )}
                        {typeof activeSpec.prefix === "string" && activeSpec.prefix && (
                          <div className="se-core-item">prefix: {activeSpec.prefix}://</div>
                        )}
                        {Boolean(activeSpec.one_instance) && <div className="se-core-item">ONE_INSTANCE</div>}
                        {activeSpec.srv !== undefined && (
                          <div className="se-core-item">srv: {shortTypeLabel(activeSpec.srv)}</div>
                        )}
                        {typeof activeSpec.on_error === "string" && activeSpec.on_error && (
                          <div className="se-core-item">on_error: {activeSpec.on_error}</div>
                        )}
                        {!activeSpec.period && !activeSpec.params && !activeSpec.prefix && !activeSpec.srv && (
                          <span>Click to edit block properties</span>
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
                            return (
                              <div
                                key={idx}
                                className={`se-pin-row se-pin-row-out ${isSel ? "selected" : ""}`}
                                data-testid={`pin-out-${idx}`}
                                onClick={() => setActiveSelection({ kind: "output", index: idx })}
                              >
                                <div className="se-pin-controls" onClick={(e) => e.stopPropagation()}>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    disabled={idx === 0}
                                    title="Move up"
                                    onClick={() => reorderInArray("outputs", idx, -1, "output")}
                                  >
                                    ↑
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    disabled={idx === outputs.length - 1}
                                    title="Move down"
                                    onClick={() => reorderInArray("outputs", idx, 1, "output")}
                                  >
                                    ↓
                                  </button>
                                  <button
                                    type="button"
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    title="Remove output"
                                    onClick={() => removeFromArray("outputs", idx)}
                                  >
                                    ×
                                  </button>
                                </div>
                                <div className="se-pin-info">
                                  <div className="se-pin-name-line">
                                    {Boolean(out.device) && <span className="se-chip">dev</span>}
                                    {out.stream !== undefined && <span className="se-chip">stream:{String(out.stream)}</span>}
                                    {Boolean(out.guaranteed) && <span className="se-chip">guar</span>}
                                    <span>{String(out.name ?? "")}</span>
                                    {sev && <span className={`se-dot se-dot-${sev}`} />}
                                  </div>
                                  <div className="se-pin-type">{shortTypeLabel(out.type)}</div>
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
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("resources", idx);
                                    }}
                                  >
                                    ×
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
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("calls", idx);
                                    }}
                                  >
                                    ×
                                  </button>
                                </span>
                              );
                            })}
                            <button
                              type="button"
                              className="se-btn se-btn-xs"
                              data-testid="add-call"
                              onClick={addCall}
                            >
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
                                    className="se-btn se-btn-xs se-btn-ghost"
                                    onClick={(e) => {
                                      e.stopPropagation();
                                      removeFromArray("serves", idx);
                                    }}
                                  >
                                    ×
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

                {/* ---- Class Handler Matrix (BE6: 100% driven by derived.matrix) ---- */}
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
                                <div className="se-chip">{p.group}</div>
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
                                    <span>
                                      {hSev && <span className={`se-dot se-dot-${hSev}`} />}{" "}
                                      <span className="se-chip">{h.kind}</span>{" "}
                                      <span className="se-handler-method">{method}</span>
                                    </span>
                                    <button
                                      type="button"
                                      className="se-btn se-btn-xs se-btn-ghost"
                                      title="Remove handler"
                                      onClick={(e) => {
                                        e.stopPropagation();
                                        removeHandler(hIdx);
                                      }}
                                    >
                                      ×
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
                                        {allowed.includes("trigger") && <span className="se-pill">TRIG</span>}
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
                <span className="se-pill" data-testid="problems-count">
                  {errors.length}E / {warnings.length}W
                </span>
              </button>
              <button
                type="button"
                className={`se-tab ${bottomTab === "preview" ? "active" : ""}`}
                data-testid="tab-preview"
                onClick={() => setBottomTab("preview")}
              >
                <span>Preview</span>
                <span className="se-pill">{previewFiles.length}</span>
              </button>
              <button
                type="button"
                className={`se-tab ${bottomTab === "build" ? "active" : ""}`}
                data-testid="tab-build"
                onClick={() => setBottomTab("build")}
              >
                <span>Build</span>
                <span className="se-pill">{derived?.build.length ?? 0}</span>
              </button>
            </div>

            <div className="se-bottom-body">
              {bottomTab === "problems" && (
                <div className="se-problem-list" data-testid="problems-list">
                  {problems.length === 0 ? (
                    <div className="se-muted">No problems.</div>
                  ) : (
                    problems.map((p, i) => (
                      <div
                        key={i}
                        className="se-problem-item"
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

              {bottomTab === "preview" && (
                <div data-testid="preview-pane">
                  {previewFiles.length === 0 ? (
                    <div className="se-muted">
                      {hasErrors ? "Fix errors above to preview generated files." : "No file preview available."}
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
          {renderPropertyPanel()}
        </aside>
      </div>
    </div>
  );
}

createRoot(document.getElementById("root")!).render(<App />);
