import { S, inContainer, shot, waitRemote, quickOpen, guarded, frameWith, quickTitle, answer } from './lib.mjs';
const mid = async (l) => { const b = await l.boundingBox(); return [b.x + b.width / 2, b.y + b.height / 2]; };
export default {
  app: inContainer(),
  run: guarded('t18', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'lab.tree.yaml');
    await D.wait(6);
    const t = await frameWith(D, '#view-control');
    const cards = () => t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.dataset.node}=${n.innerText.split('\n')[0]}`));
    await t.locator('.react-flow__controls-fitview').click();
    await D.wait(1);
    console.log('cards', await cards());
    await shot(D, 't18-a-tree');
    // a leaf from the palette, between the first two children
    const [ax, ay] = await mid(t.locator('.tree-card[data-node="0"]'));
    const [bx, by] = await mid(t.locator('.tree-card[data-node="1"]'));
    const src = t.locator('.palette-item[data-item="battery_ok"]');
    await src.scrollIntoViewIfNeeded();
    const [sx, sy] = await mid(src);
    await D.page.mouse.move(sx, sy, { steps: 4 }); await D.page.mouse.down(); await D.page.mouse.move(sx + 40, sy, { steps: 4 });
    await D.page.mouse.move((ax + bx) / 2, ay, { steps: 25 });
    await D.wait(0.6);
    await shot(D, 't18-b-dropmark');
    await D.page.mouse.up();
    await D.wait(1.5);
    await t.locator('.react-flow__controls-fitview').click();
    await D.wait(1);
    console.log('after add', await cards());
    for (const c of ['0', '1', '2', '3']) console.log(c, JSON.stringify(await t.locator(`.tree-card[data-node="${c}"]`).boundingBox()));
    // drag card 1 past the right edge of the last child
    const lastId = (await cards()).filter((c) => /^\d+=/.test(c)).length - 1;
    const lb = await t.locator(`.tree-card[data-node="${lastId}"]`).boundingBox();
    const [mx, my] = await mid(t.locator('.tree-card[data-node="1"]'));
    const tx = lb.x + lb.width + 40;
    await D.page.mouse.move(mx, my, { steps: 5 });
    await D.page.mouse.down();
    for (let i = 1; i <= 40; i++) { await D.page.mouse.move(mx + (tx - mx) * i / 40, my + 3, { steps: 1 }); await D.page.waitForTimeout(25); }
    await D.wait(0.6);
    await shot(D, 't18-c-moving');
    await D.page.mouse.up();
    await D.wait(1.5);
    console.log('after move', await cards());
    await shot(D, 't18-d-moved');
    // the data view: key battery -> battery_ok's input
    await D.click(t.locator('#view-data'));
    await D.wait(2.5);
    console.log('handles', await t.locator('.react-flow__handle').evaluateAll((ns) => ns.map((n) => n.dataset.id)));
    const from = t.locator('.react-flow__handle[data-id$="key:battery-r-source"]');
    const to = t.locator('.react-flow__handle[data-id$="in:level-target"]');
    console.log('ends', await from.count(), await to.count());
    if ((await from.count()) && (await to.count())) {
      const [x, y] = await mid(from), [u, v] = await mid(to);
      await D.page.mouse.move(x, y, { steps: 5 }); await D.page.mouse.down();
      for (let i = 1; i <= 30; i++) { await D.page.mouse.move(x + (u - x) * i / 30, y + (v - y) * i / 30); await D.page.waitForTimeout(20); }
      await D.wait(0.6);
      await shot(D, 't18-e-wiring');
      console.log('hint', await t.locator('#wire-hint').allInnerTexts());
      await D.page.mouse.up();
      await D.wait(1.5);
    }
    await shot(D, 't18-f-data');
    console.log('banners', await t.locator('.banner').allInnerTexts());
    await D.key('Meta+S');
    await D.wait(1);
  })
};
