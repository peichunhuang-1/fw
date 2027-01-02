// Lets the tests look at the real page. The page only listens when the extension runs in test mode.
import type { LinePoint, Probe } from "../shared/protocol";

type Point = { x: number; y: number };
const middle = (e: Element) => {
  const r = e.getBoundingClientRect();
  return { x: r.left + r.width / 2, y: r.top + r.height / 2 };
};

function mouse(type: string, at: Point, target: EventTarget, buttons = 1) {
  target.dispatchEvent(
    new MouseEvent(type, {
      bubbles: true,
      cancelable: true,
      view: window,
      clientX: at.x,
      clientY: at.y,
      button: 0,
      buttons,
    }),
  );
}

const frame = () => new Promise((r) => requestAnimationFrame(r));

// A press where it is: detail counts the clicks, as the system does (2 for a double-click's second press)
function press(target: Element, detail: number, at = middle(target)) {
  const options = { bubbles: true, cancelable: true, view: window, clientX: at.x, clientY: at.y, button: 0, detail };
  target.dispatchEvent(new MouseEvent("mousedown", { ...options, buttons: 1 }));
  target.dispatchEvent(new MouseEvent("mouseup", { ...options, buttons: 0 }));
}

// As a hand moves it there: React tells what the mouse goes onto and leaves by the element it comes from
let mouseOn: Element | null = null;
function moveTo(at: Point): Element | null {
  const from = mouseOn?.isConnected ? mouseOn : null;
  const on = document.elementFromPoint(at.x, at.y);
  const options = { bubbles: true, cancelable: true, view: window, clientX: at.x, clientY: at.y };
  if (from !== on) {
    from?.dispatchEvent(new MouseEvent("mouseout", { ...options, relatedTarget: on }));
    on?.dispatchEvent(new MouseEvent("mouseover", { ...options, relatedTarget: from }));
  }
  on?.dispatchEvent(new MouseEvent("mousemove", options));
  return (mouseOn = on);
}

const LINE_STEPS = 60;
function linePoints(line: Element): LinePoint[] {
  const path = line.querySelector<SVGPathElement>(".react-flow__edge-path")!;
  const toPage = path.getScreenCTM()!;
  return Array.from({ length: LINE_STEPS + 1 }, (_, i) => {
    const { x, y } = path.getPointAtLength((path.getTotalLength() * i) / LINE_STEPS).matrixTransform(toPage);
    const on = document.elementFromPoint(x, y)?.closest(".react-flow__edge")?.getAttribute("data-id") ?? null;
    return { x, y, on };
  });
}

// What React Flow listens to: down on the element, moves and up where the mouse is
async function drag(from: Element, to: Point) {
  const start = middle(from);
  mouse("mousedown", start, from);
  await frame();
  const steps = 5;
  for (let i = 1; i <= steps; i++) {
    const at = { x: start.x + ((to.x - start.x) * i) / steps, y: start.y + ((to.y - start.y) * i) / steps };
    mouse("mousemove", at, document.elementFromPoint(at.x, at.y) ?? document);
    await frame();
  }
  mouse("mouseup", to, document.elementFromPoint(to.x, to.y) ?? document, 0);
  await frame();
}

async function paletteDrop(item: Element, x: number, y: number) {
  const pane = document.querySelector(".react-flow")!;
  const data = new DataTransfer();
  const at = { clientX: x, clientY: y, bubbles: true, cancelable: true, dataTransfer: data };
  item.dispatchEvent(new DragEvent("dragstart", { ...at, clientX: 0, clientY: 0 }));
  pane.dispatchEvent(new DragEvent("dragover", at));
  pane.dispatchEvent(new DragEvent("drop", at));
  item.dispatchEvent(new DragEvent("dragend", at));
  await frame();
}

export async function answerProbe(probe: Probe): Promise<unknown> {
  if (probe.action === "breakPolicy") {
    const style = document.createElement("style");
    style.textContent = "body { margin: 0; }";
    document.head.appendChild(style);
    return true;
  }
  if (probe.action === "key") {
    for (const type of ["keydown", "keyup"]) {
      document.dispatchEvent(new KeyboardEvent(type, { key: probe.key, code: probe.key, bubbles: true }));
      await frame(); // a key held for no time at all is not seen as pressed
    }
    return true;
  }
  if (probe.action === "drag") {
    const from = document.querySelector(probe.from);
    const to = document.querySelector(probe.to);
    if (!from || !to) return false;
    await drag(from, middle(to));
    return true;
  }
  if (probe.action === "dragBy") {
    const from = document.querySelector(probe.from);
    if (!from) return false;
    const m = middle(from);
    await drag(from, { x: m.x + probe.dx, y: m.y + probe.dy });
    return true;
  }
  if (probe.action === "paletteDrop") {
    const item = document.querySelector(probe.item);
    if (!item) return false;
    const box = document.querySelector(".react-flow")!.getBoundingClientRect();
    await paletteDrop(item, box.left + probe.dx, box.top + probe.dy);
    return true;
  }
  if (probe.action === "paletteDropOn") {
    const item = document.querySelector(probe.item);
    const on = document.querySelector(probe.on);
    if (!item || !on) return false;
    const m = middle(on);
    await paletteDrop(item, m.x, m.y);
    return true;
  }
  if (probe.action === "mouse") {
    const on = moveTo(probe);
    if (on && probe.click) {
      press(on, 1, probe);
      const at = { clientX: probe.x, clientY: probe.y };
      on.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, view: window, detail: 1, ...at }));
    }
    return on !== null;
  }
  if (probe.action === "lines") {
    const lines = document.querySelectorAll(".react-flow__edge:not(.edge-lit):not(.edge-raised)");
    return Object.fromEntries(Array.from(lines, (line) => [line.getAttribute("data-id"), linePoints(line)]));
  }
  const all = document.querySelectorAll<HTMLElement>(probe.selector);
  const first = all[0];
  switch (probe.action) {
    case "count":
      return all.length;
    case "text":
      return first?.textContent ?? null;
    case "texts":
      return Array.from(all, (e) => e.textContent);
    case "style":
      return first ? getComputedStyle(first).getPropertyValue(probe.property) : null;
    case "attr":
      return first?.getAttribute(probe.name) ?? null;
    case "attrs":
      return Array.from(all, (e) => e.getAttribute(probe.name));
    case "value":
      return first && "value" in first ? first.value : null;
    case "rect": {
      const r = first?.getBoundingClientRect();
      return r ? { x: r.left, y: r.top, width: r.width, height: r.height } : null;
    }
    case "hover":
      first?.dispatchEvent(new MouseEvent("mouseenter", { bubbles: true, view: window }));
      first?.dispatchEvent(new MouseEvent("mouseover", { bubbles: true, view: window }));
      return first !== undefined;
    case "unhover":
      first?.dispatchEvent(new MouseEvent("mouseout", { bubbles: true, view: window, relatedTarget: document.body }));
      first?.dispatchEvent(new MouseEvent("mouseleave", { bubbles: true, view: window, relatedTarget: document.body }));
      return first !== undefined;
    case "width":
      return first?.getBoundingClientRect().width ?? null;
    case "onCanvas": {
      const pane = document.querySelector(".react-flow")?.getBoundingClientRect();
      const r = first?.getBoundingClientRect();
      return (
        !!pane && !!r && r.left >= pane.left && r.top >= pane.top && r.right <= pane.right && r.bottom <= pane.bottom
      );
    }
    case "click": // a press and its release come first, as a hand makes them: the details' wait counts from the release
      if (first) press(first, 1);
      first?.dispatchEvent(new MouseEvent("click", { bubbles: true, view: window, detail: 1 })); // an edge is SVG, with no click()
      return first !== undefined;
    case "clickAt": {
      if (!first) return null;
      const at = middle(first);
      const top = document.elementFromPoint(at.x, at.y);
      if (!top) return null;
      press(top, 1);
      top.dispatchEvent(
        new MouseEvent("click", { bubbles: true, view: window, detail: 1, clientX: at.x, clientY: at.y }),
      );
      return first === top || first.contains(top)
        ? "itself"
        : `${top.tagName.toLowerCase()}.${String(top.getAttribute("class") ?? "")
            .split(" ")
            .join(".")}`;
    }
    case "dblclick": // the second press of one, a frame before the double-click
      if (first) press(first, 2);
      await frame();
      first?.dispatchEvent(new MouseEvent("click", { bubbles: true, view: window, detail: 2 }));
      // After the answer: what a double-click opens may put this tab behind, and a tab behind answers nothing
      setTimeout(() => first?.dispatchEvent(new MouseEvent("dblclick", { bubbles: true, detail: 2 })));
      return first !== undefined;
    case "type": {
      const input = first as HTMLInputElement | HTMLTextAreaElement | undefined;
      if (!input) return false;
      // As typing is: past React's own record of the value, which would else take it for no change
      Object.getOwnPropertyDescriptor(Object.getPrototypeOf(input), "value")!.set!.call(input, probe.text);
      input.dispatchEvent(new Event("input", { bubbles: true }));
      // Told as left: blur() tells nothing in a window that the system has not given focus
      if (probe.end === "blur") input.dispatchEvent(new FocusEvent("focusout", { bubbles: true }));
      else input.dispatchEvent(new KeyboardEvent("keydown", { key: probe.end, bubbles: true }));
      return true;
    }
    case "select": {
      const select = first as unknown as HTMLSelectElement | undefined;
      if (!select) return false;
      const set = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value")!.set!;
      set.call(select, probe.value);
      select.dispatchEvent(new Event("change", { bubbles: true }));
      return true;
    }
  }
}
