// The details of what is selected, under the bar that folds them, in the graph editor and the tree editor alike. A page
// opens with them folded: a click then selects without covering the canvas, and the bar names what is selected. Opened
// once, they stay open for what is selected next.
import type { ReactNode } from "react";
import { Icon } from "../../shared/icons";

export function DetailsFold({
  name,
  folded,
  fold,
  children,
}: {
  name: string;
  folded: boolean;
  fold: (folded: boolean) => void;
  children: ReactNode;
}) {
  return (
    <div className={`details-stack${folded ? " details-folded" : ""}`}>
      <button
        id="details-toggle"
        className="details-toggle"
        aria-expanded={!folded}
        title={folded ? "Show the details" : "Hide the details: what is selected stays selected"}
        onClick={() => fold(!folded)}
      >
        <Icon name={folded ? "chevronRight" : "chevronDown"} size={14} className="details-toggle-mark" />
        <span className="details-toggle-label">{folded ? "Details" : "Hide details"}</span>
        {folded && <span className="details-toggle-name">{name}</span>}
      </button>
      {!folded && children}
    </div>
  );
}
