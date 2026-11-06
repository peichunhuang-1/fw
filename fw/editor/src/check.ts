// fw check --json in a child process, so that a block crashing while it loads stays there (§4.9)
import * as path from "node:path";
import { FW_TIMEOUT_MS, lastLine, runFw } from "./fw_process";
import type { Problem, ThreadBudget } from "./protocol";

// line: from 1; 0 when it has no place in the file
export type CheckDiagnostic = Problem;

export interface CheckResult {
  diagnostics: CheckDiagnostic[];
  budget: ThreadBudget | null;  // none when the graph does not resolve
}
export type CheckOutcome = (CheckResult & { failure: null }) | { diagnostics: null; budget: null; failure: string };

export function readCheckOutput(stdout: string): CheckResult | string {
  let doc: { fw_check?: unknown; diagnostics?: CheckDiagnostic[]; budget?: ThreadBudget | null };
  try {
    doc = JSON.parse(stdout);
  } catch {
    return "fw check gave no result";
  }
  if (doc.fw_check !== 1 || !Array.isArray(doc.diagnostics))
    return `this editor reads fw check format 1, fw gave ${JSON.stringify(doc.fw_check)}; update the extension or fw`;
  return { diagnostics: doc.diagnostics, budget: doc.budget ?? null };
}

export async function runCheck(file: string, text: string, env: NodeJS.ProcessEnv, signal: AbortSignal,
                               timeoutMs = FW_TIMEOUT_MS): Promise<CheckOutcome> {
  const run = await runFw(["check", "--json", "--stdin", file], { cwd: path.dirname(file), env, signal, stdin: text, timeoutMs });
  const fail = (failure: string): CheckOutcome => ({ diagnostics: null, budget: null, failure });
  switch (run.kind) {
    case "timeout": return fail(`fw check did not finish within ${timeoutMs / 1000} s`);
    case "not_found": return fail("fw is not on the PATH after sourcing the setup script");
    case "failed": return fail(`could not run fw check: ${run.message}`);
  }
  if (run.signal) return fail(`fw check ended with ${run.signal} (a block crashing while it loads?): ${lastLine(run.stderr)}`);
  const read = readCheckOutput(run.stdout);
  if (typeof read !== "string") return { ...read, failure: null };
  return fail(`${read} (exit code ${run.code}): ${lastLine(run.stderr)}`);
}
