// Binding a port to the simulated world's resource on the canvas: the rules of fw check's sim
// target, from what it read (the robot's resources, the ports' .msg forms), so that a line that would not stand is not
// drawn. fw check still has the last word.
import { LOOP_ID } from "../shared/group_view";
import type { GraphBlock, GraphView, WorldResource } from "../shared/protocol";

// A block only in the world names no kind: its bindings are its outputs
export const onlyInWorld = (b: GraphBlock): boolean => b.kind === "" && Object.keys(b.sim).length > 0;

// Whether a port may be bound to the world's resource, and why not, from what fw check read
export function bindProblem(graph: GraphView, node: string, port: string, res: string): string | null {
  const [name, p] =
    node.startsWith(LOOP_ID) && port.includes(".")
      ? [port.slice(0, port.indexOf(".")), port.slice(port.indexOf(".") + 1)]
      : [node, port];
  const b = graph.blocks.find((x) => x.id === name);
  const r = graph.world?.resources?.find((x) => x.name === res);
  if (!b || !r) return null;
  // A block only in the world: its ports are its bindings, and a sensor's message is the port's type (fw check says
  // whether this fw has it); the world is not written through one
  if (onlyInWorld(b))
    return r.actuator
      ? `${res} is an actuator, which the world is written: a block only in the world has outputs only, a device's written input binds it`
      : null;
  if (b.simPorts === null)
    return b.kind === "device" || b.kind === "driver"
      ? null
      : `${name} is ${b.kind ? `${/^[aeiou]/.test(b.kind) ? "an" : "a"} ${b.kind}` : "not a device or a driver"}: only devices and drivers, which touch hardware, are swapped for the world`;
  const sp = b.simPorts.find((x) => x.port === p);
  if (!sp)
    return `${name}.${p} is not a port the world serves: ${b.kind === "device" ? "a device's outputs and written inputs" : "a driver's outputs"} bind`;
  if (sp.dir === "output" && r.actuator)
    return `${res} is an actuator, which the world is written: a device's written input binds it`;
  if (sp.dir === "input" && !r.actuator) return `${res} is a sensor, which the world sends: an output binds it`;
  const adapter = sp.cpp ? `; to bind it, register ${sp.cpp} with ${r.type} and a TypeAdapter` : "";
  if (!sp.wire) return `${name}.${p} is ${sp.type}, which has no .msg form, and ${res} is ${r.type}${adapter}`;
  if (sp.wire !== r.type)
    return `${name}.${p} is ${sp.wire}, and ${res} is ${r.type}${sp.type !== sp.wire ? adapter : ""}`;
  return null;
}

// What Run does to the running world when its mode is not the graph's (sim-protocol.md, hello): the world takes the
// mode of the graph that connects, unless another launch is in it. null: the same, or no world known
export function modeNote(graphMode: string, worldMode: string | null | undefined): string | null {
  if (!worldMode || worldMode === graphMode) return null;
  const busy = " (not while another fw launch runs in it)";
  if (graphMode === "lockstep")
    return `the world runs ${worldMode}: Run switches it to lockstep, and it starts over from step 0, as a reset${busy}`;
  if (graphMode === "realtime")
    return `the world runs ${worldMode}: Run switches it to realtime, and it goes on from where it is${busy}`;
  return null;
}

// The TypeAdapter a refused binding lacks: the port's type is one of the project's (a C++ name, not fw's) with no .msg
// form yet, so fw scaffold --kind adapter can write one to the resource's message. null: not that refusal
export function missingAdapter(
  graph: GraphView,
  node: string,
  port: string,
  res: string,
): { portType: string; msg: string } | null {
  const [name, p] =
    node.startsWith(LOOP_ID) && port.includes(".")
      ? [port.slice(0, port.indexOf(".")), port.slice(port.indexOf(".") + 1)]
      : [node, port];
  const sp = graph.blocks.find((x) => x.id === name)?.simPorts?.find((x) => x.port === p);
  const r = graph.world?.resources?.find((x) => x.name === res);
  if (!sp || !r || !sp.cpp || sp.wire || sp.type.startsWith("fw/") || bindProblem(graph, node, port, res) === null)
    return null;
  if ((sp.dir === "output") === Boolean(r.actuator)) return null; // the direction is wrong: no type makes it fit
  return { portType: sp.type, msg: r.type };
}

// A line from the robot's hardware port, or into a FW_HARDWARE input: why it would not stand.
// from_hardware: the line starts at the robot node's hardware port. A folded group's pin is its block's port.
export function hardwareProblem(graph: GraphView, node: string, port: string, fromHardware: boolean): string | null {
  const [name, input] =
    node.startsWith(LOOP_ID) && port.includes(".")
      ? [port.slice(0, port.indexOf(".")), port.slice(port.indexOf(".") + 1)]
      : [node, port];
  const b = graph.blocks.find((x) => x.id === name);
  const p = b?.inputs.find((x) => x.name === input);
  if (!b || !p) return null;
  if (fromHardware && !p.hardware)
    return `${name}.${input} is ${p.type ?? "not known"}, not hardware: the robot's hardware feeds a FW_HARDWARE input only`;
  if (!fromHardware && p.hardware)
    return `${name}.${input} is hardware (FW_HARDWARE ${p.type}): it takes only the robot's hardware; drag from the robot's hardware port`;
  if (fromHardware && graph.world?.robotName === null)
    return "the robot has no name in the graph yet: add it to robots: (Add robot…)";
  return null;
}

// The fields of a FW_HARDWARE input with no robot entry of their name, and none named in the block's hardware:, where
// the mapping they need is written
export function unmappedFields(graph: GraphView, node: string, port: string): string[] {
  const b = graph.blocks.find((x) => x.id === node);
  const p = b?.inputs.find((x) => x.name === port);
  const hw = graph.world?.hardware;
  if (!b || !p?.hardware || !hw) return [];
  return p.hardware.filter((f) => !b.hardware?.[f.key] && !hw.some((e) => e.name === f.key)).map((f) => f.key);
}

// The fix of a problem about a FW_HARDWARE field: the robot has no entry of the name the field
// reads, and fw check found one near it that would fill it. Which field: the problem names the port, its message the
// field and the name looked for. null: no such problem, or fw check has not read the field since the file changed
export function hardwareFix(
  graph: GraphView,
  p: { message: string; ports: string[] },
): { node: string; field: string; entry: string } | null {
  for (const ref of p.ports) {
    const dot = ref.indexOf(".");
    const b = graph.blocks.find((x) => x.id === ref.slice(0, dot));
    for (const f of b?.inputs.find((x) => x.name === ref.slice(dot + 1))?.hardware ?? []) {
      const now = b!.hardware?.[f.key] ?? f.key;
      const near = f.filled?.closest;
      if (!near || f.filled!.entry !== now || !p.message.includes(`has no '${now}'`)) continue;
      if (p.message.includes(`.${f.key}: robot '`) || p.message.includes(` ${f.key}: robot '`))
        return { node: b!.id, field: f.key, entry: near };
    }
  }
  return null;
}

// The resources a port may be bound to
export function bindable(graph: GraphView, block: GraphBlock, port: string): WorldResource[] {
  return (graph.world?.resources ?? []).filter((r) => bindProblem(graph, block.id, port, r.name) === null);
}
