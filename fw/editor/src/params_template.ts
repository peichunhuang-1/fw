// A parameter file's first text, from the structure that reads it: every field with its default, and what it is in a
// comment. The manifest has the structures; nothing here is guessed, so a field without a default has no value.
export interface ParamsField {
  key: string;
  group: string;
  type: string; // a nested structure's is that structure's name
  default: string | null; // as YAML writes it
  min: number | null;
  max: number | null;
  desc: string;
  unit?: string; // FW_HARDWARE
}
export interface ParamsSchema {
  type: string;
  hardware?: boolean; // FW_HARDWARE: its values are the robot's (robot://)
  fields: ParamsField[];
}

function fieldLines(
  schema: ParamsSchema,
  schemas: ReadonlyMap<string, ParamsSchema>,
  indent: string,
  seen: ReadonlySet<string>,
): string[] {
  const out: string[] = [];
  for (const f of schema.fields) {
    const nested = schemas.get(f.type);
    if (nested && !seen.has(f.type)) {
      out.push(
        `${indent}${f.key}:${f.desc ? `  # ${f.desc}` : ""}`,
        ...fieldLines(nested, schemas, indent + "  ", new Set([...seen, f.type])),
      );
      continue;
    }
    const range =
      f.min !== null && f.max !== null
        ? `, ${f.min} .. ${f.max}`
        : f.min !== null
          ? `, from ${f.min}`
          : f.max !== null
            ? `, up to ${f.max}`
            : "";
    const what = `${f.default === null ? "required: " : ""}${f.type}${range}${f.desc ? `: ${f.desc}` : ""}`;
    out.push(`${indent}${f.key}:${f.default === null ? "" : ` ${f.default}`}  # ${what}`);
  }
  return out;
}

// What reads a file: a structure at a scope ("" for the file's top, else "a/b" of config://file.yaml#/a/b)
export interface ParamsUse {
  scope: string;
  type: string;
}

// The file's text, or null when none of the structures is known. Two uses of one scope are one set of keys: the first
// structure to name a key says what it is.
export function paramsFileText(uses: ParamsUse[], schemas: ReadonlyMap<string, ParamsSchema>): string | null {
  const known = uses.filter((u) => schemas.has(u.type));
  if (known.length === 0) return null;
  const scopes = [...new Set(known.map((u) => u.scope))].sort();
  const out: string[] = [];
  for (const scope of scopes) {
    const types = [...new Set(known.filter((u) => u.scope === scope).map((u) => u.type))];
    const path = scope.split("/").filter(Boolean);
    path.forEach((key, depth) => out.push(`${"  ".repeat(depth)}${key}:`));
    const indent = "  ".repeat(path.length);
    out.push(`${indent}# ${types.join(", ")}: its fields and their defaults`);
    const keys = new Set<string>();
    for (const type of types) {
      const schema = schemas.get(type)!;
      const fresh = { type, fields: schema.fields.filter((f) => !keys.has(f.key)) };
      for (const f of fresh.fields) keys.add(f.key);
      out.push(...fieldLines(fresh, schemas, indent, new Set([type])));
    }
  }
  return out.join("\n") + "\n";
}

// config://sensors/imu.yaml#/left:group -> the file under config/ and its scope
export function configTarget(uri: string): { file: string; scope: string } | null {
  if (!uri.startsWith("config://")) return null;
  const [file, rest = ""] = uri.slice("config://".length).split("#", 2);
  return file ? { file, scope: rest.split(":", 1)[0].replace(/^\//, "") } : null;
}

function yamlDefaultText(v: unknown): string | null {
  if (v === undefined || v === null) return null;
  if (typeof v === "boolean" || typeof v === "number") return String(v);
  if (typeof v === "string") return JSON.stringify(v);
  if (Array.isArray(v)) return JSON.stringify(v);
  if (typeof v === "object" && typeof (v as { cpp?: unknown }).cpp === "string") {
    return null; // C++ expression cannot be assumed as a YAML scalar
  }
  return null;
}

function toSnakeName(name: string): string {
  let out = "";
  for (let i = 0; i < name.length; i++) {
    const c = name[i];
    if (c >= "A" && c <= "Z") {
      if (i > 0 && name[i - 1] !== "_" && !(name[i - 1] >= "A" && name[i - 1] <= "Z")) out += "_";
      out += c.toLowerCase();
    } else {
      out += c;
    }
  }
  return out;
}

// Builds a starter `config/<snake>.yaml` for a newly created FW_PARAMS spec.
export function paramsConfigYamlFromSpec(
  spec: Record<string, unknown>,
  packageName: string,
): { rel: string; text: string } | null {
  if (spec.kind !== "params") return null;
  const name = typeof spec.name === "string" ? spec.name.trim() : "";
  if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(name)) return null;
  const ns = (typeof spec.namespace === "string" && spec.namespace.trim()) || packageName;
  const typeId = ns ? `${ns}::${name}` : name;
  const rawFields = Array.isArray(spec.fields) ? (spec.fields as Record<string, unknown>[]) : [];
  const fields: ParamsField[] = rawFields
    .filter((f) => typeof f.name === "string" && f.name.trim().length > 0)
    .map((f) => {
      const fName = String(f.name).trim();
      const key = typeof f.key === "string" && f.key.trim() ? f.key.trim() : fName;
      const typeStr =
        typeof f.type === "string"
          ? f.type
          : typeof f.type === "object" && f.type !== null
            ? String((f.type as { id?: string; cpp?: string }).id ?? (f.type as { cpp?: string }).cpp ?? "auto")
            : "auto";
      return {
        key,
        group: typeof f.group === "string" ? f.group : "",
        type: typeStr,
        default: yamlDefaultText(f.default),
        min: typeof f.min === "number" ? f.min : null,
        max: typeof f.max === "number" ? f.max : null,
        desc: typeof f.desc === "string" ? f.desc : "",
      };
    });
  const schema: ParamsSchema = { type: typeId, fields };
  const text = paramsFileText([{ scope: "", type: typeId }], new Map([[typeId, schema]]));
  if (text === null) return null;
  return { rel: `config/${toSnakeName(name)}.yaml`, text };
}
