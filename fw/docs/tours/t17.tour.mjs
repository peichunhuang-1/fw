import { S, inContainer, shot, waitRemote, quickOpen, guarded, frameWith, quickTitle, answer } from './lib.mjs';
const mid = async (l) => { const b = await l.boundingBox(); return [b.x + b.width / 2, b.y + b.height / 2]; };
export default {
  app: inContainer(),
  run: guarded('t17', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'lab.tree.yaml');
    await D.wait(6);
    const t = await frameWith(D, '#view-control');
    const cards = () => t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.dataset.node}=${n.innerText.split('\n')[0]}`));
    console.log('cards', await cards());
    // palette: a Fallback between the root's children
    const [ax, ay] = await mid(t.locator('.tree-card[data-node="0"]'));
    const [bx, by] = await mid(t.locator('.tree-card[data-node="1"]'));
    const src = t.locator('.palette-item[data-item="AlwaysSuccess"]');
    await src.scrollIntoViewIfNeeded();
    await D.drag(src, [(ax + bx) / 2, (ay + by) / 2]);
    await D.wait(1.5);
    console.log('after add', await cards());
    // drag the new card to the far left: before next_goal
    const first = await t.locator('.tree-card[data-node="0"]').boundingBox();
    const [mx, my] = await mid(t.locator('.tree-card[data-node="1"]'));
    await D.page.mouse.move(mx, my, { steps: 5 });
    await D.page.mouse.down();
    for (let i = 1; i <= 40; i++) { await D.page.mouse.move(mx + (first.x - 60 - mx) * i / 40, my + 4, { steps: 1 }); await D.page.waitForTimeout(20); }
    await D.wait(0.5);
    await shot(D, 't17-a-moving');
    await D.page.mouse.up();
    await D.wait(1.5);
    console.log('after move', await cards());
    await shot(D, 't17-b-moved');
    // + input: latest
    await D.click(t.locator('.tree-toolbar .add-input'));
    await D.wait(1.2);
    await answer(D, 'battery');
    await answer(D, 'fw/float64');
    await shot(D, 't17-c-mode');
    await answer(D, 'latest');
    for (let i = 0; i < 3 && (await quickTitle(D)) !== '(no quick input)'; i++) { console.log('input asks', await quickTitle(D)); await D.key('Enter'); await D.wait(1.2); }
    await D.click(t.locator('.tree-toolbar .add-output'));
    await D.wait(1.2);
    await answer(D, 'done');
    await answer(D, 'fw/bool');
    for (let i = 0; i < 3 && (await quickTitle(D)) !== '(no quick input)'; i++) { console.log('output asks', await quickTitle(D)); await D.key('Enter'); await D.wait(1.2); }
    console.log('banners', await t.locator('.banner').allInnerTexts());
    await shot(D, 't17-d-ports');
    // data view: the new input key into next_goal's ... a wire from key pose to GoTo.goal
    await D.click(t.locator('#view-data'));
    await D.wait(2.5);
    console.log('keys', await t.locator('.data-key').evaluateAll((ns) => ns.map((n) => `${n.dataset.key}|${n.className}`)));
    await shot(D, 't17-e-data');
    const from = t.locator('.react-flow__handle[data-id$="key:battery-r-source"]');
    const to = t.locator('.react-flow__handle[data-id$="in:goal-target"]');
    console.log('ends', await from.count(), await to.count());
    if ((await from.count()) && (await to.count())) {
      const [x, y] = await mid(from), [u, v] = await mid(to);
      await D.page.mouse.move(x, y, { steps: 5 }); await D.page.mouse.down();
      await D.page.mouse.move((x + u) / 2, (y + v) / 2, { steps: 15 });
      await D.wait(0.4);
      await D.page.mouse.move(u, v, { steps: 15 });
      await D.wait(0.6);
      await shot(D, 't17-f-wire-hint');
      console.log('hint', await t.locator('#wire-hint').allInnerTexts());
      await D.page.mouse.up();
      await D.wait(1.5);
    }
    // a wire of fitting types: key pose is already on GoTo.pose; wp -> next_goal.index exists. cmd key <- GoTo.cmd exists.
    // select a key: its panel
    await D.click(t.locator('.data-key[data-key="battery"]'));
    await D.wait(1.2);
    await shot(D, 't17-g-key');
    console.log('key details', (await t.locator('#key-details').allInnerTexts()).join('').replace(/\n/g, ' | '));
    console.log('banners', await t.locator('.banner').allInnerTexts());
    await D.key('Meta+S');
    await D.wait(1);
  })
};
