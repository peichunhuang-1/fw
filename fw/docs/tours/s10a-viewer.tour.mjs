// Step 10.1: fw recordings → a session in the viewer; a message panel and a plot; Open tree; then the live panel of a run
import { inContainer, shot, waitRemote, guarded, frameWith, palette, only, canvas } from './lib.mjs';
const pane = (D) => D.page.locator('.pane:has(.pane-header:has-text("fw recordings"))');
// The fw recordings view of the Explorer, open: a click on its header closes one that is open
async function recordings(D) {
  if (!(await pane(D).locator('.monaco-list-row').count())) await D.click(D.page.locator('.pane-header', { hasText: 'fw recordings' }));
  await D.wait(3);
}
export default {
  app: inContainer(),
  run: guarded('s10a', async (D) => {
    await D.skip(() => waitRemote(D));
    await recordings(D);
    const rows = await pane(D).locator('.monaco-list-row').allInnerTexts();
    console.log('rows', rows);
    await pane(D).locator('.monaco-list-row').nth(rows.findIndex((r) => !/Live/.test(r))).locator('.label-name').click();
    await D.wait(9);
    const v = await frameWith(D, '#add-topic');
    const topics = await v.locator('#add-topic option').allInnerTexts();
    console.log('topics', topics);
    for (let k = 0; k < 30; k++) { await v.locator('[data-act="next"]').click(); await D.page.waitForTimeout(60); }
    await D.wait(1.5);
    await shot(D, 'ui-viewer-replay');
    await v.locator('#add-topic').selectOption({ index: topics.findIndex((o) => /ekf.*status/.test(o)) });
    await D.wait(0.8);
    await D.click(v.locator('[data-add="message"]').first());
    await D.wait(2.5);
    console.log('fields', await v.locator('.node').evaluateAll((ns) => ns.map((n) => `${n.dataset.field}${n.querySelector(':scope > .row .plot-btn') ? '*' : ''}`)));
    await v.locator('.plot-btn').first().scrollIntoViewIfNeeded();
    await D.click(v.locator('.plot-btn').first());
    await D.wait(3);
    await D.click(v.locator('.plot-btn').nth(1));
    await D.wait(0.8);
    const into = v.locator('[data-act="plot-into"]').first();
    if (await into.count()) { await D.click(into); await D.wait(3); } else console.log('!! no plot-into');
    console.log('panels', await v.locator('.panel').evaluateAll((ps) => ps.map((p) => `${p.dataset.kind}:${p.querySelector('.panel-title')?.innerText}`)));
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1.5);
    await v.locator('.panel-area').scrollIntoViewIfNeeded();
    await D.wait(1);
    await shot(D, 'ui-viewer-plot');
    const open = v.locator('[data-act="open-tree"]').first();
    console.log('open-tree', await open.count());
    await open.scrollIntoViewIfNeeded();
    await D.click(open);
    await D.wait(7);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    const t = await frameWith(D, '#replay-bar', 20000);
    for (let k = 0; k < 8; k++) { await D.click(t.locator('#replay-bar [data-act="next"]')); await D.wait(0.3); }
    await D.wait(1.5);
    console.log('time', await t.locator('#replay-time').innerText(), 'statuses', await t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.innerText.split('\n')[0]}:${n.dataset.status}`)));
    await shot(D, 'ui-tree-replay');
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    // Live: the graph runs
    await only(D, 'nav.graph.yaml');
    const f = await canvas(D);
    await D.click(f.locator('#run'));
    await D.wait(14);
    await palette(D, 'View: Close Panel');
    // The toolbar's Live opens the same panel as fw recordings → Live → the graph, wherever that row is in the list
    await D.click(f.locator('#open-live'));
    await D.wait(10);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    const l = await frameWith(D, 'text=Panels');
    console.log('LIVE', (await l.locator('body').innerText()).replace(/\n+/g, ' | ').slice(0, 500));
    await D.wait(4);
    await shot(D, 'ui-viewer-live');
    await only(D, 'nav.graph.yaml');
    const g = await frameWith(D, '#stop');
    await D.click(g.locator('#stop'));
    await D.wait(22);
  })
};
