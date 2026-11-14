import { S, inContainer, shot, waitRemote, guarded, frameWith, palette } from './lib.mjs';
const pane = (D) => D.page.locator('.pane:has(.pane-header:has-text("fw recordings"))');
export default {
  app: inContainer(),
  run: guarded('t20', async (D) => {
    await D.skip(() => waitRemote(D));
    await D.click(D.page.locator('.pane-header', { hasText: 'fw recordings' }));
    await D.wait(3);
    const rows = await pane(D).locator('.monaco-list-row').allInnerTexts();
    console.log('rows', rows);
    const i = rows.findIndex((r) => !/Live/.test(r));
    await pane(D).locator('.monaco-list-row').nth(i).locator('.label-name').click();
    await D.wait(8);
    const v = await frameWith(D, '#add-topic');
    console.log('topics', await v.locator('#add-topic option').allInnerTexts());
    console.log('bar', (await v.locator('.panel-bar').innerText()).replace(/\n/g, ' | '));
    await v.locator('#add-topic').selectOption({ index: (await v.locator('#add-topic option').allInnerTexts()).findIndex((o) => /ekf.*status/.test(o)) });
    await D.wait(0.8);
    console.log('add buttons', await v.locator('[data-add]').evaluateAll((bs) => bs.map((b) => `${b.dataset.add}@${b.dataset.topic}:${b.innerText}`)));
    await D.click(v.locator('[data-add="message"]').first());
    await D.wait(2.5);
    await shot(D, 't20-a-message');
    console.log('fields', await v.locator('.node').evaluateAll((ns) => ns.map((n) => `${n.dataset.field}${n.querySelector(':scope > .row .plot-btn') ? '*' : ''}`)));
    const plot = v.locator('.plot-btn').first();
    if (await plot.count()) { await plot.scrollIntoViewIfNeeded(); await D.click(plot); await D.wait(3); }
    const second = v.locator('.plot-btn').nth(1);
    if (await second.count()) {
      await D.click(second); await D.wait(0.8);
      console.log('plot menu', await v.locator('.plot-menu').allInnerTexts());
      const into = v.locator('[data-act="plot-into"]').first();
      if (await into.count()) { await D.click(into); await D.wait(2.5); }
    }
    console.log('panels', await v.locator('.panel').evaluateAll((ps) => ps.map((p) => `${p.dataset.kind}:${p.querySelector('.panel-title')?.innerText}`)));
    // a 3D panel of the lidar
    const opts = await v.locator('#add-topic option').allInnerTexts();
    const li = opts.findIndex((o) => /lidar/.test(o));
    if (li >= 0) {
      await v.locator('#add-topic').selectOption({ index: li });
      await D.wait(0.8);
      console.log('add buttons', await v.locator('[data-add]').evaluateAll((bs) => bs.map((b) => `${b.dataset.add}:${b.innerText}`)));
      const c = v.locator('[data-add="cloud"], [data-add="3d"]').first();
      if (await c.count()) { await D.click(c); await D.wait(4); }
    }
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1.5);
    // move the cursor into the run
    for (let k = 0; k < 6; k++) { await D.click(v.locator('[data-act="next"]')); await D.wait(0.3); }
    await D.wait(2);
    await shot(D, 't20-b-panels');
    await v.locator('.panel[data-kind="plot"]').first().scrollIntoViewIfNeeded().catch(() => {});
    await D.wait(1);
    await shot(D, 't20-c-plot');
    console.log('layout', await v.locator('#layout-source').innerText(), await v.locator('#save-layout').isDisabled());
    // the tree tab that follows this replay
    const open = v.locator('[data-act="open-tree"]').first();
    console.log('open-tree', await open.count());
    if (await open.count()) {
      await open.scrollIntoViewIfNeeded();
      await D.click(open);
      await D.wait(6);
      console.log('tabs', await D.page.locator('.tab').allInnerTexts());
      const t = await frameWith(D, '#replay-bar', 15000).catch(() => null);
      if (t) {
        console.log('binding', await t.locator('#tree-binding option:checked').innerText());
        for (let k = 0; k < 5; k++) { await D.click(t.locator('#replay-bar [data-act="next"]')); await D.wait(0.4); }
        await D.wait(1.5);
        console.log('time', await t.locator('#replay-time').innerText(), 'banners', await t.locator('.banner').allInnerTexts());
        console.log('statuses', await t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.innerText.split('\n')[0]}:${n.dataset.status}`)));
        await shot(D, 't20-d-tree-replay');
        await t.locator('.palette-item').first().count().then((n) => console.log('palette items in replay', n));
      } else console.log('!! no replay bar');
    }
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1);
  })
};
