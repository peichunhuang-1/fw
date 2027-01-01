// An input whose value is not another block's output: a config file, the robot's hardware or the built-in tf_buffer gives
// it. The block editor and a graph's details mark it alike (no React, no Node or VS Code imports).

export interface InputSource {
  tag: "params" | "hardware" | "tf";
  label: string;
  from: string; // what a graph connects to it
  note: string;
}

const SOURCES: Record<InputSource["tag"], InputSource> = {
  params: {
    tag: "params",
    label: "params",
    from: "config://",
    note: "Parameters: a config file gives them (config://), not a block",
  },
  hardware: {
    tag: "hardware",
    label: "hardware",
    from: "robot://",
    note: "The robot's hardware values: only robot://<robot>/hardware gives them",
  },
  tf: {
    tag: "tf",
    label: "TF",
    from: "tf_buffer",
    note: "The transforms: the output buffer of the built-in tf_buffer block gives them",
  },
};

// struct: what the type is, when it is a FW_PARAMS or a FW_HARDWARE. type: its ID, or its C++.
export function inputSource(
  type: string | null | undefined,
  struct: "params" | "hardware" | null | undefined,
): InputSource | null {
  if (struct) return SOURCES[struct];
  return type === "fw/TfBuffer" || type === "fw::TfBuffer" ? SOURCES.tf : null;
}

// A filesystem plugin reads the files of a folder of its own: <prefix>://<file> can be connected to an input of a type
// that it gives, as a block can
export interface FilePlugin {
  prefix: string;
  types: string[];
}
export function prefixesFor(type: string | null | undefined, plugins: readonly FilePlugin[]): string[] {
  return type ? plugins.filter((p) => p.types.includes(type)).map((p) => `${p.prefix}://`) : [];
}
export const filesInWords = (prefixes: readonly string[]): string =>
  `A file can give it: ${prefixes.map((p) => `${p}<file>`).join(" or ")}`;
