// What the explorer does on the page, and what has to hold in every state it reaches (host.ts serves the page).
import { always, eventually, now } from "@antithesishq/bombadil";
import { actions, extract, getFingerprint, registerCustomAction, weighted } from "@antithesishq/bombadil/browser";
import { clicks, hovers, inputs, reload } from "@antithesishq/bombadil/browser/defaults/actions";

export {
  noConsoleErrors,
  noHttpErrorCodes,
  noUncaughtExceptions,
  noUnhandledPromiseRejections,
} from "@antithesishq/bombadil/browser/defaults/properties";

// ---- What has to hold ----

type Host = { problems: string[]; blocks: string[] };
const hostOf = (window: Window) => (window as unknown as { fwHost?: Host }).fwHost;

const problem = extract(({ window }) => hostOf(window)?.problems[0] ?? null);
export const nothingWentWrongInTheExtension = always(() => problem.current === null);

const failed = extract(({ document }) => document.querySelector("#page-error")?.textContent ?? null);
export const thePageIsDrawn = always(() => failed.current === null);

// Every block of the file has its node, soon after the file changed
const missing = extract(({ document, window }) =>
  (hostOf(window)?.blocks ?? []).filter(
    (id) => !document.querySelector(`.react-flow__node[data-id="${CSS.escape(id)}"]`),
  ),
);
export const everyBlockIsShown = always(
  now(() => missing.current.length > 0).implies(eventually(() => missing.current.length === 0).within(5, "seconds")),
);

// ---- What it does ----

type Spot = { x: number; y: number };
// Where the mouse reaches these elements, at most 40 of them
const reach = (document: Document, selector: string) =>
  [...document.querySelectorAll(selector)]
    .flatMap((e) => {
      const r = e.getBoundingClientRect();
      const point = { x: Math.round(r.left + r.width / 2), y: Math.round(r.top + r.height / 2) };
      const top = r.width > 0 ? document.elementFromPoint(point.x, point.y) : null;
      return top && (e.contains(top) || top.contains(e)) ? [{ fingerprint: getFingerprint(e), point }] : [];
    })
    .slice(0, 40);

const ports = extract(({ document }) => reach(document, ".react-flow__handle").map((p) => p.point));
const nodes = extract(({ document }) => reach(document, ".react-flow__node"));
const lines = extract(({ document }) => reach(document, ".react-flow__edge"));
const pane = extract(({ document }) => {
  const r = document.querySelector(".react-flow")?.getBoundingClientRect();
  return r && r.width > 100 ? { left: r.left, top: r.top, right: r.right, bottom: r.bottom } : null;
});
const typing = extract(({ document }) => /^(INPUT|TEXTAREA|SELECT)$/.test(document.activeElement?.tagName ?? ""));

const random = (below: number) => Math.floor(Math.random() * below);
const drag = (from: Spot, to: Spot) => ({ MouseDrag: { from, to, steps: 6, delayMillis: 5 } });
const some = (all: Spot[]) => all[random(all.length)];
// Somewhere on the canvas
const spot = () => {
  const p = pane.current!;
  return { x: p.left + 20 + random(p.right - p.left - 40), y: p.top + 20 + random(p.bottom - p.top - 40) };
};

// A line from port to port, right or wrong
export const connect = actions(() =>
  ports.current.length < 2 ? [] : Array.from({ length: 8 }, () => drag(some(ports.current), some(ports.current))),
);
export const moveNode = actions(() => (pane.current ? nodes.current.map((n) => drag(n.point, spot())) : []));

// What a browser does for a click with the right button is VS Code's in the extension: the nearest contexts, one over
// the other, and a menu made of them
const rightClick = registerCustomAction("rightClick", async (document, window, at: Spot) => {
  let context: Record<string, unknown> = {};
  for (let e = document.elementFromPoint(at.x, at.y); e; e = e.parentElement) {
    const own = e.getAttribute("data-vscode-context");
    if (own) context = { ...(JSON.parse(own) as Record<string, unknown>), ...context };
  }
  (window as unknown as { fwMenu(c: unknown): void }).fwMenu(context);
});
export const menus = actions(() =>
  [...ports.current, ...nodes.current.map((n) => n.point)].map((at) => rightClick(at)),
);

// From the palette onto the canvas: the browser's own drag and drop
const dropFromPalette = registerCustomAction("dropFromPalette", async (document, _window, n: number, at: Spot) => {
  const items = document.querySelectorAll(".palette-item");
  const item = items[n % items.length];
  if (!item) return;
  const dataTransfer = new DataTransfer();
  item.dispatchEvent(new DragEvent("dragstart", { bubbles: true, dataTransfer }));
  const target = document.elementFromPoint(at.x, at.y);
  for (const type of ["dragover", "drop"])
    target?.dispatchEvent(
      new DragEvent(type, { bubbles: true, cancelable: true, clientX: at.x, clientY: at.y, dataTransfer }),
    );
});
export const drops = actions(() =>
  pane.current ? Array.from({ length: 5 }, () => dropFromPalette(random(1000), spot())) : [],
);

// VS Code's keys, which never reach the page: undo, redo, save
const key = registerCustomAction("key", async (_document, window, name: string) => {
  (window as unknown as { fwKey(k: string): void }).fwKey(name);
});
export const keys = actions(() => ["undo", "undo", "undo", "redo", "redo", "save"].map((k) => key(k)));

const DELETE = 46;
const ESCAPE = 27;
export const remove = weighted([
  [3, { PressKey: { code: DELETE } }],
  [1, { PressKey: { code: ESCAPE } }],
]).when(() => !typing.current);

export const pick = actions(() => [...nodes.current, ...lines.current].map((Click) => ({ Click })));
export const open = actions(() => nodes.current.map((DoubleClick) => ({ DoubleClick })));

// Not `scroll`: over it chrome-headless-shell now and then never draws another frame, and the run ends there
export const usual = weighted([
  [40, clicks],
  [30, inputs],
  [5, hovers],
  [1, reload],
]);
