// The details wait out a double-click, in the graph editor and the tree editor alike
import { useEffect, useRef, useState } from "react";

export const DOUBLE_CLICK_MS = 200;  // how long a first press waits for a second, before its details show
// px: a hand moves a little during a click, and within this it is still one. 3 was too tight for a trackpad: a click
// that slid further became a drag, which selects nothing, and its details never came.
export const CLICK_SLOP = 8;

// What may show its details: the one thing selected, unless a press on it can still become a double-click.
// The wait runs from the press, not the release, so a single click shows soon after it is let go.
// Which press is a double-click's second is the system's to say (a mousedown's detail counts the clicks, with
// the system's interval and distance): two presses of ours in a row that it does not count as one double-click
// are two single clicks, and a second one shows its details as the first would have.
// The second press of a double-click holds its details closed until it is pressed again.
// What a double-click opens nothing on (opens(id) false) waits for nothing, and so does a selection made
// without a press on it (a box, a problem's place, a view change).
// A double-click on a name renames, and opens nothing: its second press holds nothing, or the details would stay
// closed after the rename until the node is pressed once more.
export function useClickWait(onlyId: string | null, opens: (id: string) => boolean): string | null {
  const [waiting, setWaiting] = useState<string | null>(null);
  const timer = useRef<ReturnType<typeof setTimeout> | undefined>(undefined);
  const opensNow = useRef(opens);
  opensNow.current = opens;
  useEffect(() => {
    const down = (e: MouseEvent) => {
      if (e.button !== 0) return;
      const id = (e.target as Element | null)?.closest?.(".react-flow__node")?.getAttribute("data-id");
      if (!id || !opensNow.current(id)) return;
      clearTimeout(timer.current);
      timer.current = undefined;
      setWaiting(id);
      const renames = (e.target as Element).closest(".block-name, .name-input") !== null;
      if (e.detail >= 2 && !renames) return;  // the second press of a double-click: held
      timer.current = setTimeout(() => {
        timer.current = undefined;
        setWaiting(null);
      }, DOUBLE_CLICK_MS);
    };
    window.addEventListener("mousedown", down, true);
    return () => {
      window.removeEventListener("mousedown", down, true);
      clearTimeout(timer.current);
    };
  }, []);
  useEffect(() => setWaiting((w) => (w === onlyId ? w : null)), [onlyId]);  // what is held goes with its selection
  return onlyId !== null && onlyId !== waiting ? onlyId : null;
}
