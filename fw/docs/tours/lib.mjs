// Shared pieces of the tours.
// Where the tours work: the project they build is under ui/ws, their screenshots under ui/shots (see README.md)
export const S = process.env.FW_TOUR_WORK ?? new URL('./work', import.meta.url).pathname;
export const CODE = process.env.FW_TOUR_CODE ?? '/Applications/Visual Studio Code.app/Contents/MacOS/Code';
// A short path: a long one makes the remote extension host's socket path too long
export const PROFILE = process.env.FW_TOUR_PROFILE ?? '/tmp/fw-tour-vsc';
export function app(args, window = { width: 1440, height: 900 }) {
  return {
    kind: 'electron',
    executable: CODE,
    args: [...args, `--user-data-dir=${PROFILE}`, `--extensions-dir=${PROFILE}/ext`, '--disable-workspace-trust', '--skip-welcome', '--new-window'],
    window,
    ready: '.monaco-workbench'
  };
}
let n = 0;
export async function shot(D, name) {
  n += 1;
  const file = `${S}/ui/shots/${name}.png`;
  await D.page.screenshot({ path: file });
  return file;
}
export async function palette(D, text) {
  await D.key('Meta+Shift+P');
  await D.wait(0.4);
  await D.type(text);
  await D.wait(0.6);
  await D.key('Enter');
}

const hex = (s) => Buffer.from(s).toString('hex');
// The project a tour builds: FW_TOUR_PROJECT (diffbot_fw by default, track B of the tutorial)
export const NAME = process.env.FW_TOUR_PROJECT || 'diffbot_fw';
export const PROJECT = `${S}/ui/ws/${NAME}`;
// The project folder as the Dev Containers extension names it: straight into the container.
export function inContainer(window) {
  return app([`--folder-uri=vscode-remote://dev-container+${hex(PROJECT)}/workspaces/${NAME}`], window);
}
export async function quickOpen(D, name) {
  await D.key('Meta+P');
  await D.wait(0.4);
  await D.type(name);
  await D.wait(0.8);
  await D.key('Enter');
}
// The innermost frame of the webview whose document has the selector.
export async function frameWith(D, selector, timeout = 20000) {
  const end = Date.now() + timeout;
  for (;;) {
    for (const f of D.page.frames()) {
      try { if (await f.locator(selector).count()) return f; } catch {}
    }
    if (Date.now() > end) throw new Error(`no frame has ${selector}`);
    await D.page.waitForTimeout(300);
  }
}
export async function waitRemote(D) {
  await D.page.locator('.statusbar-item[id="status.host"]', { hasText: `Dev Container: ${NAME}` }).waitFor({ timeout: 180000 });
  await D.page.waitForTimeout(4000);
}

import fs from 'node:fs';
export async function until(D, test, timeout = 240000) {
  const end = Date.now() + timeout;
  while (!(await test())) {
    if (Date.now() > end) throw new Error('timed out waiting');
    await D.page.waitForTimeout(500);
  }
}
export const exists = (p) => fs.existsSync(p);
// The canvas frame of a graph tab.
export const canvas = (D) => frameWith(D, '.toolbar');
export async function dump(D, f, selectors) {
  for (const s of selectors) console.log(`[${s}]`, JSON.stringify(await f.locator(s).allInnerTexts()));
}

// Wraps a tour's run: a failure leaves a screenshot of where it stopped.
export function guarded(name, run) {
  return async (D) => {
    try { await run(D); } catch (e) {
      try { await D.page.screenshot({ path: `${S}/ui/shots/${name}-FAIL.png` }); } catch {}
      throw e;
    }
  };
}
export async function terminal(D, command) {
  await D.key('Control+Shift+`');
  await D.wait(2.5);
  await D.type(command);
  await D.key('Enter');
}

// One answer of a quick pick or an input box: type, let the list settle, Enter.
export async function answer(D, text, name) {
  await D.type(text);
  await D.wait(0.7);
  if (name) await shot(D, name);
  await D.key('Enter');
  await D.wait(1.2);
}
export async function quickTitle(D) {
  const t = await D.page.locator('.quick-input-widget:visible').innerText().catch(() => '(no quick input)');
  return t.split('\n').slice(0, 14).join(' | ');
}

// The wizard's "add a port" round: step, name, type (a listed ID, or other: true for "Other…").
export async function addPort(D, step, name, type, other = false) {
  await answer(D, step);
  await answer(D, name);
  if (other) { await answer(D, 'Other'); await answer(D, type); }
  else await answer(D, type);
}

// ---- canvas actions, as a person does them ----
export async function fit(D, f) {
  await f.locator('.react-flow__controls-fitview').click();
  await D.wait(0.6);
}
// Drags a palette item into a box; a box that does not exist yet is asked for when dropped on empty canvas.
export async function addBlock(D, f, item, box, name, emptySpot = [1250, 760]) {
  const src = f.locator(`.palette-item[data-item="${item}"]`);
  await src.scrollIntoViewIfNeeded();
  const target = f.locator(`[data-box="${box}"]`);
  const before = await f.locator('.react-flow__node-block').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  if (await target.count()) await D.drag(src, target.locator('.box-head'));
  else {
    await D.drag(src, emptySpot);
    await D.wait(1);
    await answer(D, box);
  }
  await D.wait(1.2);
  const after = await f.locator('.react-flow__node-block').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  const made = after.find((id) => !before.includes(id));
  if (!made) { console.log(`!! ${item} was not added to ${box}`); return; }
  if (name && made !== name) await rename(D, f, made, name);
}
export async function rename(D, f, from, to) {
  await f.locator(`.react-flow__node[data-id="${from}"] .block-name`).dblclick();
  await D.wait(0.5);
  await D.key('Meta+A');
  await D.type(to);
  await D.key('Enter');
  await D.wait(0.9);
}
export async function connect(D, f, from, to) {
  const a = f.locator(`[data-port="${from}"] .react-flow__handle`);
  const b = f.locator(`[data-port="${to}"] .react-flow__handle`);
  if (!(await a.count()) || !(await b.count())) { console.log(`!! no port for ${from} -> ${to}`); return; }
  await D.drag(a, b);
  await D.wait(0.9);
}
export async function connectUri(D, f, port, uri) {
  await f.locator(`[data-port="${port}"]`).click({ button: 'right' });
  await D.wait(0.8);
  const item = D.page.locator('.context-view .action-label', { hasText: 'Connect a URI' });
  if (!(await item.count())) { console.log(`!! no context menu on ${port}`); await D.key('Escape'); return; }
  await D.click(item);
  await D.wait(0.8);
  // With URIs on the canvas already, a list of them comes first: one of them, or New URI… and then the text
  const rows = await D.page.locator('.quick-input-widget:visible .monaco-list-row').allInnerTexts();
  if (rows.length > 0 && !rows.includes(uri)) await answer(D, 'New URI');
  await answer(D, uri);
}
export const blocksOf = (f) => f.locator('.react-flow__node-block').evaluateAll((ns) => ns.map((n) => n.dataset.id));
export const problems = async (f) => (await f.locator('.badge').evaluateAll((ns) => ns.map((n) => n.title)));

// One editor group with one file: what a person gets by closing the tabs left from last time.
export async function only(D, file) {
  await palette(D, 'File: Save All Files');
  await D.wait(0.8);
  await palette(D, 'View: Close All Editors');
  await D.wait(1);
  await palette(D, 'View: Single Column Editor Layout');
  await D.wait(0.6);
  await palette(D, 'View: Close Panel');
  await D.wait(0.6);
  await quickOpen(D, file);
  await D.wait(5);
}

// An end of an edge: block.port, or a bare node name (a resource).
function end(f, name) {
  return name.includes('.') ? f.locator(`[data-port="${name}"] .react-flow__handle`) : f.locator(`.react-flow__node[data-id="${name}"] .react-flow__handle`).first();
}
export async function wire(D, f, from, to) {
  const a = end(f, from), b = end(f, to);
  if (!(await a.count()) || !(await b.count())) { console.log(`!! no end for ${from} -> ${to}`); return; }
  await a.scrollIntoViewIfNeeded().catch(() => {});
  await D.drag(a, b);
  await D.wait(0.8);
}
export async function addNode(D, f, item, box, name) {
  const src = f.locator(`.palette-item[data-item="${item}"]`);
  await src.scrollIntoViewIfNeeded();
  const before = await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  await D.drag(src, f.locator(`[data-box="${box}"] .box-head`));
  await D.wait(1.2);
  console.log(`after dropping ${item}:`, await quickTitle(D));
  if ((await quickTitle(D)) !== '(no quick input)') { await answer(D, name); await D.wait(1); console.log('  then:', await quickTitle(D)); }
  const after = await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  console.log('  new nodes:', after.filter((id) => !before.includes(id)));
}
export async function layout(D, f) {
  await f.locator('button:has-text("Auto layout")').first().click();
  await D.wait(1.5);
  await fit(D, f);
}

export async function moveTo(D, f, node, box) {
  await D.drag(f.locator(`.react-flow__node[data-id="${node}"] .block-type`).first(), f.locator(`[data-box="${box}"] .box-head`));
  await D.wait(1);
}
export const boxOf = (f) => f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => `${n.dataset.id}@${n.dataset.parentid ?? ''}`));

// ---- New block…, as the example tutorial answers it ----
// kind: algorithm | driver | tree | parameters | type (the graph tab); f is the tab's frame
export async function newBlock(D, f, kind, name) {
  await D.click(f.locator('#new-block'));
  await D.wait(1.5);
  await answer(D, kind);
  await answer(D, name);
  await D.wait(1.2);
}
// fields: [name, type, default] with '' for no default
export async function newStruct(D, f, kind, name, fields) {
  await newBlock(D, f, kind, name);
  for (const [n, type, value] of fields) {
    await answer(D, 'Add a field');
    await answer(D, n);
    await answer(D, type);
    await answer(D, value);
  }
  await answer(D, 'Done');
  await D.wait(2.5);
}
// A type from the list: what the first row is once the ID is typed, so a wrong pick shows in the log
export async function pickType(D, type, other = false) {
  if (other) { await answer(D, 'Other'); await answer(D, type); return; }
  await D.type(type);
  await D.wait(0.8);
  const first = await D.page.locator('.quick-input-widget:visible .monaco-list-row').first().innerText().catch(() => '');
  if (!first.replace(/\n/g, ' ').startsWith(type)) console.log(`!! type ${type}: the first row is "${first.replace(/\n/g, ' | ')}"`);
  await D.key('Enter');
  await D.wait(1.2);
}
export async function port(D, step, name, type, other = false) {
  await answer(D, step);
  await answer(D, name);
  await pickType(D, type, other);
}
export async function params(D, type) {
  await answer(D, 'Add parameters');
  await pickType(D, type);
}
export const toasts = (D) => D.page.locator('.notification-toast').allInnerTexts();
export async function clearToasts(D) {
  await palette(D, 'Notifications: Clear All Notifications');
  await D.wait(0.6);
}
// The toolbar's Build, until its progress notification is gone; the banners say whether it built
export async function build(D, f) {
  await D.click(f.locator('#build'));
  await D.wait(3);
  await D.skip(async () => {
    for (let i = 0; i < 900; i++) {
      if (!(await toasts(D)).join(' ').includes('Building')) break;
      await D.page.waitForTimeout(1000);
    }
  });
  await D.wait(4);
  const banners = await f.locator('.banner').allInnerTexts();
  if (banners.length) console.log('!! after Build:', banners);
  return banners.length === 0;
}
export const paletteItems = (f) => f.locator('.palette-item').evaluateAll((ns) => ns.map((n) => n.dataset.item));
export async function openGraph(D, name = 'nav.graph.yaml') {
  await quickOpen(D, name);
  await D.wait(5);
  return canvas(D);
}

// The hand-written part between two UI passages (code.py): what the tutorial tells the reader to type
import { execFileSync } from 'node:child_process';
export function code(stage) {
  console.log(execFileSync('python3', [new URL('./code.py', import.meta.url).pathname, stage, PROJECT], { encoding: 'utf8' }).trim());
}
// Selects a block and says how long its details took to show
export async function details(D, f, block) {
  const t0 = Date.now();
  await f.locator(`.react-flow__node[data-id="${block}"] .block-type`).click();
  await f.locator('#details').waitFor({ timeout: 30000 });
  const ms = Date.now() - t0;
  if (ms > 1500) console.log(`!! the details of ${block} took ${ms} ms`);
  await D.wait(1.5);
  return (await f.locator('#details').innerText()).replace(/\n/g, ' | ');
}

// A palette item dropped into a box, or on empty canvas for a box that is not there yet (New box… and its name), then
// what a ROS boundary block asks (asks), then the name typed into the field the new block opens with
export async function drop(D, f, item, box, name, { asks = [], spot = null } = {}) {
  const src = f.locator(`.palette-item[data-item="${item}"]`);
  await src.scrollIntoViewIfNeeded();
  const before = await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  const target = f.locator(`[data-box="${box}"]`);
  if (await target.count()) await D.drag(src, target.locator('.box-head'));
  else {
    await D.drag(src, spot ?? await emptySpot(f));
    await D.wait(1);
    await answer(D, 'New box');
    await answer(D, box);
  }
  await D.wait(1);
  for (const a of asks) { console.log(`  ${item} asks: ${(await quickTitle(D)).slice(0, 90)}`); await answer(D, a); }
  await D.wait(0.8);
  if (name) { await D.type(name); await D.key('Enter'); }
  await D.wait(1.2);
  const after = await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.dataset.id));
  const made = after.filter((id) => !before.includes(id) && !id.startsWith('box:'));
  if (made.length !== 1 || (name && made[0] !== name)) console.log(`!! ${item} into ${box} as ${name}: new nodes ${JSON.stringify(made)}`);
}
// A command in the project's container, as in a terminal of the project
export function cx(command) {
  try {
    return execFileSync(new URL('./cx.sh', import.meta.url).pathname, [command], { encoding: 'utf8', timeout: 60000 }).trim();
  } catch (e) { return `FAILED: ${e.stdout ?? ''}${e.stderr ?? e.message}`; }
}
export async function save(D) {
  await D.key('Meta+S');
  await D.wait(1.5);
}

// A point of the canvas that is in no box and on no node, away from the edges (a drop near one pans the view)
export async function emptySpot(f) {
  const pane = await f.locator('.react-flow__pane').boundingBox();
  const taken = await f.locator('.react-flow__node, .react-flow__panel, .details').evaluateAll((ns) => ns.map((n) => { const r = n.getBoundingClientRect(); return [r.left, r.top, r.right, r.bottom]; }));
  const frame = await (await f.frameElement()).boundingBox();
  const free = (x, y) => taken.every(([l, t, r, b]) => x < l + frame.x - 30 || x > r + frame.x + 30 || y < t + frame.y - 30 || y > b + frame.y + 30);
  for (let y = pane.y + pane.height - 70; y > pane.y + 90; y -= 40)
    for (let x = pane.x + pane.width - 90; x > pane.x + 90; x -= 40)
      if (free(x, y)) return [x, y];
  throw new Error('no empty spot on the canvas: zoom out first');
}
