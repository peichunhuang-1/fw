import { S, inContainer, shot, waitRemote, guarded, frameWith, palette } from './lib.mjs';
const pane = (D) => D.page.locator('.pane:has(.pane-header:has-text("fw recordings"))');
export default {
  app: inContainer(),
  run: guarded('t21', async (D) => {
    await D.skip(() => waitRemote(D));
    await D.click(D.page.locator('.pane-header', { hasText: 'fw recordings' }));
    await D.wait(3);
    await pane(D).locator('.monaco-list-row').first().locator('.label-name').click();
    await D.wait(8);
    const v = await frameWith(D, '#add-topic');
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1.5);
    console.log('panels at start', await v.locator('.panel').evaluateAll((ps) => ps.map((p) => `${p.dataset.kind}:${p.querySelector('.panel-title')?.innerText}`)));
    for (let k = 0; k < 40; k++) { await v.locator('[data-act="next"]').click(); await D.page.waitForTimeout(60); }
    await D.wait(1.5);
    console.log('time', await v.locator('.time').innerText());
    if (!(await v.locator('.panel[data-kind="message"]').count())) { await D.click(v.locator('.panel-bar [data-add="message"]').first()); await D.wait(2); }
    console.log('fields', await v.locator('.node').evaluateAll((ns) => ns.map((n) => `${n.dataset.field}${n.querySelector(':scope > .row .plot-btn') ? '*' : ''}`)));
    console.log('caption', await v.locator('.message .caption').allInnerTexts());
    const plots = v.locator('.plot-btn');
    const n = await plots.count();
    console.log('plot buttons', n);
    if (n) {
      await plots.first().scrollIntoViewIfNeeded();
      await D.click(plots.first());
      await D.wait(3);
      if (n > 1) {
        await D.click(v.locator('.plot-btn').nth(1)); await D.wait(0.8);
        console.log('plot menu', await v.locator('.plot-menu').allInnerTexts());
        await shot(D, 't21-a-plot-menu');
        const into = v.locator('[data-act="plot-into"]').first();
        if (await into.count()) { await D.click(into); await D.wait(3); }
      }
    }
    console.log('panels', await v.locator('.panel').evaluateAll((ps) => ps.map((p) => `${p.dataset.kind}:${p.querySelector('.panel-title')?.innerText}`)));
    console.log('legend', await v.locator('.legend').allInnerTexts());
    await v.locator('.panel-area').scrollIntoViewIfNeeded();
    await D.wait(1);
    await shot(D, 't21-b-panels');
    const pl = v.locator('.panel[data-kind="plot"]').first();
    if (await pl.count()) { await pl.scrollIntoViewIfNeeded(); await D.wait(1); await shot(D, 't21-c-plot'); }
    const cl = v.locator('.panel[data-kind="cloud"]').first();
    if (await cl.count()) { await cl.scrollIntoViewIfNeeded(); await D.wait(2); await shot(D, 't21-d-cloud'); console.log('cloud', (await cl.innerText()).replace(/\n/g, ' | ').slice(0, 300)); }
    await D.click(v.locator('#save-layout'));
    await D.wait(1.5);
    console.log('layout', await v.locator('#layout-source').innerText());
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1);
  })
};
