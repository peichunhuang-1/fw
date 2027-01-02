// The details panel of what is selected: a block's (its taps, numbers, settings, inputs, ROS names, the robot's hardware
// it reads, binding to the world), a resource's and a group's; with nothing selected, the graph's own settings
import { useContext } from "react";
import { Icon } from "../../../shared/icons";
import { LOOP_ID } from "../../shared/group_view";
import { filesInWords } from "../../shared/input_source";
import type { TapSwitch } from "../../shared/live_stats";
import { blockLive, formatNs, formatRate, resourceLive, tapOf } from "../../shared/live_stats";
import type {
  FileTapKind,
  GraphBlock,
  GraphEdge,
  GraphGroup,
  GraphPort,
  GraphResource,
  GraphWorld,
  HardwareEntryView,
  HardwareField as HardwareFieldView,
  RosName,
  SimPort,
  SyncWay,
  TapKind,
} from "../../shared/protocol";
import type { InputQueue, QueuePolicy } from "../../shared/queues";
import { POLICIES, queueInWords, queueOrigin } from "../../shared/queues";
import { dataFileOf, optionOff, optionsOf } from "../../shared/resource_options";
import type { Durability, Reliability, RosStamp, RosTopic, TopicChange } from "../../shared/ros_topics";
import { STAMPS } from "../../shared/ros_topics";
import {
  blockSettings,
  durationText,
  inputSettings,
  LINKS,
  restartsOf,
  ROS_DISTROS,
  TAP_CHECKPOINT,
  TAP_PERIOD,
} from "../../shared/settings";
import { sharedInWords } from "../../shared/shared_robot";
import { traceTapTarget } from "../../shared/tree_live";
import { bindable, onlyInWorld } from "../sim_bind";
import { SourceMark } from "../source_mark";
import { FileTapContext, GraphContext, LiveContext, TapContext } from "./contexts";
import { Choice, CountInput, SettingRow, TextInput, TimeInput } from "./fields";
import { host } from "./host";

export function GroupDetails({ group }: { group: GraphGroup }) {
  // In the graph's tab its blocks are folded into its node: its box is the node's
  const box =
    useContext(GraphContext)?.blocks.find((b) => b.id === group.blocks[0] || b.id === LOOP_ID + group.id)?.box ?? "";
  const live = useContext(LiveContext)
    .get(box)
    ?.now.stats.groups.find((x) => x.name === group.id);
  const set = (key: "period" | "jitter_warn" | "rt_priority" | "cpu") =>
    host.postMessage({ type: "setGroup", group: group.id, key });
  const row = (key: "period" | "jitter_warn" | "rt_priority" | "cpu", value: string | null, empty: string) => (
    <div className="stat-row">
      <span className="details-key">{key}</span> {value ?? empty}{" "}
      <button className="tool details-change" data-group-set={key} onClick={() => set(key)}>
        Change…
      </button>
    </div>
  );
  return (
    <div id="details" className="details">
      <div className="details-title">
        {group.id} <span className="block-type">group</span>
      </div>
      {row("period", group.period, "none")}
      {row("jitter_warn", group.jitterWarn, "10%")}
      {row("rt_priority", group.rtPriority === null ? null : String(group.rtPriority), "normal scheduling")}
      {row("cpu", group.cpu === null ? null : String(group.cpu), "any")}
      <div className="stat-note">
        Blocks: {group.blocks.join(", ")}. Drag a block onto the group's node to add it; double-click the node for its
        blocks, where a block's details take it out.
      </div>
      {!live && <div className="block-type">Live metrics appear while running</div>}
      {live && (
        <div id="details-live" className="details-live">
          <div className="stat-row">
            {live.cycles} cycles, {live.skipped} periods missed, {live.aborted} cut short
          </div>
          {live.start_delay.count > 0 && (
            <div className="stat-note">
              late start: p95 {formatNs(live.start_delay.p95_ns)}, max {formatNs(live.start_delay.max_ns)} (
              {live.late_starts} past jitter_warn)
            </div>
          )}
          {live.cycle_time.count > 0 && (
            <div className="stat-note">
              cycle: mean {formatNs(live.cycle_time.mean_ns)}, max {formatNs(live.cycle_time.max_ns)} ({live.overruns}{" "}
              over the period)
            </div>
          )}
          {!!live.longest_gap_ns && (
            <div
              className="stat-note"
              title="From one cycle's start to the next, pauses that skipped periods included; an actuator's WATCHDOG on a member stops it when this exceeds its time"
            >
              longest gap between cycles: {formatNs(live.longest_gap_ns)}
            </div>
          )}
        </div>
      )}
      <button
        id="remove-group"
        className="tool"
        title="Its blocks stay"
        onClick={() => host.postMessage({ type: "remove", nodes: [], edges: [], boxes: [], groups: [group.id] })}
      >
        Remove group
      </button>
    </div>
  );
}

function FileTapSwitches({
  kind,
  refName,
  box,
}: {
  kind: Exclude<FileTapKind, "key">;
  refName: string;
  box: string | null;
}) {
  const { taps, recording } = useContext(FileTapContext);
  const tap = taps.find((t) => t.kind === kind && t.ref === refName);
  const title = (which: TapSwitch) =>
    which === "publish"
      ? "Written in the graph's taps; every run publishes it on /fw/tap/..."
      : box === null || recording.includes(box)
        ? "Written in the graph's taps; every run records it"
        : `Written in the graph's taps, and sets tap_record: true on box ${box}, which recording needs`;
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title={title(which)}>
      <input
        type="checkbox"
        data-file-tap={`${refName}/${which}`}
        checked={tap?.[which] ?? false}
        onChange={(e) => host.postMessage({ type: "setFileTap", kind, ref: refName, which, on: e.target.checked })}
      />
      {which}
    </label>
  );
  return (
    <>
      <span className="tap-switches">
        {one("record")}
        {one("publish")}
      </span>
      {tap && (kind === "resource" || kind === "trace") && (
        <SettingRow
          mark={`tap/${refName}/${kind === "trace" ? "checkpoint" : "period"}`}
          setting={
            kind === "trace" ? { ...TAP_CHECKPOINT, written: tap.checkpoint } : { ...TAP_PERIOD, written: tap.period }
          }
          onSet={(key, value) => host.postMessage({ type: "setTapOption", kind, ref: refName, key, value })}
        />
      )}
    </>
  );
}

// Before a run: the switches write taps:, as the file is what the run starts with
function BlockFileTaps({ block }: { block: GraphBlock }) {
  const all = useContext(LiveContext);
  const { taps } = useContext(FileTapContext);
  if (blockLive(all, block.id, block.box, block.subgraph?.ports)) return null;
  const declared = block.outputs.filter((o) => !o.unknown && o.role === "output").map((o) => o.name);
  const written = taps
    .filter((t) => t.kind === "output" && t.ref.startsWith(`${block.id}.`))
    .map((t) => t.ref.slice(block.id.length + 1));
  const outputs = [...declared, ...written.filter((p) => !declared.includes(p))];
  if (outputs.length === 0 && block.kind !== "tree") return null;
  return (
    <div id="details-taps" className="details-live">
      <div className="block-type">Startup taps (saved in graph file)</div>
      {block.kind === "tree" && (
        <div className="stat-row" data-file-stat="trace">
          <span className="details-key">trace</span> <FileTapSwitches kind="trace" refName={block.id} box={block.box} />
        </div>
      )}
      {outputs.map((port) => (
        <div className="stat-row" data-file-stat={`out.${port}`} key={port}>
          <span className="details-key">out</span> {port}{" "}
          <FileTapSwitches kind="output" refName={`${block.id}.${port}`} box={block.box} />
        </div>
      ))}
    </div>
  );
}

function TapSwitches({ pid, kind, target }: { pid: number; kind: TapKind; target: string }) {
  const live = useContext(LiveContext);
  const { asked, refused, press } = useContext(TapContext);
  const state = asked.get(target) ?? tapOf(live, target);
  const why = (which: TapSwitch) => refused.find((r) => r.target === target && r.which === which)?.why;
  const one = (which: TapSwitch) => (
    <label className="tap-switch" title={why(which) ?? `Only while it runs: to keep it, write it in taps:`}>
      <input
        type="checkbox"
        data-tap={`${target}/${which}`}
        checked={state[which]}
        disabled={why(which) !== undefined}
        onChange={(e) => press(pid, kind, target, which, { ...state, [which]: e.target.checked })}
      />
      {which}
    </label>
  );
  const reasons = [...new Set([why("record"), why("publish")].filter((w): w is string => w !== undefined))];
  return (
    <>
      <span className="tap-switches">
        {one("record")}
        {one("publish")}
      </span>
      {reasons.map((r) => (
        <div className="tap-refused" key={r}>
          {r}
        </div>
      ))}
    </>
  );
}

// While it runs, what it does comes before its settings: it is what one looks at then, and it is in sight without
// scrolling
function BlockNumbers({ block }: { block: GraphBlock }) {
  const all = useContext(LiveContext);
  const live = blockLive(all, block.id, block.box, block.subgraph?.ports);
  if (!live) return null;
  // What runs names an output by: a sub-graph instance's is the inner block.port it stands for
  const tapTarget = (port: string) => row(port)?.tap ?? block.subgraph?.ports?.outputs[port] ?? `${block.id}.${port}`;
  const tree = all.get(block.box)?.now.stats.trees.some((t) => t.block === block.id) ?? false; // a behavior block
  const tappable = live.state === "active" || live.state === "inactive";
  const declared = block.outputs.filter((o) => !o.unknown && o.role === "output").map((o) => o.name);
  const outputs = [...declared, ...live.outputs.map((o) => o.port).filter((p) => !declared.includes(p))];
  const row = (port: string) => live.outputs.find((o) => o.port === port);
  return (
    <div id="details-live" className="details-live">
      {live.health && (
        <div id="details-health" className={`details-health health-text-${live.health.health}`}>
          {live.health.health}
          {live.health.message ? `: ${live.health.message}` : ""}
          {live.health.restarts > 0 ? ` (restarted ${live.health.restarts})` : ""}
          {live.health.sources.map((s) => (
            <div key={s} className="block-type">
              {s}
            </div>
          ))}
        </div>
      )}
      {tree && tappable && (
        <div className="stat-row" data-stat="trace">
          <span className="details-key">trace</span>{" "}
          <TapSwitches pid={live.pid} kind="trace" target={traceTapTarget(block.id)} />
        </div>
      )}
      {live.inputs.map((p) => (
        <div className="stat-row" data-stat={`in.${p.port}`} key={p.port}>
          <div className="stat-row-top">
            <span className="stat-row-label">
              <span className="details-key">in</span> {p.port}
            </span>
            <span className="stat">
              {formatRate(p.rate)} · {p.count}
            </span>
          </div>
          {p.note && <div className="stat-note">{p.note}</div>}
        </div>
      ))}
      {outputs.map((port) => {
        const o = row(port);
        return (
          <div className="stat-row" data-stat={`out.${port}`} key={port}>
            <div className="stat-row-top">
              <span className="stat-row-label">
                <span className="details-key">out</span> {port}
              </span>
              {o && (
                <span className="stat">
                  {formatRate(o.rate)} · {o.count}
                </span>
              )}
            </div>
            {o?.note && <div className="stat-note">{o.note}</div>}
            {tappable && <TapSwitches pid={live.pid} kind="output" target={tapTarget(port)} />}
          </div>
        );
      })}
      {live.handlers.map((h) => (
        <div className="stat-row" data-stat={`handler.${h.name}`} key={h.name}>
          <div className="stat-row-top">
            <span className="stat-row-label">
              <span className="details-key">fn</span> {h.name}
            </span>
            <span className="stat">
              {formatRate(h.rate)} · {h.calls}
            </span>
          </div>
          <div className="stat-note">
            mean {formatNs(h.meanNs)}, max {formatNs(h.maxNs)}
            {h.exceptions > 0 ? `, exceptions ${h.exceptions}` : ""}
          </div>
        </div>
      ))}
      {live.calls.map((c) => (
        <div className="stat-row" data-stat={`call.${c.port}`} key={c.port}>
          <div className="stat-row-top">
            <span className="stat-row-label">
              <span className="details-key">call</span> {c.port}
            </span>
            <span className="stat">
              {c.ok} / {c.sent} ok
            </span>
          </div>
          {c.failed + c.timeouts + c.unavailable > 0 && (
            <div className="stat-note">
              failed {c.failed}, timeouts {c.timeouts}, unavailable {c.unavailable}
            </div>
          )}
        </div>
      ))}
    </div>
  );
}

// A resource's options, each with Change…: the host asks for it as the option needs. A fw::File (plugin:) has its
// own, a typed resource the sharing and storing ones. One that cannot be set as the others are says why.
const OPTION_EMPTY: Record<string, string> = {
  policy: "writer_pref",
  create_if_missing: "false",
  backup_on_open: "false",
  after_crash: "use_as_is",
  copy_on_open: "false",
};
function ResourceOptions({ resource }: { resource: GraphResource }) {
  const options = resource.options ?? {};
  const file = resource.type === "fw/File";
  const kept = dataFileOf(resource);
  const change = (key: string) => host.postMessage({ type: "setResourceOption", resource: resource.id, key });
  const what = file ? "plugin" : "type";
  return (
    <div id="details-options" className="details-live">
      <div className="stat-row">
        <span className="details-key">{what}</span> {resource.plugin ?? (resource.type || "?")}{" "}
        <button
          className="tool details-change"
          data-resource-option={what}
          title={file ? "The file it opens" : "What it holds: a type that a block of a built package uses"}
          onClick={() => change(what)}
        >
          Change…
        </button>
      </div>
      {optionsOf(file, options).map((k) => {
        const off = optionOff(file, options, k);
        return (
          <div className="stat-row" key={k} title={off ?? undefined}>
            <span className="details-key">{k}</span>{" "}
            {options[k] ?? <span className="stat-note">{OPTION_EMPTY[k] ?? "not written"}</span>}{" "}
            <button
              className="tool details-change"
              data-resource-option={k}
              disabled={off !== null}
              onClick={() => change(k)}
            >
              Change…
            </button>
          </div>
        );
      })}
      {kept && (
        <div className="stat-row">
          <span className="details-key">backups</span>{" "}
          <button
            id="resource-restore"
            className="tool details-change"
            title={`Lists the backups of ${kept}, to put one back (fw data restore). What uses the file is stopped first`}
            onClick={() => host.postMessage({ type: "restoreBackup", resource: resource.id })}
          >
            Restore…
          </button>
        </div>
      )}
    </div>
  );
}

export function ResourceDetails({ resource }: { resource: GraphResource }) {
  const r = resourceLive(useContext(LiveContext), resource.id);
  return (
    <div id="details" className="details">
      <div className="details-title">
        {resource.id} <span className="block-type">{resource.type}</span>
      </div>
      {r && (
        <div id="details-live" className="details-live">
          <div className="stat-row">
            reads {r.reads}, writes {r.writes}
          </div>
          {r.wait.count > 0 && (
            <div className="stat-note">
              lock wait: mean {formatNs(r.wait.mean_ns)}, max {formatNs(r.wait.max_ns)}
            </div>
          )}
          {r.hold.count > 0 && (
            <div className="stat-note">
              held: mean {formatNs(r.hold.mean_ns)}, max {formatNs(r.hold.max_ns)}
            </div>
          )}
          <div className="stat-row">
            <span className="details-key">tap</span> <TapSwitches pid={r.pid} kind="resource" target={resource.id} />
          </div>
        </div>
      )}
      <ResourceOptions resource={resource} />
      {!r && <div className="block-type">Live metrics appear while running</div>}
      {!r && (
        <div id="details-taps" className="details-live">
          <div className="stat-row">
            <span className="details-key">tap</span>{" "}
            <FileTapSwitches kind="resource" refName={resource.id} box={resource.box} />
          </div>
        </div>
      )}
    </div>
  );
}

// The graph's robot: whether it is the shared one of its name, where not, and the two ways to make them the same
export function RobotDetails({ world }: { world: GraphWorld }) {
  const s = world.shared;
  return (
    <div id="details" className="details">
      <div className="details-title">
        {world.robotName ?? "robot"} <span className="block-type">{world.name ?? "?"}</span>
      </div>
      {world.robot && (
        <div>
          <span className="details-key">folder</span> {world.robot}
        </div>
      )}
      {s ? (
        <SharedRobot world={world} />
      ) : (
        <div className="stat-note">
          {world.robot
            ? "Once fw check reads its robot.yaml, whether it is the shared robot shows here"
            : "The graph only names the robot: the world says what it is. Change robot… gives it a folder"}
        </div>
      )}
    </div>
  );
}

function SharedRobot({ world }: { world: GraphWorld }) {
  const s = world.shared!;
  const own = s.state !== "shared";
  const words = own ? sharedInWords(s.state, s.differences.length) : "the robot of this graph is the shared one itself";
  return (
    <div id="details-shared-robot" className="details-handler" data-shared={s.state}>
      <div className="details-name">
        Shared robot <span className="block-type">{s.folder}</span>
      </div>
      <div className={`shared-state world-shared-${s.state}`}>
        {words}
        {s.why ? `: ${s.why}` : ""}
      </div>
      <div className="stat-note">
        The simulated world reads the shared robot
        {s.state === "different" ? ": no box starts in it while the two differ" : ""}
      </div>
      <div className="world-tools">
        {own && (
          <button
            id="robot-to-shared"
            className="tool"
            title="fw robots sync --to-shared: this project's files over the shared robot's. Asks first, with the files"
            onClick={() => host.postMessage({ type: "syncRobot", to: "shared" })}
          >
            Update the shared robot…
          </button>
        )}
        <button
          id="robot-from-shared"
          className="tool"
          disabled={s.state === "not_shared"}
          title={
            s.state === "not_shared"
              ? `${s.folder} is not there: nothing to take`
              : "fw robots sync --from-shared: the shared robot's files over this project's. Asks first, with the files"
          }
          onClick={() => host.postMessage({ type: "syncRobot", to: "project" })}
        >
          {own ? "Take the shared robot…" : "Copy it into this project…"}
        </button>
      </div>
      {s.differences.map((d) => (
        <div key={d.path} className="robot-difference" data-difference={d.path}>
          <div>{d.path}</div>
          <span className="details-key">this project</span>
          <span>{d.project || "none"}</span>
          <span className="details-key">shared</span>
          <span>{d.shared || "none"}</span>
        </div>
      ))}
    </div>
  );
}

// What the block does once it is in error
function OnErrorChoice({ block }: { block: GraphBlock }) {
  const value = block.written?.on_error ?? "report";
  const backoff = block.written?.restart_backoff ?? null;
  const send = (v: string, backoff: string | null) =>
    host.postMessage({ type: "setOnError", node: block.id, value: v as "report" | "restart" | "stop_box", backoff });
  const restartWhy =
    block.kind === "ros"
      ? "A ROS boundary block has nothing to rebuild"
      : "This block declares RESTART_PROCESS: only its box's process can be restarted";
  return (
    <div className="details-on-error">
      <Choice
        mark={{ id: "details-on-error" }}
        name="on_error"
        title="What happens once this block is in error; degraded does not set it off"
        value={value}
        byDefault="report"
        options={[
          { value: "report" },
          { value: "stop_box" },
          { value: "restart", off: block.canRestart ? undefined : restartWhy },
        ]}
        onChoose={(v) => send(v, backoff)}
      />
      {value === "restart" && (
        <button
          id="details-backoff"
          className="details-link"
          title="How long to wait before each restart (restart_backoff)"
          onClick={() => send("restart", backoff)}
        >
          after {backoff ?? "?"}
        </button>
      )}
    </div>
  );
}

// An actuator: its watchdogs and its emergency input; while it runs, its stops
function ActuatorDetails({ block }: { block: GraphBlock }) {
  const e = useContext(LiveContext)
    .get(block.box)
    ?.now.stats.actuators.find((x) => x.block === block.id);
  const emergency = block.handlers.filter((h) => h.emergency).flatMap((h) => h.triggers);
  const stops = e
    ? Object.entries(e.safe_stops)
        .filter(([, n]) => n > 0)
        .map(([why, n]) => `${why} ${n}`)
    : [];
  return (
    <div id="details-actuator" className="details-live">
      <div className="stat-row">
        <span className="details-key">actuator</span> SAFE_STOP sends its devices the stop values
      </div>
      {emergency.length > 0 && (
        <div className="stat-row">
          <span className="details-key">emergency</span> {emergency.join(", ")}
        </div>
      )}
      {e && (
        <>
          {e.latched && (
            <div className="stat-row" id="details-actuator-state">
              latched by an emergency stop: commands wait for the next activate
            </div>
          )}
          <div className="stat-note">
            safe stops: {stops.length === 0 ? "none" : stops.join(", ")} · watchdog trips {e.watchdog_trips} · not
            handled {e.latched_commands}
          </div>
        </>
      )}
    </div>
  );
}

// Its settings that are one value each, and how often it may be restarted (beside on_error, which restarts it)
function BlockSettings({ block }: { block: GraphBlock }) {
  const graph = useContext(GraphContext);
  const group = graph?.groups.find((g) => g.blocks.includes(block.id))?.id ?? null;
  const restart = block.written?.on_error === "restart";
  const rows = [
    ...restartsOf(block.written, 1).filter((s) => restart || s.written !== null),
    ...blockSettings(block, group),
  ];
  if (rows.length === 0) return null;
  return (
    <div id="details-settings" className="details-live">
      {rows.map((s) => (
        <SettingRow
          key={s.key}
          mark={`${block.id}/${s.key}`}
          setting={s}
          fixed={graph?.readOnly}
          onSet={(key, value) => host.postMessage({ type: "setBlock", node: block.id, key, value })}
        />
      ))}
    </div>
  );
}

// A device, while it runs: whether it is opened, and what it wrote and read
function DeviceDetails({ block }: { block: GraphBlock }) {
  const d = useContext(LiveContext)
    .get(block.box)
    ?.now.stats.devices.find((x) => x.block === block.id);
  if (!d) return null;
  return (
    <div id="details-device" className="details-live">
      <div className="stat-row" id="details-device-state">
        {d.drives ? "opened" : "not opened here (a replay or a job): what it is sent is counted, not written"}
      </div>
      <div className="stat-note">
        writes {d.writes}
        {d.write_errors > 0 ? ` (${d.write_errors} failed)` : ""} · reads {d.reads}
        {d.read_errors > 0 ? ` (${d.read_errors} failed)` : ""}
        {d.suppressed > 0 ? ` · not written ${d.suppressed}` : ""}
      </div>
    </div>
  );
}

// Its inputs: what gives each its value where that is no block, the queue of each that waits in one, and its settings.
// A tree's queues are in its file
const WITH_INPUTS = ["algorithm", "driver", "device", "tree"];
function BlockInputs({ block }: { block: GraphBlock }) {
  const inputs = block.inputs.filter((p) => p.role === "input" && !p.unknown);
  if (!WITH_INPUTS.includes(block.kind) || inputs.length === 0) return null;
  return (
    <div id="details-inputs" className="details-live">
      <div className="details-name">Inputs</div>
      {inputs.map((p) => (
        <div className="details-input" data-input={`${block.id}.${p.name}`} key={p.name}>
          <div className="stat-row">
            <span className="details-key">in</span> {p.name}{" "}
            {p.source ? <SourceMark source={p.source} /> : <span className="block-type">{p.trigger}</span>}
          </div>
          {p.files && <div className="stat-note">{filesInWords(p.files)}</div>}
          {p.queue && (
            <QueueChoice
              at={`${block.id}.${p.name}`}
              title={
                p.trigger === "sync"
                  ? "How many items wait for the ones they match; the least depth among the sync inputs of its group counts for them all"
                  : "How many items wait for the handler"
              }
              queue={p.queue}
              send={(queue) => host.postMessage({ type: "setQueue", node: block.id, port: p.name, queue })}
            />
          )}
          <InputSettings block={block} port={p} />
        </div>
      ))}
    </div>
  );
}

// An input's settings: an actuator's watchdog, what a gate starts with and what the file says are seen at once, the
// others that it may have are a click away
const SEEN = ["watchdog", "init"];
function InputSettings({ block, port }: { block: GraphBlock; port: GraphPort }) {
  const fixed = useContext(GraphContext)?.readOnly;
  const all = inputSettings(block, port);
  const seen = all.filter((s) => s.written !== null || SEEN.includes(s.key));
  const more = all.filter((s) => !seen.includes(s));
  const row = (s: (typeof all)[number]) => (
    <SettingRow
      key={s.key}
      mark={`${block.id}.${port.name}/${s.key}`}
      setting={s}
      fixed={fixed}
      onSet={(key, value) => host.postMessage({ type: "setInput", node: block.id, port: port.name, key, value })}
    />
  );
  return (
    <>
      {seen.map(row)}
      {more.length > 0 && (
        <details className="details-more" data-more={`${block.id}.${port.name}`}>
          <summary>{more.map((s) => s.key).join(", ")}</summary>
          {more.map(row)}
        </details>
      )}
    </>
  );
}

// A queue, written as it is changed: an input's (the graph's queue:), or what waits to be written into a URI (the
// connection's queue:). The depth alone keeps the policy that its block or plugin gives it.
function QueueChoice({
  at,
  title,
  queue: q,
  send,
}: {
  at: string;
  title: string;
  queue: InputQueue;
  send: (queue: { depth: number; policy?: QueuePolicy | null } | null) => void;
}) {
  const fixed = useContext(GraphContext)?.readOnly;
  return (
    <div className="stat-row">
      <label title={fixed ?? title}>
        <span className="details-key">queue</span>{" "}
        <CountInput
          mark={{ "data-queue-depth": at }}
          label="depth"
          value={q.depth}
          disabled={Boolean(fixed)}
          onCommit={(depth) => send({ depth })}
        />
      </label>{" "}
      <select
        className="details-select"
        data-queue-policy={at}
        aria-label="queue policy"
        title={fixed ?? POLICIES.find((p) => p.value === q.policy)?.description}
        value={q.policy}
        disabled={Boolean(fixed)}
        onChange={(e) => {
          const policy = e.target.value as QueuePolicy;
          send({ depth: q.depth, policy: policy === q.without.policy ? null : policy });
        }}
      >
        {POLICIES.map((p) => (
          <option key={p.value} value={p.value} title={p.description}>
            {p.label}
          </option>
        ))}
      </select>{" "}
      {q.from === "graph" ? (
        <button
          className="tool details-change"
          data-queue-default={at}
          title={`Take the file's queue: out: ${queueInWords(q.without)} (${queueOrigin(q.without)})`}
          disabled={Boolean(fixed)}
          onClick={() => send(null)}
        >
          Default
        </button>
      ) : (
        <span className="block-type">{queueOrigin(q.without)}</span>
      )}
    </div>
  );
}

// Its connections to other boxes, each with the QoS it travels with as fw check resolved it, from its ports or the
// graph's qos:. Only what the ports allow can be chosen: an output's STREAM(n) needs reliable with depth n or more, a
// job is always reliable, and into a latest input the depth is 1
function BlockConnections({ block }: { block: GraphBlock }) {
  const out = (useContext(GraphContext)?.edges ?? []).filter((e) => e.source === block.id && e.crossesBoxes);
  if (out.length === 0) return null;
  return (
    <div id="details-connections" className="details-live">
      <div className="details-name">To other boxes</div>
      {out.map((e) => (
        <ConnectionQos key={e.id} edge={e} />
      ))}
    </div>
  );
}

// What it writes into files: each connection's queue, where what is sent waits for the disk
function BlockFiles({ block }: { block: GraphBlock }) {
  const out = (useContext(GraphContext)?.edges ?? []).filter((e) => e.source === block.id && e.queue !== undefined);
  if (out.length === 0) return null;
  return (
    <div id="details-files" className="details-live">
      <div className="details-name">To files</div>
      {out.map((e) => (
        <div className="details-connection" data-edge-queue={e.id} key={e.id}>
          <div className="stat-row">
            <span className="details-key">out</span> {e.sourcePort} → {e.to}
          </div>
          <QueueChoice
            at={e.id}
            title="How many items wait to be written; what a full queue drops is missing from the file"
            queue={e.queue!}
            send={(queue) => host.postMessage({ type: "setEdgeQueue", from: e.from, to: e.to, queue })}
          />
        </div>
      ))}
    </div>
  );
}

function ConnectionQos({ edge }: { edge: GraphEdge }) {
  const q = edge.qos;
  const head = (
    <div className="stat-row">
      <span className="details-key">out</span> {edge.sourcePort} → {edge.to}
      {q && <span className="block-type"> box {q.toBox}</span>}
    </div>
  );
  const link = (
    <div className="stat-row">
      <Choice
        mark={{ "data-edge-link": edge.id }}
        name="link"
        title="How it travels. Every connection of the same output into the same box takes the same way: they change together"
        value={edge.link ?? ""}
        options={LINKS}
        onChoose={(v) =>
          host.postMessage({
            type: "setEdgeLink",
            from: edge.from,
            to: edge.to,
            link: v === "shm" || v === "ros" ? v : null,
          })
        }
      />
    </div>
  );
  if (!q)
    return (
      <div className="details-connection" data-edge-qos={edge.id}>
        {head}
        {link}
        <div className="block-type">Its QoS shows once fw check has read the graph</div>
      </div>
    );
  const over = q.override;
  // Only what changed: the file's qos: keeps the rest, also when fw check has not read the last change yet
  const send = (change: { reliability?: Reliability | null; depth?: number | null }) =>
    host.postMessage({ type: "setEdgeQos", from: edge.from, to: edge.to, ...change });
  const reliableOnly = q.job
    ? "mode: job: every connection between boxes is reliable"
    : q.stream !== null
      ? `The output declares STREAM(${q.stream}): every item must arrive, so it is reliable`
      : undefined;
  return (
    <div className="details-connection" data-edge-qos={edge.id}>
      {head}
      <div className="stat-row">
        <Choice
          mark={{ "data-edge-reliability": edge.id }}
          name="reliability"
          title={reliableOnly ?? "reliable: what is lost is sent again; best_effort: it is not"}
          value={q.reliability}
          disabled={q.job}
          options={[{ value: "reliable" }, { value: "best_effort", off: reliableOnly }]}
          onChoose={(v) => send({ reliability: v as Reliability })}
        />{" "}
        <label
          title={
            q.latest
              ? "Into a latest input: only the last value is kept"
              : q.stream !== null
                ? `How many messages wait for the receiver: ${q.stream} or more (STREAM(${q.stream}))`
                : "How many messages wait for the receiver"
          }
        >
          <span className="details-key">depth</span>{" "}
          {q.latest ? (
            "1"
          ) : (
            <CountInput
              mark={{ "data-edge-depth": edge.id }}
              label="depth"
              value={q.depth}
              min={q.stream ?? 1}
              onCommit={(d) => send({ depth: d })}
            />
          )}
        </label>{" "}
        {over ? (
          <button
            className="tool details-change"
            data-edge-qos-default={edge.id}
            title="Take the graph's qos: out: the QoS its ports give"
            onClick={() => send({ reliability: null, depth: null })}
          >
            Default
          </button>
        ) : (
          <span className="block-type">from its ports</span>
        )}
      </div>
      {q.reliability === "best_effort" && (
        <div className="stat-note">
          {q.latest
            ? "best_effort into a latest input: a box that starts later may get no value"
            : "best_effort: a lost message is not sent again, and a large one is lost whole when one of its UDP fragments is"}
        </div>
      )}
      {link}
    </div>
  );
}

// Its control-loop group, and the way out of it: dragging it out of the outline only widens the outline
function BlockGroup({ block }: { block: GraphBlock }) {
  const group = useContext(GraphContext)?.groups.find((g) => g.blocks.includes(block.id));
  if (!group) return null;
  return (
    <div className="stat-row">
      <span className="details-key">group</span> {group.id}{" "}
      <button
        id="leave-group"
        className="tool details-change"
        title="It stays where it is, out of the group"
        onClick={() => host.postMessage({ type: "groupMembers", nodes: [block.id], group: null })}
      >
        Take out
      </button>
    </div>
  );
}

// What a ROS boundary block or an mcap driver is bound to in the graph: a topic per port, its service, its recording;
// one not written yet is red, and Set… or Change… asks for it, as the right-click's ROS topics… or Recording… does. Under
// a topic are its options.
function RosNames({ block }: { block: GraphBlock }) {
  return (
    <div id="details-ros" className="details-live">
      {block.ros!.map((n) =>
        n.map === "service" && n.key !== "name" ? (
          <ServiceOption key={n.key} block={block} name={n} />
        ) : (
          <div className="details-topic" key={`${n.map}.${n.key}`}>
            {!n.tf && <BoundName block={block} name={n} />}
            {n.tf && <TfTopic block={block} port={n.key} isStatic={n.tf.static} />}
            {n.topic && <TopicOptions block={block} port={n.key} topic={n.topic} />}
          </div>
        ),
      )}
    </div>
  );
}

function BoundName({ block, name: n }: { block: GraphBlock; name: RosName }) {
  const label = n.map === "service" ? `service ${n.key}` : n.map === "file" ? "recording" : n.key;
  const own = n.topic?.without.topic;
  return (
    <div className="stat-row">
      <span className="details-key">{label}</span>{" "}
      {n.value ??
        (own ? (
          <>
            {own} <span className="block-type">(the block's own)</span>
          </>
        ) : (
          <span className="tool-error">not set</span>
        ))}{" "}
      <button
        className="tool details-change"
        data-ros-name={`${n.map}.${n.key}`}
        onClick={() => host.postMessage({ type: "bindRos", node: block.id, name: n })}
      >
        {n.value === null && !own ? "Set…" : "Change…"}
      </button>
    </div>
  );
}

// A TF output's port: which of the two topics of TF it is for, whose QoS is fixed
function TfTopic({ block, port, isStatic }: { block: GraphBlock; port: string; isStatic: boolean }) {
  return (
    <div className="stat-row">
      <Choice
        mark={{ "data-topic-static": `${block.id}.${port}` }}
        name={port}
        value={isStatic ? "/tf_static" : "/tf"}
        byDefault="/tf"
        options={[
          { value: "/tf", title: "Transforms that change: each is sent as it comes" },
          { value: "/tf_static", title: "Transforms that stay: who subscribes later gets them too (static: true)" },
        ]}
        onChoose={(v) =>
          host.postMessage({
            type: "setTopicOptions",
            node: block.id,
            port,
            change: { static: v === "/tf_static" ? true : null },
          })
        }
      />
    </div>
  );
}

// A ROS input's or output's topic: how the time of its data goes with the header's, and its QoS, each as it applies. The
// default, chosen, takes the option out of the file.
function TopicOptions({ block, port, topic: t }: { block: GraphBlock; port: string; topic: RosTopic }) {
  const at = `${block.id}.${port}`;
  const send = (change: TopicChange) => host.postMessage({ type: "setTopicOptions", node: block.id, port, change });
  const { stamp, reliability, depth, durability } = t.written;
  const [usual] = t.stamps;
  const orNull = <T extends string>(value: string, byDefault: T): T | null =>
    value === byDefault ? null : (value as T);
  return (
    <>
      {(t.stamps.length > 1 || stamp !== null) && (
        <div className="stat-row details-option">
          <Choice
            mark={{ "data-topic-stamp": at }}
            name="stamp"
            title={STAMPS[(stamp ?? usual) as RosStamp]}
            value={stamp ?? usual ?? ""}
            byDefault={usual}
            options={t.stamps.map((s) => ({ value: s, title: STAMPS[s] }))}
            onChoose={(v) => send({ stamp: v === usual ? null : (v as RosStamp) })}
          />
        </div>
      )}
      {t.stamps.length === 1 && stamp === null && (
        <div className="stat-row details-option" data-topic-stamp={at} title={STAMPS[usual!]}>
          <span className="details-key">stamp</span> {usual}{" "}
          <span className="block-type">(its type has no header)</span>
        </div>
      )}
      <div className="stat-row details-option">
        <Choice
          mark={{ "data-topic-reliability": at }}
          name="reliability"
          title={
            t.dir === "in"
              ? "reliable: what is lost is sent again, but nothing comes from a publisher that is best_effort, as many sensors are; best_effort: takes what either sends"
              : "reliable: what is lost is sent again; best_effort: it is not, and a subscriber that asks for reliable gets nothing"
          }
          value={reliability ?? t.without.reliability}
          byDefault={t.without.reliability}
          options={[{ value: "reliable" }, { value: "best_effort" }]}
          onChoose={(v) => send({ reliability: orNull(v, t.without.reliability) as Reliability | null })}
        />
      </div>
      <div className="stat-row details-option">
        <label title={t.dir === "in" ? "How many messages wait to be taken" : "How many messages wait to be sent"}>
          <span className="details-key">depth</span>{" "}
          <CountInput
            mark={{ "data-topic-depth": at }}
            label="depth"
            value={depth ?? t.without.depth}
            onCommit={(n) => send({ depth: n === t.without.depth ? null : n })}
          />
        </label>{" "}
        <DefaultCount written={depth} value={t.without.depth} />
      </div>
      <div className="stat-row details-option">
        <Choice
          mark={{ "data-topic-durability": at }}
          name="durability"
          title={
            t.dir === "in"
              ? "transient_local: also what a publisher kept from before this box subscribed, as of a map; only a publisher that is transient_local too sends here then"
              : "transient_local: the last messages are kept for who subscribes later"
          }
          value={durability ?? t.without.durability}
          byDefault={t.without.durability}
          options={[{ value: "volatile" }, { value: "transient_local" }]}
          onChoose={(v) => send({ durability: orNull(v, t.without.durability) as Durability | null })}
        />
      </div>
    </>
  );
}

// Beside a number's field: that it is the default, or what the default is, which takes it out of the file
function DefaultCount({ written, value }: { written: number | null; value: number }) {
  return <span className="block-type">{written === null ? "(default)" : `(default: ${value})`}</span>;
}

// What a ROS service in the graph has apart from its name: how long a call may take, which fw does not choose, and how
// many may wait for their answer at once
function ServiceOption({ block, name: n }: { block: GraphBlock; name: RosName }) {
  const mark = { "data-service-option": `${block.id}.${n.key}` };
  const send = (value: string | null) =>
    host.postMessage({
      type: "setServiceOption",
      node: block.id,
      key: n.key as "timeout" | "max_inflight",
      value,
    });
  return (
    <div className="stat-row details-option">
      <label
        title={
          n.key === "timeout"
            ? "How long the graph may take to answer a call from outside; after it the call has failed"
            : "How many calls from outside may wait for their answer at once; one more is refused (busy)"
        }
      >
        <span className="details-key">{n.key}</span>{" "}
        {n.key === "timeout" ? (
          <TimeInput mark={mark} label={n.key} value={n.value} onCommit={send} />
        ) : (
          <CountInput
            mark={mark}
            label={n.key}
            value={Number(n.value ?? 1)}
            onCommit={(count) => send(count === 1 ? null : String(count))}
          />
        )}
      </label>{" "}
      {n.key === "max_inflight" && <DefaultCount written={n.value === null ? null : Number(n.value)} value={1} />}
      {n.key === "timeout" && n.value === null && <span className="tool-error">not set</span>}
    </div>
  );
}

// A sub-graph instance's config: the overrides file on its config pin, or the defaults; each
// config file it reads, where its defaults are, and the keys the overrides set
function InstanceConfig({ block }: { block: GraphBlock }) {
  const c = block.subgraph?.config;
  if (!c) return null;
  return (
    <div id="details-config" className="details-live">
      <div className="details-name">Config</div>
      <div className="stat-row">
        <span className="details-key">overrides</span>{" "}
        {c.overrides ?? <span className="block-type">none: every file reads its defaults</span>}{" "}
        <button
          className="tool details-change"
          id="config-overrides"
          onClick={() => host.postMessage({ type: "configPin", node: block.id })}
        >
          {c.overrides ? "Open" : "Create…"}
        </button>
      </div>
      {c.files.length === 0 && <div className="block-type">No config files used</div>}
      {c.files.map((f) => (
        <div
          className="stat-row"
          key={f.key}
          title={`defaults: ${f.defaultPath}${f.readOnly ? " (an installed package's, read-only)" : ""}`}
        >
          <span className="details-key">{f.key}</span>{" "}
          {f.overridden.length > 0 ? (
            `overrides ${f.overridden.join(", ")}`
          ) : (
            <span className="block-type">defaults</span>
          )}
          {f.readOnly && <span className="block-type"> · read-only defaults</span>}
        </div>
      ))}
    </div>
  );
}

// A sub-graph instance's probes: the sets of taps its author offers, each turned on in this graph's taps: by name. They
// are the file's, so they show whether the box runs or not: every run starts with them.
function InstanceProbes({ block }: { block: GraphBlock }) {
  const probes = Object.entries(block.subgraph?.probes ?? {});
  if (probes.length === 0) return null;
  return (
    <div id="details-probes" className="details-live">
      <div className="details-name">Probes</div>
      <div className="block-type">The sub-graph's sets of taps, written in taps: here: every run starts with them</div>
      {probes.map(([name, taps]) => (
        <div
          className="stat-row"
          data-probe={name}
          key={name}
          title={taps.map((t) => t.slice(block.id.length + 2)).join("\n")}
        >
          <span className="details-key">{name}</span>{" "}
          <span className="block-type">
            {taps.length} tap{taps.length === 1 ? "" : "s"}
          </span>{" "}
          <FileTapSwitches kind="probe" refName={`${block.id}/${name}`} box={block.box} />
        </div>
      ))}
    </div>
  );
}

// A sub-graph's probes on one of its blocks (its author's side): each output, and a behavior block's trace, with the
// probes that have it (× takes it out) and + probe to add it to one. An installed sub-graph's are shown, not changed.
function BlockProbes({ block }: { block: GraphBlock }) {
  const graph = useContext(GraphContext);
  if (!graph?.subgraph) return null;
  const probes = Object.entries(graph.probes ?? {});
  const fixed = graph.readOnly !== undefined && graph.readOnly !== null;
  const rows = [
    ...(block.kind === "tree" ? [{ label: "trace", entry: block.id }] : []),
    ...block.outputs
      .filter((o) => o.role === "output" && !o.unknown)
      .map((o) => ({ label: `out ${o.name}`, entry: `${block.id}.${o.name}` })),
  ];
  if (rows.length === 0) return null;
  return (
    <div id="details-block-probes" className="details-live">
      <div className="details-name">Probes</div>
      {rows.map(({ label, entry }) => (
        <div className="stat-row" data-probe-entry={entry} key={entry}>
          <span className="details-key">{label}</span>{" "}
          {probes
            .filter(([, es]) => es.includes(entry))
            .map(([name]) => (
              <span className="probe-chip" key={name} data-probe-chip={`${name}/${entry}`}>
                {name}
                {!fixed && (
                  <button
                    className="probe-chip-x"
                    title={`Remove ${entry} from ${name}`}
                    aria-label={`Remove ${entry} from ${name}`}
                    onClick={() => host.postMessage({ type: "probeDrop", probe: name, entry })}
                  >
                    <Icon name="x" size={11} />
                  </button>
                )}
              </span>
            ))}
          {!fixed && (
            <button
              className="tool details-change"
              data-probe-add={entry}
              title="Add it to a probe: a set of taps whoever places this sub-graph turns on by name"
              onClick={() => host.postMessage({ type: "probeAdd", entries: [entry] })}
            >
              + probe
            </button>
          )}
        </div>
      ))}
    </div>
  );
}

// A sub-graph's probes, when nothing is selected: each with what it taps; rename, remove, or take one tap out
export function SubgraphProbes() {
  const graph = useContext(GraphContext);
  const probes = Object.entries(graph?.probes ?? {});
  if (!graph?.subgraph || probes.length === 0) return null;
  const fixed = graph.readOnly !== undefined && graph.readOnly !== null;
  return (
    <div id="details" className="details">
      <div className="details-title">
        Probes <span className="block-type">sets of taps whoever places this sub-graph turns on by name</span>
      </div>
      {probes.map(([name, entries]) => (
        <div id={`probe-${name}`} className="details-live" key={name}>
          <div className="stat-row">
            <span className="details-name">{name}</span>{" "}
            {!fixed && (
              <button
                className="tool details-change"
                data-probe-rename={name}
                onClick={() => host.postMessage({ type: "probeRename", probe: name })}
              >
                Rename…
              </button>
            )}
            {!fixed && (
              <button
                className="tool details-change"
                data-probe-remove={name}
                onClick={() => host.postMessage({ type: "probeDrop", probe: name, entry: null })}
              >
                Remove
              </button>
            )}
          </div>
          {entries.map((e) => (
            <div className="stat-row" key={e}>
              <span className="details-key">{e.includes(".") ? "out" : "trace"}</span> {e}{" "}
              {!fixed && (
                <button
                  className="probe-chip-x"
                  title={`Remove ${e} from ${name}`}
                  aria-label={`Remove ${e} from ${name}`}
                  onClick={() => host.postMessage({ type: "probeDrop", probe: name, entry: e })}
                >
                  <Icon name="x" size={11} />
                </button>
              )}
            </div>
          ))}
        </div>
      ))}
      {!fixed && (
        <div className="stat-note">
          Add taps from a block's details (+ probe), or right-click blocks: Make Probe from Selection…
        </div>
      )}
    </div>
  );
}

// The graph's own settings, when nothing is selected
export function GraphSettings() {
  const graph = useContext(GraphContext);
  const time = graph?.simTime;
  if (!time) return null;
  const mode = graph.mode ?? "service";
  return (
    <div id="graph-settings" className="details">
      <div className="details-title">Graph</div>
      <label className="details-check">
        <input
          type="checkbox"
          id="use-sim-time"
          checked={time.on}
          disabled={time.on && time.fixed !== null}
          onChange={(e) => host.postMessage({ type: "setSimTime", on: e.target.checked })}
        />
        use_sim_time
      </label>
      <div className="stat-note">
        {time.fixed ??
          (time.on
            ? "The time is what /clock says, as ros2 bag play --clock publishes it: with nobody publishing it, no period starts"
            : "The time is the computer's. On, it is what /clock says, as ros2 bag play --clock publishes it")}
      </div>
      <div className="stat-note">Under the sim target the world gives the time, on or off.</div>
      <Choice
        mark={{ id: "graph-mode" }}
        name="mode"
        value={mode}
        byDefault="service"
        options={[
          { value: "service", title: "It runs until it is stopped" },
          { value: "job", title: "It ends by itself when its data ends" },
        ]}
        onChoose={(value) => host.postMessage({ type: "setGraph", key: "mode", value })}
      />
      <div className="stat-note">
        {mode === "job"
          ? "It ends by itself once everything that sends has ended, as a recording does at its end. Devices are not opened, except those with actuate: true"
          : "It runs until it is stopped. As a job it ends by itself when its data does"}
      </div>
      <SettingRow
        mark="graph/cores"
        setting={{
          key: "cores",
          as: "count",
          byDefault: null,
          without: "this machine's",
          title: "The CPU cores of the machine the graph is for: fw check compares its threads with them",
          written: graph.cores ?? null,
        }}
        onSet={(key, value) => host.postMessage({ type: "setGraph", key, value })}
      />
      <div className="stat-row details-option">
        <Choice
          mark={{ id: "graph-distro" }}
          name="ros_distro"
          title="The ROS 2 distribution the graph is for: the one its fw is built for"
          value={graph.rosDistro ?? ""}
          options={ROS_DISTROS}
          onChoose={(value) => host.postMessage({ type: "setGraph", key: "ros_distro", value })}
        />
      </div>
    </div>
  );
}

// A sub-graph file's own settings, when nothing is selected
export function SubgraphSettings() {
  const graph = useContext(GraphContext);
  if (!graph?.subgraph) return null;
  return (
    <div id="subgraph-settings" className="details">
      <div className="details-title">Sub-graph</div>
      <label>
        <span className="details-key">description</span>
        <TextInput
          mark={{ id: "subgraph-description" }}
          label="description"
          value={graph.description ?? ""}
          hint="What it does: the palette and its node show it"
          rows={3}
          disabled={graph.readOnly !== undefined}
          onCommit={(t) => host.postMessage({ type: "setDescription", value: t === "" ? null : t })}
        />
      </label>
    </div>
  );
}

// Why it shows no handlers: most kinds have none of their own, and only the rest should have some
function withoutHandlers(block: GraphBlock): string {
  if (block.kind === "tree") return "A behavior tree: double-click to open it";
  if (block.kind === "subgraph") return "A sub-graph: double-click to open it";
  if (onlyInWorld(block)) return "Only in the world: it has no code, its ports are bound to the world (sim:)";
  if (block.kind === "driver" && !block.missing) return "A driver: it has no handlers, it sends from its own thread";
  if (block.kind === "ros" && !block.missing) return "A ROS boundary: it has no handlers, fw receives and sends for it";
  return "No handlers known: is it in the manifest?";
}

// What a handler does with its sync group: the label and the words
function syncInWords(way: SyncWay): [string, string] {
  if ("timeoutNs" in way) return ["waits", `${durationText(way.timeoutNs)} for a group, then takes what has come`];
  if (way.exact) return ["pairs", "equal stamps"];
  const apart = way.slopNs === null ? "" : `, at most ${durationText(way.slopNs)} apart`;
  return ["pairs", `the closest stamps${apart}`];
}

export function Details({ block }: { block: GraphBlock }) {
  const list = (label: string, items: string[]) =>
    items.length > 0 ? (
      <div>
        <span className="details-key">{label}</span> {items.join(", ")}
      </div>
    ) : null;
  return (
    <div id="details" className="details">
      <div className="details-title">
        {block.label} <span className="block-type">{block.type}</span>
      </div>
      <BlockNumbers block={block} />
      <div className="details-options">{block.reentrant && <span>reentrant</span>}</div>
      {block.kind !== "transport" && block.kind !== "subgraph" && <OnErrorChoice block={block} />}
      <BlockSettings block={block} />
      {block.kind === "subgraph" && <InstanceConfig block={block} />}
      {block.kind === "subgraph" && <InstanceProbes block={block} />}
      <BlockProbes block={block} />
      {(block.ros?.length ?? 0) > 0 && <RosNames block={block} />}
      {block.actuator && <ActuatorDetails block={block} />}
      {block.kind === "device" && <DeviceDetails block={block} />}
      <BlockGroup block={block} />
      <BlockInputs block={block} />
      <BlockConnections block={block} />
      <BlockFiles block={block} />
      <BlockFileTaps block={block} />
      {block.handlers.length === 0 && <div className="block-type">{withoutHandlers(block)}</div>}
      {block.handlers.map((h) => (
        <div className="details-handler" data-handler={h.name} key={h.name}>
          <div className="details-name">
            {h.name}{" "}
            <span className="block-type">{h.sync ? ("timeoutNs" in h.sync ? "sync_timeout" : "sync") : h.kind}</span>
          </div>
          {list("triggers", h.triggers)}
          {h.sync && list(syncInWords(h.sync)[0], [syncInWords(h.sync)[1]])}
          {list(
            "USES",
            h.uses.map((u) => (u.optional ? `${u.port} (optional)` : u.port)),
          )}
          {list("EMITS", h.emits)}
          {list("CALLS", h.calls)}
          {list("resources", h.resources)}
        </div>
      ))}
    </div>
  );
}

// A block's FW_HARDWARE inputs: each field, the robot's entry it reads and the
// value it gets in its unit, as fw check read them. The choices are the entries that would fill it; the entry of the
// field's own name needs no hardware:, so choosing it takes the field out of hardware:.
export function HardwareMap({ block }: { block: GraphBlock }) {
  const graph = useContext(GraphContext);
  const world = graph?.world;
  const ports = block.inputs.filter((p) => (p.hardware?.length ?? 0) > 0);
  if (ports.length === 0) return null;
  const read = ports.some((p) => p.hardware!.some((f) => f.filled));
  return (
    <div id="details-hardware" className="details">
      <div className="details-name">
        Hardware{world?.robotName && !graph?.subgraph ? ` from ${world.robotName}` : ""}
      </div>
      {!read && (
        <div className="stat-note">
          {graph?.subgraph
            ? "A sub-graph has no robot: expose this input as a port, and the graph that places it connects robot://<robot>/hardware to it"
            : world?.none
              ? "No robot yet: Add robot… on the robot node"
              : "Once fw check reads the robot's robot.yaml (robots: with its path), each field shows the entry it reads"}
        </div>
      )}
      {ports.map((p) => (
        <div key={p.name} data-hardware-port={p.name}>
          {ports.length > 1 && <div className="details-key">{p.name}</div>}
          {p.hardware!.map((f) => (
            <HardwareField key={f.key} block={block} port={p.name} field={f} entries={world?.hardware ?? []} />
          ))}
        </div>
      ))}
    </div>
  );
}

function HardwareField({
  block,
  port,
  field: f,
  entries,
}: {
  block: GraphBlock;
  port: string;
  field: HardwareFieldView;
  entries: HardwareEntryView[];
}) {
  const now = block.hardware?.[f.key] ?? f.key; // the file's, at once: fw check's filled follows when it has run again
  const filled = f.filled?.entry === now ? f.filled : undefined;
  const fits = f.filled?.fits ?? [];
  const unit = f.unit ? ` ${f.unit}` : "";
  const as = (entry: string) => {
    // what the robot writes, when it is in another unit: 60 mm
    const e = entries.find((x) => x.name === entry);
    return e && e.unit && e.unit !== f.unit ? ` (${e.value} ${e.unit})` : "";
  };
  const send = (entry: string) =>
    host.postMessage({ type: "mapHardware", node: block.id, field: f.key, entry: entry === f.key ? null : entry });
  const choices = fits.some((x) => x.entry === now) ? fits : [{ entry: now, value: "" }, ...fits]; // what it reads now, though nothing comes of it: so that the choice says so
  return (
    <div className="stat-row hardware-field" data-hardware-field={`${port}.${f.key}`}>
      <span className="details-key">{f.key}</span>{" "}
      <select
        data-hardware-select={`${port}.${f.key}`}
        value={now}
        className={filled?.problem ? "details-select tool-error" : "details-select"}
        title={`the robot's entry that fills ${f.key}${unit}: the robot's own name for it`}
        onChange={(e) => send(e.target.value)}
      >
        {choices.map((c) => (
          <option key={c.entry} value={c.entry}>
            {c.value
              ? `${c.entry} = ${c.value}${unit}${as(c.entry)}`
              : `${c.entry} (${entries.some((x) => x.name === c.entry) ? "does not fit" : "not in the robot"})`}
          </option>
        ))}
      </select>
      {filled?.problem && (
        <div className="stat-note tool-error" data-hardware-problem={`${port}.${f.key}`}>
          {filled.problem}
        </div>
      )}
      {filled?.closest && (
        <button
          className="tool details-change"
          data-hardware-closest={`${port}.${f.key}`}
          title={`hardware: { ${f.key}: ${filled.closest} }`}
          onClick={() => send(filled.closest)}
        >
          Use {filled.closest}
        </button>
      )}
    </div>
  );
}

// A device's or driver's ports and the world's resource each is bound to (its sim:); of a block only in the world, whose
// bindings are its outputs, those it has, and another one
export function SimBinding({ block }: { block: GraphBlock }) {
  const graph = useContext(GraphContext);
  const own = onlyInWorld(block);
  const ports = own
    ? Object.keys(block.sim).map((port): SimPort => ({ port, dir: "output", type: "", wire: "", cpp: "" }))
    : (block.simPorts ?? []);
  if (!graph?.world || graph.subgraph || ports.length === 0) return null;
  const sensors = own ? (graph.world.resources ?? []).filter((r) => !r.actuator) : [];
  return (
    <div id="details-sim" className="details">
      <div className="details-name">Sim binding</div>
      {ports.map((p) => {
        const now = block.sim[p.port] ?? "";
        const fit = bindable(graph, block, p.port).map((r) => r.name);
        const choices = now && !fit.includes(now) ? [now, ...fit] : fit;
        return (
          <div className="stat-row" key={p.port}>
            <span className="details-key">{p.port}</span>{" "}
            <select
              data-sim-port={p.port}
              className="details-select"
              value={now}
              title={p.dir === "output" ? "the sensor it sends" : "the actuator it writes"}
              onChange={(e) =>
                host.postMessage({ type: "bind", node: block.id, port: p.port, resource: e.target.value || null })
              }
            >
              <option value="">
                {own ? (ports.length > 1 ? "— take it out" : "— delete the block") : "— not bound"}
              </option>
              {choices.map((c) => (
                <option key={c} value={c}>
                  {c}
                </option>
              ))}
            </select>
            {choices.length === 0 && (
              <span className="stat-note"> nothing in the robot fits: {p.wire || `${p.type} has no .msg form`}</span>
            )}
          </div>
        );
      })}
      {own && (
        <div className="stat-row">
          <select
            id="sim-add-output"
            className="details-select"
            value=""
            disabled={sensors.length === 0}
            title={
              sensors.length === 0
                ? "The robot's sensors are not known: fw check has not read its robot.yaml"
                : "Another output of this block, from a sensor of the world"
            }
            onChange={(e) => host.postMessage({ type: "newSimOutput", block: block.id, resource: e.target.value })}
          >
            <option value="">Add an output…</option>
            {sensors.map((r) => (
              <option key={r.name} value={r.name}>
                {r.name}
              </option>
            ))}
          </select>
        </div>
      )}
    </div>
  );
}
