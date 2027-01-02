// A resource's options in the details panel, and what each of them needs of the others (no React, no Node or VS Code
// imports). What fw takes is check_file_spec() in src/sources.cpp; here it decides what the panel offers, so that what
// it writes passes fw check.

export type ResourceOptions = Readonly<Record<string, string>>; // as the file writes them, by key

// The file it is kept in, whose backups fw has: a typed one's store, a fw::File's plugin. null: none under data/
export function dataFileOf(resource: { plugin?: string; options?: ResourceOptions }): string | null {
  const uri = resource.options?.store ?? resource.plugin;
  return uri?.startsWith("data://") ? uri : null;
}

const SHARED = ["policy", "max_retained_tiles", "store", "create_if_missing", "backup_on_open", "keep"];
const FILE = ["create_if_missing", "backup_on_open", "keep", "after_crash", "validate", "copy_on_open"];

// file: a fw::File (plugin:); otherwise a typed resource. max_retained_tiles shows once policy is versioned
export const optionsOf = (file: boolean, options: ResourceOptions): string[] =>
  (file ? FILE : SHARED).filter(
    (k) => k !== "max_retained_tiles" || options.policy === "versioned" || options[k] !== undefined,
  );

const on = (options: ResourceOptions, key: string) => options[key] === "true";

// Why an option cannot be set as the others are; null: it can. One that the file has can always be changed
export function optionOff(file: boolean, options: ResourceOptions, key: string): string | null {
  if (options[key] !== undefined) return null;
  const kept = ["create_if_missing", "backup_on_open", "keep", "after_crash", "validate"];
  if (file && kept.includes(key) && on(options, "copy_on_open"))
    return "copy_on_open gives the block a copy and leaves the file as it is";
  if (!file && kept.includes(key) && options.store === undefined)
    return "It is about the file the resource is kept in: set store first";
  switch (key) {
    case "max_retained_tiles":
      return options.policy === "versioned" ? null : "It applies to policy: versioned: set that first";
    case "keep":
      return on(options, "backup_on_open") ? null : "It is how many backups backup_on_open keeps: set that first";
    case "after_crash":
      return on(options, "backup_on_open")
        ? null
        : "restore_last_clean restores a backup that backup_on_open made: set that first";
    case "validate":
      return options.after_crash === "restore_last_clean"
        ? null
        : "It checks the backup that after_crash: restore_last_clean restores: set that first";
    case "copy_on_open": {
      const has = ["create_if_missing", "backup_on_open", "after_crash"].filter(
        (k) => options[k] !== undefined && options[k] !== "false",
      );
      return has.length > 0 ? `It leaves the file as it is: take ${has.join(", ")} out first` : null;
    }
  }
  return null;
}

// The options that go with one that is taken out: those that mean nothing without it, and that the file has
export function optionsWithout(options: ResourceOptions, key: string): string[] {
  const NEED: Record<string, string[]> = {
    policy: ["max_retained_tiles"],
    store: ["create_if_missing", "backup_on_open", "keep"],
    backup_on_open: ["keep", "after_crash", "validate"],
    after_crash: ["validate"],
  };
  return [key, ...(NEED[key] ?? [])].filter((k) => options[k] !== undefined);
}
