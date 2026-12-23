// Reusable schema-driven controls and inline JSX SVG pin glyphs for the Spec Editor.
// Security: 100% React JSX auto-escaping; zero dangerouslySetInnerHTML / innerHTML; zero alert/confirm/prompt/console.log.
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { Icon } from "../../shared/icons";
import type { DurationUnit, SchemaFieldDescriptor } from "../shared/spec_model";
import {
  fieldKindCapabilities,
  fieldTypeCandidatesForKind,
  formatDurationValue,
  formatFieldValueInput,
  FW_UNITS,
  isCppExpr,
  parseDurationText,
  parseFieldValueInput,
  schemaFieldsFor,
  splitDurationNs,
  UNIT_NS,
} from "../shared/spec_model";
import type { SpecKind, SpecProblem, SpecSchema, SpecServiceRow, SpecTypeRow } from "../shared/spec_protocol";

// ---- Inline JSX SVG pin icons (no innerHTML / external assets) ----

export function InputPinIcon({ role }: { role?: string }) {
  if (role === "latest") {
    return (
      <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <circle cx="5" cy="7" r="3.5" fill="none" stroke="currentColor" strokeWidth="1.5" />
        <line x1="8.5" y1="7" x2="17" y2="7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      </svg>
    );
  }
  if (role === "sync") {
    return (
      <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <polygon points="5,2.5 9.5,7 5,11.5 0.5,7" fill="currentColor" />
        <line x1="9.5" y1="7" x2="17" y2="7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      </svg>
    );
  }
  if (role === "inout") {
    return (
      <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <polygon points="1,7 6,3.5 6,10.5" fill="currentColor" />
        <line x1="6" y1="7" x2="12" y2="7" stroke="currentColor" strokeWidth="1.5" />
        <polygon points="17,7 12,3.5 12,10.5" fill="currentColor" />
      </svg>
    );
  }
  if (role === "trigger") {
    return (
      <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
        <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
        <polygon points="10,2.5 17,7 10,11.5" fill="currentColor" />
      </svg>
    );
  }
  return (
    <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
      <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <polygon points="10,3 16.5,7 10,11" fill="none" stroke="currentColor" strokeWidth="1.5" strokeLinejoin="round" />
    </svg>
  );
}

export function OutputPinIcon({ device }: { device?: boolean }) {
  return (
    <svg className="se-pin-svg" width="16" height="14" viewBox="0 0 18 14" aria-hidden="true">
      <line x1="1" y1="7" x2="10" y2="7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <polygon
        points="10,2.5 17,7 10,11.5"
        fill={device ? "currentColor" : "none"}
        stroke="currentColor"
        strokeWidth="1.5"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// ---- Field wrapper with x-fw-clause, description, and inline pointer problems ----

function FieldShell({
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

// ---- Searchable Select Combobox (auto-enables search when options exceed threshold, default 10) ----

export interface SearchableSelectOption {
  value: string;
  label: string;
  searchText?: string;
}

export interface SearchableSelectGroup {
  label: string;
  options: readonly SearchableSelectOption[];
}

export function SearchableSelect({
  value,
  onChange,
  groups,
  options,
  emptyLabel,
  includeEmptyOption = true,
  footerActions,
  placeholder,
  searchPlaceholder = "Search",
  searchThreshold = 10,
  triggerClassName,
  ariaLabel,
  testId,
  minMenuWidth = 220,
  alignRight = false,
}: {
  value: string;
  onChange: (value: string) => void;
  groups?: readonly SearchableSelectGroup[];
  options?: readonly SearchableSelectOption[];
  emptyLabel?: string;
  includeEmptyOption?: boolean;
  footerActions?: readonly SearchableSelectOption[];
  placeholder?: string;
  searchPlaceholder?: string;
  searchThreshold?: number;
  triggerClassName?: string;
  ariaLabel?: string;
  testId?: string;
  minMenuWidth?: number;
  alignRight?: boolean;
}) {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const [activeIdx, setActiveIdx] = useState(-1);
  const [menuStyle, setMenuStyle] = useState<React.CSSProperties>({});

  const rootRef = useRef<HTMLDivElement | null>(null);
  const triggerRef = useRef<HTMLButtonElement | null>(null);
  const menuRef = useRef<HTMLDivElement | null>(null);
  const searchRef = useRef<HTMLInputElement | null>(null);
  const onChangeRef = useRef(onChange);
  onChangeRef.current = onChange;

  const totalOptions = useMemo(() => {
    let count = options?.length ?? 0;
    if (groups) {
      for (const g of groups) count += g.options.length;
    }
    return count;
  }, [groups, options]);

  const showSearch = totalOptions > searchThreshold;

  const selectedLabel = useMemo(() => {
    if (!value) return placeholder ?? emptyLabel ?? "— select —";
    if (options) {
      const hit = options.find((o) => o.value === value);
      if (hit) return hit.label;
    }
    if (groups) {
      for (const g of groups) {
        const hit = g.options.find((o) => o.value === value);
        if (hit) return hit.label;
      }
    }
    if (footerActions) {
      const hit = footerActions.find((o) => o.value === value);
      if (hit) return hit.label;
    }
    return value;
  }, [value, options, groups, footerActions, placeholder, emptyLabel]);

  const tokens = useMemo(() => query.trim().toLowerCase().split(/\s+/).filter(Boolean), [query]);

  const matchesOption = useCallback(
    (opt: SearchableSelectOption, groupLabel = ""): boolean => {
      if (tokens.length === 0) return true;
      const hay = `${opt.label} ${opt.value} ${opt.searchText ?? ""} ${groupLabel}`.toLowerCase();
      return tokens.every((tok) => hay.includes(tok));
    },
    [tokens],
  );

  const filteredFlat = useMemo(() => (options ?? []).filter((o) => matchesOption(o)), [options, matchesOption]);

  const filteredGroups = useMemo(() => {
    if (!groups) return [];
    const out: SearchableSelectGroup[] = [];
    for (const g of groups) {
      const opts = g.options.filter((o) => matchesOption(o, g.label));
      if (opts.length > 0) out.push({ label: g.label, options: opts });
    }
    return out;
  }, [groups, matchesOption]);

  const visibleItems = useMemo(() => {
    const items: SearchableSelectOption[] = [];
    if (emptyLabel && includeEmptyOption && tokens.length === 0) {
      items.push({ value: "", label: emptyLabel });
    }
    for (const o of filteredFlat) items.push(o);
    for (const g of filteredGroups) {
      for (const o of g.options) items.push(o);
    }
    if (footerActions) {
      for (const a of footerActions) items.push(a);
    }
    return items;
  }, [emptyLabel, includeEmptyOption, tokens.length, filteredFlat, filteredGroups, footerActions]);

  const computePosition = useCallback(() => {
    const el = triggerRef.current;
    if (!el) return;
    const rect = el.getBoundingClientRect();
    const vw = window.innerWidth;
    const vh = window.innerHeight;
    const width = Math.min(vw - 16, Math.max(rect.width, minMenuWidth));
    let left = alignRight ? rect.right - width : rect.left;
    if (left + width > vw - 8) left = Math.max(8, vw - width - 8);
    if (left < 8) left = 8;

    const spaceBelow = vh - rect.bottom - 8;
    const spaceAbove = rect.top - 8;
    if (spaceBelow >= 200 || spaceBelow >= spaceAbove) {
      setMenuStyle({
        position: "fixed",
        top: rect.bottom + 2,
        left,
        width,
        maxHeight: Math.min(340, Math.max(120, spaceBelow)),
      });
    } else {
      setMenuStyle({
        position: "fixed",
        bottom: vh - rect.top + 2,
        left,
        width,
        maxHeight: Math.min(340, Math.max(120, spaceAbove)),
      });
    }
  }, [minMenuWidth, alignRight]);

  const openMenu = useCallback(() => {
    computePosition();
    setOpen(true);
  }, [computePosition]);

  const closeMenu = useCallback(() => {
    setOpen(false);
    setQuery("");
    setActiveIdx(-1);
  }, []);

  const selectValue = useCallback(
    (nextVal: string) => {
      closeMenu();
      onChangeRef.current(nextVal);
      triggerRef.current?.focus({ preventScroll: true });
    },
    [closeMenu],
  );

  // Support test probe `action: "select"` via CustomEvent("fw-probe-select")
  useEffect(() => {
    const el = rootRef.current;
    if (!el) return;
    const handler = (ev: Event) => {
      const detail = (ev as CustomEvent<{ value?: string }>).detail;
      if (detail && typeof detail.value === "string") {
        onChangeRef.current(detail.value);
      }
    };
    el.addEventListener("fw-probe-select", handler);
    return () => el.removeEventListener("fw-probe-select", handler);
  }, []);

  useLayoutEffect(() => {
    if (!open) return;
    computePosition();
  }, [open, computePosition]);

  useEffect(() => {
    if (!open) return;
    if (showSearch) {
      requestAnimationFrame(() => searchRef.current?.focus({ preventScroll: true }));
    }
    const onPointerDown = (e: MouseEvent) => {
      const target = e.target as Node | null;
      if (rootRef.current?.contains(target) || menuRef.current?.contains(target)) return;
      closeMenu();
    };
    const onScroll = (e: Event) => {
      const target = e.target as Node | null;
      if (target && menuRef.current?.contains(target)) return;
      computePosition();
    };
    const onResize = () => computePosition();
    window.addEventListener("mousedown", onPointerDown, true);
    window.addEventListener("scroll", onScroll, true);
    window.addEventListener("resize", onResize);
    return () => {
      window.removeEventListener("mousedown", onPointerDown, true);
      window.removeEventListener("scroll", onScroll, true);
      window.removeEventListener("resize", onResize);
    };
  }, [open, showSearch, computePosition, closeMenu]);

  useEffect(() => {
    setActiveIdx(tokens.length > 0 && visibleItems.length > 0 ? 0 : -1);
  }, [tokens.length, visibleItems.length]);

  const handleKeyDown = (e: React.KeyboardEvent) => {
    if (e.key === "Escape") {
      e.preventDefault();
      e.stopPropagation();
      closeMenu();
      triggerRef.current?.focus();
      return;
    }
    if (e.key === "ArrowDown") {
      e.preventDefault();
      setActiveIdx((prev) => {
        const next = visibleItems.length === 0 ? -1 : (prev + 1) % visibleItems.length;
        return next;
      });
      return;
    }
    if (e.key === "ArrowUp") {
      e.preventDefault();
      setActiveIdx((prev) => {
        if (visibleItems.length === 0) return -1;
        return prev <= 0 ? visibleItems.length - 1 : prev - 1;
      });
      return;
    }
    if (e.key === "Enter") {
      e.preventDefault();
      const idx = activeIdx >= 0 ? activeIdx : visibleItems.length > 0 ? 0 : -1;
      if (idx >= 0 && visibleItems[idx]) {
        selectValue(visibleItems[idx].value);
      }
    }
  };

  let flatCursor = 0;

  return (
    <div ref={rootRef} className="se-combo" data-testid={testId} data-searchable-select="true" data-value={value}>
      <button
        ref={triggerRef}
        type="button"
        className={`se-combo-trigger ${triggerClassName ?? "se-select"}`}
        aria-label={ariaLabel}
        aria-haspopup="listbox"
        aria-expanded={open}
        title={selectedLabel}
        onClick={() => {
          if (open) closeMenu();
          else openMenu();
        }}
        onKeyDown={(e) => {
          if (!open && (e.key === "ArrowDown" || e.key === "Enter" || e.key === " ")) {
            e.preventDefault();
            openMenu();
          } else if (open) {
            handleKeyDown(e);
          }
        }}
      >
        <span className="se-combo-label">{selectedLabel}</span>
        <span className="se-combo-caret">
          <Icon name="chevronDown" size={12} />
        </span>
      </button>

      {open &&
        createPortal(
          <div ref={menuRef} className="se-combo-menu" style={menuStyle} role="listbox" onKeyDown={handleKeyDown}>
            {showSearch && (
              <div className="se-combo-search-wrap">
                <Icon name="search" size={13} className="se-combo-search-icon" />
                <input
                  ref={searchRef}
                  type="text"
                  className="se-combo-search"
                  aria-label={searchPlaceholder}
                  placeholder={searchPlaceholder}
                  value={query}
                  onChange={(e) => setQuery(e.target.value)}
                />
                {query && (
                  <button
                    type="button"
                    className="se-combo-search-clear"
                    aria-label="Clear search"
                    onClick={() => {
                      setQuery("");
                      searchRef.current?.focus();
                    }}
                  >
                    <Icon name="x" size={12} />
                  </button>
                )}
              </div>
            )}

            <div className="se-combo-list">
              {emptyLabel &&
                includeEmptyOption &&
                tokens.length === 0 &&
                (() => {
                  const idx = flatCursor++;
                  return (
                    <button
                      type="button"
                      role="option"
                      aria-selected={value === ""}
                      className={`se-combo-opt ${value === "" ? "se-combo-opt-selected" : ""} ${activeIdx === idx ? "se-combo-opt-active" : ""}`}
                      onMouseEnter={() => setActiveIdx(idx)}
                      onClick={() => selectValue("")}
                    >
                      {emptyLabel}
                    </button>
                  );
                })()}

              {filteredFlat.map((opt) => {
                const idx = flatCursor++;
                return (
                  <button
                    key={opt.value}
                    type="button"
                    role="option"
                    data-value={opt.value}
                    aria-selected={value === opt.value}
                    className={`se-combo-opt ${value === opt.value ? "se-combo-opt-selected" : ""} ${activeIdx === idx ? "se-combo-opt-active" : ""}`}
                    onMouseEnter={() => setActiveIdx(idx)}
                    onClick={() => selectValue(opt.value)}
                  >
                    {opt.label}
                  </button>
                );
              })}

              {filteredGroups.map((g) => (
                <div key={g.label} className="se-combo-group">
                  <div className="se-combo-group-label">{g.label}</div>
                  {g.options.map((opt) => {
                    const idx = flatCursor++;
                    return (
                      <button
                        key={`${g.label}:${opt.value}`}
                        type="button"
                        role="option"
                        data-value={opt.value}
                        aria-selected={value === opt.value}
                        className={`se-combo-opt ${value === opt.value ? "se-combo-opt-selected" : ""} ${activeIdx === idx ? "se-combo-opt-active" : ""}`}
                        onMouseEnter={() => setActiveIdx(idx)}
                        onClick={() => selectValue(opt.value)}
                      >
                        {opt.label}
                      </button>
                    );
                  })}
                </div>
              ))}

              {filteredFlat.length === 0 && filteredGroups.length === 0 && tokens.length > 0 && (
                <div className="se-combo-empty">No matching options</div>
              )}
            </div>

            {footerActions && footerActions.length > 0 && (
              <div className="se-combo-footer">
                {footerActions.map((act) => {
                  const idx = flatCursor++;
                  return (
                    <button
                      key={act.value}
                      type="button"
                      role="option"
                      aria-selected={value === act.value}
                      className={`se-combo-opt se-combo-opt-action ${value === act.value ? "se-combo-opt-selected" : ""} ${activeIdx === idx ? "se-combo-opt-active" : ""}`}
                      onMouseEnter={() => setActiveIdx(idx)}
                      onClick={() => selectValue(act.value)}
                    >
                      {act.label}
                    </button>
                  );
                })}
              </div>
            )}
          </div>,
          document.body,
        )}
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
  const hasCppProp = typeof obj.cpp === "string";
  const [cppMode, setCppMode] = useState(!hasId && hasCppProp);

  useEffect(() => {
    if (!hasId && hasCppProp) setCppMode(true);
    else if (hasId || value === undefined) setCppMode(false);
  }, [hasId, hasCppProp, value]);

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
  const [customIdMode, setCustomIdMode] = useState(
    Boolean(currentId && allKnownIds.size > 0 && !allKnownIds.has(currentId)),
  );

  useEffect(() => {
    if (currentId && allKnownIds.size > 0 && !allKnownIds.has(currentId)) setCustomIdMode(true);
  }, [currentId, allKnownIds]);

  const selectValue = customIdMode ? "__custom__" : currentId;

  const selectGroups: SearchableSelectGroup[] = useMemo(
    () => groups.map(([label, opts]) => ({ label, options: opts })),
    [groups],
  );
  const footerActions: SearchableSelectOption[] = useMemo(() => {
    const acts: SearchableSelectOption[] = [{ value: "__custom__", label: "Other type ID…" }];
    if (onNewType) acts.push({ value: "__new__", label: `+ New ${isService ? "service" : "type"}…` });
    return acts;
  }, [onNewType, isService]);

  return (
    <div className="se-field">
      <div className="se-field-row">
        {!cppMode ? (
          <SearchableSelect
            testId={testId ? `${testId}-select` : undefined}
            value={selectValue}
            groups={selectGroups}
            emptyLabel={isService ? "— choose service —" : "— choose type —"}
            searchPlaceholder={isService ? "Search services" : "Search types"}
            footerActions={footerActions}
            minMenuWidth={280}
            onChange={(v) => {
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
          />
        ) : (
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="my_ns::MyType"
            value={obj.cpp ?? ""}
            onChange={(e) => {
              onChange({ cpp: e.target.value });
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
          <span className="se-pill se-pill-cpp">Raw C++ expression · verified at build</span>
        </div>
      )}
    </div>
  );
}

// ---- Duration Editor (`#/$defs/duration`) ----

function DurationEditor({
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
        {mode === "unbounded" && <span className="se-pill">fw::unbounded</span>}
        {mode === "cpp" && (
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="std::chrono::milliseconds(20)"
            value={isCppExpr(value) ? value.cpp : ""}
            onChange={(e) => onChange({ cpp: e.target.value })}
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
      {mode === "cpp" && <span className="se-pill se-pill-cpp">Raw C++ expression · verified at build</span>}
    </div>
  );
}

// ---- Value Editor (`#/$defs/value`) ----

function ScalarValueEditor({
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
            if (cppMode) onChange({ cpp: v });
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
      {cppMode && <span className="se-pill se-pill-cpp">Raw C++ expression · verified at build</span>}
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
  const cap = fieldKindCapabilities(effectiveKind);
  const isObj = typeof value === "object" && value !== null && !Array.isArray(value);
  const objVal = isObj ? (value as { id?: string; cpp?: string }) : null;
  const strVal = typeof value === "string" ? value : "";
  const [spellingMode, setSpellingMode] = useState(isObj);

  useEffect(() => {
    setSpellingMode(typeof value === "object" && value !== null && !Array.isArray(value));
  }, [value]);

  const scalarList = cap.scalars;
  const listPresets = cap.listPresets;
  const candidates = fieldTypeCandidatesForKind(types, effectiveKind);
  const placeholder = cap.placeholder;
  const allowCppToggle = cap.allowCpp;

  const pickGroups: SearchableSelectGroup[] = useMemo(() => {
    const out: SearchableSelectGroup[] = [
      { label: "Scalars", options: scalarList.map((t) => ({ value: t, label: t })) },
    ];
    if (listPresets.length > 0) {
      out.push({ label: "Lists", options: listPresets.map((t) => ({ value: t, label: t })) });
    }
    if (candidates) {
      out.push({ label: candidates.label, options: candidates.ids.map((id) => ({ value: id, label: id })) });
    }
    return out;
  }, [scalarList, listPresets, candidates]);

  if (effectiveKind !== "msg" && spellingMode) {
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
        <span className="se-pill se-pill-cpp">Raw C++ type · verified at build</span>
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
        <SearchableSelect
          triggerClassName="se-select se-field-type-pick"
          ariaLabel="Quick field type"
          value=""
          placeholder="pick…"
          includeEmptyOption={false}
          groups={pickGroups}
          searchPlaceholder="Search field types…"
          minMenuWidth={240}
          alignRight
          onChange={(v) => {
            if (v) onChange(v);
          }}
        />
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

function FieldValueEditor({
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
    if (formatted !== rawText && JSON.stringify(parseFieldValueInput(rawText)) !== JSON.stringify(value)) {
      setRawText(formatted);
    }
    // As the value changes from outside, not as the text is typed
    // eslint-disable-next-line react-hooks/exhaustive-deps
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
            if (cppMode) onChange({ cpp: v });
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
      {cppMode && <span className="se-pill se-pill-cpp">Raw C++ expression · verified at build</span>}
    </div>
  );
}

// ---- Unit Selector (FW_HARDWARE / FW_PARAMS `unit`) ----

const UNIT_OPTIONS: readonly SearchableSelectOption[] = FW_UNITS.map((u) => ({
  value: u.name,
  label: `${u.name} (${u.dimension})`,
  searchText: u.dimension,
}));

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
    <SearchableSelect
      triggerClassName="se-select se-input-mono"
      testId={testId}
      value={value}
      options={UNIT_OPTIONS}
      emptyLabel="— none —"
      searchPlaceholder="Search units…"
      minMenuWidth={180}
      onChange={(v) => onChange(v || undefined)}
    />
  );
}

// ---- Comma-Separated Strings Editor (keeps trailing comma/space while typing) ----

function StringsFieldEditor({
  value,
  onChange,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  testId?: string;
}) {
  const arr = useMemo(() => (Array.isArray(value) ? value.map(String) : []), [value]);
  const [text, setText] = useState(arr.join(", "));

  useEffect(() => {
    const parsed = text
      .split(",")
      .map((x) => x.trim())
      .filter(Boolean);
    if (parsed.length !== arr.length || parsed.some((v, i) => v !== arr[i])) {
      setText(arr.join(", "));
    }
    // As the value changes from outside, not as the text is typed
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [arr]);

  return (
    <input
      type="text"
      className="se-input se-input-mono"
      data-testid={testId}
      placeholder="comma-separated names"
      value={text}
      onChange={(e) => {
        const raw = e.target.value;
        setText(raw);
        const items = raw
          .split(",")
          .map((x) => x.trim())
          .filter(Boolean);
        onChange(items.length > 0 ? items : undefined);
      }}
    />
  );
}

// ---- Fallback Generic JSON Editor (keeps draft text while typing partial JSON) ----

function JsonFieldEditor({
  value,
  onChange,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  testId?: string;
}) {
  const [text, setText] = useState(value === undefined ? "" : JSON.stringify(value));
  const [invalid, setInvalid] = useState(false);

  useEffect(() => {
    const serialized = value === undefined ? "" : JSON.stringify(value);
    const trimmed = text.trim();
    if (!trimmed && value === undefined) return;
    try {
      if (trimmed && JSON.stringify(JSON.parse(trimmed)) === serialized) return;
    } catch {
      // External value changed while draft was invalid
    }
    setText(serialized);
    setInvalid(false);
    // As the value changes from outside, not as the text is typed
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [value]);

  return (
    <textarea
      className={`se-textarea${invalid ? " se-input-error" : ""}`}
      rows={2}
      data-testid={testId}
      value={text}
      onChange={(e) => {
        const nextText = e.target.value;
        setText(nextText);
        const raw = nextText.trim();
        if (!raw) {
          setInvalid(false);
          onChange(undefined);
          return;
        }
        try {
          const parsed = JSON.parse(raw);
          setInvalid(false);
          onChange(parsed);
        } catch {
          setInvalid(true);
        }
      }}
    />
  );
}

// ---- A field drawn from the schema alone, for a newer fw's optional keys too ----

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
          <span>{value ? "enabled" : "off"}</span>
        </label>
      </FieldShell>
    );
  }

  if (field.widget === "enum" && field.enumValues) {
    if (field.enumValues.length > 10) {
      return (
        <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
          <SearchableSelect
            testId={testId}
            value={typeof value === "string" ? value : ""}
            options={field.enumValues.map((opt) => ({ value: opt, label: opt }))}
            emptyLabel={!field.required ? "— default —" : undefined}
            includeEmptyOption={!field.required}
            searchPlaceholder={`Search ${label}…`}
            onChange={(v) => onChange(v || undefined)}
          />
        </FieldShell>
      );
    }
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
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <StringsFieldEditor value={value} onChange={onChange} testId={testId} />
      </FieldShell>
    );
  }

  if (field.widget === "duration") {
    return (
      <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
        <DurationEditor value={value} onChange={onChange} allowUnbounded={field.name === "max_wait"} testId={testId} />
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

  // Fallback generic JSON editor for any future unknown schema shape
  return (
    <FieldShell label={label} clause={field.clause} description={field.description} problems={problems}>
      <JsonFieldEditor value={value} onChange={onChange} testId={testId} />
    </FieldShell>
  );
}
