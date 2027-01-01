// Reusable schema-driven controls and inline JSX SVG pin glyphs for the Spec Editor.
// Security: 100% React JSX auto-escaping; zero dangerouslySetInnerHTML / innerHTML; zero alert/confirm/prompt/console.log.
import { createContext, useCallback, useContext, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { Icon } from "../../shared/icons";
import { defaultQueue, FIRST_QUEUE, queueInWords } from "../shared/queues";
import type { FieldShape, FieldTypeGroup } from "../shared/spec_fields";
import {
  fieldShapes,
  formatFieldType,
  formatFieldValue,
  isCppExpr,
  parseFieldType,
  parseFieldValue,
} from "../shared/spec_fields";
import type { DurationUnit } from "../shared/spec_model";
import {
  formatDurationValue,
  FW_UNITS,
  highestSeverity,
  parseDurationText,
  problemsAtPath,
  serviceRef,
  splitDurationNs,
  UNIT_NS,
} from "../shared/spec_model";
import type { SpecKind, SpecProblem, SpecServiceRow, SpecTypeRow } from "../shared/spec_protocol";
import type { SchemaChoice, SchemaFieldDescriptor, SpecContext } from "../shared/spec_schema";
import { fitItem, itemFields, servicesTaken, typesTaken, withKey } from "../shared/spec_schema";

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

export function FieldShell({
  label,
  clause,
  description,
  path,
  problems = [],
  children,
}: {
  label?: string;
  clause?: string;
  description?: string;
  path?: string; // of what it sets in the spec: what fw says of that is here, and a click on it there comes here
  problems?: readonly SpecProblem[]; // the spec's
  children: React.ReactNode;
}) {
  const said = path === undefined ? [] : problemsAtPath(problems, path);
  return (
    <div className={`se-field${errorClass(said)}`} data-path={path}>
      {label && (
        <div className="se-field-label-row">
          <span className="se-field-label">{label}</span>
          {clause && <span className="se-field-clause">{clause}</span>}
        </div>
      )}
      {children}
      {description && <div className="se-field-desc">{description}</div>}
      {said.map((p, i) => (
        <div key={i} className={`se-field-problem se-field-problem-${p.severity}`}>
          {p.message}
        </div>
      ))}
    </div>
  );
}
function errorClass(said: readonly SpecProblem[]): string {
  return highestSeverity(said) === "error" ? " se-field-error" : "";
}

// The same in a cell of a table, which says what is wrong when the pointer is on it
export function FieldCell({
  path,
  problems,
  children,
}: {
  path: string;
  problems: readonly SpecProblem[];
  children: React.ReactNode;
}) {
  const said = problemsAtPath(problems, path);
  return (
    <td className={errorClass(said).trim()} data-path={path} title={said.map((p) => p.message).join("\n")}>
      {children}
    </td>
  );
}

// ---- A box whose text is read into a value ----

// What is typed stays as it is typed while it says the value, or nothing yet ("0." and "-" on the way to a number);
// leaving the box shows the value.
function useTyped<T>(
  value: T | undefined,
  format: (v: T) => string,
  parse: (text: string) => T | undefined | null, // undefined: no value; null: none yet, and nothing is told
  onChange: (v: T | undefined) => void,
) {
  const [draft, setDraft] = useState<string | null>(null);
  const said = draft === null ? null : parse(draft);
  const stays = draft !== null && (said === null || JSON.stringify(said) === JSON.stringify(value));
  return {
    value: stays ? draft : value === undefined ? "" : format(value),
    onChange: (e: React.ChangeEvent<HTMLInputElement>) => {
      const text = e.target.value;
      setDraft(text);
      const next = parse(text);
      if (next !== null) onChange(next);
    },
    onBlur: () => setDraft(null),
  };
}

// ---- A menu, with a search box when it is long ----

export interface SearchableSelectOption {
  value: string;
  label: string;
  note?: string; // what it is, under its name; searched too
  off?: string; // why it cannot be chosen: greyed, with this in place of the note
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
  other,
  placeholder,
  searchPlaceholder = "Search",
  searchThreshold = 10,
  triggerClassName,
  ariaLabel,
  testId,
  minMenuWidth = 220,
  alignRight = false,
  onOpen,
}: {
  value: string;
  onChange: (value: string) => void;
  groups?: readonly SearchableSelectGroup[];
  options?: readonly SearchableSelectOption[];
  emptyLabel?: string;
  includeEmptyOption?: boolean;
  footerActions?: readonly SearchableSelectOption[];
  other?: (typed: string) => boolean; // whether a value that is not listed can be given by its text
  placeholder?: string;
  searchPlaceholder?: string;
  searchThreshold?: number;
  triggerClassName?: string;
  ariaLabel?: string;
  testId?: string;
  minMenuWidth?: number;
  alignRight?: boolean;
  onOpen?: () => void;
}) {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const [activeIdx, setActiveIdx] = useState(-1);
  const [menuStyle, setMenuStyle] = useState<React.CSSProperties>({});

  const rootRef = useRef<HTMLDivElement | null>(null);
  const triggerRef = useRef<HTMLButtonElement | null>(null);
  const menuRef = useRef<HTMLDivElement | null>(null);
  const searchRef = useRef<HTMLInputElement | null>(null);
  // What is chosen already changes nothing
  const chooseRef = useRef<(next: string) => void>(() => {});
  chooseRef.current = (next) => {
    if (next !== value) onChange(next);
  };

  const totalOptions = useMemo(() => {
    let count = options?.length ?? 0;
    if (groups) {
      for (const g of groups) count += g.options.length;
    }
    return count;
  }, [groups, options]);

  const showSearch = totalOptions > searchThreshold || Boolean(other);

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
      const hay = `${opt.label} ${opt.value} ${opt.off ?? opt.note ?? ""} ${groupLabel}`.toLowerCase();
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

  const typed = query.trim();
  const asTyped = useMemo<SearchableSelectOption | null>(() => {
    if (!typed || !other?.(typed)) return null;
    const listed = [...(options ?? []), ...(groups ?? []).flatMap((g) => g.options)].some((o) => o.value === typed);
    return listed ? null : { value: typed, label: `Use “${typed}”` };
  }, [typed, other, options, groups]);

  // Every entry in the order it is drawn in
  const visibleItems = useMemo<SearchableSelectOption[]>(() => {
    const empty = emptyLabel && includeEmptyOption && tokens.length === 0 ? [{ value: "", label: emptyLabel }] : [];
    const grouped = filteredGroups.flatMap((g) => g.options);
    return [...empty, ...filteredFlat, ...grouped, ...(asTyped ? [asTyped] : []), ...(footerActions ?? [])];
  }, [emptyLabel, includeEmptyOption, tokens.length, filteredFlat, filteredGroups, asTyped, footerActions]);
  const choosable = visibleItems.flatMap((o, i) => (o.off ? [] : [i])); // the places of those that can be chosen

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

  const openMenu = () => {
    computePosition();
    setOpen(true);
    onOpen?.();
  };

  const closeMenu = useCallback(() => {
    setOpen(false);
    setQuery("");
    setActiveIdx(-1);
  }, []);

  const selectValue = useCallback(
    (nextVal: string) => {
      closeMenu();
      chooseRef.current(nextVal);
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
        chooseRef.current(detail.value);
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

  const firstHit = tokens.length > 0 ? (choosable[0] ?? -1) : -1;
  useEffect(() => {
    setActiveIdx(firstHit);
  }, [firstHit, tokens.length, visibleItems.length]);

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
      setActiveIdx((prev) => choosable.find((i) => i > prev) ?? choosable[0] ?? -1);
      return;
    }
    if (e.key === "ArrowUp") {
      e.preventDefault();
      setActiveIdx((prev) => choosable.filter((i) => i < prev).at(-1) ?? choosable.at(-1) ?? -1);
      return;
    }
    if (e.key === "Enter") {
      e.preventDefault();
      const item = visibleItems[activeIdx >= 0 ? activeIdx : (choosable[0] ?? -1)];
      if (item && !item.off) selectValue(item.value);
    }
  };

  let drawn = 0;
  const entry = (opt: SearchableSelectOption, look = "") => {
    const idx = drawn++;
    const off = Boolean(opt.off);
    const selected = value === opt.value ? " se-combo-opt-selected" : "";
    return (
      <button
        key={`${idx}:${opt.value}`}
        type="button"
        role="option"
        data-value={opt.value}
        aria-selected={value === opt.value}
        aria-disabled={off} // not disabled: a press on a disabled button takes the focus, and the keys, off the menu
        className={`se-combo-opt${look}${selected}${activeIdx === idx ? " se-combo-opt-active" : ""}`}
        onMouseEnter={() => {
          if (!off) setActiveIdx(idx);
        }}
        onClick={() => {
          if (!off) selectValue(opt.value);
        }}
      >
        <span className="se-combo-opt-label">{opt.label}</span>
        {(opt.off ?? opt.note) && <span className="se-combo-opt-note">{opt.off ?? opt.note}</span>}
      </button>
    );
  };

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
          <div
            ref={menuRef}
            className="se-combo-menu"
            style={menuStyle}
            role="listbox"
            onKeyDown={handleKeyDown}
            onMouseDown={(e) => {
              if (e.target !== searchRef.current) e.preventDefault(); // the keys stay with the menu
            }}
          >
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
              {emptyLabel && includeEmptyOption && tokens.length === 0 && entry({ value: "", label: emptyLabel })}
              {filteredFlat.map((opt) => entry(opt))}
              {filteredGroups.map((g) => (
                <div key={g.label} className="se-combo-group">
                  <div className="se-combo-group-label">{g.label}</div>
                  {g.options.map((opt) => entry(opt))}
                </div>
              ))}
              {filteredFlat.length === 0 && filteredGroups.length === 0 && tokens.length > 0 && !asTyped && (
                <div className="se-combo-empty">No matching options</div>
              )}
              {asTyped && entry(asTyped)}
            </div>

            {footerActions && footerActions.length > 0 && (
              <div className="se-combo-footer">{footerActions.map((act) => entry(act, " se-combo-opt-action"))}</div>
            )}
          </div>,
          document.body,
        )}
    </div>
  );
}

// ---- A type, or a service, by its ID; C++ where the build can take it ----

const CPP = "__cpp__";
const NEW = "__new__";
const cppAction: SearchableSelectOption = { value: CPP, label: "C++ type…", note: "as written; the build checks it" };

function typeLabel(row: { id: string | null; cpp: string | null }): SearchableSelectOption {
  const value = row.id ?? row.cpp ?? "";
  return { value, label: value, note: row.id && row.cpp && row.cpp !== row.id ? row.cpp : undefined };
}
function byGroup(rows: readonly { id: string | null; cpp: string | null; group: string }[]): SearchableSelectGroup[] {
  const groups = new Map<string, SearchableSelectOption[]>();
  for (const row of rows) groups.set(row.group, [...(groups.get(row.group) ?? []), typeLabel(row)]);
  return [...groups].map(([label, options]) => ({ label, options }));
}
// Those fw types does not list, in the group of their package's others
function withMore(groups: SearchableSelectGroup[], more: readonly SchemaChoice[]): SearchableSelectGroup[] {
  const out = [...groups];
  for (const { value, description } of more) {
    const label = value.split("/")[0]!;
    const option = { value, label: value, note: description };
    const at = out.findIndex((g) => g.label === label);
    if (at < 0) out.push({ label, options: [option] });
    else out[at] = { label, options: [option, ...out[at]!.options] };
  }
  return out;
}
// A menu of types is of the files as they are: it asks for them again as it opens
export const RereadTypes = createContext<() => void>(() => {});

const isTypeId = (text: string) => /^[A-Za-z_]\w*(\/\w+)+$|^[A-Za-z_]\w*(::\w+)+$/.test(text);

export function TypeValueEditor({
  value,
  onChange,
  types,
  services,
  takes,
  more = [],
  isService = false,
  optional = false,
  onNewType,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  takes?: string[]; // the types it takes, as x-fw-types says them; none: any
  more?: readonly SchemaChoice[]; // those it takes that fw types does not list
  isService?: boolean;
  optional?: boolean; // whether there may be none
  onNewType?: () => void;
  testId?: string;
}) {
  const obj = typeof value === "object" && value !== null ? (value as { id?: string; cpp?: string }) : {};
  const listed = useMemo(
    () => (isService ? servicesTaken(services, takes) : typesTaken(types, takes)),
    [isService, services, types, takes],
  );
  const groups = withMore(
    useMemo(() => byGroup(listed), [listed]),
    more,
  );
  const own = isService && obj.cpp !== undefined && listed.some((s) => s.id === null && s.cpp === obj.cpp);
  const cppMode = !obj.id && obj.cpp !== undefined && !own;
  const what = isService ? "service" : takes?.join() === "message" ? "message" : "type";
  const reread = useContext(RereadTypes);
  const footer = [
    ...(onNewType ? [{ value: NEW, label: `+ New ${what}…` }] : []),
    ...(takes ? [] : [cppAction]), // of a key that takes only some, fw writes the C++ itself
  ];

  if (cppMode) {
    return (
      <div className="se-field">
        <div className="se-field-row">
          <input
            type="text"
            className="se-input se-input-mono"
            data-testid={testId ? `${testId}-cpp` : undefined}
            placeholder="my_ns::MyType"
            value={obj.cpp ?? ""}
            onChange={(e) => onChange({ cpp: e.target.value })}
          />
          <button
            type="button"
            className="se-btn se-btn-xs"
            data-testid={testId ? `${testId}-list` : undefined}
            onClick={() => onChange(undefined)}
          >
            List
          </button>
        </div>
        <span className="se-pill se-pill-cpp">C++ as written · the build checks it</span>
      </div>
    );
  }
  return (
    <SearchableSelect
      testId={testId ? `${testId}-select` : undefined}
      value={obj.id ?? (own ? (obj.cpp ?? "") : "")}
      groups={groups}
      placeholder={optional ? undefined : `— choose a ${what} —`}
      emptyLabel={optional ? "— none —" : undefined}
      searchPlaceholder={`Search ${what}s`}
      footerActions={footer}
      other={isTypeId}
      minMenuWidth={300}
      onOpen={reread}
      onChange={(v) => {
        if (v === NEW) onNewType?.();
        else if (!v) onChange(undefined);
        else if (v === CPP) onChange({ cpp: "" });
        else {
          const row = isService ? services.find((s) => (s.id ?? s.cpp) === v) : undefined;
          onChange(row ? serviceRef(row) : { id: v });
        }
      }}
    />
  );
}

// ---- Duration Editor (`#/$defs/duration`) ----

interface TypedDuration {
  text: string;
  unit: DurationUnit;
}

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
  const [draft, setDraft] = useState<TypedDuration | null>(null); // as useTyped has it, with its unit
  const read = ({ text, unit }: TypedDuration) => (text.trim() ? parseDurationText(text.trim() + unit) : undefined);
  const split = typeof value === "number" && value > 0 ? splitDurationNs(value) : null;
  const said = draft && read(draft);
  const { text, unit }: TypedDuration =
    draft && (said === null || said === value)
      ? draft
      : { text: split ? String(split.amount) : "", unit: split?.unit ?? "ms" };
  const type = (typed: TypedDuration) => {
    const whole = /^(.*?)\s*(ns|us|ms|min|s|h)$/.exec(typed.text.trim()); // 20ms, typed with its unit
    const next = whole ? { text: whole[1]!, unit: whole[2] as DurationUnit } : typed; // neither group is optional
    setDraft(next);
    const ns = read(next);
    if (ns !== null) onChange(ns);
  };
  const mode = isCppExpr(value) ? "cpp" : value === "unbounded" ? "unbounded" : "duration";

  return (
    <div className="se-field">
      <div className="se-field-row se-value-row">
        {mode === "duration" && (
          <>
            <input
              type="text"
              className="se-input se-input-mono"
              data-testid={testId ? `${testId}-amount` : undefined}
              placeholder="e.g. 20"
              value={text}
              onChange={(e) => type({ text: e.target.value, unit })}
              onBlur={() => setDraft((d) => (d?.text.trim() ? null : d))} // a unit chosen first stays
            />
            <select
              className="se-select se-select-unit"
              aria-label="Unit"
              data-testid={testId ? `${testId}-unit` : undefined}
              value={unit}
              onChange={(e) => type({ text, unit: e.target.value as DurationUnit })}
            >
              {Object.keys(UNIT_NS).map((u) => (
                <option key={u} value={u}>
                  {u}
                </option>
              ))}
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
            title="fw::unbounded: it waits without an end"
            onClick={() => onChange(mode === "unbounded" ? undefined : "unbounded")}
          >
            ∞
          </button>
        )}
        <button
          type="button"
          className={`se-btn se-btn-xs se-cpp-toggle ${mode === "cpp" ? "se-btn-primary" : ""}`}
          title="A C++ expression: the build checks it"
          onClick={() =>
            onChange(
              mode === "cpp"
                ? undefined
                : { cpp: (split && formatDurationValue(value)) || "std::chrono::milliseconds(20)" },
            )
          }
        >
          {"{cpp}"}
        </button>
      </div>
      {mode === "cpp" && <span className="se-pill se-pill-cpp">Raw C++ expression · verified at build</span>}
    </div>
  );
}

// ---- The type of a struct's field: what it is of, and whether it is one, a list or an array of it ----

const SHAPE_LABEL: Record<FieldShape, string> = {
  one: "one",
  list: "list [ ]",
  array: "array [N]",
  bounded: "list ≤ N",
};

export function fieldTypeMenu(groups: readonly FieldTypeGroup[]): SearchableSelectGroup[] {
  return groups.map((g) => ({
    label: g.label,
    options: g.bases.map(({ base, row }) => ({
      value: base,
      label: base,
      note: row?.cpp && row.cpp !== base ? row.cpp : undefined,
    })),
  }));
}

export function FieldTypeEditor({
  value,
  onChange,
  menu,
  kind,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  menu: readonly SearchableSelectGroup[]; // fieldTypeMenu
  kind: SpecKind;
  testId: string;
}) {
  const reread = useContext(RereadTypes);
  const spelled = typeof value === "object" && value !== null ? (value as { id?: string; cpp?: string }) : null;
  const text = spelled ? (spelled.id ?? "") : typeof value === "string" ? value : "";
  const parts = parseFieldType(text);
  if (spelled && !spelled.id) {
    return (
      <div className="se-field-row">
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={`${testId}-cpp`}
          placeholder="Eigen::Vector3d"
          title="C++ as written; the build checks it"
          value={spelled.cpp ?? ""}
          onChange={(e) => onChange({ cpp: e.target.value })}
        />
        <button type="button" className="se-btn se-btn-xs" onClick={() => onChange("float64")}>
          List
        </button>
      </div>
    );
  }
  const shapes = fieldShapes(kind, parts?.base ?? "");
  const change = (next: Partial<NonNullable<typeof parts>>) => {
    const all = { base: "float64", shape: "one" as FieldShape, ...parts, ...next };
    if (!fieldShapes(kind, all.base).includes(all.shape)) all.shape = "one";
    if (all.base !== "string" && all.base !== "wstring") delete all.limit;
    onChange(formatFieldType(all));
  };
  return (
    <div className="se-field-row" title={spelled?.cpp ? `In the file: ${spelled.cpp}` : undefined}>
      <SearchableSelect
        testId={testId}
        ariaLabel="Type"
        value={parts?.base ?? text}
        groups={menu}
        searchPlaceholder="Search types"
        other={kind === "msg" ? (t) => /^[A-Za-z]\w*\/[A-Za-z]\w*$/.test(t) : undefined}
        footerActions={kind === "type" || kind === "service" ? [cppAction] : undefined}
        minMenuWidth={260}
        onOpen={reread}
        onChange={(v) => (v === CPP ? onChange({ cpp: "" }) : change({ base: v }))}
      />
      {parts && shapes.length > 1 && (
        <select
          className="se-select se-select-shape"
          aria-label="One, a list or an array"
          data-testid={`${testId}-shape`}
          value={parts.shape}
          onChange={(e) => change({ shape: e.target.value as FieldShape })}
        >
          {shapes.map((shape) => (
            <option key={shape} value={shape}>
              {SHAPE_LABEL[shape]}
            </option>
          ))}
        </select>
      )}
      {parts && (parts.shape === "array" || parts.shape === "bounded") && (
        <SizeInput value={parts.size ?? 1} onChange={(size) => change({ size })} testId={`${testId}-size`} />
      )}
    </div>
  );
}

// ---- A field's value, as its type has it: a literal, a JSON array, or C++ ----

export function FieldValueEditor({
  value,
  onChange,
  type,
  placeholder,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  type?: unknown; // the field's
  placeholder?: string; // what it is without one
  testId?: string;
}) {
  const cppMode = isCppExpr(value);
  const typed = useTyped(value, formatFieldValue, (t) => (cppMode ? { cpp: t } : parseFieldValue(t, type)), onChange);

  return (
    <div className="se-field-row se-value-row">
      {!cppMode && type === "bool" ? (
        <select
          className="se-select"
          data-testid={testId}
          value={value === undefined ? (placeholder === "false" ? "false" : "") : String(value)}
          onChange={(e) => onChange(e.target.value === "" ? undefined : e.target.value === "true")}
        >
          {placeholder !== "false" && <option value="">{placeholder ?? "—"}</option>}
          <option value="true">true</option>
          <option value="false">false</option>
        </select>
      ) : (
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          placeholder={cppMode ? "C++ expression" : placeholder}
          title={cppMode ? "C++ as written; the build checks it" : undefined}
          {...typed}
        />
      )}
      <button
        type="button"
        className={`se-btn se-btn-xs se-cpp-toggle ${cppMode ? "se-btn-primary" : ""}`}
        title="A C++ expression: the build checks it"
        data-testid={testId ? `${testId}-cpp-toggle` : undefined}
        onClick={() => onChange(cppMode ? undefined : { cpp: formatFieldValue(value) })}
      >
        {"{cpp}"}
      </button>
    </div>
  );
}

// ---- Unit Selector (FW_HARDWARE / FW_PARAMS `unit`) ----

const UNIT_OPTIONS: readonly SearchableSelectOption[] = FW_UNITS.map((u) => ({
  value: u.name,
  label: u.name,
  note: u.dimension,
}));

export function UnitSelect({
  value,
  onChange,
  needed = false,
  testId,
}: {
  value: string;
  onChange: (next: string | undefined) => void;
  needed?: boolean;
  testId?: string;
}) {
  return (
    <SearchableSelect
      triggerClassName="se-select se-input-mono"
      testId={testId}
      value={value}
      options={UNIT_OPTIONS}
      emptyLabel={needed ? undefined : "— none —"}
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

// ---- A name of a list: a port's, a group's, a handler's ----

// What goes by a name follows it as it is typed. So a text that cannot be one yet stays here: an empty one, and one that
// another of the list has. A name that can be taken away (onClear) goes when its box is left empty: on the way to
// another name it is empty too.
export function NameInput({
  value,
  taken = [],
  onChange,
  onClear,
  placeholder,
  testId,
}: {
  value: string;
  taken?: readonly string[]; // the others' names
  onChange: (name: string) => void;
  onClear?: () => void;
  placeholder?: string;
  testId?: string;
}) {
  const [text, setText] = useState(value);
  const before = useRef(value);
  useEffect(() => setText(value), [value]);
  const clash = text !== value && taken.includes(text);

  return (
    <>
      <input
        type="text"
        className={`se-input se-input-mono${clash ? " se-input-error" : ""}`}
        data-testid={testId}
        placeholder={placeholder}
        value={text}
        onFocus={() => {
          before.current = value;
        }}
        onChange={(e) => {
          const next = e.target.value;
          setText(next);
          if (next && !taken.includes(next)) onChange(next);
        }}
        onKeyDown={(e) => {
          if (e.key === "Enter") e.currentTarget.blur();
        }}
        onBlur={() => {
          if (text === value) return;
          if (!text && onClear) return onClear();
          setText(before.current);
          onChange(before.current);
        }}
      />
      {clash && <div className="se-field-problem se-field-problem-error">There is a “{text}” already</div>}
    </>
  );
}

// ---- A number ----

export function NumberInput({
  value,
  onChange,
  whole = false,
  min,
  placeholder,
  testId,
}: {
  value: unknown;
  onChange: (next: number | undefined) => void;
  whole?: boolean;
  min?: number;
  placeholder?: string;
  testId?: string;
}) {
  const typed = useTyped(
    typeof value === "number" ? value : undefined,
    String,
    (t) => readNumber(t, whole, min),
    onChange,
  );
  return (
    <input
      type="number"
      step={whole ? 1 : "any"}
      min={min}
      className="se-input se-input-mono"
      data-testid={testId}
      placeholder={placeholder}
      aria-label={placeholder}
      {...typed}
    />
  );
}
function readNumber(text: string, whole: boolean, min = -Infinity): number | undefined | null {
  if (!text.trim()) return undefined;
  const n = Number(text);
  return Number.isFinite(n) && n >= min && (!whole || Number.isInteger(n)) ? n : null;
}

// How many: there is always a number
function SizeInput({ value, onChange, testId }: { value: number; onChange: (n: number) => void; testId?: string }) {
  const typed = useTyped(
    value,
    String,
    (t) => readNumber(t, true, 1) ?? null,
    (n) => n !== undefined && onChange(n),
  );
  return (
    <input
      type="number"
      min={1}
      className="se-input se-input-mono se-input-size"
      aria-label="Size"
      data-testid={testId}
      {...typed}
    />
  );
}

// ---- A queue ----

function QueueEditor({
  value,
  onChange,
  needed,
  role,
  policies,
  testId,
}: {
  value: unknown;
  onChange: (next: unknown) => void;
  needed: boolean;
  role: string | undefined; // the input's: what it has without one
  policies: readonly SchemaChoice[];
  testId?: string;
}) {
  const given = typeof value === "object" && value !== null ? (value as { depth?: number; policy?: string }) : null;
  const queue = { ...FIRST_QUEUE, ...given };
  return (
    <>
      {!needed && (
        <label className="se-check-label">
          <input
            type="checkbox"
            data-testid={testId}
            checked={given !== null}
            onChange={(e) => onChange(e.target.checked ? queue : undefined)}
          />
          <span>its own size and policy</span>
        </label>
      )}
      {!needed && !given && (
        <div className="se-field-desc" data-testid={testId ? `${testId}-default` : undefined}>
          Without it: {queueInWords(defaultQueue(role))}; n when the upstream declares STREAM(n)
        </div>
      )}
      {(needed || given) && (
        <div className="se-field-row">
          <SizeInput
            value={queue.depth}
            onChange={(depth) => onChange({ ...queue, depth })}
            testId={testId ? `${testId}-depth` : undefined}
          />
          <ChoiceSelect
            value={queue.policy}
            choices={policies}
            onChange={(policy) => onChange({ ...queue, policy })}
            testId={testId ? `${testId}-policy` : undefined}
          />
        </div>
      )}
    </>
  );
}

// ---- One of a few, each with what it means ----

export function ChoiceSelect({
  value,
  choices,
  onChange,
  byDefault,
  emptyLabel,
  testId,
}: {
  value: unknown;
  choices: readonly SchemaChoice[];
  onChange: (next: string | undefined) => void;
  byDefault?: unknown; // the choice fw takes when none is made: making it is to make none
  emptyLabel?: string; // none of these, where that is a choice; with neither, one has to be chosen
  testId?: string;
}) {
  const options = useMemo(
    () =>
      choices.map((c) => ({
        value: c.value,
        label: c.value === byDefault ? `${c.value} (default)` : c.value,
        note: c.description,
        off: c.off,
      })),
    [choices, byDefault],
  );
  const chosen = value ?? byDefault;
  return (
    <SearchableSelect
      testId={testId}
      value={typeof chosen === "string" ? chosen : ""}
      options={options}
      placeholder={emptyLabel ? undefined : "— choose —"}
      emptyLabel={byDefault === undefined ? emptyLabel : undefined}
      minMenuWidth={260}
      onChange={(v) => onChange(v === byDefault || !v ? undefined : v)}
    />
  );
}

// ---- A key drawn from the schema alone, so a newer fw's optional keys too ----

// What fw has no default for: a file without it does not build
const NEEDS_A_CHOICE = new Set(["role", "access"]);

export function SchemaFieldControl({
  ctx,
  field,
  item,
  value,
  onChange,
  types,
  services,
  path,
  problems,
  onNewType,
  testId,
}: {
  ctx: SpecContext;
  field: SchemaFieldDescriptor;
  item?: Record<string, unknown>; // what it is a key of
  value: unknown;
  onChange: (next: unknown) => void;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  path?: string; // of the key in the spec, as FieldShell has it
  problems?: readonly SpecProblem[];
  onNewType?: () => void;
  testId?: string;
}) {
  const isTick = field.widget === "boolean";
  // Of a choice, what is chosen means: the menu has the others. A tick has its text beside it
  const chosen = field.choices?.find((c) => c.value === value)?.description;
  const says = isTick ? undefined : chosen || field.description;
  const control = isTick ? (
    <label className="se-check-label">
      <input
        type="checkbox"
        data-testid={testId}
        checked={Boolean(value)}
        onChange={(e) => onChange(e.target.checked ? true : undefined)}
      />
      <span>{field.description || field.name}</span>
    </label>
  ) : (
    <SchemaControl {...{ ctx, field, item, value, onChange, types, services, path, problems, onNewType, testId }} />
  );
  const keysSay = isObject(field); // each has its own problems under it
  return (
    <FieldShell
      label={field.name}
      clause={field.clause}
      description={field.off ?? says}
      path={path}
      problems={keysSay ? problems?.filter((p) => p.path === path) : problems}
    >
      {field.off ? (
        <fieldset className="se-off" data-testid={testId ? `${testId}-off` : undefined} disabled>
          {control}
        </fieldset>
      ) : (
        control
      )}
    </FieldShell>
  );
}

// Drawn as its keys are (ObjectControl)
function isObject(field: SchemaFieldDescriptor): boolean {
  return ["period", "options", "hints", "view", "object"].includes(field.widget) && Boolean(field.refName);
}

function SchemaControl({
  ctx,
  field,
  item,
  value,
  onChange,
  types,
  services,
  path,
  problems,
  onNewType,
  testId,
}: Parameters<typeof SchemaFieldControl>[0]) {
  const text = typeof value === "string" ? value : "";
  if (isObject(field))
    return <ObjectControl {...{ ctx, field, value, onChange, types, services, path, problems, testId }} />;
  switch (field.widget) {
    case "enum":
      return (
        <ChoiceSelect
          value={value}
          choices={field.choices ?? []}
          onChange={onChange}
          byDefault={field.prop.default}
          emptyLabel={field.required || NEEDS_A_CHOICE.has(field.name) ? undefined : "— default —"}
          testId={testId}
        />
      );
    case "integer":
    case "number":
      return (
        <NumberInput
          value={value}
          onChange={onChange}
          whole={field.widget === "integer"}
          min={field.prop.minimum}
          testId={testId}
        />
      );
    case "string":
      if (field.name === "unit") return <UnitSelect value={text} onChange={onChange} testId={testId} />;
      return (
        <input
          type="text"
          className="se-input se-input-mono"
          data-testid={testId}
          value={text}
          onChange={(e) => onChange(e.target.value || undefined)}
        />
      );
    case "strings":
      return <StringsFieldEditor value={value} onChange={onChange} testId={testId} />;
    case "duration":
      return (
        <DurationEditor value={value} onChange={onChange} allowUnbounded={field.name === "max_wait"} testId={testId} />
      );
    case "value":
    case "field_value":
      return <FieldValueEditor value={value} onChange={onChange} testId={testId} />;
    case "type":
      return (
        <TypeValueEditor
          value={value}
          onChange={onChange}
          types={types}
          services={services}
          takes={field.takes}
          more={field.choices}
          isService={field.name === "srv"}
          optional={field.name === "params"}
          onNewType={onNewType}
          testId={testId}
        />
      );
    case "queue":
      return (
        <QueueEditor
          value={value}
          onChange={onChange}
          needed={ctx.kind === "fs_plugin"} // its files are read as fast as they come: QUEUE is not left out
          role={typeof item?.role === "string" ? item.role : undefined}
          policies={itemFields(ctx, "queue", {}).find((f) => f.name === "policy")?.choices ?? []}
          testId={testId}
        />
      );
  }
  return <JsonFieldEditor value={value} onChange={onChange} testId={testId} />;
}

// An object's keys: the ones it cannot be without first, the others once it has those
function ObjectControl({
  ctx,
  field,
  value,
  onChange,
  types,
  services,
  path,
  problems,
  testId,
}: Parameters<typeof SchemaFieldControl>[0]) {
  const object = field.refName ?? "";
  const item = typeof value === "object" && value !== null ? (value as Record<string, unknown>) : {};
  const whole = (of: Record<string, unknown>) =>
    (ctx.schema.$defs[object]?.required ?? []).every((key) => of[key] !== undefined);
  const set = (key: string, v: unknown) => {
    const next = fitItem(ctx, object, withKey(item, key, v));
    onChange(whole(next) && Object.keys(next).length > 0 ? next : undefined);
  };
  const shown = itemFields(ctx, object, item).filter((f) => f.required || whole(item));
  return (
    <div className={shown.some((f) => f.name === field.name) ? "se-field" : "se-subbox"}>
      {shown.map((f) => {
        const props = {
          ctx,
          field: f,
          item,
          value: item[f.name],
          onChange: (v: unknown) => set(f.name, v),
          types,
          services,
          path: path === undefined ? undefined : `${path}/${f.name}`,
          problems,
          testId: testId ? `${testId}-${f.name}` : undefined,
        };
        // period.period: its label is over it already
        return f.name === field.name ? (
          <FieldShell key={f.name} path={props.path} problems={problems}>
            <SchemaControl {...props} />
          </FieldShell>
        ) : (
          <SchemaFieldControl key={f.name} {...props} />
        );
      })}
    </div>
  );
}
