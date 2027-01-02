// The fields of the details panel: a menu of known values, a count, a time, a line of text, and a row that shows one of
// the settings of shared/settings.ts in the field it needs. Each is written when it is chosen, left, or Enter is pressed.
import { useEffect, useState } from "react";
import type { Known, SettingNow } from "../../shared/settings";

type Mark = Record<string, string>; // the attributes the tests find the field by

// One of the values that fw knows, written in the file as it is chosen; what there is where the file says nothing is
// marked, once, in its place. A value that fw does not know stays shown, so that the menu does not hide what the file
// says. off: why one cannot be chosen.
export function Choice({
  mark,
  name,
  title,
  value,
  byDefault,
  options,
  disabled = false,
  onChoose,
}: {
  mark: Mark;
  name: string;
  title?: string;
  value: string;
  byDefault?: string;
  options: readonly Known[];
  disabled?: boolean;
  onChoose: (value: string) => void;
}) {
  const known = options.some((o) => o.value === value);
  return (
    <label title={title}>
      <span className="details-key">{name}</span>{" "}
      <select
        {...mark}
        className={known ? "details-select" : "details-select tool-error"}
        value={value}
        disabled={disabled}
        onChange={(e) => e.target.value !== value && onChoose(e.target.value)}
      >
        {options.map((o) => (
          <option key={o.value} value={o.value} disabled={!!o.off && o.value !== value} title={o.off ?? o.title}>
            {`${o.label ?? o.value}${o.value === byDefault ? " (default)" : ""}`}
          </option>
        ))}
        {!known && <option value={value}>{value === "" ? "not set" : `${value} (not known)`}</option>}
      </select>
    </label>
  );
}

// A whole number from min to max; null: none yet
export function CountInput({
  mark,
  label,
  value,
  min = 1,
  max = Infinity,
  disabled = false,
  onCommit,
}: {
  mark: Mark;
  label: string;
  value: number | null;
  min?: number;
  max?: number;
  disabled?: boolean;
  onCommit: (n: number) => void;
}) {
  const now = value === null ? "" : String(value);
  const [text, setText] = useState(now);
  useEffect(() => setText(now), [now]);
  const fits = (t: string) => t.trim() !== "" && Number.isInteger(Number(t)) && Number(t) >= min && Number(t) <= max;
  const commit = (t: string) => {
    if (fits(t) && Number(t) !== value) onCommit(Number(t));
    else setText(now);
  };
  return (
    <input
      type="number"
      min={min}
      max={Number.isFinite(max) ? max : undefined}
      step={1}
      className={`details-number${fits(text) || text === now ? "" : " tool-error"}`}
      {...mark}
      aria-label={label}
      value={text}
      disabled={disabled}
      onChange={(e) => setText(e.target.value)}
      onBlur={(e) => commit(e.currentTarget.value)}
      onKeyDown={(e) => e.key === "Enter" && commit(e.currentTarget.value)}
    />
  );
}

// How long: a number and its unit, written when the number is left, Enter is pressed or another unit is chosen. words:
// what it may be that is no time (unbounded, 0 for off), beside the units. What the file has in another form stays in the
// title, until one is written.
const UNITS = ["us", "ms", "s"];
export function TimeInput({
  mark,
  label,
  value,
  words = [],
  disabled = false,
  onCommit,
}: {
  mark: Mark;
  label: string;
  value: string | null;
  words?: readonly Known[];
  disabled?: boolean;
  onCommit: (time: string) => void;
}) {
  const word = words.find((w) => w.value === value)?.value;
  const [, n = "", u = word ?? "s"] =
    (word === undefined && /^(\d+\.?\d*|\.\d+)([a-z]+)$/.exec((value ?? "").replaceAll(" ", ""))) || [];
  const [text, setText] = useState(n);
  const [unit, setUnit] = useState(u);
  useEffect(() => {
    setText(n);
    setUnit(u);
  }, [n, u]);
  const isWord = words.some((w) => w.value === unit);
  const fits = (t: string) => Number(t) > 0;
  const commit = (t: string, in_: string) => {
    if (!fits(t)) setText(n);
    else if (t + in_ !== value) onCommit(`${Number(t)}${in_}`);
  };
  const choose = (next: string) => {
    setUnit(next);
    if (words.some((w) => w.value === next)) onCommit(next);
    else if (fits(text)) commit(text, next);
  };
  return (
    <>
      {!isWord && (
        <input
          type="number"
          min={0}
          step="any"
          className={`details-number${fits(text) || text === n ? "" : " tool-error"}`}
          {...mark}
          aria-label={label}
          title={value !== null && n === "" ? `the file says ${value}` : undefined}
          value={text}
          disabled={disabled}
          onChange={(e) => setText(e.target.value)}
          onBlur={(e) => commit(e.currentTarget.value, unit)}
          onKeyDown={(e) => e.key === "Enter" && commit(e.currentTarget.value, unit)}
        />
      )}{" "}
      <select
        className="details-select"
        {...Object.fromEntries(Object.entries(mark).map(([k, v]) => [`${k}-unit`, v]))}
        aria-label={`${label}'s unit`}
        value={unit}
        disabled={disabled}
        onChange={(e) => choose(e.target.value)}
      >
        {(UNITS.includes(unit) || isWord ? UNITS : [...UNITS, unit]).map((x) => (
          <option key={x}>{x}</option>
        ))}
        {words.map((w) => (
          <option key={w.value} value={w.value} title={w.title}>
            {w.label ?? w.value}
          </option>
        ))}
      </select>
    </>
  );
}

// Text: a line, or with rows several, where Enter is a new line. problem: why what is typed cannot be written
export function TextInput({
  mark,
  label,
  value,
  hint,
  rows,
  disabled = false,
  problem = () => null,
  onCommit,
}: {
  mark: Mark;
  label: string;
  value: string;
  hint?: string;
  rows?: number;
  disabled?: boolean;
  problem?: (text: string) => string | null;
  onCommit: (text: string) => void;
}) {
  const [text, setText] = useState(value);
  useEffect(() => setText(value), [value]);
  const why = problem(text);
  const commit = (t: string) => {
    if (problem(t) !== null) setText(value);
    else if (t.trim() !== value.trim()) onCommit(t.trim());
  };
  const field = {
    ...mark,
    className: `details-text${why === null ? "" : " tool-error"}`,
    "aria-label": label,
    title: why ?? undefined,
    placeholder: hint,
    value: text,
    disabled,
    onChange: (e: { target: { value: string } }) => setText(e.target.value),
    onBlur: (e: { currentTarget: { value: string } }) => commit(e.currentTarget.value),
  };
  return rows === undefined ? (
    <input type="text" {...field} onKeyDown={(e) => e.key === "Enter" && commit(e.currentTarget.value)} />
  ) : (
    <textarea rows={rows} {...field} />
  );
}

// One of the settings that are one value each. What the file says can be taken out; where it says nothing, what there is
// then is said. Why one cannot be written is under it. fixed: why nothing here can be changed.
export function SettingRow<Key extends string>({
  mark,
  setting: s,
  fixed,
  onSet,
}: {
  mark: string;
  setting: SettingNow<Key>;
  fixed?: string;
  onSet: (key: Key, value: string | null) => void;
}) {
  const disabled = s.off !== undefined || fixed !== undefined;
  const value = s.written ?? s.byDefault;
  const set = (v: string) => onSet(s.key, v === s.byDefault ? null : v);
  const at = { "data-setting": mark };
  const without = s.byDefault ?? s.without;
  const field =
    s.as === "choice" || (s.as === "flag" && s.byDefault === null) ? (
      <Choice
        mark={at}
        name={s.key}
        title={s.title}
        value={value ?? ""}
        options={[
          ...(s.written === null ? [{ value: "", label: s.without ?? "not set" }] : []),
          ...(s.as === "flag" ? [{ value: "true" }, { value: "false" }] : (s.options ?? [])),
        ]}
        disabled={disabled}
        onChoose={set}
      />
    ) : (
      <label title={s.title}>
        <span className="details-key">{s.key}</span>{" "}
        {s.as === "flag" ? (
          <input
            type="checkbox"
            {...at}
            checked={value === "true"}
            disabled={disabled}
            onChange={(e) => set(String(e.target.checked))}
          />
        ) : s.as === "count" ? (
          <CountInput
            mark={at}
            label={s.key}
            value={value === null ? null : Number(value)}
            min={s.min}
            max={s.max}
            disabled={disabled}
            onCommit={(n) => set(String(n))}
          />
        ) : (
          <TimeInput mark={at} label={s.key} value={value} words={s.words} disabled={disabled} onCommit={set} />
        )}
      </label>
    );
  return (
    <div className="stat-row details-option">
      {field}{" "}
      {s.written !== null && !s.needed ? (
        <button
          className="tool details-change"
          data-setting-default={mark}
          title={`Take ${s.key} out of the file${without ? `: ${without}` : ""}`}
          disabled={fixed !== undefined}
          onClick={() => onSet(s.key, null)}
        >
          Default
        </button>
      ) : s.written === null && s.byDefault !== null ? (
        <span className="block-type">(default)</span>
      ) : s.written === null && (s.as === "count" || s.as === "time") ? (
        <span className="block-type">{s.without}</span>
      ) : null}
      {s.off !== undefined && <div className="stat-note">{s.off}</div>}
    </div>
  );
}
