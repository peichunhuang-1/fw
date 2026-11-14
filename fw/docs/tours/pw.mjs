// Runs a tour without the recorder (no video; works with the screen locked): same director verbs, by Playwright alone.
import { _electron } from 'playwright';
import path from 'node:path';
const tour = (await import(path.resolve(process.argv[2]))).default;
const env = Object.fromEntries(Object.entries(process.env).filter(([k]) => !/^(VSCODE_|ELECTRON_)/.test(k)));
const app = await _electron.launch({ executablePath: tour.app.executable, args: tour.app.args, env });
const page = await app.firstWindow();
await page.setViewportSize(tour.app.window).catch(() => {});
await page.locator(tour.app.ready).waitFor({ timeout: 120000 });
const centre = async (t) => {
  if (Array.isArray(t)) return t;
  const loc = typeof t === 'string' ? page.locator(t) : t;
  const b = await loc.first().boundingBox();
  if (!b) throw new Error('target has no box');
  return [b.x + b.width / 2, b.y + b.height / 2];
};
const D = {
  page,
  wait: (s) => page.waitForTimeout(s * 1000),
  skip: (work) => work(),
  key: (k) => page.keyboard.press(k),
  type: (text) => page.keyboard.type(text, { delay: 25 }),
  click: async (t) => { const [x, y] = await centre(t); await page.mouse.move(x, y, { steps: 8 }); await page.mouse.click(x, y); },
  drag: async (from, to) => {
    const [x, y] = await centre(from), [u, v] = await centre(to);
    await page.mouse.move(x, y, { steps: 6 });
    await page.mouse.down();
    await page.mouse.move(x + 6, y + 6, { steps: 3 });
    await page.mouse.move(u, v, { steps: 25 });
    await page.waitForTimeout(250);
    await page.mouse.up();
  },
};
let failed = null;
try { await tour.run(D); } catch (e) { failed = e; console.log('FAILED', e.message); }
await app.close().catch(() => {});
process.exit(failed ? 1 : 0);
