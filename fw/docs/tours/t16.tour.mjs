import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, fit, dump, terminal, palette, frameWith, quickTitle, answer } from './lib.mjs';
const mid = async (l) => { const b = await l.boundingBox(); return [b.x + b.width / 2, b.y + b.height / 2]; };
export default {
  app: inContainer(),
  run: guarded('t16', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    if (await f.locator('#run').count()) await D.click(f.locator('#run'));
    console.log('files', await f.locator('.params-file').evaluateAll((ns) => ns.map((n) => n.dataset.file)));
    await D.wait(10);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    console.log('toolbar', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`)));
    await D.click(f.locator('#params-button'));
    await D.wait(1.2);
    await D.click(f.locator('.params-file-name input').first());
    await D.wait(0.6);
    await shot(D, 't16-a-ticked');
    await D.click(f.locator('#params-commit'));
    await D.wait(2.5);
    await shot(D, 't16-b-committed');
    await dump(D, f, ['#params-result', '#params-list', '.banner']);
    const kf = f.locator('.params-file-name input').first();
    if (await kf.count()) { await D.click(kf); await D.wait(0.5); await D.click(f.locator('#params-discard')); await D.wait(2.5); }
    await dump(D, f, ['#params-result', '#params-list', '.banner']);
    console.log('toolbar', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`)));
    await shot(D, 't16-c-discarded');
    await D.click(f.locator('#stop'));
    await D.wait(8);

    // ---- the tree tab's edits ----
    await palette(D, 'View: Close All Editors');
    await D.wait(1);
    await quickOpen(D, 'lab.tree.yaml');
    await D.wait(6);
    const t = await frameWith(D, '#view-control');
    const cards = () => t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.dataset.node}=${n.innerText.replace(/\n/g, '/')}`));
    console.log('cards', await cards());
    console.log('palette', await t.locator('.palette-item').evaluateAll((ns) => ns.map((n) => n.dataset.item)));
    await shot(D, 't16-d-tree');
    // from the palette, between the root's two children
    const [ax, ay] = await mid(t.locator('.tree-card[data-node="0"]'));
    const [bx, by] = await mid(t.locator('.tree-card[data-node="1"]'));
    const src = t.locator('.palette-item[data-item="AlwaysSuccess"]');
    await src.scrollIntoViewIfNeeded();
    const [sx, sy] = await mid(src);
    await D.page.mouse.move(sx, sy); await D.page.mouse.down(); await D.page.mouse.move(sx + 30, sy + 10, { steps: 4 });
    await D.page.mouse.move((ax + bx) / 2, (ay + by) / 2, { steps: 25 });
    await D.wait(0.6);
    await shot(D, 't16-e-dropmark');
    await D.page.mouse.up();
    await D.wait(1.5);
    console.log('after add', await cards(), await quickTitle(D));
    // drag the last child before the first
    const last = (await cards()).filter((c) => /^\d+=/.test(c)).length - 1;
    const [fx, fy] = await mid(t.locator('.tree-card[data-node="0"]'));
    const fb = await t.locator('.tree-card[data-node="0"]').boundingBox();
    await D.drag(t.locator(`.tree-card[data-node="${last}"]`), [fb.x - 30, fy]);
    await D.wait(1.5);
    console.log('after move', await cards());
    await shot(D, 't16-f-moved');
    // + input, + output
    await D.click(t.locator('.tree-toolbar .add-input'));
    await D.wait(1.2);
    for (const a of ['battery', 'fw/float64', '']) {
      console.log('in?', await quickTitle(D));
      if ((await quickTitle(D)) === '(no quick input)') break;
      if (a === '') { await shot(D, 't16-g-mode'); await D.key('Enter'); await D.wait(1.2); } else await answer(D, a);
    }
    console.log('after input', await quickTitle(D));
    await D.click(t.locator('.tree-toolbar .add-output'));
    await D.wait(1.2);
    for (const a of ['done', 'fw/bool', '']) {
      console.log('out?', await quickTitle(D));
      if ((await quickTitle(D)) === '(no quick input)') break;
      if (a === '') { await D.key('Enter'); await D.wait(1.2); } else await answer(D, a);
    }
    console.log('banners', await t.locator('.banner').allInnerTexts());
    // the data view
    await D.click(t.locator('#view-data'));
    await D.wait(2.5);
    await shot(D, 't16-h-data');
    console.log('keys', await t.locator('.data-key').evaluateAll((ns) => ns.map((n) => `${n.dataset.key}|${n.className}`)));
    console.log('ports', await t.locator('.data-port').evaluateAll((ns) => ns.map((n) => `${n.closest('.data-card')?.dataset.node}:${n.dataset.port}:${n.className}:${n.querySelectorAll('.react-flow__handle').length}`)));
    console.log('handles', await t.locator('.react-flow__handle').evaluateAll((ns) => ns.map((n) => `${n.dataset.id}|${n.className.replace('react-flow__handle', '').trim().slice(0, 60)}`).slice(0, 30)));
    await D.key('Meta+S');
    await D.wait(1);
  })
};
