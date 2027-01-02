// A parameter file as the details of its node show it: the fields of the structure that reads it (FW_PARAMS), each with
// what the file says, its DEFAULT and its RANGE. Made in the extension (src/config_view.ts), which has the file.

export type FieldKind = "flag" | "integer" | "number" | "text" | "choice" | "list";

export interface ConfigField {
  key: string; // where it is in the file: a JSON Pointer, /left/kp
  name: string; // as it is in the structure: left.kp
  kind: FieldKind;
  type: string; // as fw names it: float64, int32[], string
  min: number | null;
  max: number | null;
  unit: string;
  desc: string;
  group: string; // the GROUP that is committed whole; "" for none
  persist: boolean; // false: PERSIST(never), which a run may change and the file never gets
  options?: string[]; // a choice's
  // A text as it is, without quotes; anything else as YAML writes it. null: there is none
  byDefault: string | null;
  written: string | null;
  problem: string | null; // why fw refuses what is written, or that it has to be
}

// The fields of one structure. An overrides file (a sub-graph instance's config pin) has one for each file it stands over
export interface ConfigPart {
  of: string | null; // that file, as the overrides file names it
  type: string;
  fields: ConfigField[];
  unknown: { key: string; name: string }[]; // what the file has and the structure does not: where, and as a field's
}

export interface ConfigView {
  file: string; // under config/
  missing: boolean; // there is no such file yet
  error: string | null; // the file is not YAML: nothing can be set here
  parts: ConfigPart[];
}

const numeric = (type: string) => /^(u?int|float)\d+/.test(type);

function numberProblem(type: string, text: string, min: number | null, max: number | null): string | null {
  const t = text.trim();
  const n = Number(t);
  const whole = !type.startsWith("float");
  if (t === "" || Number.isNaN(n)) return whole ? "a whole number" : "a number";
  if (whole && !Number.isInteger(n)) return "a whole number";
  if (type.startsWith("uint") && n < 0) return "not below 0";
  if ((min !== null && n < min) || (max !== null && n > max)) return rangeText(min, max);
  return null;
}

export function rangeText(min: number | null, max: number | null): string {
  if (min !== null && max !== null) return `${min} to ${max}`;
  return min !== null ? `from ${min}` : max !== null ? `up to ${max}` : "";
}

// Why a value is none that the field takes: what it has to be. null when it is one
export function valueProblem(field: Pick<ConfigField, "kind" | "type" | "min" | "max" | "options">, value: string) {
  const { kind, type, min, max } = field;
  if (kind === "flag") return value === "true" || value === "false" ? null : "true or false";
  if (kind === "choice") return field.options!.includes(value) ? null : `one of ${field.options!.join(", ")}`;
  if (kind === "integer" || kind === "number") return numberProblem(type, value, min, max);
  if (kind === "text") return null;
  const inside = /^\s*\[([\s\S]*)\]\s*$/.exec(value)?.[1];
  if (inside === undefined) return "a list: [1, 2]";
  const items = inside.trim() === "" ? [] : inside.split(",");
  const [, of = type, size = ""] = /^(.*)\[(\d*)\]$/.exec(type) ?? [];
  if (numeric(of)) {
    if (size !== "" && items.length !== Number(size)) return `a list of ${size}`;
    for (const i of items) {
      const why = numberProblem(of, i, min, max);
      if (why) return `each ${why}`;
    }
  }
  return null;
}
