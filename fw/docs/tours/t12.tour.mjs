import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, quickTitle, fit, layout, dump, frameWith } from './lib.mjs';
const rows = (D) => D.page.locator('.pane:has(.pane-header:has-text("fw recordings")) .monaco-list-row').allInnerTexts();
export default {
  app: inContainer(),
  run: guarded('t12', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await layout(D, f);
    await D.click(f.locator('#run'));
    await D.wait(14);
    await fit(D, f);
    await shot(D, 't12-a-running');
    await dump(D, f, ['.toolbar', '.banner', '.box-head']);
    await f.locator('.react-flow__node[data-id="ekf"] .block-type').click();
    await D.wait(2);
    await shot(D, 't12-b-details');
    await dump(D, f, ['.details']);
    console.log('toolbar buttons', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}:${b.title}`)));
    // the viewer's side: Explorer > fw recordings
    await D.click(D.page.locator('.pane-header', { hasText: 'fw recordings' }));
    await D.wait(2.5);
    console.log('rows', await rows(D));
    await shot(D, 't12-c-recordings');
    const live = D.page.locator('.pane:has(.pane-header:has-text("fw recordings")) .monaco-list-row', { hasText: 'Live' });
    if (await live.count()) { await D.click(live.first()); await D.wait(2.5); console.log('rows after Live', await rows(D)); }
    const g = D.page.locator('.pane:has(.pane-header:has-text("fw recordings")) .monaco-list-row', { hasText: 'nav' }).first();
    if (await g.count()) { await D.click(g); await D.wait(8); }
    await shot(D, 't12-d-live');
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    for (const fr of D.page.frames()) {
      const t = await fr.locator('body').innerText().catch(() => '');
      if (t && fr.url().includes('fake.html')) console.log('FRAME', t.replace(/\n+/g, ' | ').slice(0, 1500));
    }
    await D.wait(2);
  })
};
