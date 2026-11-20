// The details wait out a double-click, in the graph editor and the tree editor alike
import { useEffect, useRef, useState } from "react";

export const DOUBLE_CLICK_MS = 200;  // how long a press waits for a double-click, before its details show
// px: a hand moves a little during a click, and within this it is still one. 3 was too tight for a trackpad: a click
// that slid further became a drag, which selects nothing, and its details never came.
export const CLICK_SLOP = 8;

// What may show its details: the one thing selected, unless a press on it can still become a double-click.
// Every press waits the same, at most DOUBLE_CLICK_MS from the press, so a single click shows soon after it is let go.
// Only a double-click that happened (the dblclick event, at the second release) holds the details closed until the
// next press: a second press the system counts as one (detail >= 2) but that ends as no double-click (it was too
// slow for this wait, it slid into a drag) shows them as a first press would. Holding on the second press itself
// left the details closed until the node was pressed once more, and that read as a click being slow (P1).
// What a double-click opens nothing on (opens(id) false) waits for nothing, and so does a selection made
// without a press on it (a box, a problem's place, a view change).
// A double-click on a name renames, and opens nothing: it holds nothing, or the details would stay closed after the
// rename until the node is pressed once more.
export function useClickWait(onlyId: string | null, opens: (id: string) => boolean): string | null {
  const [waiting, setWaiting] = useState<string | null>(null);
  const timer = useRef<ReturnType<typeof setTimeout> | undefined>(undefined);
  const opensNow = useRef(opens);
  opensNow.current = opens;
  useEffect(() => {
    const target = (e: MouseEvent) => {
      const id = (e.target as Element | null)?.closest?.(".react-flow__node")?.getAttribute("data-id");
      return id && opensNow.current(id) ? id : null;
    };
    const stop = () => {
      clearTimeout(timer.current);
      timer.current = undefined;
    };
    const down = (e: MouseEvent) => {
      if (e.button !== 0) return;
      const id = target(e);
      if (!id) return;
      stop();
      setWaiting(id);
      timer.current = setTimeout(() => {
        timer.current = undefined;
        setWaiting(null);
      }, DOUBLE_CLICK_MS);
    };
    const double = (e: MouseEvent) => {
      const id = target(e);
      if (!id || (e.target as Element).closest(".block-name, .name-input") !== null) return;
      stop();  // held: what it opened is what was asked for
      setWaiting(id);
    };
    window.addEventListener("mousedown", down, true);
    window.addEventListener("dblclick", double, true);
    return () => {
      window.removeEventListener("mousedown", down, true);
      window.removeEventListener("dblclick", double, true);
      stop();
    };
  }, []);
  useEffect(() => setWaiting((w) => (w === onlyId ? w : null)), [onlyId]);  // what is held goes with its selection
  return onlyId !== null && onlyId !== waiting ? onlyId : null;
}
