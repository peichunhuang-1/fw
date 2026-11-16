// Step 2: the banner of a project never built, the toolbar's Build, Run, the details of a block, Stop
import { S, PROJECT, inContainer, shot, quickOpen, canvas, waitRemote, dump, guarded, build, palette } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('s02c', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'example.graph.yaml');
    await D.wait(8);
    let f = await canvas(D);
    await dump(D, f, ['.banner', '.toolbar']);
    await shot(D, 's02c-a-not-built');
    console.log('built', await build(D, f));
    await D.wait(4);
    await dump(D, f, ['.banner', '.palette']);
    await D.click(f.locator('#run'));
    await D.wait(9);
    await dump(D, f, ['.banner', '.toolbar', '.box-head']);
    await D.click(f.locator('.block-name', { hasText: 'print' }));
    await D.wait(2.5);
    await shot(D, 'ui-first-run');
    await dump(D, f, ['.details']);
    console.log('terminals', await D.page.locator('.terminal-tabs-entry, .single-terminal-tab').allInnerTexts());
    await D.click(f.locator('#stop'));
    await D.wait(6);
    await dump(D, f, ['.banner', '.toolbar']);
    await shot(D, 's02c-c-stopped');
  })
};
