// The palette: what can be dragged onto the canvas, and New block…
import { useMemo, useState } from "react";
import { Icon } from "../../../shared/icons";
import type { PaletteItem } from "../../shared/protocol";
import { canvasMiddle } from "./canvas";
import { host } from "./host";
import { PALETTE_DATA } from "./model";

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

export function Palette({ items, hint = null }: { items: PaletteItem[]; hint?: string | null }) {
  const [query, setQuery] = useState("");
  const q = query.trim().toLowerCase();
  const groups = useMemo(() => {
    const out = new Map<string, Map<string, PaletteItem[]>>();
    for (const item of items) {
      if (
        q &&
        !item.name.toLowerCase().includes(q) &&
        !item.section.toLowerCase().includes(q) &&
        !item.group.toLowerCase().includes(q)
      ) {
        continue;
      }
      const sections = out.get(item.group) ?? new Map<string, PaletteItem[]>();
      out.set(item.group, sections);
      sections.set(item.section, [...(sections.get(item.section) ?? []), item]);
    }
    return [...out];
  }, [items, q]);
  return (
    <div className="palette" id="palette">
      <button
        id="new-block"
        className="tool palette-new"
        title="Create a new block source file"
        onClick={() => host.postMessage({ type: "newBlock", at: canvasMiddle() })}
      >
        <Icon name="plus" size={14} />
        <span>New block…</span>
      </button>
      <div className="palette-search-wrap">
        <Icon name="search" size={14} className="palette-search-icon" />
        <input
          type="text"
          className="palette-search"
          id="palette-search"
          aria-label="Search blocks"
          placeholder="Search"
          value={query}
          onChange={(e) => setQuery(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === "Escape" && query) {
              setQuery("");
              e.stopPropagation();
            }
          }}
        />
        {query && (
          <button
            type="button"
            className="palette-search-clear"
            aria-label="Clear search"
            title="Clear search"
            onClick={() => setQuery("")}
          >
            <Icon name="x" size={12} />
          </button>
        )}
      </div>
      {hint && !q && (
        <div className="palette-empty" id="palette-hint">
          {hint}
          <button className="tool palette-build" onClick={() => host.postMessage({ type: "build" })}>
            Build
          </button>
        </div>
      )}
      {groups.length === 0 && q ? (
        <div className="palette-empty">No matching blocks</div>
      ) : (
        groups.map(([group, sections]) => (
          <details key={group} open>
            <summary>{group}</summary>
            {[...sections].map(([section, list]) => (
              <div key={section}>
                <div className="palette-section">{section}</div>
                {list.map((item) => (
                  <PaletteEntry key={item.name} item={item} />
                ))}
              </div>
            ))}
          </details>
        ))
      )}
    </div>
  );
}
