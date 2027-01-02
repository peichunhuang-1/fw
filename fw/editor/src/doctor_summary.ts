// What fw doctor --json says in one line; null: that was no answer of it
export function doctorSummary(stdout: string): { level: "ok" | "warning" | "error"; text: string } | null {
  try {
    const doc = JSON.parse(stdout) as {
      fw_doctor?: number;
      fw_version?: string;
      warnings?: string[];
      errors?: string[];
    };
    if (doc.fw_doctor !== 1) return null;
    const { warnings = [], errors = [] } = doc;
    const [first, ...more] = [...errors, ...warnings];
    if (first === undefined) return { level: "ok", text: `Nothing is missing (fw ${doc.fw_version})` };
    return {
      level: errors.length > 0 ? "error" : "warning",
      text: more.length > 0 ? `${first} (and ${more.length} more)` : first,
    };
  } catch {
    return null;
  }
}
