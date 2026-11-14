import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, quickTitle, fit, layout, dump, frameWith, palette } from './lib.mjs';
const pane = (D) => D.page.locator('.pane:has(.pane-header:has-text("fw recordings"))');
export default {
  app: inContainer(),
  run: guarded('t13', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'mission.tree.yaml');
    await D.wait(6);
    await shot(D, 't13-a-tree-control');
    let t = await frameWith(D, 'button:has-text("Data")');
    console.log('tree toolbar', (await t.locator('button, select').evaluateAll((bs) => bs.map((b) => `${b.tagName}#${b.id}:${(b.innerText || '').replace(/\n/g, '/').slice(0, 60)}`))).join(' ; '));
    await D.click(t.locator('button:has-text("Data")').first());
    await D.wait(2);
    await shot(D, 't13-b-tree-data');
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await frameWith(D, '#run');
    await D.click(f.locator('#run'));
    await D.wait(12);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await f.locator('.react-flow__node[data-id="mission"]').dblclick();
    await D.wait(6);
    await shot(D, 't13-c-tree-live');
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    await D.click(D.page.locator('.pane-header', { hasText: 'fw recordings' }));
    await D.wait(2);
    await D.click(pane(D).locator('.monaco-list-row', { hasText: 'Live' }).first());
    await D.wait(2.5);
    await D.click(pane(D).locator('.monaco-list-row', { hasText: 'nav.graph.yaml' }).first());
    await D.wait(8);
    const v = await frameWith(D, 'text=Panels');
    console.log('viewer selects', await v.locator('select').evaluateAll((ss) => ss.map((s) => `${s.id}|${[...s.options].map((o) => o.text).join(',').slice(0, 300)}`)));
    console.log('viewer buttons', await v.locator('button').allInnerTexts());
    await shot(D, 't13-d-live');
    console.log('VIEW', (await v.locator('body').innerText()).replace(/\n+/g, ' | ').slice(0, 1200));
    await D.wait(1);
  })
};
