// The Handlers table of the Symbol Editor: what runs the block, and what each handler uses and sends.
// Security: pure React JSX auto-escaping; zero unsafe DOM sinks; zero native popups.
import { Icon } from "../../shared/icons";
import type { CellMark, HandlerChoice, HandlerRow, TablePort } from "../shared/spec_handlers";
import { handlerPath, startsWith, unusedPorts } from "../shared/spec_handlers";
import { highestSeverity, problemsAtPath } from "../shared/spec_model";
import type { SpecKind, SpecProblem, SpecSchema } from "../shared/spec_protocol";
import { valueNote } from "../shared/spec_schema";
import { SearchableSelect } from "./spec_widgets";

export interface TableColumn extends TablePort {
  group: "in" | "res" | "call" | "srv" | "out";
}

const MARKS: { mark: CellMark; letter: string; title: (port: string) => string }[] = [
  { mark: "uses", letter: "U", title: (port) => `USES("${port}"): it reads ${port}` },
  { mark: "optional", letter: "?", title: (port) => `fw::Optional: it runs while there is no ${port} too` },
  { mark: "emits", letter: "E", title: (port) => `EMITS("${port}"): it sends ${port}` },
];

function Cell({
  row,
  port,
  readOnly,
  onToggle,
}: {
  row: HandlerRow;
  port: string;
  readOnly: boolean;
  onToggle: (mark: CellMark) => void;
}) {
  const { handler, method } = row;
  const can = row.cells[port] ?? [];
  const use = handler.uses?.find((u) => u.port === port);
  const on = { uses: Boolean(use), optional: Boolean(use?.optional), emits: Boolean(handler.emits?.includes(port)) };
  const starts = can.includes("trigger") || startsWith(handler, port);
  const marks = MARKS.filter(({ mark }) => on[mark] || (can.includes(mark) && !readOnly));
  return (
    <td data-testid={`matrix-${method}-${port}`}>
      <div className="se-matrix-cell-controls">
        {starts && (
          <span className="se-matrix-trig" title={`${port} runs it`}>
            trig
          </span>
        )}
        {marks.map(({ mark, letter, title }) =>
          can.includes(mark) && !readOnly ? (
            <label key={mark} className="se-matrix-check" title={title(port)}>
              <input
                type="checkbox"
                data-testid={`cell-${method}-${port}-${mark}`}
                checked={on[mark]}
                onChange={() => onToggle(mark)}
              />
              <span>{letter}</span>
            </label>
          ) : (
            <span key={mark} className="se-matrix-mark" title={title(port)}>
              {letter}
            </span>
          ),
        )}
        {!starts && marks.length === 0 && <span className="se-matrix-empty">·</span>}
      </div>
    </td>
  );
}

const TICK = {
  uses: (c: TableColumn) => `tick U in the row of the handler that ${c.group === "call" ? "calls" : "reads"} it`,
  emits: () => "tick E in the row of the handler that sends it",
};

// What brings a handler, for a block that has nothing that does: a BT leaf always has one
const BRINGS: Partial<Record<SpecKind, string>> = {
  algorithm: "Nothing runs it yet: add a trigger or sync input, a serve port, or a period.",
  device: "Nothing runs it yet: an output brings the handler that reads it, a trigger input the one that writes it.",
  fs_plugin: "An input or a serve port brings its handler. The others are under + Handler.",
};
const AFTER_ERRORS = "Its handlers show here once the errors under Problems are fixed.";

export function HandlersTable({
  kind,
  rows,
  brought,
  hintOf,
  canAdd,
  columns,
  problems,
  schema,
  selected,
  readOnly,
  onSelect,
  onToggle,
  onAdd,
  onRemove,
}: {
  kind: SpecKind;
  rows: readonly HandlerRow[];
  brought: boolean; // something in the block brings a handler
  hintOf: (row: HandlerRow) => string | null;
  canAdd: readonly HandlerChoice[];
  columns: readonly TableColumn[];
  problems: readonly SpecProblem[];
  schema: SpecSchema;
  selected: string | null; // a row's key
  readOnly: boolean;
  onSelect: (key: string) => void;
  onToggle: (row: HandlerRow, port: string, mark: CellMark) => void;
  onAdd: (key: string) => void;
  onRemove: (row: HandlerRow) => void;
}) {
  const unused = unusedPorts(columns, rows, problems);
  return (
    <div className="se-section" data-testid="handler-matrix">
      <div className="se-section-head">
        <span>Handlers ({rows.length})</span>
        {!readOnly && canAdd.length > 0 && (
          <SearchableSelect
            testId="add-handler"
            triggerClassName="se-btn se-btn-xs"
            ariaLabel="Add a handler"
            value=""
            placeholder="+ Handler"
            options={canAdd.map(({ key, kind: k, group }) => ({
              value: key,
              label: group ? `${k}: ${group.join(", ")}` : k,
              note: valueNote(schema, "handler", "kind", k),
            }))}
            minMenuWidth={320}
            alignRight
            onChange={onAdd}
          />
        )}
      </div>
      {rows.length === 0 ? (
        <div className="se-section-foot se-muted" data-testid="no-handlers">
          {brought ? AFTER_ERRORS : (!readOnly && BRINGS[kind]) || "It has no handler"}
        </div>
      ) : (
        <>
          <div className="se-matrix-scroll">
            <table className="se-matrix">
              <thead>
                <tr>
                  <th className="se-matrix-handler-cell">Handler</th>
                  {columns.map((c) => (
                    <th key={c.path} className={unused.some((u) => u.path === c.path) ? "se-matrix-unused" : undefined}>
                      <div>{c.name}</div>
                      <div className="se-matrix-port-group">{c.group}</div>
                    </th>
                  ))}
                </tr>
              </thead>
              <tbody>
                {rows.map((row, i) => {
                  const path = handlerPath(row);
                  const sev = path && highestSeverity(problemsAtPath(problems, path));
                  const runs = row.handler.kind;
                  const hint = hintOf(row);
                  return (
                    <tr key={row.key} className={selected === row.key ? "selected" : ""}>
                      <td
                        className="se-matrix-handler-cell"
                        data-testid={`handler-row-${i}`}
                        onClick={() => onSelect(row.key)}
                      >
                        <div className="se-handler-row-head">
                          <span className="se-handler-head-left">
                            {sev && <span className={`se-dot se-dot-${sev}`} />}
                            <span className="se-chip" title={valueNote(schema, "handler", "kind", runs)}>
                              {runs}
                            </span>
                            <span className="se-handler-method">{row.method}</span>
                          </span>
                          {!readOnly && !row.always && (
                            <button
                              type="button"
                              className="se-btn se-btn-icon se-btn-ghost"
                              title="Remove handler"
                              aria-label="Remove handler"
                              onClick={(e) => {
                                e.stopPropagation();
                                onRemove(row);
                              }}
                            >
                              <Icon name="x" size={12} />
                            </button>
                          )}
                        </div>
                        {row.signature && <div className="se-handler-sig">{row.signature}</div>}
                        {hint && (
                          <div className="se-handler-hint" data-testid={`handler-hint-${i}`}>
                            {hint}
                          </div>
                        )}
                      </td>
                      {columns.map((c) => (
                        <Cell
                          key={c.path}
                          row={row}
                          port={c.name}
                          readOnly={readOnly}
                          onToggle={(mark) => onToggle(row, c.name, mark)}
                        />
                      ))}
                    </tr>
                  );
                })}
              </tbody>
            </table>
          </div>
          <div className="se-section-foot">
            {!readOnly &&
              unused.map((u) => (
                <div key={u.path} className="se-hint" data-testid={`unused-${u.name}`}>
                  <b>{u.name}</b>: {TICK[u.mark](columns.find((c) => c.path === u.path)!)}
                </div>
              ))}
            <div className="se-muted">
              trig: runs it · U: uses it · ?: runs without it too · E: may send it. A handler without × comes with its
              port, the period or the tree, and goes with it.
            </div>
          </div>
        </>
      )}
    </div>
  );
}
