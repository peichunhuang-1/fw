// The details of a box, when its frame is selected: its threads and time limits, what happens when its process crashes,
// and how the process is scheduled
import { useContext } from "react";
import type { BoxSettings, FromWebview } from "../../shared/protocol";
import { BOX_SETTINGS, NICE, REALTIME, restartsOf } from "../../shared/settings";
import { GraphContext } from "./contexts";
import { Choice, CountInput, SettingRow, TextInput } from "./fields";
import { host } from "./host";

export function BoxDetails({ box, threads }: { box: string; threads: number | null }) {
  const settings = useContext(GraphContext)?.boxSettings?.[box];
  if (!settings) return null;
  const { written } = settings;
  const set = (key: Extract<FromWebview, { type: "setBox" }>["key"], value: string | null) =>
    host.postMessage({ type: "setBox", box, key, value });
  return (
    <div id="details" className="details">
      <div className="details-title">
        {box} <span className="block-type">box</span>
      </div>
      {threads !== null && (
        <div className="stat-note">
          Its process runs {threads} thread{threads === 1 ? "" : "s"}: its workers, and those its blocks&apos; THREADS,
          its groups and the devices it reads add
        </div>
      )}
      <div id="details-settings" className="details-live">
        {BOX_SETTINGS.map((s) => (
          <SettingRow
            key={s.key}
            mark={`${box}/${s.key}`}
            setting={{ ...s, written: written[s.key] ?? null }}
            onSet={set}
          />
        ))}
      </div>
      <OnCrash box={box} written={written} set={set} />
      <Priority box={box} priority={settings.priority} />
    </div>
  );
}

// What happens when its process crashes: restart waits first, and may be limited
function OnCrash({
  box,
  written,
  set,
}: {
  box: string;
  written: BoxSettings["written"];
  set: (key: "max_restarts" | "restart_window", value: string | null) => void;
}) {
  const value = written.on_crash ?? "report";
  const backoff = written.restart_backoff ?? null;
  const send = (v: string) =>
    host.postMessage({ type: "setOnCrash", box, value: v === "restart" ? "restart" : "report", backoff });
  const limits = restartsOf(written, 0).filter((s) => value === "restart" || s.written !== null);
  return (
    <div id="details-crash" className="details-live">
      <div className="details-on-error">
        <Choice
          mark={{ id: "details-on-crash" }}
          name="on_crash"
          title="What happens when this box's process crashes; the other boxes run on"
          value={value}
          byDefault="report"
          options={[
            { value: "report", title: "It is reported, and the box stays away" },
            { value: "restart", title: "The box is started again, and configured and activated as before" },
          ]}
          onChoose={send}
        />
        {value === "restart" && (
          <button
            id="details-crash-backoff"
            className="details-link"
            title="How long to wait before each restart (restart_backoff)"
            onClick={() => send("restart")}
          >
            after {backoff ?? "?"}
          </button>
        )}
      </div>
      {limits.map((s) => (
        <SettingRow key={s.key} mark={`${box}/${s.key}`} setting={s} onSet={set} />
      ))}
    </div>
  );
}

const cpusOf = (text: string) => text.split(/[\s,]+/).filter((c) => c !== "");
const cpusProblem = (text: string) =>
  cpusOf(text).every((c) => /^\d+$/.test(c)) ? null : "the numbers of CPUs, 0 or more: 2, 3";

// How the system schedules its process (priority:): as any other, with a nice value, or in real time
function Priority({ box, priority: p }: { box: string; priority: BoxSettings["priority"] }) {
  const send = (change: Extract<FromWebview, { type: "setPriority" }>["change"]) =>
    host.postMessage({ type: "setPriority", box, change });
  const now = p.realtime !== null ? "realtime" : p.nice !== null ? "nice" : "normal";
  return (
    <div id="details-priority" className="details-live">
      <div className="details-name">Priority</div>
      <div className="stat-row details-option">
        <Choice
          mark={{ "data-priority": "scheduling" }}
          name="scheduling"
          value={now}
          byDefault="normal"
          options={[
            { value: "normal", title: "As any other process" },
            { value: "nice", title: "-20 first to 19 last; 0 is normal" },
            {
              value: "realtime",
              title:
                "Before every process that is not in real time, 1 to 99 (soft real time). It needs the permission (SYS_NICE), which the container of fw new has",
            },
          ]}
          onChoose={(v) =>
            send(
              v === "nice"
                ? { nice: NICE.first }
                : v === "realtime"
                  ? { realtime: REALTIME.first }
                  : { nice: null, realtime: null },
            )
          }
        />{" "}
        {now === "nice" && (
          <CountInput
            mark={{ "data-priority": "nice" }}
            label="nice"
            value={p.nice}
            min={NICE.least}
            max={NICE.most}
            onCommit={(nice) => send({ nice })}
          />
        )}
        {now === "realtime" && (
          <CountInput
            mark={{ "data-priority": "realtime" }}
            label="realtime"
            value={p.realtime}
            min={REALTIME.least}
            max={REALTIME.most}
            onCommit={(realtime) => send({ realtime })}
          />
        )}
      </div>
      <div className="stat-row details-option">
        <label title="The CPUs its process may run on; empty: any">
          <span className="details-key">cpus</span>{" "}
          <TextInput
            mark={{ "data-priority": "cpus" }}
            label="cpus"
            value={p.cpus.join(", ")}
            hint="any"
            problem={cpusProblem}
            onCommit={(t) => send({ cpus: cpusOf(t) })}
          />
        </label>
      </div>
      <div className="stat-row details-option">
        <label title="Its memory is never paged out, which would hold up a thread in real time">
          <span className="details-key">lock_memory</span>{" "}
          <input
            type="checkbox"
            data-priority="lock_memory"
            checked={p.lockMemory}
            onChange={(e) => send({ lock_memory: e.target.checked })}
          />
        </label>
      </div>
    </div>
  );
}
