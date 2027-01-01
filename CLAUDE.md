<!-- gitnexus:start -->
# GitNexus — Code Intelligence

This project is indexed by GitNexus as **fw** (15852 symbols, 43131 relationships, 563 execution flows).

> Index stale? Run `node .gitnexus/run.cjs analyze --index-only` from the project root — it auto-selects an available runner. No `.gitnexus/run.cjs` yet? Bootstrap with `npx`, `bunx`, or `pnpm dlx` — e.g. `bunx gitnexus@latest analyze` (npm 11 npx crash; #1939).

## Always Do

- **MUST run impact before editing.** Use `impact({target: "symbolName", direction: "upstream"})` or `node .gitnexus/run.cjs impact "symbolName" --direction upstream --repo .`; report callers, processes, and risk. Never substitute grep for graph analysis.
- **MUST analyze graph changes before committing.** Use `detect_changes({scope: "all"})` (MCP) or `node .gitnexus/run.cjs detect-changes --scope all --repo .` (CLI fallback). `partial: true` or `truncated: true` is not a clean check — a zero means unseen, not unaffected; re-run it. For regression review: `detect_changes({scope: "compare", base_ref: "main"})` or `node .gitnexus/run.cjs detect-changes --scope compare --base-ref "main" --repo .`.
- MUST warn on HIGH/CRITICAL `risk` pre-edit; never use `riskSharedAxes` to waive a HIGH/CRITICAL `risk` warning. Compare File/symbol: MCP File omits axes; Graph-RAG expands File.
- **MUST treat `risk: UNKNOWN` as unresolved, not as low.** An empty caller set is not evidence the symbol is unused — it can also mean the callers are not resolvable by the index (plain-object property access, dynamic dispatch, cross-language calls). `impact` pairs `UNKNOWN` with a `riskNote` saying so. Confirm with a text search before treating the symbol as safe to change or delete; do not proceed on the strength of a zero.
- **MUST use `query({search_query: "concept"})` for concepts/flows, `context({name: "symbolName"})` for a named symbol, or `impact` for blast radius, on read-only callers, dependencies, imports, or execution flow.** Graph first; text search only for empty/`UNKNOWN`/literals.
- For security review, `explain({target: "fileOrSymbol"})` lists taint findings (source→sink flows; needs `analyze --pdg`).

## Never Do

- NEVER edit a function, class, or method before MCP/CLI impact analysis.
- NEVER ignore HIGH or CRITICAL risk warnings from impact analysis, and never read `UNKNOWN` as an all-clear — it means the walk could not answer, which is the one verdict that requires confirming by other means.
- NEVER rename symbols with find-and-replace — use `rename` which understands the call graph.
- NEVER commit before MCP/CLI graph change analysis.

## Resources

| Resource | Use for |
| --- | --- |
| `gitnexus://repo/fw/context` | Codebase overview, check index freshness |
| `gitnexus://repo/fw/clusters` | All functional areas |
| `gitnexus://repo/fw/processes` | All execution flows |
| `gitnexus://repo/fw/process/{name}` | Step-by-step execution trace |

## CLI

| Task | Read this skill file |
| --- | --- |
| Understand architecture / "How does X work?" | `.claude/skills/gitnexus-exploring/SKILL.md` |
| Blast radius / "What breaks if I change X?" | `.claude/skills/gitnexus-impact-analysis/SKILL.md` |
| Trace bugs / "Why is X failing?" | `.claude/skills/gitnexus-debugging/SKILL.md` |
| Rename / extract / split / refactor | `.claude/skills/gitnexus-refactoring/SKILL.md` |
| Tools, resources, schema reference | `.claude/skills/gitnexus-guide/SKILL.md` |
| Index, status, clean, wiki CLI commands | `.claude/skills/gitnexus-cli/SKILL.md` |

<!-- gitnexus:end -->

# This repository

What fw is and where things are: [README.md](README.md). Read these before changing anything:

| Doing | Read |
|---|---|
| Any change: what CI runs, the stress pass before a pull request, what to do when a check fails, the problems that came back | [CONTRIBUTING.md](CONTRIBUTING.md) |
| A release, a version number, the example projects | [RELEASING.md](RELEASING.md) |
| The framework's design rules | [docs/plans/framework/README.md](docs/plans/framework/README.md) |
| What is current and what is history under `docs/` | [docs/README.md](docs/README.md) |
| The user documentation | [fw/docs/README.md](fw/docs/README.md) (Chinese), [fw/docs/en/README.md](fw/docs/en/README.md) (English) |

Rules that are easy to miss:

- A change users can see changes `fw/docs/` too, in both languages, page for page.
- Every change to a feature or to the UI: check whether the step-by-step tutorial and the docs about that UI
  need updating, and update them. The tutorial is in `~/Desktop/code/tutorial` for now (the maintainer's own git:
  edit it, never commit there); it is to move into `fw/docs/`. Look for its notes (⚠️, 📝, 💡) and screenshots
  that describe what changed; `docs/plans/2026-12-26-plan-small-fixes.md` maps each small fix to its notes.
- A test that fails now and then is a bug: write a note in `docs/plans/issues/` and a row in
  `docs/plans/framework/07-08-risks-open-items.md` before fixing it, and reproduce it under load
  (`fw/docker/stress.sh`). A fix of a race comes with a test that fails without it.
- A patch version keeps the ABI: add an overload rather than change a signature, keep a public class's layout.
- Commit, push and open pull requests only when asked; gather related work into one branch and one pull request.
  Release tags are pushed by the maintainer, by hand.
- UI lab runs (`ui-lab/`) and the doc fixes they make go on a branch of their own, apart from other work.
