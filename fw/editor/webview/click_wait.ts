// The details and a double-click, in the graph editor and the tree editor alike
import { useEffect, useRef, useState } from "react";

// px: a hand moves a little during a click, and within this it is still one. 3 was too tight for a trackpad: a click
// that slid further became a drag, which selects nothing, and its details never came.
export const CLICK_SLOP = 8;

// What may show its details: the one thing selected, at once, unless a double-click opened something from it.
// A click never waits. It used to wait 200 ms after its release in case a second click came, but only on what a
// double-click opens (a block with a source, a tree, a SubTree): the same click showed its details at once on one
// block and late on the next, and a click on a block already shown at once again, and that read as the editor being
// slow at random. A double-click that happened (the dblclick event, at the second release) holds the details closed
// until the next press: what it opened, in its own tab, is what was asked for. The first click of it shows them for
// that moment, which costs less than every click waiting.
// A double-click on what opens nothing (opens(id) false), or on a name (it renames), holds nothing.
export function useClickWait(onlyId: string | null, opens: (id: string) => boolean): string | null {
  const [held, setHeld] = useState<string | null>(null);
  const opensNow = useRef(opens);
  opensNow.current = opens;
  useEffect(() => {
    const down = (e: MouseEvent) => {
      if (e.button === 0) setHeld(null);  // a press asks again
    };
    const double = (e: MouseEvent) => {
      const at = e.target as Element | null;
      const id = at?.closest?.(".react-flow__node")?.getAttribute("data-id");
      if (!id || !opensNow.current(id) || at?.closest(".block-name, .name-input")) return;
      setHeld(id);
    };
    window.addEventListener("mousedown", down, true);
    window.addEventListener("dblclick", double, true);
    return () => {
      window.removeEventListener("mousedown", down, true);
      window.removeEventListener("dblclick", double, true);
    };
  }, []);
  useEffect(() => setHeld((h) => (h === onlyId ? h : null)), [onlyId]);  // what is held goes with its selection
  return onlyId !== null && onlyId !== held ? onlyId : null;
}
