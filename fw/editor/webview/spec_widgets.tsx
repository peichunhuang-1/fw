// Reusable schema-driven controls and inline JSX SVG pin glyphs for the Spec Editor (block editor plan 2a.3 / 2a.4).
// Security: 100% React JSX auto-escaping; zero dangerouslySetInnerHTML / innerHTML; zero alert/confirm/prompt/console.log.
import { useEffect, useMemo, useState } from "react";
import {
  FIELD_SCALAR_TYPES,
  fieldTypeCandidatesForKind,
  formatDurationValue,
  formatFieldValueInput,
  FW_UNITS,
  isCppExpr,
  MSG_SCALAR_TYPES,
  parseDurationText,
  parseFieldValueInput,
  schemaFieldsFor,
  splitDurationNs,
  UNIT_NS,
} from "../shared/spec_model";
import type { DurationUnit, SchemaFieldDescriptor } from "../shared/spec_model";
import type {
  SpecKind,
  SpecProblem,
  SpecSchema,
  SpecServiceRow,
  SpecTypeRow,
} from "../shared/spec_protocol";

// ---- Inline JSX SVG pin icons (no innerHTML / external assets) ----

export function InputPinIcon({ role }: { role?: string }) {
  if (role === "latest") {
    return (
      <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <circle cx="5" cy="7" r="3.5" fill="none" stroke="currentColor" strokeWidth="1.6" />
        <line x1="9" y1="7" x2="17" y2="7" stroke="currentColor" strokeWidth="1.6" />
      </svg>
    );
  }
  if (role === "sync") {
    return (
      <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <polygon points="5,2.5 9.5,7 5,11.5 0.5,7" fill="currentColor" />
        <line x1="9.5" y1="7" x2="17" y2="7" stroke="currentColor" strokeWidth="1.6" />
      </svg>
    );
  }
  if (role === "inout") {
    return (
      <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <polygon points="1,7 6,3.5 6,10.5" fill="currentColor" />
        <line x1="6" y1="7" x2="12" y2="7" stroke="currentColor" strokeWidth="1.6" />
        <polygon points="17,7 12,3.5 12,10.5" fill="currentColor" />
      </svg>
    );
  }
  if (role === "trigger") {
    return (
      <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth="1.6" />
        <polygon points="10,2.5 17,7 10,11.5" fill="currentColor" />
      </svg>
    );
  }
  return (
    <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
      <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth="1.4" />
      <polygon points="10,3 16.5,7 10,11" fill="none" stroke="currentColor" strokeWidth="1.4" />
    </svg>
  );
}

export function OutputPinIcon({ device }: { device?: boolean }) {
  return (
    <svg className="se-pin-svg" width="18" height="14" viewBox="0 0 18 14" aria-hidden="true">
      <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth={device ? "2.1" : "1.6"} />
      <polygon points="10,2.5 17,7 10,11.5" fill={device ? "currentColor" : "none"} stroke="currentColor" strokeWidth="1.5" />
    </svg>
  );
}

// ---- Field wrapper with x-fw-clause, description, and inline pointer problems ----

export function FieldShell({
  label,
  clause,
  description,
  problems,
  children,
}: {
  label: string;
  clause?: string;
  description?: string;
  problems?: readonly SpecProblem[];
  children: React.ReactNode;
}) {
  return (
    <div className="se-field">
      <div className="se-field-label-row">
        <span className="se-field-label">{label}</span>
        {clause && <span className="se-field-clause">{clause}</span>}
      </div>
      {children}
      {description && <div className="se-field-desc">{description}</div>}
      {problems?.map((p, i) => (
        <div key={i} className={`se-field-problem se-field-problem-${p.severity}`}>
          {p.message}
        </div>
      ))}
    </div>
  );
}

// ---- Type / Service Picker (`#/$defs/type`) ----

export function TypeValueEditor({
  value,
  onChange,
  types,
  services,
  isService = false,
  onNewType,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  isService?: boolean;
  onNewType?: () => void;
  testId?: string;
}) {
  const obj = typeof value === "object" && value !== null ? (value as { id?: string; cpp?: string }) : {};
  const hasId = typeof obj.id === "string" && obj.id.length > 0;
  const hasCpp = typeof obj.cpp === "string" && obj.cpp.length > 0;
  const [cppMode, setCppMode] = useState(!hasId && hasCpp);

  useEffect(() => {
    if (!hasId && hasCpp) setCppMode(true);
    else if (hasId && !hasCpp) setCppMode(false);
  }, [hasId, hasCpp]);

  const groups = useMemo(() => {
    const map = new Map<string, { value: string; label: string }[]>();
    if (isService) {
      for (const s of services) {
        const val = s.id || s.cpp || "";
        if (!val) continue;
        const g = s.group || s.source || "services";
        const list = map.get(g) ?? [];
        const label = s.id && s.cpp && s.cpp !== s.id ? `${s.id} (${s.cpp})` : val;
        list.push({ value: val, label });
        map.set(g, list);
      }
    } else {
      for (const t of types) {
        const g = t.group || t.source || "types";
        const list = map.get(g) ?? [];
        const label = t.cpp && t.cpp !== t.id ? `${t.id} (${t.cpp})` : t.id;
        list.push({ value: t.id, label });
        map.set(g, list);
      }
    }
    return [...map.entries()];
  }, [types, services, isService]);

  const currentId = obj.id ?? "";
  const allKnownIds = useMemo(() => new Set(groups.flatMap(([, items]) => items.map((x) => x.value))), [groups]);
  const [customIdMode, setCustomIdMode] = useState(Boolean(currentId && !allKnownIds.has(currentId)));

  useEffect(() => {
    if (currentId && !allKnownIds.has(currentId)) setCustomIdMode(true);
  }, [currentId, allKnownIds]);

  const selectValue = customIdMode ? "__custom__" : currentId;

  return (
    <div className="se-field">
      <div className="se-field-row">
        {!cppMode ? (
          <select
            className="se-select"
            data-testid={testId ? `${testId}-select` : undefined}
            value={selectValue}
            onChange={(e) => {
              const v = e.target.value;
              if (v === "__new__") {
                onNewType?.();
                return;
              }
              if (v === "__custom__") {
                setCustomIdMode(true);
                return;
              }
              setCustomIdMode(false);
              if (!v) onChange(undefined);
              else onChange({ id: v });
            }}
          >
            <option value="">{isService ? "— choose service —" : "— choose type —"}</option>
            {groups.map(([group, items]) => (
              <optgroup key={group} label={group}>
                {items.map((item) => (
                  <option key={item.value} value={item.value}>
                    {item.label}
                  </option>
                ))}
              </optgroup>
            ))}
            <option value="__custom__">Other type ID…</option>
            {onNewType && <option value="__new__">+ New {isService ? "service" : "type"}…</option>}
          </select>
        ) : (
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="my_ns::MyType"
            value={obj.cpp ?? ""}
            onChange={(e) => {
              const v = e.target.value;
              onChange(v ? { cpp: v } : undefined);
            }}
          />
        )}
        <button
          type="button"
          className={`se-btn se-btn-xs ${cppMode ? "se-btn-primary" : ""}`}
          title="Toggle raw C++ type spelling (checked at build time)"
          data-testid={testId ? `${testId}-cpp-toggle` : undefined}
          onClick={() => {
            if (cppMode) {
              setCppMode(false);
              if (!obj.id) onChange(undefined);
            } else {
              setCppMode(true);
              setCustomIdMode(false);
              onChange({ cpp: obj.cpp ?? obj.id ?? "" });
            }
          }}
        >
          {"{cpp}"}
        </button>
      </div>
      {!cppMode && customIdMode && (
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId ? `${testId}-custom-id` : undefined}
          placeholder={isService ? "pkg/srv/Name or pkg::Service" : "pkg/Name, pkg/msg/Name, or pkg::Params"}
          value={currentId}
          onChange={(e) => {
            const v = e.target.value;
            onChange(v ? { id: v } : undefined);
          }}
        />
      )}
      {cppMode && (
        <div className="se-field-row">
          <span className="se-pill se-pill-cpp">C++ expression — checked at build time (BE12)</span>
        </div>
      )}
    </div>
  );
}

// ---- Duration Editor (`#/$defs/duration`) ----

export function DurationEditor({
  value,
  onChange,
  allowUnbounded = false,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  allowUnbounded?: boolean;
  testId?: string;
}) {
  const isCpp = isCppExpr(value);
  const isUnbounded = value === "unbounded";
  const [mode, setMode] = useState<"duration" | "cpp" | "unbounded">(
    isCpp ? "cpp" : isUnbounded ? "unbounded" : "duration",
  );
  const split = typeof value === "number" && value > 0 ? splitDurationNs(value) : null;
  const [amountText, setAmountText] = useState(split ? String(split.amount) : "");
  const [unit, setUnit] = useState<DurationUnit>(split ? split.unit : "ms");

  useEffect(() => {
    if (isCppExpr(value)) {
      setMode("cpp");
    } else if (value === "unbounded") {
      setMode("unbounded");
    } else if (typeof value === "number" && value > 0) {
      setMode("duration");
      const s = splitDurationNs(value);
      setAmountText(String(s.amount));
      setUnit(s.unit);
    } else if (value === undefined) {
      setMode("duration");
      setAmountText("");
    }
  }, [value]);

  const commitDuration = (nextAmount: string, nextUnit: DurationUnit) => {
    const trimmed = nextAmount.trim();
    if (!trimmed) {
      onChange(undefined);
      return;
    }
    // Accept either a bare number (uses selected unit) or full text like "20ms"
    const parsed = /[a-zA-Z]/.test(trimmed)
      ? parseDurationText(trimmed, allowUnbounded)
      : (() => {
          const n = Number(trimmed);
          if (!Number.isFinite(n) || n <= 0) return null;
          const ns = Math.round(n * UNIT_NS[nextUnit]);
          return Number.isSafeInteger(ns) && ns >= 1 ? ns : null;
        })();
    if (parsed !== null) onChange(parsed);
  };

  return (
    <div className="se-field">
      <div className="se-field-row">
        {mode === "duration" && (
          <>
            <input
              type="text"
              className="se-input se-input-mono"
              data-testid={testId ? `${testId}-amount` : undefined}
              placeholder="e.g. 20"
              value={amountText}
              onChange={(e) => {
                setAmountText(e.target.value);
                commitDuration(e.target.value, unit);
              }}
            />
            <select
              className="se-select"
              data-testid={testId ? `${testId}-unit` : undefined}
              value={unit}
              onChange={(e) => {
                const u = e.target.value as DurationUnit;
                setUnit(u);
                commitDuration(amountText, u);
              }}
            >
              <option value="ns">ns</option>
              <option value="us">us</option>
              <option value="ms">ms</option>
              <option value="s">s</option>
              <option value="min">min</option>
              <option value="h">h</option>
            </select>
          </>
        )}
        {mode === "unbounded" && (
          <span className="se-pill">fw::unbounded</span>
        )}
        {mode === "cpp" && (
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="std::chrono::milliseconds(20)"
            value={isCppExpr(value) ? value.cpp : ""}
            onChange={(e) => onChange(e.target.value ? { cpp: e.target.value } : undefined)}
          />
        )}
        {allowUnbounded && (
          <button
            type="button"
            className={`se-btn se-btn-xs ${mode === "unbounded" ? "se-btn-primary" : ""}`}
            onClick={() => {
              if (mode === "unbounded") {
                setMode("duration");
                onChange(undefined);
              } else {
                setMode("unbounded");
                onChange("unbounded");
              }
            }}
          >
            ∞
          </button>
        )}
        <button
          type="button"
          className={`se-btn se-btn-xs ${mode === "cpp" ? "se-btn-primary" : ""}`}
          title="Toggle C++ duration expression (checked at build time)"
          onClick={() => {
            if (mode === "cpp") {
              setMode("duration");
              onChange(undefined);
            } else {
              setMode("cpp");
              onChange({ cpp: formatDurationValue(value) || "std::chrono::milliseconds(20)" });
            }
          }}
        >
          {"{cpp}"}
        </button>
      </div>
      {mode === "cpp" && (
        <span className="se-pill se-pill-cpp">C++ expression — checked at build time (BE12)</span>
      )}
    </div>
  );
}

// ---- Value Editor (`#/$defs/value`) ----

export function ScalarValueEditor({
  value,
  onChange,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  testId?: string;
}) {
  const cppMode = isCppExpr(value);
  const literalText = cppMode
    ? value.cpp
    : value === undefined || value === null
      ? ""
      : typeof value === "string"
        ? value
        : String(value);

  const parseLiteral = (raw: string): unknown => {
    const trimmed = raw.trim();
    if (!trimmed) return undefined;
    if (trimmed === "true") return true;
    if (trimmed === "false") return false;
    if (/^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/.test(trimmed)) return Number(trimmed);
    return raw;
  };

  return (
    <div className="se-field">
      <div className="se-field-row">
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          placeholder={cppMode ? "C++ expression" : "literal (e.g. 0, true, text)"}
          value={literalText}
          onChange={(e) => {
            const v = e.target.value;
            if (cppMode) onChange(v ? { cpp: v } : undefined);
            else onChange(parseLiteral(v));
          }}
        />
        <button
          type="button"
          className={`se-btn se-btn-xs ${cppMode ? "se-btn-primary" : ""}`}
          title="Toggle C++ expression (checked at build time)"
          onClick={() => {
            if (cppMode) onChange(undefined);
            else onChange({ cpp: literalText || "" });
          }}
        >
          {"{cpp}"}
        </button>
      </div>
      {cppMode && (
        <span className="se-pill se-pill-cpp">C++ expression — checked at build time (BE12)</span>
      )}
    </div>
  );
}

// ---- Field Type Editor (`#/$defs/field_type`: scalars, T[], T[N], type IDs, or {id, cpp}) ----

export function FieldTypeEditor({
  value,
  onChange,
  types,
  specKind,
  msgMode = false,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  types: readonly SpecTypeRow[];
  specKind?: SpecKind;
  msgMode?: boolean;
  testId?: string;
}) {
  const effectiveKind: SpecKind | undefined = specKind ?? (msgMode ? "msg" : undefined);
  const isMsg = effectiveKind === "msg";
  const isParams = effectiveKind === "params";
  const isHardware = effectiveKind === "hardware";
  const isObj = typeof value === "object" && value !== null && !Array.isArray(value);
  const objVal = isObj ? (value as { id?: string; cpp?: string }) : null;
  const strVal = typeof value === "string" ? value : "";
  const [spellingMode, setSpellingMode] = useState(isObj);

  useEffect(() => {
    setSpellingMode(typeof value === "object" && value !== null && !Array.isArray(value));
  }, [value]);

  const scalarList = isMsg ? MSG_SCALAR_TYPES : FIELD_SCALAR_TYPES;
  const listPresets = isParams
    ? ["float64[]", "float64[3]", "int32[]", "string[]", "bool[]"]
    : isHardware
      ? ["float64[]", "float64[3]"]
      : [];
  const candidates = fieldTypeCandidatesForKind(types, effectiveKind);
  const placeholder = isMsg
    ? "float64, string<=32, geometry_msgs/Point[]"
    : isParams
      ? "float64, float64[], float64[3], MySubParams"
      : isHardware
        ? "float64, float64[3], string, bool"
        : "float64, float64[3], pkg/Type[]";

  const allowCppToggle = !isMsg && !isParams && !isHardware;

  if (!isMsg && spellingMode) {
    const hasId = Boolean(objVal?.id);
    return (
      <div className="se-field">
        <div className="se-field-row">
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="C++ spelling (e.g. Eigen::Vector3d)"
            value={objVal?.cpp ?? ""}
            onChange={(e) => {
              const cpp = e.target.value;
              const id = objVal?.id ?? "";
              const next: Record<string, string> = {};
              if (id) next.id = id;
              if (cpp) next.cpp = cpp;
              onChange(Object.keys(next).length > 0 ? next : { cpp: "" });
            }}
          />
          <button
            type="button"
            className="se-btn se-btn-xs se-btn-primary"
            title="Switch back to FieldType string"
            data-testid={testId ? `${testId}-cpp-toggle` : undefined}
            onClick={() => {
              setSpellingMode(false);
              onChange(objVal?.id || "float64");
            }}
          >
            {"{cpp}"}
          </button>
        </div>
        {hasId && (
          <div className="se-field-row">
            <span className="se-muted">id:</span>
            <input
              type="text"
              className="se-input se-input-mono"
              data-testid={testId ? `${testId}-id` : undefined}
              placeholder="FieldType id (e.g. float64)"
              value={objVal?.id ?? ""}
              onChange={(e) => {
                const id = e.target.value.trim();
                const cpp = objVal?.cpp ?? "";
                const next: Record<string, string> = {};
                if (id) next.id = id;
                if (cpp) next.cpp = cpp;
                onChange(Object.keys(next).length > 0 ? next : "float64");
              }}
            />
          </div>
        )}
        <span className="se-pill se-pill-cpp">C++ spelling — checked at build time (BE12)</span>
      </div>
    );
  }

  return (
    <div className="se-field">
      <div className="se-field-row">
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          placeholder={placeholder}
          value={strVal}
          onChange={(e) => onChange(e.target.value)}
        />
        <select
          className="se-select se-field-type-pick"
          aria-label="Quick field type"
          value=""
          onChange={(e) => {
            if (e.target.value) onChange(e.target.value);
          }}
        >
          <option value="">pick…</option>
          <optgroup label="Scalars">
            {scalarList.map((t) => (
              <option key={t} value={t}>
                {t}
              </option>
            ))}
          </optgroup>
          {listPresets.length > 0 && (
            <optgroup label="Lists">
              {listPresets.map((t) => (
                <option key={t} value={t}>
                  {t}
                </option>
              ))}
            </optgroup>
          )}
          {candidates && (
            <optgroup label={candidates.label}>
              {candidates.ids.map((id) => (
                <option key={id} value={id}>
                  {id}
                </option>
              ))}
            </optgroup>
          )}
        </select>
        {allowCppToggle && (
          <button
            type="button"
            className="se-btn se-btn-xs"
            title="Use {cpp} raw C++ type spelling (fw_spec 1.2)"
            data-testid={testId ? `${testId}-cpp-toggle` : undefined}
            onClick={() => {
              setSpellingMode(true);
              onChange({ cpp: strVal || "double" });
            }}
          >
            {"{cpp}"}
          </button>
        )}
      </div>
    </div>
  );
}

// ---- Field Value Editor (`#/$defs/field_value`: scalar, JSON array `[1, 0, 0]`, or `{cpp}`) ----

export function FieldValueEditor({
  value,
  onChange,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  testId?: string;
}) {
  const cppMode = isCppExpr(value);
  const [rawText, setRawText] = useState(formatFieldValueInput(value));

  useEffect(() => {
    const formatted = formatFieldValueInput(value);
    if (formatted !== rawText && parseFieldValueInput(rawText) !== value) {
      setRawText(formatted);
    }
  }, [value]);

  return (
    <div className="se-field">
      <div className="se-field-row">
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          placeholder={cppMode ? "C++ expression" : "literal or JSON array, e.g. 1.0, [1, 0, 0]"}
          value={cppMode ? value.cpp : rawText}
          onChange={(e) => {
            const v = e.target.value;
            setRawText(v);
            if (cppMode) onChange(v ? { cpp: v } : undefined);
            else onChange(parseFieldValueInput(v));
          }}
        />
        <button
          type="button"
          className={`se-btn se-btn-xs ${cppMode ? "se-btn-primary" : ""}`}
          title="Toggle C++ expression (checked at build time)"
          data-testid={testId ? `${testId}-cpp-toggle` : undefined}
          onClick={() => {
            if (cppMode) {
              setRawText("");
              onChange(undefined);
            } else {
              onChange({ cpp: rawText || "" });
            }
          }}
        >
          {"{cpp}"}
        </button>
      </div>
      {cppMode && (
        <span className="se-pill se-pill-cpp">C++ expression — checked at build time (BE12)</span>
      )}
    </div>
  );
}

// ---- Unit Selector (FW_HARDWARE / FW_PARAMS `unit`) ----

export function UnitSelect({
  value,
  onChange,
  testId,
}: {
  value: string;
  onChange: (next: string | undefined) => void;
  testId?: string;
}) {
  return (
    <select
      className="se-select se-input-mono"
      data-testid={testId}
      value={value}
      onChange={(e) => onChange(e.target.value || undefined)}
    >
      <option value="">— none —</option>
      {FW_UNITS.map((u) => (
        <option key={u.name} value={u.name}>
          {u.name} ({u.dimension})
        </option>
      ))}
    </select>
  );
}

// ---- Generic Schema Field Renderer (also handles BE11 newer-minor unknown optional keys!) ----

export function SchemaFieldControl({
  field,
  value,
  onChange,
  schema,
  kind,
  types,
  services,
  problems,
  onNewType,
  testId,
}: {
  field: SchemaFieldDescriptor;
  value: unknown;
  onChange: (next: unknown) => void;
  schema: SpecSchema;
  kind?: string;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  problems?: readonly SpecProblem[];
  onNewType?: () => void;
  testId?: string;
}) {
  const label = field.name;

  if (field.widget === "boolean") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <label className="se-check-label">
          <input
            type="checkbox"
            data-testid={testId}
            checked={Boolean(value)}
            onChange={(e) => onChange(e.target.checked ? true : undefined)}
          />
          <span>{Boolean(value) ? "enabled" : "off"}</span>
        </label>
      </FieldShell>
    );
  }

  if (field.widget === "enum" && field.enumValues) {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <select
          className="se-select"
          data-testid={testId}
          value={typeof value === "string" ? value : ""}
          onChange={(e) => onChange(e.target.value || undefined)}
        >
          {!field.required && <option value="">— default —</option>}
          {field.enumValues.map((opt) => (
            <option key={opt} value={opt}>
              {opt}
            </option>
          ))}
        </select>
      </FieldShell>
    );
  }

  if (field.widget === "integer" || field.widget === "number") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <input
          type="number"
          step={field.widget === "integer" ? 1 : "any"}
          className="se-input se-input-mono"
          data-testid={testId}
          value={typeof value === "number" ? String(value) : ""}
          onChange={(e) => {
            const raw = e.target.value.trim();
            if (!raw) {
              onChange(undefined);
              return;
            }
            const n = field.widget === "integer" ? parseInt(raw, 10) : Number(raw);
            if (Number.isFinite(n)) onChange(n);
          }}
        />
      </FieldShell>
    );
  }

  if (field.name === "unit" && field.widget === "string") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <UnitSelect value={typeof value === "string" ? value : ""} onChange={onChange} testId={testId} />
      </FieldShell>
    );
  }

  if (field.widget === "string") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          value={typeof value === "string" ? value : ""}
          onChange={(e) => onChange(e.target.value || undefined)}
        />
      </FieldShell>
    );
  }

  if (field.widget === "strings") {
    const arr = Array.isArray(value) ? value.map(String) : [];
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          placeholder="comma-separated names"
          value={arr.join(", ")}
          onChange={(e) => {
            const items = e.target.value
              .split(",")
              .map((x) => x.trim())
              .filter(Boolean);
            onChange(items.length > 0 ? items : undefined);
          }}
        />
      </FieldShell>
    );
  }

  if (field.widget === "duration") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <DurationEditor
          value={value}
          onChange={onChange}
          allowUnbounded={field.name === "max_wait"}
          testId={testId}
        />
      </FieldShell>
    );
  }

  if (field.widget === "value") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <ScalarValueEditor value={value} onChange={onChange} testId={testId} />
      </FieldShell>
    );
  }

  if (field.widget === "field_type") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <FieldTypeEditor
          value={value}
          onChange={onChange}
          types={types}
          specKind={kind as SpecKind | undefined}
          testId={testId}
        />
      </FieldShell>
    );
  }

  if (field.widget === "field_value") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <FieldValueEditor value={value} onChange={onChange} testId={testId} />
      </FieldShell>
    );
  }

  if (field.widget === "type") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <TypeValueEditor
          value={value}
          onChange={onChange}
          types={types}
          services={services}
          isService={field.name === "srv"}
          onNewType={onNewType}
          testId={testId}
        />
      </FieldShell>
    );
  }

  if (field.widget === "queue") {
    const q = typeof value === "object" && value !== null ? (value as { depth?: number; policy?: string }) : {};
    const enabled = q.depth !== undefined || q.policy !== undefined;
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <div className="se-subbox">
          <label className="se-check-label">
            <input
              type="checkbox"
              checked={enabled}
              onChange={(e) => {
                if (e.target.checked) onChange({ depth: 16, policy: "drop_oldest" });
                else onChange(undefined);
              }}
            />
            <span>Custom queue</span>
          </label>
          {enabled && (
            <div className="se-field-row">
              <input
                type="number"
                min={1}
                className="se-input se-input-mono"
                value={q.depth ?? 16}
                onChange={(e) => {
                  const depth = parseInt(e.target.value, 10);
                  if (Number.isFinite(depth) && depth >= 1) {
                    onChange({ depth, policy: q.policy ?? "drop_oldest" });
                  }
                }}
              />
              <select
                className="se-select"
                value={q.policy ?? "drop_oldest"}
                onChange={(e) => onChange({ depth: q.depth ?? 16, policy: e.target.value })}
              >
                <option value="drop_oldest">drop_oldest</option>
                <option value="drop_newest">drop_newest</option>
              </select>
            </div>
          )}
        </div>
      </FieldShell>
    );
  }

  if (
    field.widget === "period" ||
    field.widget === "options" ||
    field.widget === "hints" ||
    field.widget === "view" ||
    (field.widget === "object" && field.refName)
  ) {
    const subObjName = field.refName ?? field.widget;
    const subFields = schemaFieldsFor(schema, subObjName, kind);
    const obj = typeof value === "object" && value !== null ? (value as Record<string, unknown>) : {};
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <div className="se-subbox">
          {subFields.map((sf) => (
            <SchemaFieldControl
              key={sf.name}
              field={sf}
              value={obj[sf.name]}
              onChange={(nv) => {
                const next = { ...obj };
                if (nv === undefined) delete next[sf.name];
                else next[sf.name] = nv;
                onChange(Object.keys(next).length > 0 ? next : undefined);
              }}
              schema={schema}
              kind={kind}
              types={types}
              services={services}
              testId={testId ? `${testId}-${sf.name}` : undefined}
            />
          ))}
        </div>
      </FieldShell>
    );
  }

  // Fallback generic JSON editor for any future unknown schema shape (BE11)
  return (
    <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
      <textarea
        className="se-textarea"
        rows={2}
        data-testid={testId}
        value={value === undefined ? "" : JSON.stringify(value)}
        onChange={(e) => {
          const raw = e.target.value.trim();
          if (!raw) {
            onChange(undefined);
            return;
          }
          try {
            onChange(JSON.parse(raw));
          } catch {
            // Keep editing until valid JSON
          }
        }}
      />
    </FieldShell>
  );
}
