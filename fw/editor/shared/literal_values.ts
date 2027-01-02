// The only values a literal of a type can have, for a menu in place of a field: true and false, or the names of a FW_ENUM
// type. null: it is typed. enums: each FW_ENUM type's names, as fw manifest gives them
export function literalValues(type: string | null, enums: Readonly<Record<string, string[]>>): string[] | null {
  if (type === "fw/bool") return ["true", "false"];
  return (type !== null && Object.hasOwn(enums, type) && enums[type]) || null;
}
