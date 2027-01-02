// The details of a config:// node: the fields of the structure that reads the file, as the file has them, each written
// as it is set. While something that reads the file runs, a value goes to what runs, and stays out of the file until it
// is committed (the list of unsaved parameters).
import { useContext } from "react";
import type { ConfigField, ConfigPart } from "../../shared/config_form";
import { rangeText, valueProblem } from "../../shared/config_form";
import type { PendingGroup } from "../../shared/pending_view";
import type { GraphUri } from "../../shared/protocol";
import { LiveContext } from "./contexts";
import { Choice, TextInput } from "./fields";
import { host } from "./host";

// What fw params set gave it and no file has yet, as a field shows it: a text without its quotes
function pendingOf(field: ConfigField, file: string, pending: readonly PendingGroup[]): string | null {
  const line = pending.filter((g) => g.file === file).flatMap((g) => g.lines.filter((l) => l.key === field.key))[0];
  if (!line || line.proposal) return null;
  return field.kind === "text" && line.value.startsWith('"') ? String(JSON.parse(line.value)) : line.value;
}

function Field({
  uri,
  file,
  field,
  pending,
}: {
  uri: string;
  file: string;
  field: ConfigField;
  pending: PendingGroup[];
}) {
  const tried = pendingOf(field, file, pending);
  const running = useContext(LiveContext).size > 0 ? tried : null; // what is left of an earlier run is in nothing
  const value = running ?? field.written ?? field.byDefault;
  const set = (v: string | null) => {
    const same = running === null && v === field.byDefault; // what it is without being written is not written
    host.postMessage({ type: "setConfig", uri, key: field.key, value: same ? null : v });
  };
  const picked = field.kind === "flag" || field.kind === "choice"; // its menu says which one is the default
  const at = { "data-config": field.key };
  const about = [field.type, rangeText(field.min, field.max)].filter(Boolean).join(", ");
  return (
    <div className="details-param">
      <div className="stat-row details-option">
        {picked ? (
          <Choice
            mark={at}
            name={field.name}
            title={about}
            value={value ?? ""}
            byDefault={field.byDefault ?? undefined}
            options={(field.kind === "flag" ? ["true", "false"] : field.options!).map((v) => ({ value: v }))}
            onChoose={set}
          />
        ) : (
          <label title={about}>
            <span className="details-key">{field.name}</span>{" "}
            <TextInput
              mark={at}
              label={field.name}
              value={value ?? ""}
              hint={field.type}
              problem={(t) => (t === (value ?? "") ? null : valueProblem(field, t))}
              onCommit={set}
            />
          </label>
        )}{" "}
        {field.unit && <span className="block-type">{field.unit} </span>}
        {running === null && field.written !== null && field.byDefault !== null ? (
          <button
            className="tool details-change"
            data-config-default={field.key}
            title={`Take it out of the file: ${field.byDefault === "" ? "an empty text" : field.byDefault}`}
            onClick={() => set(null)}
          >
            Default
          </button>
        ) : !picked && running === null && field.written === null && field.byDefault !== null ? (
          <span className="block-type">(default)</span>
        ) : null}
      </div>
      {field.desc && <div className="stat-note">{field.desc}</div>}
      {tried !== null && (
        <div className="stat-note" data-config-tried={field.key}>
          {running !== null
            ? `In this run only: the file ${field.written === null ? "does not have it" : `has ${field.written}`}. `
            : `${tried} was tried in a run and is not in the file. `}
          {field.persist
            ? "Commit or discard it in the list of unsaved parameters"
            : "It is never written (PERSIST(never))"}
        </div>
      )}
      {running === null && field.problem && (
        <div className="stat-note tool-error" data-config-problem={field.key}>
          {field.problem}
        </div>
      )}
    </div>
  );
}

function Part({ uri, file, part, pending }: { uri: string; file: string; part: ConfigPart; pending: PendingGroup[] }) {
  // Together where they are committed together, in the order of the structure
  const groups = [...new Set(part.fields.map((f) => f.group))];
  return (
    <div className="details-live" data-config-part={part.of ?? ""}>
      {part.of !== null && (
        <div className="details-name">
          {part.of} <span className="block-type">{part.type}</span>
        </div>
      )}
      {groups.map((g) => (
        <div key={g}>
          {g !== "" && (
            <div className="details-name" title="Its fields are committed or discarded together">
              {g}
            </div>
          )}
          {part.fields
            .filter((f) => f.group === g)
            .map((f) => (
              <Field key={f.key} {...{ uri, file, pending }} field={f} />
            ))}
        </div>
      ))}
      {part.unknown.map((u) => (
        <div key={u.key} className="stat-note tool-error" data-config-unknown={u.key}>
          {`The file has ${u.name}, which is no field of ${part.type} `}
          <button
            className="tool details-change"
            title={`Take ${u.name} out of the file`}
            onClick={() => host.postMessage({ type: "setConfig", uri, key: u.key, value: null })}
          >
            Take it out
          </button>
        </div>
      ))}
    </div>
  );
}

export function ConfigDetails({ uri, pending }: { uri: GraphUri; pending: PendingGroup[] }) {
  const view = uri.config!;
  const open = () => host.postMessage({ type: "openNode", node: uri.id });
  return (
    <div id="details" className="details">
      <div className="details-title">
        {view.file} {view.parts[0]!.of === null && <span className="block-type">{view.parts[0]!.type}</span>}
      </div>
      <div className="stat-row">
        <button className="tool details-change" id="config-open" onClick={open}>
          {view.missing ? "Create with the defaults…" : "Open the file"}
        </button>
        {view.missing && <span className="stat-note"> It is not there yet: the first value set here makes it too</span>}
      </div>
      {view.error !== null ? (
        <div className="stat-note tool-error" id="config-error">
          {`Its text cannot be read: ${view.error}`}
        </div>
      ) : (
        view.parts.map((p, i) => <Part key={`${p.of} ${i}`} uri={uri.id} file={view.file} part={p} pending={pending} />)
      )}
    </div>
  );
}
