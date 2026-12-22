// Type Editor View for all 7 non-block kinds (`params`, `hardware`, `type`, `enum`, `msg`, `service`, `file_validator`)
// and inline "New type…" sub-view inside Symbol Editor.
// Security: pure React JSX auto-escaping; zero unsafe DOM sinks; zero native popups.
import { Icon } from "../../shared/icons";
import type { SpecSelection } from "../shared/spec_model";
import {
  cloneJson,
  fieldKindCapabilities,
  formatFieldValueInput,
  hardwareFieldFromRobotEntry,
  highestSeverity,
  isCppExpr,
  moveItem,
  nextPortName,
  parseFieldValueInput,
  problemsAtPath,
  snakeCase,
} from "../shared/spec_model";
import type {
  RobotHardwareCandidate,
  SpecDerived,
  SpecKind,
  SpecProblem,
  SpecServiceRow,
  SpecTypeRow,
} from "../shared/spec_protocol";
import { FieldTypeEditor, TypeValueEditor, UnitSelect } from "./spec_widgets";

function FieldTable({
  title,
  listKey,
  selKind,
  specKind,
  fields,
  selection,
  problems,
  types,
  onSelect,
  onUpdateList,
}: {
  title: string;
  listKey: "fields" | "request" | "response";
  selKind: "field" | "request" | "response";
  specKind: SpecKind;
  fields: Record<string, unknown>[];
  selection: SpecSelection;
  problems: readonly SpecProblem[];
  types: readonly SpecTypeRow[];
  onSelect: (sel: SpecSelection) => void;
  onUpdateList: (next: Record<string, unknown>[]) => void;
}) {
  const isParams = specKind === "params";
  const isHardware = specKind === "hardware";
  const showInit = specKind === "type" || specKind === "service";

  const addField = () => {
    const existing = fields.map((f) => String(f.name ?? ""));
    const newName = nextPortName("field", existing);
    const entry = fieldKindCapabilities(specKind).defaultFieldEntry(newName);
    const next = [...cloneJson(fields), entry];
    onUpdateList(next);
    onSelect({ kind: selKind, index: next.length - 1 });
  };

  const updateRow = (idx: number, patch: Record<string, unknown>) => {
    const next = cloneJson(fields);
    next[idx] = { ...next[idx], ...patch };
    for (const [k, v] of Object.entries(patch)) {
      if (v === undefined) delete next[idx][k];
    }
    onUpdateList(next);
  };

  const removeRow = (idx: number) => {
    const next = cloneJson(fields);
    next.splice(idx, 1);
    onUpdateList(next);
    onSelect({ kind: "block" });
  };

  const moveRow = (idx: number, delta: -1 | 1) => {
    onUpdateList(moveItem(fields, idx, delta));
    const target = idx + delta;
    if (selection.kind === selKind && selection.index === idx && target >= 0 && target < fields.length) {
      onSelect({ kind: selKind, index: target });
    }
  };

  return (
    <div className="se-section" data-testid={`table-${listKey}`}>
      <div className="se-section-head">
        <span>
          {title} ({fields.length})
        </span>
        <button type="button" className="se-btn se-btn-xs" data-testid={`add-${listKey}`} onClick={addField}>
          + Field
        </button>
      </div>
      <div className="se-matrix-scroll">
        <table className="se-table">
          <thead>
            <tr>
              <th>Name</th>
              <th>Type</th>
              {isParams && <th>Default</th>}
              {showInit && <th>Init</th>}
              {isHardware && <th>Unit</th>}
              {isParams && <th>Group / Range</th>}
              <th className="se-table-act">Actions</th>
            </tr>
          </thead>
          <tbody>
            {fields.length === 0 ? (
              <tr>
                <td colSpan={6} className="se-muted">
                  No fields yet — add a field to get started
                </td>
              </tr>
            ) : (
              fields.map((f, idx) => {
                const sev = highestSeverity(problemsAtPath(problems, `/${listKey}/${idx}`));
                const isSel = selection.kind === selKind && selection.index === idx;
                return (
                  <tr
                    key={idx}
                    className={isSel ? "selected" : ""}
                    data-testid={`row-${listKey}-${idx}`}
                    onClick={() => onSelect({ kind: selKind, index: idx })}
                  >
                    <td>
                      <div className="se-field-row">
                        {sev && <span className={`se-dot se-dot-${sev}`} />}
                        <input
                          type="text"
                          className="se-input se-input-mono"
                          data-testid={`cell-${listKey}-${idx}-name`}
                          value={String(f.name ?? "")}
                          onChange={(e) => updateRow(idx, { name: e.target.value })}
                        />
                      </div>
                    </td>
                    <td>
                      <FieldTypeEditor
                        value={f.type}
                        onChange={(nextType) => updateRow(idx, { type: nextType })}
                        types={types}
                        specKind={specKind}
                        testId={`cell-${listKey}-${idx}-type`}
                      />
                    </td>
                    {isParams && (
                      <td>
                        <div className="se-field-row">
                          <input
                            type="text"
                            className="se-input se-input-mono"
                            data-testid={`cell-${listKey}-${idx}-default`}
                            placeholder={isCppExpr(f.default) ? "C++ expression" : "(required)"}
                            value={formatFieldValueInput(f.default)}
                            onChange={(e) =>
                              updateRow(idx, {
                                default: isCppExpr(f.default)
                                  ? { cpp: e.target.value }
                                  : parseFieldValueInput(e.target.value),
                              })
                            }
                          />
                          {isCppExpr(f.default) && (
                            <span className="se-chip" title="C++ expression (edit mode in Property Panel)">
                              {"{cpp}"}
                            </span>
                          )}
                        </div>
                      </td>
                    )}
                    {showInit && (
                      <td>
                        <div className="se-field-row">
                          <input
                            type="text"
                            className="se-input se-input-mono"
                            data-testid={`cell-${listKey}-${idx}-init`}
                            placeholder={isCppExpr(f.init) ? "C++ expression" : "0 / [1, 0]"}
                            value={formatFieldValueInput(f.init)}
                            onChange={(e) =>
                              updateRow(idx, {
                                init: isCppExpr(f.init)
                                  ? { cpp: e.target.value }
                                  : parseFieldValueInput(e.target.value),
                              })
                            }
                          />
                          {isCppExpr(f.init) && (
                            <span className="se-chip" title="C++ expression (edit mode in Property Panel)">
                              {"{cpp}"}
                            </span>
                          )}
                        </div>
                      </td>
                    )}
                    {isHardware && (
                      <td>
                        <UnitSelect
                          value={typeof f.unit === "string" ? f.unit : ""}
                          onChange={(u) => updateRow(idx, { unit: u })}
                          testId={`cell-${listKey}-${idx}-unit`}
                        />
                      </td>
                    )}
                    {isParams && (
                      <td className="se-muted">
                        {[
                          typeof f.group === "string" && f.group ? `group:${f.group}` : "",
                          f.min !== undefined || f.max !== undefined ? `[${f.min ?? ""}..${f.max ?? ""}]` : "",
                          typeof f.key === "string" && f.key ? `key:${f.key}` : "",
                        ]
                          .filter(Boolean)
                          .join(" ") || "—"}
                      </td>
                    )}
                    <td className="se-table-act" onClick={(e) => e.stopPropagation()}>
                      <button
                        type="button"
                        className="se-btn se-btn-icon se-btn-ghost"
                        disabled={idx === 0}
                        title="Move up"
                        aria-label="Move up"
                        onClick={() => moveRow(idx, -1)}
                      >
                        <Icon name="arrowUp" size={12} />
                      </button>
                      <button
                        type="button"
                        className="se-btn se-btn-icon se-btn-ghost"
                        disabled={idx === fields.length - 1}
                        title="Move down"
                        aria-label="Move down"
                        onClick={() => moveRow(idx, 1)}
                      >
                        <Icon name="arrowDown" size={12} />
                      </button>
                      <button
                        type="button"
                        className="se-btn se-btn-icon se-btn-ghost"
                        title="Remove field"
                        aria-label="Remove field"
                        data-testid={`remove-${listKey}-${idx}`}
                        onClick={() => removeRow(idx)}
                      >
                        <Icon name="x" size={12} />
                      </button>
                    </td>
                  </tr>
                );
              })
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
}

export function TypeEditorStage({
  spec,
  derived,
  problems,
  types,
  services,
  selection,
  robotHardware,
  subView,
  paramsYamlCreated,
  canCreateParamsYaml,
  onSelect,
  onUpdateSpec,
  onCreateParamsYaml,
}: {
  spec: Record<string, unknown>;
  derived: SpecDerived | null;
  problems: readonly SpecProblem[];
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  selection: SpecSelection;
  robotHardware: readonly RobotHardwareCandidate[];
  subView: boolean;
  paramsYamlCreated: string | null;
  canCreateParamsYaml: boolean;
  onSelect: (sel: SpecSelection) => void;
  onUpdateSpec: (updater: (prev: Record<string, unknown>) => Record<string, unknown>) => void;
  onCreateParamsYaml: () => void;
}) {
  const kind = String(spec.kind ?? "type") as SpecKind;
  const name = String(spec.name ?? "");
  const fields = (Array.isArray(spec.fields) ? spec.fields : []) as Record<string, unknown>[];
  const request = (Array.isArray(spec.request) ? spec.request : []) as Record<string, unknown>[];
  const response = (Array.isArray(spec.response) ? spec.response : []) as Record<string, unknown>[];
  const groups = (Array.isArray(spec.groups) ? spec.groups : []) as Record<string, unknown>[];
  const values = (Array.isArray(spec.values) ? spec.values : []).map(String);
  const constants = (Array.isArray(spec.constants) ? spec.constants : []) as Record<string, unknown>[];
  const sigEntries = Object.entries(derived?.signatures ?? {});

  const existingFieldNames = new Set(fields.map((f) => String(f.name ?? "")));
  const importRobotEntry = (entry: RobotHardwareCandidate) => {
    if (existingFieldNames.has(entry.key)) return;
    const field = hardwareFieldFromRobotEntry(entry);
    onUpdateSpec((prev) => ({
      ...prev,
      fields: [...(Array.isArray(prev.fields) ? prev.fields : []), field],
    }));
  };
  const importAllRobotEntries = () => {
    const toAdd = robotHardware
      .filter((e) => !existingFieldNames.has(e.key))
      .map((e) => hardwareFieldFromRobotEntry(e));
    if (toAdd.length === 0) return;
    onUpdateSpec((prev) => ({
      ...prev,
      fields: [...(Array.isArray(prev.fields) ? prev.fields : []), ...toAdd],
    }));
  };

  return (
    <>
      {/* Post-create config/<snake>.yaml offer for params */}
      {!subView && kind === "params" && canCreateParamsYaml && (
        <div className="se-banner se-banner-info" data-testid="params-yaml-offer">
          <span>
            {paramsYamlCreated
              ? `Created ${paramsYamlCreated}`
              : `Generate starter parameter file config/${snakeCase(name || "params")}.yaml?`}
          </span>
          {!paramsYamlCreated && (
            <button
              type="button"
              className="se-btn se-btn-xs se-btn-primary"
              data-testid="btn-create-params-yaml"
              onClick={onCreateParamsYaml}
            >
              Create config/{snakeCase(name || "params")}.yaml
            </button>
          )}
        </div>
      )}

      {/* Robot.yaml one-click hardware import */}
      {kind === "hardware" && robotHardware.length > 0 && (
        <div className="se-section" data-testid="robot-hardware-import">
          <div className="se-section-head">
            <span>Import from robot.yaml ({robotHardware.length})</span>
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="import-all-robot-hw"
              onClick={importAllRobotEntries}
            >
              Import all
            </button>
          </div>
          <div className="se-peripherals">
            {robotHardware.map((entry) => {
              const added = existingFieldNames.has(entry.key);
              return (
                <button
                  key={entry.key}
                  type="button"
                  className="se-periph-chip"
                  data-testid={`robot-hw-${entry.key}`}
                  disabled={added}
                  onClick={() => importRobotEntry(entry)}
                >
                  <Icon name={added ? "check" : "plus"} size={12} />
                  <span>{entry.key}</span>
                  <span className="se-chip">
                    {entry.value}
                    {entry.unit ? ` ${entry.unit}` : ""}
                  </span>
                </button>
              );
            })}
          </div>
        </div>
      )}

      {/* Fields table for type / params / hardware / msg */}
      {(kind === "type" || kind === "params" || kind === "hardware" || kind === "msg") && (
        <FieldTable
          title={kind === "msg" ? "Message Fields (rosidl)" : "Fields"}
          listKey="fields"
          selKind="field"
          specKind={kind}
          fields={fields}
          selection={selection}
          problems={problems}
          types={types}
          onSelect={onSelect}
          onUpdateList={(next) => onUpdateSpec((prev) => ({ ...prev, fields: next }))}
        />
      )}

      {/* Service Request & Response dual tables (fw_spec 1.3) */}
      {kind === "service" && (
        <>
          <FieldTable
            title="Request Fields"
            listKey="request"
            selKind="request"
            specKind="service"
            fields={request}
            selection={selection}
            problems={problems}
            types={types}
            onSelect={onSelect}
            onUpdateList={(next) => onUpdateSpec((prev) => ({ ...prev, request: next }))}
          />
          <FieldTable
            title="Response Fields"
            listKey="response"
            selKind="response"
            specKind="service"
            fields={response}
            selection={selection}
            problems={problems}
            types={types}
            onSelect={onSelect}
            onUpdateList={(next) => onUpdateSpec((prev) => ({ ...prev, response: next }))}
          />
        </>
      )}

      {/* Params Groups Table */}
      {kind === "params" && (
        <div className="se-section" data-testid="table-groups">
          <div className="se-section-head">
            <span>Parameter Groups ({groups.length})</span>
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="add-group"
              onClick={() => {
                const existing = groups.map((g) => String(g.name ?? ""));
                const newName = nextPortName("tuning", existing);
                const next = [...cloneJson(groups), { name: newName, persist: "ask", apply_immediate: false }];
                onUpdateSpec((prev) => ({ ...prev, groups: next }));
                onSelect({ kind: "group", index: next.length - 1 });
              }}
            >
              + Group
            </button>
          </div>
          <div className="se-matrix-scroll">
            <table className="se-table">
              <thead>
                <tr>
                  <th>Name</th>
                  <th>Persist</th>
                  <th>Apply Immediate</th>
                  <th className="se-table-act">Actions</th>
                </tr>
              </thead>
              <tbody>
                {groups.length === 0 ? (
                  <tr>
                    <td colSpan={4} className="se-muted">
                      Optional — add named parameter groups for PERSIST / APPLY policies
                    </td>
                  </tr>
                ) : (
                  groups.map((g, idx) => {
                    const isSel = selection.kind === "group" && selection.index === idx;
                    return (
                      <tr
                        key={idx}
                        className={isSel ? "selected" : ""}
                        data-testid={`row-group-${idx}`}
                        onClick={() => onSelect({ kind: "group", index: idx })}
                      >
                        <td>
                          <input
                            type="text"
                            className="se-input se-input-mono"
                            data-testid={`cell-group-${idx}-name`}
                            value={String(g.name ?? "")}
                            onChange={(e) => {
                              const next = cloneJson(groups);
                              next[idx] = { ...next[idx], name: e.target.value };
                              onUpdateSpec((prev) => ({ ...prev, groups: next }));
                            }}
                          />
                        </td>
                        <td>
                          <select
                            className="se-select"
                            data-testid={`cell-group-${idx}-persist`}
                            value={typeof g.persist === "string" ? g.persist : ""}
                            onChange={(e) => {
                              const next = cloneJson(groups);
                              if (e.target.value) next[idx] = { ...next[idx], persist: e.target.value };
                              else delete next[idx].persist;
                              onUpdateSpec((prev) => ({ ...prev, groups: next }));
                            }}
                          >
                            <option value="">— default —</option>
                            <option value="ask">ask</option>
                            <option value="never">never</option>
                          </select>
                        </td>
                        <td>
                          <label className="se-check-label">
                            <input
                              type="checkbox"
                              data-testid={`cell-group-${idx}-apply`}
                              checked={Boolean(g.apply_immediate)}
                              onChange={(e) => {
                                const next = cloneJson(groups);
                                if (e.target.checked) next[idx] = { ...next[idx], apply_immediate: true };
                                else delete next[idx].apply_immediate;
                                onUpdateSpec((prev) => ({ ...prev, groups: next }));
                              }}
                            />
                            <span>immediate</span>
                          </label>
                        </td>
                        <td className="se-table-act" onClick={(e) => e.stopPropagation()}>
                          <button
                            type="button"
                            className="se-btn se-btn-icon se-btn-ghost"
                            title="Remove group"
                            aria-label="Remove group"
                            onClick={() => {
                              const next = cloneJson(groups);
                              next.splice(idx, 1);
                              onUpdateSpec((prev) => {
                                const out = { ...prev };
                                if (next.length > 0) out.groups = next;
                                else delete out.groups;
                                return out;
                              });
                              onSelect({ kind: "block" });
                            }}
                          >
                            <Icon name="x" size={12} />
                          </button>
                        </td>
                      </tr>
                    );
                  })
                )}
              </tbody>
            </table>
          </div>
        </div>
      )}

      {/* Type Traits & Wire / Adapter / View card */}
      {kind === "type" && (
        <div className="se-section" data-testid="type-options-card">
          <div className="se-section-head">
            <span>Wire, TypeAdapter, View &amp; Traits</span>
          </div>
          <div className="se-type-opts-grid">
            <div className="se-field">
              <span className="se-field-label">Wire .msg (cross-box transport)</span>
              <TypeValueEditor
                value={spec.wire}
                onChange={(v) =>
                  onUpdateSpec((prev) => {
                    const next = { ...prev };
                    if (v === undefined) {
                      delete next.wire;
                      delete next.adapter;
                    } else {
                      next.wire = v;
                    }
                    return next;
                  })
                }
                types={types.filter((t) => t.source === "ros")}
                services={services}
                testId="type-wire"
              />
            </div>

            <div className="se-field">
              <span className="se-field-label">TypeAdapter</span>
              <label className="se-check-label">
                <input
                  type="checkbox"
                  data-testid="type-adapter"
                  checked={Boolean(spec.adapter)}
                  disabled={!spec.wire}
                  onChange={(e) =>
                    onUpdateSpec((prev) => {
                      const next = { ...prev };
                      if (e.target.checked) next.adapter = true;
                      else delete next.adapter;
                      return next;
                    })
                  }
                />
                <span>Generate rclcpp::TypeAdapter stub (requires wire .msg)</span>
              </label>
            </div>

            <div className="se-field">
              <span className="se-field-label">Traits</span>
              <div className="se-field-row">
                <label className="se-check-label">
                  <input
                    type="checkbox"
                    data-testid="type-cow"
                    checked={Boolean(spec.cow)}
                    onChange={(e) =>
                      onUpdateSpec((prev) => {
                        const next = { ...prev };
                        if (e.target.checked) next.cow = true;
                        else delete next.cow;
                        return next;
                      })
                    }
                  />
                  <span>FW_COW_TYPE</span>
                </label>
                <label className="se-check-label">
                  <input
                    type="checkbox"
                    data-testid="type-store"
                    checked={Boolean(spec.store)}
                    onChange={(e) =>
                      onUpdateSpec((prev) => {
                        const next = { ...prev };
                        if (e.target.checked) next.store = true;
                        else delete next.store;
                        return next;
                      })
                    }
                  />
                  <span>fw_save / fw_load (data://)</span>
                </label>
                <select
                  className="se-select"
                  data-testid="type-tile"
                  value={typeof spec.tile === "string" ? spec.tile : ""}
                  onChange={(e) =>
                    onUpdateSpec((prev) => {
                      const next = { ...prev };
                      if (e.target.value) next.tile = e.target.value;
                      else delete next.tile;
                      return next;
                    })
                  }
                >
                  <option value="">tile: none</option>
                  <option value="checked">FW_TILE_TYPE (checked)</option>
                  <option value="unchecked">FW_TILE_UNCHECKED</option>
                </select>
              </div>
            </div>
          </div>
        </div>
      )}

      {/* Enum Values List */}
      {kind === "enum" && (
        <div className="se-section" data-testid="table-values">
          <div className="se-section-head">
            <span>Enum Values ({values.length})</span>
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="add-enum-value"
              onClick={() => {
                const newVal = nextPortName("State", values);
                onUpdateSpec((prev) => ({ ...prev, values: [...values, newVal] }));
              }}
            >
              + Value
            </button>
          </div>
          <div className="se-props-body">
            {values.map((v, idx) => (
              <div key={idx} className="se-field-row">
                <input
                  type="text"
                  className="se-input se-input-mono"
                  data-testid={`enum-val-${idx}`}
                  value={v}
                  onChange={(e) => {
                    const next = [...values];
                    next[idx] = e.target.value;
                    onUpdateSpec((prev) => ({ ...prev, values: next }));
                  }}
                />
                <button
                  type="button"
                  className="se-btn se-btn-icon se-btn-ghost"
                  disabled={idx === 0}
                  title="Move up"
                  aria-label="Move up"
                  onClick={() => onUpdateSpec((prev) => ({ ...prev, values: moveItem(values, idx, -1) }))}
                >
                  <Icon name="arrowUp" size={12} />
                </button>
                <button
                  type="button"
                  className="se-btn se-btn-icon se-btn-ghost"
                  disabled={idx === values.length - 1}
                  title="Move down"
                  aria-label="Move down"
                  onClick={() => onUpdateSpec((prev) => ({ ...prev, values: moveItem(values, idx, 1) }))}
                >
                  <Icon name="arrowDown" size={12} />
                </button>
                <button
                  type="button"
                  className="se-btn se-btn-icon se-btn-ghost"
                  title="Remove value"
                  aria-label="Remove value"
                  onClick={() => {
                    const next = [...values];
                    next.splice(idx, 1);
                    onUpdateSpec((prev) => ({ ...prev, values: next }));
                  }}
                >
                  <Icon name="x" size={12} />
                </button>
              </div>
            ))}
          </div>
        </div>
      )}

      {/* Message Constants Table */}
      {kind === "msg" && (
        <div className="se-section" data-testid="table-constants">
          <div className="se-section-head">
            <span>Message Constants ({constants.length})</span>
            <button
              type="button"
              className="se-btn se-btn-xs"
              data-testid="add-constant"
              onClick={() => {
                const existing = constants.map((c) => String(c.name ?? ""));
                const newName = nextPortName("MODE", existing);
                const next = [...cloneJson(constants), { name: newName, type: "uint8", value: 0 }];
                onUpdateSpec((prev) => ({ ...prev, constants: next }));
                onSelect({ kind: "constant", index: next.length - 1 });
              }}
            >
              + Constant
            </button>
          </div>
          <div className="se-matrix-scroll">
            <table className="se-table">
              <thead>
                <tr>
                  <th>Name (UPPER_CASE)</th>
                  <th>Type</th>
                  <th>Value</th>
                  <th className="se-table-act">Actions</th>
                </tr>
              </thead>
              <tbody>
                {constants.length === 0 ? (
                  <tr>
                    <td colSpan={4} className="se-muted">
                      Optional — add rosidl constants (e.g. uint8 MODE_IDLE=0)
                    </td>
                  </tr>
                ) : (
                  constants.map((c, idx) => (
                    <tr
                      key={idx}
                      className={selection.kind === "constant" && selection.index === idx ? "selected" : ""}
                      onClick={() => onSelect({ kind: "constant", index: idx })}
                    >
                      <td>
                        <input
                          type="text"
                          className="se-input se-input-mono"
                          data-testid={`cell-const-${idx}-name`}
                          value={String(c.name ?? "")}
                          onChange={(e) => {
                            const next = cloneJson(constants);
                            next[idx] = { ...next[idx], name: e.target.value };
                            onUpdateSpec((prev) => ({ ...prev, constants: next }));
                          }}
                        />
                      </td>
                      <td>
                        <input
                          type="text"
                          className="se-input se-input-mono"
                          data-testid={`cell-const-${idx}-type`}
                          value={String(c.type ?? "")}
                          onChange={(e) => {
                            const next = cloneJson(constants);
                            next[idx] = { ...next[idx], type: e.target.value };
                            onUpdateSpec((prev) => ({ ...prev, constants: next }));
                          }}
                        />
                      </td>
                      <td>
                        <div className="se-field-row">
                          <input
                            type="text"
                            className="se-input se-input-mono"
                            data-testid={`cell-const-${idx}-value`}
                            value={formatFieldValueInput(c.value)}
                            onChange={(e) => {
                              const next = cloneJson(constants);
                              next[idx] = {
                                ...next[idx],
                                value: isCppExpr(c.value)
                                  ? { cpp: e.target.value }
                                  : parseFieldValueInput(e.target.value),
                              };
                              onUpdateSpec((prev) => ({ ...prev, constants: next }));
                            }}
                          />
                          {isCppExpr(c.value) && (
                            <span className="se-chip" title="C++ expression (edit mode in Property Panel)">
                              {"{cpp}"}
                            </span>
                          )}
                        </div>
                      </td>
                      <td className="se-table-act" onClick={(e) => e.stopPropagation()}>
                        <button
                          type="button"
                          className="se-btn se-btn-icon se-btn-ghost"
                          title="Remove constant"
                          aria-label="Remove constant"
                          onClick={() => {
                            const next = cloneJson(constants);
                            next.splice(idx, 1);
                            onUpdateSpec((prev) => {
                              const out = { ...prev };
                              if (next.length > 0) out.constants = next;
                              else delete out.constants;
                              return out;
                            });
                            onSelect({ kind: "block" });
                          }}
                        >
                          <Icon name="x" size={12} />
                        </button>
                      </td>
                    </tr>
                  ))
                )}
              </tbody>
            </table>
          </div>
        </div>
      )}

      {/* File Validator */}
      {kind === "file_validator" && (
        <div className="se-section" data-testid="file-validator-box">
          <div className="se-section-head">
            <span>File Validator Function</span>
          </div>
          <div className="se-props-body">
            <div className="se-field">
              <span className="se-field-label">Function name</span>
              <input
                type="text"
                className="se-input se-input-mono"
                data-testid="validator-fn-input"
                value={String(spec.function ?? "")}
                onChange={(e) => onUpdateSpec((prev) => ({ ...prev, function: e.target.value }))}
              />
            </div>
            {sigEntries.map(([fn, sig]) => (
              <div key={fn} className="se-sig-line">
                {sig}
              </div>
            ))}
          </div>
        </div>
      )}
    </>
  );
}
