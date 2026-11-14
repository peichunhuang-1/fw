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
export const PROJECT = `${S}/ui/ws/ekf_nav`;
// The project folder as the Dev Containers extension names it: straight into the container.
export function inContainer(window) {
  return app([`--folder-uri=vscode-remote://dev-container+${hex(PROJECT)}/workspaces/ekf_nav`], window);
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
  await D.page.locator('.statusbar-item[id="status.host"]', { hasText: 'Dev Container: ekf_nav' }).waitFor({ timeout: 180000 });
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
