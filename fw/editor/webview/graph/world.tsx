// The robot node, under the sim target: the world's resources, the robot's hardware, and
// what is missing before it can run
import type { NodeProps } from "@xyflow/react";
import { Handle, Position, useUpdateNodeInternals } from "@xyflow/react";
import { useContext, useEffect } from "react";
import { Icon } from "../../../shared/icons";
import type { GraphWorld } from "../../shared/protocol";
import { HARDWARE_HANDLE, WORLD_ID } from "../../shared/protocol";
import { sharedInWords } from "../../shared/shared_robot";
import { modeNote } from "../sim_bind";
import { OpenDetailsContext, OverPortContext, TargetContext, WorldLiveContext } from "./contexts";
import { host } from "./host";
import type { WorldNode } from "./model";
import { Name } from "./nodes";

// The world a graph with sim: runs in: the robot's sensors and actuators. A block's output is bound to a sensor by a
// line into it, a device's written input to an actuator by a line out of it.
export function World({ id, data: { world } }: NodeProps<WorldNode>) {
  const target = useContext(TargetContext);
  if (world.none) return <NoRobot world={world} />;
  if (target === "real") return <RobotHardware world={world} />;
  return <WorldSim id={id} world={world} />;
}

// Older dev container without the fixed /robots mount: say how to update it
function Unmounted({ world }: { world: GraphWorld }) {
  if (!world.unmounted) return null;
  return (
    <div
      id="robots-unmounted"
      className="world-unmounted tool-error"
      title="Shared robot repositories live at ~/.local/share/fw/assets/robots on the host (managed by fw sim) and are mounted at /robots"
    >
      not mounted: {world.unmounted} is not in this container, so the robot's robot.yaml cannot be read{" "}
      <button
        id="migrate-robots-root"
        className="tool world-robot"
        onClick={() => host.postMessage({ type: "migrateRobotsRoot" })}
      >
        Update .devcontainer…
      </button>
    </div>
  );
}

// The robot of the graph: Add robot… (Change robot… once there is one)
function RobotTools({ world }: { world: GraphWorld }) {
  return (
    <div className="world-tools">
      <button
        id="add-robot"
        className="tool world-robot"
        title="The robot this graph runs on: this project's own, one from /robots (managed by fw sim), the running world's, or a robot.yaml"
        onClick={() => host.postMessage({ type: "addRobot" })}
      >
        {world.none ? "Add robot…" : "Change robot…"}
      </button>
    </div>
  );
}

// Whether the graph's robot is the shared one the world reads: in one line, which opens the details that say where not.
// Nothing for the shared robot itself, and for one the graph only names
function SharedState({ world }: { world: GraphWorld }) {
  const open = useContext(OpenDetailsContext);
  const s = world.shared;
  if (!s || s.state === "shared") return null;
  return (
    <button
      id="robot-shared"
      className={`tool world-robot world-shared world-shared-${s.state}`}
      title={
        s.state === "different"
          ? "No box starts in the simulated world while its robot is another one. The details list each difference and make the two the same"
          : `The shared robot is the one the simulated world reads: ${s.folder}`
      }
      onClick={open}
    >
      {sharedInWords(s.state, s.differences.length)}
    </button>
  );
}

// The robot's hardware: one port, the whole of it, for a FW_HARDWARE input; its entries listed
function HardwareRows({ world }: { world: GraphWorld }) {
  const setOverPort = useContext(OverPortContext);
  return (
    <>
      <Unmounted world={world} />
      <div
        className="port-row world-hardware"
        data-hardware={world.robotName ?? ""}
        title={
          world.robotName
            ? `robot://${world.robotName}/hardware: drag it to a block's FW_HARDWARE input`
            : "add the robot to robots: to use its hardware"
        }
        onMouseEnter={() => setOverPort({ kind: "port", node: WORLD_ID, port: HARDWARE_HANDLE, side: "out" })}
        onMouseLeave={() => setOverPort(null)}
      >
        <span className="port port-in">hardware</span>
        <span className="port port-out">
          {world.unmounted
            ? "not mounted"
            : world.hardware
              ? `${world.hardware.length} entr${world.hardware.length === 1 ? "y" : "ies"}`
              : ""}
          <Handle type="source" position={Position.Right} id={HARDWARE_HANDLE} />
        </span>
      </div>
      {(world.hardware ?? []).map((h) => (
        <div className="world-hardware-entry" key={h.name} data-hardware-entry={h.name} title={h.doc || h.name}>
          {h.name}{" "}
          <span className="world-kind">
            {h.value}
            {h.unit && h.unit !== "1" ? ` ${h.unit}` : ""}
          </span>
        </div>
      ))}
      {world.robotName && world.hardware && (
        <div className="world-tools">
          <button
            id="new-hardware"
            className="tool world-robot"
            title="Write a FW_HARDWARE struct of the entries you pick, in their names and units: an algorithm's input that this port fills"
            onClick={() => host.postMessage({ type: "newHardware" })}
          >
            New struct…
          </button>
        </div>
      )}
    </>
  );
}

// Its name in the graph (robots:), which the connections to its hardware use
function RobotName({ world, without }: { world: GraphWorld; without: string }) {
  const name = world.robotName;
  if (name === null || !world.inRobots) return <span className="block-name">{name ?? without}</span>;
  return (
    <Name
      id={name}
      label={name}
      className="block-name"
      rename={(_, to) => host.postMessage({ type: "renameRobot", to })}
    />
  );
}

// Under the real target: the robot, with its hardware only (its sensors and actuators are the hardware itself)
function RobotHardware({ world }: { world: GraphWorld }) {
  const update = useUpdateNodeInternals();
  useEffect(() => update(WORLD_ID), [world.hardware?.length, world.unmounted, update]);
  return (
    <div className="block world world-real" data-world={world.robot}>
      <div className="block-head">
        <div className="block-title">
          <RobotName world={world} without="robot" />
        </div>
        <div className="block-type" title={world.robot}>
          {world.name ?? "?"}
          {world.robot ? ` · ${world.robot}` : " · named only"}
        </div>
        <RobotTools world={world} />
      </div>
      <HardwareRows world={world} />
    </div>
  );
}

// No robot chosen yet: the node says so, with Add robot…; the sim target has no world to run in until then
function NoRobot({ world }: { world: GraphWorld }) {
  return (
    <div className="block world world-none" data-world="">
      <div className="block-head">
        <div className="block-title">
          <span className="block-name">robot</span>
        </div>
        <div className="block-type">No robot configured (required for Sim)</div>
        <RobotTools world={world} />
      </div>
    </div>
  );
}

// How the world and the graph keep time (sim: mode, sim-protocol.md): realtime, or lockstep with its step timeout; and
// what Run does to the running world when it runs the other one
function WorldMode({ world }: { world: GraphWorld }) {
  const { live } = useContext(WorldLiveContext);
  const note = modeNote(world.mode, live?.found ? live.mode : null);
  return (
    <div className="world-mode">
      <span className="details-key">mode</span>{" "}
      <select
        id="world-mode"
        className="details-select"
        value={world.mode}
        title="sim: mode. realtime: the world runs at its own pace. lockstep: each step waits until every box has handled it, so a run gives the same results each time"
        onChange={(e) =>
          host.postMessage({ type: "setSimMode", mode: e.target.value === "lockstep" ? "lockstep" : "realtime" })
        }
      >
        {[...new Set(["realtime", "lockstep", world.mode])].map((m) => (
          <option key={m} value={m}>
            {m}
          </option>
        ))}
      </select>
      {world.mode === "lockstep" && (
        <button
          id="step-timeout"
          className="tool world-robot"
          title="sim: step_timeout: how long a box waits for a step's data before it goes on without them"
          onClick={() => host.postMessage({ type: "setStepTimeout" })}
        >
          step timeout: {world.stepTimeout ?? "2s"}
        </button>
      )}
      {note && (
        <div id="world-mode-note" className="world-mode-note">
          {note}
        </div>
      )}
    </div>
  );
}

function WorldSim({ id, world }: { id: string; world: GraphWorld }) {
  const update = useUpdateNodeInternals();
  const { live, failure, looking } = useContext(WorldLiveContext);
  // What moves the ports below: the rows, and the head's mode row (its step timeout, its note on the world's mode)
  const names =
    (world.resources ?? []).map((r) => r.name).join() +
    `|${world.hardware?.length ?? 0}|${world.unmounted ?? ""}|${world.shared?.state ?? ""}` +
    `|${world.mode}|${live?.found ? live.mode : ""}`;
  useEffect(() => update(id), [names, id, update]);
  const setOverPort = useContext(OverPortContext);
  const topic = (name: string) => live?.topics.find((t) => t.resource === name);
  const sameKind = (live?.instances ?? []).filter((i) => world.name !== null && i.robot === world.name);
  return (
    <div className={`block world${live ? (live.ok ? " world-ok" : " world-bad") : ""}`} data-world={world.robot}>
      <div className="block-head">
        <div className="block-title">
          <RobotName world={world} without="world" /> <span className="sim-mark">sim</span>
        </div>
        <div className="block-type" title={world.robot}>
          {world.name ?? (world.robot || "no robot")}
          {world.instance ? ` · ${world.instance}` : ""}
        </div>
        <SharedState world={world} />
        <RobotTools world={world} />
        <div id="world-live" className="world-live">
          {failure ? (
            <span className="tool-error">{failure}</span>
          ) : !live ? (
            <span>{looking ? "Checking running world…" : "World status not checked"}</span>
          ) : !live.found ? (
            <span title={live.where}>no world running ({live.where})</span>
          ) : (
            <>
              <span title={live.where}>
                world {live.name || "?"} · {live.mode} ·{" "}
                {live.clocks === 0 ? "/clock paused" : `${Math.round(live.rate)}/s · ${live.rtf.toFixed(2)}×`}
              </span>
              {live.problem ? (
                <div className="tool-error" id="world-problem">
                  {live.problem}
                </div>
              ) : (
                live.instance && <div id="world-drives">drives {live.instance}</div>
              )}
            </>
          )}
          <button
            id="probe-world"
            className="tool world-robot"
            disabled={looking}
            title="Refresh running world status (fw sim world)"
            onClick={() => host.postMessage({ type: "probeWorld" })}
          >
            <Icon name="refresh" size={12} />
            <span>{looking ? "Checking…" : "Refresh"}</span>
          </button>
        </div>
        {(sameKind.length > 1 || world.instance !== null) && (
          <div className="world-instance">
            <span className="details-key">instance</span>{" "}
            <select
              id="world-instance"
              className="details-select"
              value={world.instance ?? ""}
              title="Which of the world's robots of this kind the graph drives (sim: instance:)"
              onChange={(e) => host.postMessage({ type: "setInstance", instance: e.target.value || null })}
            >
              <option value="">the only one</option>
              {[...new Set([...(world.instance ? [world.instance] : []), ...sameKind.map((i) => i.ns)])].map((ns) => (
                <option key={ns} value={ns}>
                  {ns}
                </option>
              ))}
            </select>
          </div>
        )}
        <WorldMode world={world} />
      </div>
      <HardwareRows world={world} />
      {world.resources === null && (
        <div className="world-note">What the robot offers shows once fw check has read its robot.yaml</div>
      )}
      {(world.resources ?? []).map((r) => (
        <div
          className={`port-row world-row world-${r.actuator ? "actuator" : "sensor"}`}
          key={r.name}
          data-resource={r.name}
          title={`${r.name}: ${r.actuator ? "an actuator, written by a device's input" : "a sensor, sent by a block's output"} (${r.kind}, ${r.type})`}
          onMouseEnter={() =>
            setOverPort({ kind: "port", node: WORLD_ID, port: r.name, side: r.actuator ? "out" : "in" })
          }
          onMouseLeave={() => setOverPort(null)}
        >
          <span className="port port-in">
            {r.actuator ? (
              <Handle type="source" position={Position.Left} id={r.name} className="world-grip" />
            ) : (
              <Handle type="target" position={Position.Left} id={r.name} className="world-grip" />
            )}
            {r.actuator ? "← " : ""}
            {r.name}
            {topic(r.name) && (
              <span
                className={`world-topic ${topic(r.name)!.peers > 0 ? "world-up" : "world-down"}`}
                title={`${topic(r.name)!.topic}: ${topic(r.name)!.peers > 0 ? (r.actuator ? "world subscribed" : "world publishing") : r.actuator ? "no subscriber in world" : "not published by world"}`}
              >
                <span className={`ui-dot ${topic(r.name)!.peers > 0 ? "ui-dot-ok" : "ui-dot-error"}`} />
              </span>
            )}
          </span>
          <span className="world-kind">{r.kind}</span>
        </div>
      ))}
    </div>
  );
}
