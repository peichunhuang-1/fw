// The palette: what can be dragged onto the canvas, and New block…
import { useMemo } from "react";
import type { PaletteItem } from "../../shared/protocol";
import { host } from "./host";
import { PALETTE_DATA } from "./model";
import { canvasMiddle } from "./canvas";

function PaletteEntry({ item }: { item: PaletteItem }) {
  return (
    <div
      className="palette-item"
      draggable
      data-item={item.name}
      title={`Drag onto the canvas: ${item.section} ${item.name}`}
      onDragStart={(e) => {
        e.dataTransfer.setData(PALETTE_DATA, JSON.stringify(item));
        e.dataTransfer.effectAllowed = "copy";
      }}
    >
      {item.name}
    </div>
  );
}

export function Palette({ items }: { items: PaletteItem[] }) {
  const groups = useMemo(() => {
    const out = new Map<string, Map<string, PaletteItem[]>>();
    for (const item of items) {
      const sections = out.get(item.group) ?? new Map<string, PaletteItem[]>();
      out.set(item.group, sections);
      sections.set(item.section, [...(sections.get(item.section) ?? []), item]);
    }
    return [...out];
  }, [items]);
  return (
    <div className="palette" id="palette">
      <button id="new-block" className="tool palette-new" title="Write a new block's source file: it shows here once it is built" onClick={() => host.postMessage({ type: "newBlock", at: canvasMiddle() })}>New block…</button>
      {groups.map(([group, sections]) => (
        <details key={group} open>
          <summary>{group}</summary>
          {[...sections].map(([section, list]) => (
            <div key={section}>
              <div className="palette-section">{section}</div>
              {list.map((item) => <PaletteEntry key={item.name} item={item} />)}
            </div>
          ))}
        </details>
      ))}
    </div>
  );
}
