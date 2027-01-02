// The left side of a struct's page (params, hardware, type, enum, msg, service, file_validator), and of the inline "New
// type…" page: all that the struct is built of.
// Security: pure React JSX auto-escaping; zero unsafe DOM sinks; zero native popups.
import { useMemo } from "react";
import { Icon } from "../../shared/icons";
import {
  changeGroup,
  fieldIsNumber,
  fieldTypeGroups,
  fitField,
  groupsOf,
  hardwareFieldFromRobotEntry,
  newField,
  renameGroup,
} from "../shared/spec_fields";
import type { Leaves, SpecSelection } from "../shared/spec_model";
import {
  highestSeverity,
  leavesAs,
  moveItem,
  nextPortName,
  problemsAtPath,
  snakeCase,
  withLeaves,
  withoutExample,
} from "../shared/spec_model";
import type {
  RobotHardwareCandidate,
  SpecDerived,
  SpecKind,
  SpecProblem,
  SpecServiceRow,
  SpecTypeRow,
} from "../shared/spec_protocol";
import type { SchemaChoice, SpecContext } from "../shared/spec_schema";
import { itemFields, withKey } from "../shared/spec_schema";
import {
  ChoiceSelect,
  FieldCell,
  FieldShell,
  FieldTypeEditor,
  fieldTypeMenu,
  FieldValueEditor,
  NameInput,
  NumberInput,
  SearchableSelect,
  TypeValueEditor,
  UnitSelect,
} from "./spec_widgets";

type Item = Record<string, unknown>;
type Update = (updater: (prev: Item) => Item) => void;

function listOf(spec: Item, key: string): Item[] {
  return Array.isArray(spec[key]) ? (spec[key] as Item[]) : [];
}
function keyOf(ctx: SpecContext, object: string, key: string): { choices: SchemaChoice[]; byDefault?: unknown } {
  const field = itemFields(ctx, object, {}).find((f) => f.name === key);
  return { choices: field?.choices ?? [], byDefault: field?.prop.default };
}

// ---- Parts of the tables ----

function Section({
  title,
  testId,
  add,
  children,
}: {
  title: string;
  testId: string;
  add?: { label: string; testId: string; onAdd: () => void };
  children: React.ReactNode;
}) {
  return (
    <div className="se-section" data-testid={testId}>
      <div className="se-section-head">
        <span>{title}</span>
        {add && (
          <button type="button" className="se-btn se-btn-xs" data-testid={add.testId} onClick={add.onAdd}>
            {add.label}
          </button>
        )}
      </div>
      {children}
    </div>
  );
}

function RowActions({
  what,
  index,
  count,
  onMove,
  onRemove,
  testId,
}: {
  what: string;
  index: number;
  count: number;
  onMove?: (delta: -1 | 1) => void;
  onRemove: () => void;
  testId?: string;
}) {
  const button = (
    label: string,
    icon: "arrowUp" | "arrowDown" | "x",
    onClick: () => void,
    off = false,
    id?: string,
  ) => (
    <button
      type="button"
      className="se-btn se-btn-icon se-btn-ghost"
      title={label}
      aria-label={label}
      disabled={off}
      data-testid={id}
      onClick={(e) => {
        e.stopPropagation();
        onClick();
      }}
    >
      <Icon name={icon} size={12} />
    </button>
  );
  return (
    <>
      {onMove && button("Move up", "arrowUp", () => onMove(-1), index === 0)}
      {onMove && button("Move down", "arrowDown", () => onMove(1), index === count - 1)}
      {button(`Remove ${what}`, "x", onRemove, false, testId)}
    </>
  );
}

// ---- Fields ----

const FIELD_SELECTION = { fields: "field", request: "request", response: "response" } as const;

function FieldTable({
  title,
  list,
  ctx,
  packageName,
  types,
  selection,
  problems,
  onSelect,
  onUpdateSpec,
}: {
  title: string;
  list: keyof typeof FIELD_SELECTION;
  ctx: SpecContext;
  packageName: string;
  types: readonly SpecTypeRow[];
  selection: SpecSelection;
  problems: readonly SpecProblem[];
  onSelect: (sel: SpecSelection) => void;
  onUpdateSpec: Update;
}) {
  const kind = ctx.kind as SpecKind;
  const selKind = FIELD_SELECTION[list];
  const fields = listOf(ctx.spec, list);
  const menu = useMemo(() => fieldTypeMenu(fieldTypeGroups(kind, types, packageName)), [kind, types, packageName]);
  const isParams = kind === "params";
  const isHardware = kind === "hardware";
  const value = isParams ? "default" : kind === "type" || kind === "service" ? "init" : null;
  const groups = isParams ? groupsOf(ctx.spec).map((g) => String(g.name)) : [];

  const update = (index: number, key: string, next: unknown) =>
    onUpdateSpec((prev) => ({
      ...prev,
      [list]: listOf(prev, list).map((f, i) => {
        if (i !== index) return f;
        const field = withKey(f, key, next);
        return key === "type" ? fitField(kind, field) : field;
      }),
    }));
  const move = (index: number, delta: -1 | 1) => {
    onUpdateSpec((prev) => ({ ...prev, [list]: moveItem(listOf(prev, list), index, delta) }));
    onSelect({ kind: selKind, index: index + delta });
  };
  const newGroup = (index: number) => {
    const name = nextPortName("tuning", groups);
    onUpdateSpec((prev) => ({
      ...prev,
      groups: [...groupsOf(prev), { name }],
      fields: listOf(prev, "fields").map((f, i) => (i === index ? { ...f, group: name } : f)),
    }));
  };

  return (
    <Section
      title={`${title} (${fields.length})`}
      testId={`table-${list}`}
      add={{
        label: "+ Field",
        testId: `add-${list}`,
        onAdd: () => {
          const name = nextPortName(
            "field",
            fields.map((f) => String(f.name ?? "")),
          );
          onUpdateSpec((prev) => ({ ...prev, [list]: [...listOf(prev, list), newField(kind, name)] }));
          onSelect({ kind: selKind, index: fields.length });
        },
      }}
    >
      <div className="se-matrix-scroll">
        <table className="se-table">
          <thead>
            <tr>
              <th>Name</th>
              <th>Type</th>
              {value && <th>{isParams ? "Default" : "Init"}</th>}
              {isParams && <th>Range</th>}
              {isParams && <th>Group</th>}
              {isHardware && <th>Unit</th>}
              <th className="se-table-act" aria-label="Actions" />
            </tr>
          </thead>
          <tbody>
            {fields.length === 0 && (
              <tr>
                <td colSpan={6} className="se-muted">
                  No fields yet
                </td>
              </tr>
            )}
            {fields.map((f, index) => {
              const at = `/${list}/${index}`;
              const sev = highestSeverity(problemsAtPath(problems, at));
              const isSel = selection.kind === selKind && selection.index === index;
              const cell = `cell-${list}-${index}`;
              const number = fieldIsNumber(f);
              return (
                <tr
                  key={index}
                  className={isSel ? "selected" : ""}
                  data-testid={`row-${list}-${index}`}
                  onClick={() => onSelect({ kind: selKind, index })}
                >
                  <FieldCell path={`${at}/name`} problems={problems}>
                    <div className="se-field-row">
                      {sev && <span className={`se-dot se-dot-${sev}`} />}
                      <input
                        type="text"
                        className="se-input se-input-mono"
                        data-testid={`${cell}-name`}
                        value={String(f.name ?? "")}
                        onChange={(e) => update(index, "name", e.target.value)}
                      />
                    </div>
                  </FieldCell>
                  <FieldCell path={`${at}/type`} problems={problems}>
                    <FieldTypeEditor
                      value={f.type}
                      onChange={(next) => update(index, "type", next)}
                      menu={menu}
                      kind={kind}
                      testId={`${cell}-type`}
                    />
                  </FieldCell>
                  {value && (
                    <FieldCell path={`${at}/${value}`} problems={problems}>
                      <FieldValueEditor
                        value={f[value]}
                        onChange={(next) => update(index, value, next)}
                        type={f.type}
                        placeholder={isParams ? "from the file" : number ? "0" : f.type === "bool" ? "false" : ""}
                        testId={`${cell}-${value}`}
                      />
                    </FieldCell>
                  )}
                  {isParams && (
                    <FieldCell path={`${at}/min`} problems={problems}>
                      {number ? (
                        <div className="se-field-row se-range">
                          <NumberInput
                            value={f.min}
                            onChange={(next) => update(index, "min", next)}
                            placeholder="min"
                            testId={`${cell}-min`}
                          />
                          <NumberInput
                            value={f.max}
                            onChange={(next) => update(index, "max", next)}
                            placeholder="max"
                            testId={`${cell}-max`}
                          />
                        </div>
                      ) : (
                        <span className="se-muted">—</span>
                      )}
                    </FieldCell>
                  )}
                  {isParams && (
                    <FieldCell path={`${at}/group`} problems={problems}>
                      <SearchableSelect
                        testId={`${cell}-group`}
                        ariaLabel="Group"
                        value={typeof f.group === "string" ? f.group : ""}
                        options={groups.map((g) => ({ value: g, label: g }))}
                        emptyLabel="none"
                        footerActions={[{ value: NEW_GROUP, label: "+ New group" }]}
                        minMenuWidth={160}
                        onChange={(v) => (v === NEW_GROUP ? newGroup(index) : update(index, "group", v || undefined))}
                      />
                    </FieldCell>
                  )}
                  {isHardware && (
                    <FieldCell path={`${at}/unit`} problems={problems}>
                      {number ? (
                        <UnitSelect
                          value={typeof f.unit === "string" ? f.unit : ""}
                          onChange={(next) => update(index, "unit", next)}
                          needed
                          testId={`${cell}-unit`}
                        />
                      ) : (
                        <span className="se-muted">—</span>
                      )}
                    </FieldCell>
                  )}
                  <td className="se-table-act">
                    <RowActions
                      what="field"
                      index={index}
                      count={fields.length}
                      onMove={(delta) => move(index, delta)}
                      onRemove={() => {
                        onUpdateSpec((prev) => ({ ...prev, [list]: listOf(prev, list).filter((_, i) => i !== index) }));
                        onSelect({ kind: "block" });
                      }}
                      testId={`remove-${list}-${index}`}
                    />
                  </td>
                </tr>
              );
            })}
          </tbody>
        </table>
      </div>
    </Section>
  );
}
const NEW_GROUP = "__new__";

// ---- The groups of a FW_PARAMS ----

function GroupTable({ ctx, onUpdateSpec }: { ctx: SpecContext; onUpdateSpec: Update }) {
  const groups = groupsOf(ctx.spec);
  const names = groups.map((g) => String(g.name));
  const persist = keyOf(ctx, "group", "persist");
  return (
    <Section
      title={`Groups (${groups.length})`}
      testId="table-groups"
      add={{
        label: "+ Group",
        testId: "add-group",
        onAdd: () =>
          onUpdateSpec((prev) => ({
            ...prev,
            groups: [...groupsOf(prev), { name: nextPortName("tuning", names) }],
          })),
      }}
    >
      {groups.length > 0 && (
        <div className="se-matrix-scroll">
          <table className="se-table">
            <thead>
              <tr>
                <th>Name</th>
                <th>Fields</th>
                <th>Persist</th>
                <th>Apply</th>
                <th className="se-table-act" aria-label="Actions" />
              </tr>
            </thead>
            <tbody>
              {groups.map((g, index) => {
                const name = String(g.name); // names[index]
                const fields = listOf(ctx.spec, "fields").filter((f) => f.group === name);
                const change = (key: string, value: unknown) =>
                  onUpdateSpec((prev) => changeGroup(prev, name, (cur) => withKey(cur, key, value)));
                return (
                  <tr key={index} data-testid={`row-group-${index}`}>
                    <td>
                      <NameInput
                        value={name}
                        taken={names.filter((_, i) => i !== index)}
                        onChange={(next) => onUpdateSpec((prev) => renameGroup(prev, name, next))}
                        testId={`cell-group-${index}-name`}
                      />
                    </td>
                    <td className="se-muted">
                      {fields.map((f) => String(f.name)).join(", ") || "none yet: choose it in a field's Group"}
                    </td>
                    <td>
                      <ChoiceSelect
                        value={g.persist}
                        {...persist}
                        onChange={(next) => change("persist", next)}
                        emptyLabel="— default —"
                        testId={`cell-group-${index}-persist`}
                      />
                    </td>
                    <td>
                      <label className="se-check-label">
                        <input
                          type="checkbox"
                          data-testid={`cell-group-${index}-apply`}
                          checked={Boolean(g.apply_immediate)}
                          onChange={(e) => change("apply_immediate", e.target.checked || undefined)}
                        />
                        <span>at once</span>
                      </label>
                    </td>
                    <td className="se-table-act">
                      <RowActions
                        what="group"
                        index={index}
                        count={groups.length}
                        onRemove={() => onUpdateSpec((prev) => renameGroup(prev, name, undefined))}
                      />
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      )}
    </Section>
  );
}

// ---- What a type is outside its box, and what else it can do ----

const LEAVES: { as: Leaves; id: string; label: string }[] = [
  { as: null, id: "none", label: "Stays in its box: blocks of one box pass it on as it is" },
  { as: "wire", id: "wire", label: "Crosses boxes as a .msg, and is recorded as it" },
  { as: "view", id: "view", label: "Stays in its box; a tap records it as a .msg" },
];

function LeavesCard({
  ctx,
  derived,
  problems,
  types,
  services,
  onUpdateSpec,
}: {
  ctx: SpecContext;
  derived: SpecDerived | null;
  problems: readonly SpecProblem[];
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  onUpdateSpec: Update;
}) {
  const { spec } = ctx;
  const now = leavesAs(spec);
  const view = (spec.view ?? {}) as { msg?: unknown; fn?: string };
  const msg = now === "wire" ? spec.wire : view.msg;
  const takes = itemFields(ctx, "spec", spec).find((f) => f.name === "wire")?.takes;
  return (
    <Section title="Outside its box" testId="type-leaves">
      <div className="se-type-opts-grid">
        {LEAVES.map(({ as, id, label }) => (
          <div key={id} className="se-field">
            <label className="se-check-label">
              <input
                type="radio"
                name="leaves"
                data-testid={`leaves-${id}`}
                checked={now === as}
                onChange={() => onUpdateSpec((prev) => withLeaves(prev, as, msg ?? { id: "" }))}
              />
              <span>{label}</span>
            </label>
            {as && now === as && (
              <div className="se-indent">
                <FieldShell
                  label="Message"
                  path={`/${as}`}
                  problems={problems}
                  description={
                    as === "wire"
                      ? "fw writes its TypeAdapter into the header: fill in the two conversions."
                      : "fw writes the function that makes the .msg: fill it in."
                  }
                >
                  <TypeValueEditor
                    value={msg}
                    onChange={(next) => onUpdateSpec((prev) => withLeaves(prev, as, next))}
                    types={types}
                    services={services}
                    takes={takes}
                    testId="leaves-msg"
                  />
                </FieldShell>
                {as === "view" && <div className="se-sig-line">{derived?.signatures?.[view.fn ?? ""] ?? view.fn}</div>}
              </div>
            )}
          </div>
        ))}
      </div>
    </Section>
  );
}

interface TableProps {
  ctx: SpecContext;
  problems: readonly SpecProblem[];
  onUpdateSpec: Update;
}

function TraitsCard({ ctx, problems, onUpdateSpec }: TableProps) {
  const { spec } = ctx;
  const check = (key: string, label: string) => (
    <FieldShell path={`/${key}`} problems={problems}>
      <label className="se-check-label">
        <input
          type="checkbox"
          data-testid={`type-${key}`}
          checked={Boolean(spec[key])}
          onChange={(e) => onUpdateSpec((prev) => withKey(prev, key, e.target.checked || undefined))}
        />
        <span>{label}</span>
      </label>
    </FieldShell>
  );
  return (
    <Section title="As a resource" testId="type-traits">
      <div className="se-type-opts-grid">
        {check("store", "Kept in a data:// file between runs: fw writes fw_save and fw_load, fill them in")}
        {check("cow", "Copy on write (FW_COW_TYPE): readers keep their version while a writer changes the next")}
        <FieldShell label="Tile of a fw::TiledMap" path="/tile" problems={problems}>
          <ChoiceSelect
            value={spec.tile}
            {...keyOf(ctx, "spec", "tile")}
            onChange={(next) => onUpdateSpec((prev) => withKey(prev, "tile", next))}
            emptyLabel="no"
            testId="type-tile"
          />
        </FieldShell>
      </div>
    </Section>
  );
}

// ---- The values of an enum, and the constants of a .msg ----

function EnumValues({ ctx, problems, onUpdateSpec }: TableProps) {
  const values = (Array.isArray(ctx.spec.values) ? ctx.spec.values : []).map(String);
  const set = (next: string[]) => onUpdateSpec((prev) => ({ ...prev, values: next }));
  return (
    <Section
      title={`Values (${values.length})`}
      testId="table-values"
      add={{
        label: "+ Value",
        testId: "add-enum-value",
        onAdd: () => set([...values, nextPortName("State", values)]),
      }}
    >
      <div className="se-props-body">
        {values.map((v, index) => (
          <FieldShell key={index} path={`/values/${index}`} problems={problems}>
            <div className="se-field-row">
              <input
                type="text"
                className="se-input se-input-mono"
                data-testid={`enum-val-${index}`}
                value={v}
                onChange={(e) => set(values.map((x, i) => (i === index ? e.target.value : x)))}
              />
              <RowActions
                what="value"
                index={index}
                count={values.length}
                onMove={(delta) => set(moveItem(values, index, delta))}
                onRemove={() => set(values.filter((_, i) => i !== index))}
              />
            </div>
          </FieldShell>
        ))}
      </div>
    </Section>
  );
}

function ConstantTable({ ctx, problems, onUpdateSpec }: TableProps) {
  const constants = listOf(ctx.spec, "constants");
  const type = keyOf(ctx, "constant", "type");
  const update = (index: number, key: string, value: unknown) =>
    onUpdateSpec((prev) => ({
      ...prev,
      constants: listOf(prev, "constants").map((c, i) => (i === index ? withKey(c, key, value) : c)),
    }));
  return (
    <Section
      title={`Constants (${constants.length})`}
      testId="table-constants"
      add={{
        label: "+ Constant",
        testId: "add-constant",
        onAdd: () => {
          const name = nextPortName(
            "MODE",
            constants.map((c) => String(c.name ?? "")),
          );
          onUpdateSpec((prev) => ({
            ...prev,
            constants: [...listOf(prev, "constants"), { name, type: "uint8", value: 0 }],
          }));
        },
      }}
    >
      {constants.length > 0 && (
        <div className="se-matrix-scroll">
          <table className="se-table">
            <thead>
              <tr>
                <th>Name (UPPER_CASE)</th>
                <th>Type</th>
                <th>Value</th>
                <th className="se-table-act" aria-label="Actions" />
              </tr>
            </thead>
            <tbody>
              {constants.map((c, index) => (
                <tr key={index}>
                  <FieldCell path={`/constants/${index}/name`} problems={problems}>
                    <input
                      type="text"
                      className="se-input se-input-mono"
                      data-testid={`cell-const-${index}-name`}
                      value={String(c.name ?? "")}
                      onChange={(e) => update(index, "name", e.target.value)}
                    />
                  </FieldCell>
                  <FieldCell path={`/constants/${index}/type`} problems={problems}>
                    <ChoiceSelect
                      value={c.type}
                      {...type}
                      onChange={(next) => update(index, "type", next)}
                      testId={`cell-const-${index}-type`}
                    />
                  </FieldCell>
                  <FieldCell path={`/constants/${index}/value`} problems={problems}>
                    <FieldValueEditor
                      value={c.value}
                      onChange={(next) => update(index, "value", next)}
                      type={c.type}
                      testId={`cell-const-${index}-value`}
                    />
                  </FieldCell>
                  <td className="se-table-act">
                    <RowActions
                      what="constant"
                      index={index}
                      count={constants.length}
                      onRemove={() =>
                        onUpdateSpec((prev) => ({
                          ...prev,
                          constants: listOf(prev, "constants").filter((_, i) => i !== index),
                        }))
                      }
                    />
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}
    </Section>
  );
}

// ---- A file validator: its name is all there is to choose ----

function ValidatorCard({ ctx, derived }: { ctx: SpecContext; derived: SpecDerived | null }) {
  const name = String(ctx.spec.name ?? "");
  return (
    <Section title="The function that checks the file" testId="file-validator-box">
      <div className="se-type-opts-grid">
        {Object.values(derived?.signatures ?? {}).map((signature) => (
          <div key={signature} className="se-sig-line">
            {signature}
          </div>
        ))}
        <div className="se-field-desc">
          Fill it in: an empty text when the file is good, else what is wrong with it. fw asks it which backup to
          restore after a crash. A graph has it at a fw::File resource, chosen in the resource's details (validate):
        </div>
        <pre className="se-code">
          {[
            "resources:",
            '  db: { plugin: "data://db/run.db", backup_on_open: true, keep: 3,',
            `        after_crash: restore_last_clean, validate: ${name} }`,
          ].join("\n")}
        </pre>
      </div>
    </Section>
  );
}

// ---- robot.yaml's values as fields of a FW_HARDWARE ----

function RobotImport({
  ctx,
  isNew,
  robotHardware,
  onUpdateSpec,
}: {
  ctx: SpecContext;
  isNew: boolean;
  robotHardware: readonly RobotHardwareCandidate[];
  onUpdateSpec: Update;
}) {
  const offered = robotHardware.flatMap((entry) => {
    const field = hardwareFieldFromRobotEntry(entry);
    return field ? [{ entry, field }] : [];
  });
  const kept = (spec: Item) => {
    const fields = listOf(spec, "fields");
    return isNew
      ? withoutExample(
          fields,
          offered.map((o) => o.field),
        )
      : fields;
  };
  const has = new Set(kept(ctx.spec).map((f) => f.name));
  const add = (fields: Item[]) =>
    onUpdateSpec((prev) => ({ ...prev, fields: [...kept(prev), ...fields.filter((f) => !has.has(f.name))] }));
  if (offered.length === 0) return null;
  return (
    <Section
      title={`From robot.yaml (${offered.length})`}
      testId="robot-hardware-import"
      add={{ label: "Import all", testId: "import-all-robot-hw", onAdd: () => add(offered.map((o) => o.field)) }}
    >
      <div className="se-peripherals">
        {offered.map(({ entry, field }) => (
          <button
            key={entry.key}
            type="button"
            className="se-periph-chip"
            data-testid={`robot-hw-${entry.key}`}
            disabled={has.has(entry.key)}
            onClick={() => add([field])}
          >
            <Icon name={has.has(entry.key) ? "check" : "plus"} size={12} />
            <span>{entry.key}</span>
            <span className="se-chip">
              {entry.value}
              {entry.unit ? ` ${entry.unit}` : ""}
            </span>
          </button>
        ))}
      </div>
    </Section>
  );
}

// ---- The page ----

export function TypeEditorStage({
  ctx,
  isNew,
  derived,
  problems,
  packageName,
  types,
  services,
  selection,
  robotHardware,
  paramsYaml,
  onSelect,
  onUpdateSpec,
}: {
  ctx: SpecContext;
  isNew: boolean; // in no file yet
  derived: SpecDerived | null;
  problems: readonly SpecProblem[];
  packageName: string;
  types: readonly SpecTypeRow[];
  services: readonly SpecServiceRow[];
  selection: SpecSelection;
  robotHardware: readonly RobotHardwareCandidate[];
  paramsYaml: { created: string | null; onCreate: () => void } | null; // offered once the FW_PARAMS is there
  onSelect: (sel: SpecSelection) => void;
  onUpdateSpec: Update;
}) {
  const { kind } = ctx;
  const yaml = `config/${snakeCase(String(ctx.spec.name || "params"))}.yaml`;
  const table = (title: string, list: keyof typeof FIELD_SELECTION) => (
    <FieldTable {...{ title, list, ctx, packageName, types, selection, problems, onSelect, onUpdateSpec }} />
  );
  return (
    <>
      {paramsYaml && (
        <div className="se-banner se-banner-info" data-testid="params-yaml-offer">
          <span>
            {paramsYaml.created ? `Created ${paramsYaml.created}` : `Its values come from a file: write ${yaml}?`}
          </span>
          {!paramsYaml.created && (
            <button
              type="button"
              className="se-btn se-btn-xs se-btn-primary"
              data-testid="btn-create-params-yaml"
              onClick={paramsYaml.onCreate}
            >
              Create {yaml}
            </button>
          )}
        </div>
      )}
      {kind === "hardware" && <RobotImport {...{ ctx, isNew, robotHardware, onUpdateSpec }} />}
      {["type", "params", "hardware", "msg"].includes(kind) && table("Fields", "fields")}
      {kind === "service" && table("Request", "request")}
      {kind === "service" && table("Response", "response")}
      {kind === "params" && <GroupTable {...{ ctx, onUpdateSpec }} />}
      {kind === "msg" && <ConstantTable {...{ ctx, problems, onUpdateSpec }} />}
      {kind === "enum" && <EnumValues {...{ ctx, problems, onUpdateSpec }} />}
      {kind === "type" && <LeavesCard {...{ ctx, derived, problems, types, services, onUpdateSpec }} />}
      {kind === "type" && <TraitsCard {...{ ctx, problems, onUpdateSpec }} />}
      {kind === "file_validator" && <ValidatorCard {...{ ctx, derived }} />}
    </>
  );
}
