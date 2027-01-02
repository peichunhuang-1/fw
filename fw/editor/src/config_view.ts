// What a parameter file says of the structures that read it (shared/config_form.ts), and a value typed in the form as
// fw params writes it
import type { Document } from "yaml";
import { isMap, isScalar, parse, parseDocument } from "yaml";
import type { ConfigField, ConfigPart, ConfigView, FieldKind } from "../shared/config_form";
import { valueProblem } from "../shared/config_form";
import type { ParamsField, ParamsSchema } from "./params_template";

export type Schemas = ReadonlyMap<string, ParamsSchema>;

// A structure, and where in the file it is read from: [] for the whole file, ["left"] for config://<file>#/left
export interface Read {
  path: string[];
  type: string;
  // In an overrides file: the file it stands over, and that file's text
  over?: { file: string; text: string | null };
}

const pointer = (path: readonly string[]) =>
  path.map((p) => `/${p.replaceAll("~", "~0").replaceAll("/", "~1")}`).join("");

function kindOf(type: string, options: readonly string[] | undefined): FieldKind {
  if (options) return "choice";
  if (type.endsWith("]")) return "list";
  if (type === "bool") return "flag";
  if (/^u?int\d+$/.test(type)) return "integer";
  return /^float\d+$/.test(type) ? "number" : "text";
}

const inFlow = (v: unknown): string =>
  Array.isArray(v) ? `[${v.map(inFlow).join(", ")}]` : typeof v === "string" ? JSON.stringify(v) : String(v);

// What is at this place of the file: a number as it is written there, a text without its quotes
function textAt(doc: Document.Parsed | null, path: readonly string[]): string | null {
  const node = doc?.getIn(path, true);
  if (node === undefined || node === null) return null;
  if (isScalar(node)) return node.value === null ? null : typeof node.value === "string" ? node.value : node.source!;
  return inFlow((node as { toJSON(): unknown }).toJSON());
}

// A DEFAULT as the manifest has it, in YAML
function defaultText(text: string | null): string | null {
  if (text === null) return null;
  const v = parse(text) as unknown;
  return typeof v === "string" ? v : text;
}

interface Place {
  doc: Document.Parsed | null;
  base: Document.Parsed | null; // the file that this one stands over
  path: string[]; // of the structure, in doc
  basePath: string[];
}

function fieldsOf(
  schema: ParamsSchema,
  schemas: Schemas,
  enums: ReadonlyMap<string, string[]>,
  at: Place,
  within: string[],
): ConfigField[] {
  return schema.fields.flatMap((f) => {
    const path = [...within, f.key];
    const nested = schemas.get(f.type);
    if (nested && nested !== schema) return fieldsOf(nested, schemas, enums, at, path);
    return [fieldOf(f, schema, enums.get(f.type), at, path)];
  });
}

function fieldOf(
  f: ParamsField,
  schema: ParamsSchema,
  options: string[] | undefined,
  at: Place,
  path: string[],
): ConfigField {
  const written = textAt(at.doc, [...at.path, ...path]);
  const byDefault = (at.base && textAt(at.base, [...at.basePath, ...path])) ?? defaultText(f.default);
  const field = {
    key: pointer([...at.path, ...path]),
    name: path.join("."),
    kind: kindOf(f.type, options),
    type: f.type,
    min: f.min,
    max: f.max,
    unit: f.unit ?? "",
    desc: f.desc,
    group: f.group,
    persist: schema.groups?.find((g) => g.name === f.group)?.persist !== "never",
    ...(options ? { options } : {}),
    byDefault,
    written,
  };
  const why = written === null ? null : valueProblem(field, written);
  const problem = why ? `It has to be ${why}` : written === null && byDefault === null ? "It has to be given" : null;
  return { ...field, problem };
}

// What the file has where the structure is, or one within it, and is none of its fields
function unknownOf(
  schema: ParamsSchema,
  schemas: Schemas,
  at: Pick<Place, "doc" | "path">,
  within: string[],
): ConfigPart["unknown"] {
  const path = [...at.path, ...within];
  const node = path.length === 0 ? at.doc?.contents : at.doc?.getIn(path, true);
  if (!isMap(node)) return [];
  return node.items.flatMap((i) => {
    const name = String(isScalar(i.key) ? i.key.value : i.key);
    const field = schema.fields.find((f) => f.key === name);
    const here = [...within, name];
    if (!field) return [{ key: pointer([...at.path, ...here]), name: here.join(".") }];
    const nested = schemas.get(field.type);
    return nested && nested !== schema ? unknownOf(nested, schemas, at, here) : [];
  });
}

function read(text: string | null): { doc: Document.Parsed | null; error: string | null } {
  if (text === null) return { doc: null, error: null };
  const doc = parseDocument(text);
  const error = doc.errors[0];
  if (error) return { doc: null, error: error.message.split("\n")[0]! };
  return doc.contents === null || isMap(doc.contents) ? { doc, error: null } : { doc: null, error: "It is not a map" };
}

// text: null when there is no such file. null when none of the structures is known: then there is nothing to show
export function configView(
  file: string,
  text: string | null,
  reads: readonly Read[],
  schemas: Schemas,
  enums: ReadonlyMap<string, string[]> = new Map(),
): ConfigView | null {
  const known = reads.filter((r) => schemas.has(r.type));
  if (known.length === 0) return null;
  const { doc, error } = read(text);
  const parts = known.map(({ path, type, over }): ConfigPart => {
    const schema = schemas.get(type)!;
    const at: Place = {
      doc,
      base: over ? read(over.text).doc : null,
      path: over ? [over.file, ...path] : path,
      basePath: path,
    };
    return {
      of: over?.file ?? null,
      type,
      fields: fieldsOf(schema, schemas, enums, at, []),
      unknown: unknownOf(schema, schemas, at, []),
    };
  });
  return { file, missing: text === null, error, parts };
}

// A typed value as YAML: a text that YAML reads as something else goes in quotes
export function yamlOf(field: Pick<ConfigField, "kind">, typed: string): string {
  if (field.kind !== "text" && field.kind !== "choice") return typed.trim();
  const plain = /^[A-Za-z_./][\w./-]*$/.test(typed);
  return plain && parse(typed) === typed ? typed : JSON.stringify(typed);
}
