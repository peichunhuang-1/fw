// What Connect a URI… offers for a port: the URIs that fw check would take on it, by the port's type. config:// gives and
// takes parameters, state:// and out:// keep what has a .msg form, a filesystem plugin's prefix gives the types of its
// outputs and takes those of its write ports, and a FW_HARDWARE input takes the robot's hardware alone.
import type { InputSource } from "../shared/input_source";
import { inputSource } from "../shared/input_source";
import type { Manifest } from "./manifest";

export interface UriScheme {
  prefix: string; // config://
  folder: string; // the project's folder of its files
  note: string; // what a file of it is, for the row of a new one
  files: RegExp;
  port: string | null; // a plugin's port of the type
  suffix: string; // that port as the URI names it, when the plugin has several on that side: :snapshot
}

export interface UriChoices {
  schemes: UriScheme[];
  exact: string[]; // a whole URI, there without a file
  why: string | null; // nothing fits: why
}

export interface UriPort {
  side: "in" | "out";
  type: string | null; // null: not known
  generic: boolean;
  config: boolean; // a sub-graph instance's config pin
  source: InputSource | null; // what gives the input its value, as the canvas marks it
}

const scheme = (name: string, more: Partial<UriScheme> = {}): UriScheme => ({
  prefix: `${name}://`,
  folder: name,
  note: "",
  files: /./,
  port: null,
  suffix: "",
  ...more,
});
const CONFIG = scheme("config", { note: "parameters, a .yaml file in config/", files: /\.ya?ml$/ });
const STATE = scheme("state", { note: "a value kept from one run to the next, in state/" });
const OUT = scheme("out", { note: "what a run writes, .mcap or .yaml, in out/" });

export function uriChoices(port: UriPort, manifest: Manifest | null, robot: string | null): UriChoices {
  const of = (schemes: UriScheme[], why: string | null = null, exact: string[] = []): UriChoices => ({
    schemes,
    exact,
    why: schemes.length + exact.length > 0 ? null : why,
  });
  const { type } = port;
  // A plugin's ports an output writes to are its inputs, those an input reads its outputs
  const plugins = [...(manifest?.blocks.values() ?? [])]
    .filter((b) => b.kind === "fs_plugin" && b.prefix)
    .map((b) => ({
      prefix: b.prefix!,
      ports: port.side === "in" ? b.outputs : b.inputs,
      note: `a file ${b.name} ${port.side === "in" ? "reads" : "writes"}, in ${b.prefix}/`,
    }))
    .filter((p) => p.ports.length > 0);
  const ofType = plugins.flatMap(({ prefix, ports, note }) =>
    ports
      .filter((o) => o.type === type)
      .map((o) => scheme(prefix, { note, port: o.name, suffix: ports.length > 1 ? `:${o.name}` : "" })),
  );
  if (port.config) return of([CONFIG]);
  // Of a type that is not known, or not settled, fw check says what does not fit
  if (type === null || port.generic || !manifest)
    return of([
      ...(port.side === "in" ? [CONFIG, STATE] : [OUT, STATE, CONFIG]),
      ...plugins.map((p) => scheme(p.prefix, { note: p.note })),
    ]);
  const struct = manifest.params.get(type);
  const message = manifest.wires?.has(type) ?? false;
  if (port.side === "out") {
    return of(
      [...(message ? [OUT, STATE] : []), ...(struct && !struct.hardware ? [CONFIG] : []), ...ofType],
      `out:// and state:// write types with a .msg form, and ${type} has none; no filesystem plugin writes it either`,
    );
  }
  const source = port.source ?? inputSource(type, struct ? (struct.hardware ? "hardware" : "params") : null);
  if (source?.tag === "hardware")
    return of([], `${source.note}. This graph has no robot yet: Add robot… on the robot node`, [
      ...(robot ? [`robot://${robot}/hardware`] : []),
    ]);
  if (source?.tag === "tf") return of([], source.note);
  return of(
    [...(source ? [CONFIG] : []), ...ofType, ...(message ? [STATE] : [])],
    `no file gives a ${type}: it has no .msg form for state://, and no filesystem plugin reads files into it. ` +
      "Connect a block's output",
  );
}

// Whether a URI of the graph is one of those
export const uriFits = (uri: string, c: UriChoices): boolean =>
  c.exact.includes(uri) ||
  c.schemes.some((s) => {
    if (!uri.startsWith(s.prefix)) return false;
    if (s.port === null) return true;
    const named = /:([^:]+)$/.exec(uri.slice(s.prefix.length))?.[1];
    return named === undefined ? s.suffix === "" : named === s.port;
  });

// A new file's URI as it was typed, with the plugin's port when it has to be named and was not
export function withPort(uri: string, c: UriChoices): string {
  const of = c.schemes.filter((s) => uri.startsWith(s.prefix));
  return of.length === 1 && !uri.slice(of[0]!.prefix.length).includes(":") ? uri + of[0]!.suffix : uri;
}
