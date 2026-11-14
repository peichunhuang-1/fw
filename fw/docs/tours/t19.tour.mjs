import { S, inContainer, shot, waitRemote, quickOpen, guarded, frameWith } from './lib.mjs';
const mid = async (l) => { const b = await l.boundingBox(); return [b.x + b.width / 2, b.y + b.height / 2]; };
export default {
  app: inContainer(),
  run: guarded('t19', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'lab.tree.yaml');
    await D.wait(6);
    const t = await frameWith(D, '#view-control');
    const cards = () => t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.dataset.node}=${n.innerText.split('\n')[0]}`));
    await t.locator('.react-flow__controls-fitview').click();
    await D.wait(1);
    console.log('cards', await cards());
    const b2 = await t.locator('.tree-card[data-node="2"]').boundingBox();
    const b3 = await t.locator('.tree-card[data-node="3"]').boundingBox();
    const [mx, my] = await mid(t.locator('.tree-card[data-node="0"]'));
    const tx = (b2.x + b2.width + b3.x) / 2;
    await D.page.mouse.move(mx, my, { steps: 5 });
    await D.page.mouse.down();
    for (let i = 1; i <= 40; i++) { await D.page.mouse.move(mx + (tx - mx) * i / 40, my + 3, { steps: 1 }); await D.page.waitForTimeout(25); }
    await D.wait(0.6);
    await shot(D, 't19-a-moving');
    await D.page.mouse.up();
    await D.wait(1.5);
    console.log('after move', await cards());
    await shot(D, 't19-b-moved');
    await D.key('Meta+Z');
    await D.wait(1.5);
    console.log('after undo', await cards());
    await D.key('Meta+S');
    await D.wait(1);
  })
};
