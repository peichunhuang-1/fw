// A tree input's modes: the tree page lists them, the extension's questions ask them (tree_header.ts)

export type InputMode = "trigger" | "latest" | "sync" | "wake";
export const INPUT_MODES: { value: InputMode; label: string; description: string }[] = [
  { value: "trigger", label: "trigger", description: "each item updates the key and ticks the tree once" },
  { value: "latest", label: "latest", description: "keeps the key up to date; does not tick" },
  { value: "sync", label: "sync", description: "paired with the other sync inputs by stamp: one tick per set" },
  {
    value: "wake",
    label: "wake",
    description: "ticks as trigger does, but the tree's end does not wait for it (feedback)",
  },
];
export const isInputMode = (m: string | null): m is InputMode => INPUT_MODES.some((c) => c.value === m);
// A trigger or wake input needs its queue (the framework does not choose how many may wait)
export const queued = (mode: string | null) => mode === "trigger" || mode === "wake";
