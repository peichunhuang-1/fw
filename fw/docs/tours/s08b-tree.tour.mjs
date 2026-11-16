// Step 8.3: the tree tab. dock.tree.yaml is drawn here: nodes from the palette, a setting, a tree input and output,
// keys wired to ports in the Data view. Then the two views of mission.tree.yaml for the tutorial's pictures.
import { PROJECT, inContainer, shot, waitRemote, guarded, quickOpen, frameWith, answer, pickType, quickTitle, save, cx, code } from './lib.mjs';
import fs from 'node:fs';
const mid = async (l) => { const b = await l.boundingBox(); return [b.x + b.width / 2, b.y + b.height / 2]; };
export default {
  app: inContainer(),
  run: guarded('s08b', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'dock.tree.yaml');
    await D.wait(6);
    const t = await frameWith(D, '#view-control');
    const cards = () => t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.dataset.node}=${n.innerText.split('\n')[0]}`));
    const fitView = async () => { await t.locator('.react-flow__controls-fitview').click(); await D.wait(0.8); };
    // A palette item dragged to a point of the canvas; the marks show where it would go
    const dragTo = async (item, to, name) => {
      const src = t.locator(`.palette-item[data-item="${item}"]`);
      await src.scrollIntoViewIfNeeded();
      const [sx, sy] = await mid(src);
      await D.page.mouse.move(sx, sy, { steps: 4 });
      await D.page.mouse.down();
      await D.page.mouse.move(sx + 40, sy + 5, { steps: 4 });
      await D.page.mouse.move(to[0], to[1], { steps: 25 });
      await D.wait(0.6);
      if (name) await shot(D, name);
      await D.page.mouse.up();
      await D.wait(1.5);
    };
    const pane = await t.locator('.react-flow__pane').boundingBox();
    await dragTo('Sequence', [pane.x + pane.width / 2, pane.y + 200]);
    console.log('root', await cards());
    await fitView();
    let [rx, ry] = await mid(t.locator('.tree-card').first());
    await dragTo('Sleep', [rx, ry + 110]);
    await fitView();
    console.log('one child', await cards());
    const first = await t.locator('.tree-card[data-node="0"]').boundingBox();
    await dragTo('Charge', [first.x + first.width + 60, first.y + first.height / 2], 's08b-a-dropmark');
    await fitView();
    console.log('two children', await cards());
    // The Sleep's duration, in its details
    await t.locator('.tree-card[data-node="0"]').click();
    await D.wait(1.2);
    console.log('fields', await t.locator('#tree-details input').evaluateAll((ns) => ns.map((n) => n.id)));
    await t.locator('#field-duration').click();
    await D.type('1s');
    await D.key('Enter');
    await D.wait(2);
    await t.locator('.react-flow__pane').click({ position: { x: 30, y: 300 } });
    await D.wait(1);
    // + input, + output
    await D.click(t.locator('.tree-toolbar .add-input'));
    await D.wait(2);
    console.log('input asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'level');
    await pickType(D, 'fw/float64');
    console.log('input asks', (await quickTitle(D)).slice(0, 200));
    await shot(D, 's08b-b-mode');
    await answer(D, 'latest');
    console.log('input asks', (await quickTitle(D)).slice(0, 90));
    await answer(D, '');
    await D.click(t.locator('.tree-toolbar .add-output'));
    await D.wait(1.2);
    await answer(D, 'charging');
    await pickType(D, 'fw/bool');
    console.log('left open', await quickTitle(D), '| banners', await t.locator('.banner').allInnerTexts());
    // Data view: keys to ports
    await D.click(t.locator('#view-data'));
    await D.wait(2.5);
    const handles = await t.locator('.react-flow__handle').evaluateAll((ns) => ns.map((n) => n.dataset.id));
    console.log('handles', handles);
    const pull = async (from, to) => {
      const a = t.locator(`.react-flow__handle[data-id$="${from}"]`).first(), b = t.locator(`.react-flow__handle[data-id$="${to}"]`).first();
      if (!(await a.count()) || !(await b.count())) { console.log(`!! no ends for ${from} -> ${to}`); return; }
      // A handle is a few pixels wide: onto it slowly, and off it before the long move, or the card under it is taken
      const [x, y] = await mid(a), [u, v] = await mid(b);
      await D.page.mouse.move(x, y, { steps: 10 });
      await D.wait(0.3);
      await D.page.mouse.down();
      await D.page.mouse.move(x + (u > x ? 12 : -12), y, { steps: 6 });
      await D.page.mouse.move(u, v, { steps: 25 });
      await D.wait(0.4);
      await D.page.mouse.up();
      await D.wait(1.5);
    };
    const where = () => t.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => `${n.dataset.id}@${Math.round(n.getBoundingClientRect().x)},${Math.round(n.getBoundingClientRect().y)}`));
    console.log('before the wires', await where());
    await pull('key:level-r-source', 'in:level-target');
    console.log('after one wire', await where());
    await pull('out:charging-source', 'key:charging-w-target');
    console.log('after two wires', await where());
    await shot(D, 's08b-c-data');
    await save(D);
    console.log(fs.readFileSync(`${PROJECT}/graphs/trees/dock.tree.yaml`, 'utf8'));
    console.log(cx('fw check --json --tree graphs/trees/dock.tree.yaml | head -c 400'));

    // The tutorial's two pictures
    await quickOpen(D, 'mission.tree.yaml');
    await D.wait(6);
    await D.wait(1);
    code('s8e');   // dock.tree.yaml as the tutorial prints it (the drawn one names its nodes and gives the input a mode)
    await D.wait(2);
    await D.page.keyboard.press('Meta+W');
    await D.wait(1);
    await D.page.keyboard.press('Meta+W');
    await D.wait(1);
    await quickOpen(D, 'mission.tree.yaml');
    await D.wait(6);
    const m = await frameWith(D, '#view-data');
    await m.locator('.react-flow__controls-fitview').click();
    await D.wait(1);
    console.log('mission problems', await m.locator('#tree-problems').allInnerTexts(), await m.locator('.banner').allInnerTexts());
    await shot(D, 'ui-tree-control');
    await D.click(m.locator('#view-data'));
    await D.wait(2.5);
    await m.locator('.react-flow__controls-fitview').click();
    await D.wait(1);
    await shot(D, 'ui-tree-data');
  })
};
