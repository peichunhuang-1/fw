// The mark of an input that no block feeds (shared/input_source.ts): the same one in the block editor and in a graph's
// details
import type { InputSource } from "../shared/input_source";
import "./source_mark.css";

export function SourceMark({ source: { tag, label, from, note } }: { source: InputSource }) {
  return (
    <span className={`source-mark source-${tag}`} data-source={tag} title={note}>
      {label} <span className="source-from">{from}</span>
    </span>
  );
}
