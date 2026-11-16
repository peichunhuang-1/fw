// Step 8.5: the block that crashes, by the wizards; Run, the tree tab bound to what runs, and the whole graph
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, drop, connectUri, wire, layout, save, problems, dump, cx, code, build, palette, toasts, clearToasts, quickTitle, frameWith, only, canvas } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s08d', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    // 8.5
    await newStruct(D, f, 'parameters', 'ChaosParams', [['crash_after_s', 'double', '0']]);
    await clearToasts(D);
    await newBlock(D, f, 'algorithm', 'Chaos');
    await params(D, 'ekf_nav::ChaosParams');
    await answer(D, 'Done');
    console.log('Chaos asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, '1s');
    console.log('Chaos asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a class');
    await D.wait(3);
    console.log('Chaos', (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 160));
    await clearToasts(D);
    code('s8d');
    await only(D, 'nav.graph.yaml');
    f = await canvas(D);
    console.log('built', await build(D, f));
    await layout(D, f);
    await drop(D, f, 'Chaos', 'mission', 'chaos');
    await layout(D, f);
    await connectUri(D, f, 'chaos.params', 'config://chaos.yaml');
    await layout(D, f);
    await save(D);
    console.log('problems', await problems(f), await f.locator('.banner').allInnerTexts());
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8').split('  mission:')[1].split('edges:')[0]);
    console.log(cx('fw check graphs/nav.graph.yaml 2>&1 | tail -1'));
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1);
    await layout(D, f);
    await shot(D, 'ui-canvas-full');
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.click(f.locator('#run'));
    await D.wait(22);
    await palette(D, 'View: Close Panel');
    await dump(D, f, ['.banner', '.box-head']);
    console.log(cx('timeout 8 ros2 topic echo --once /nav/cmd_vel | head -4'));
    await f.locator('.react-flow__node[data-id="mission"] .block-type').dblclick();
    await D.wait(7);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    const t = await frameWith(D, '#tree-binding');
    console.log('binding', await t.locator('#tree-binding option:checked').innerText());
    console.log('statuses', await t.locator('.tree-card').evaluateAll((ns) => ns.map((n) => `${n.innerText.split('\n')[0]}:${n.dataset.status}`)));
    // The key table took room from the canvas after the tree was fitted: fitted again, as a person presses Fit view
    await t.locator('.react-flow__controls-fitview').click();
    await D.wait(1.2);
    await shot(D, 'ui-tree-live');
    await quickOpenGraph(D);
    const g = await frameWith(D, '#stop');
    await D.click(g.locator('#stop'));
    await D.wait(12);
  })
};
async function quickOpenGraph(D) {
  await D.key('Meta+P'); await D.wait(0.4); await D.type('nav.graph.yaml'); await D.wait(0.8); await D.key('Enter'); await D.wait(4);
}
