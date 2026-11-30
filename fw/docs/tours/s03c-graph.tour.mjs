// Step 3.4-3.5: Build, a graph of its own, the box, the block, its parameter file, Run
import { inContainer, shot, waitRemote, guarded, openGraph, canvas, build, palette, answer, quickTitle, paletteItems, connectUri, toasts, code, details, dump, problems } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('s03c', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D, 'example.graph.yaml');
    console.log('built', await build(D, f));
    console.log('palette has imu_fake', (await paletteItems(f)).includes('imu_fake'));
    await palette(D, 'fw: New empty graph');
    await D.wait(2);
    console.log('asks', await quickTitle(D));
    await answer(D, 'nav', 's03c-0-name');
    await D.wait(5);
    console.log('after name', await quickTitle(D), await toasts(D));
    await shot(D, 's03c-0-after');
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    await palette(D, 'View: Close Other Editors in Group');
    await D.wait(2);
    f = await canvas(D);
    await f.locator('.box-name', { hasText: 'main' }).dblclick();
    await D.wait(0.8);
    await D.key('Meta+A');
    await D.type('sense');
    await D.key('Enter');
    await D.wait(1.5);
    await D.drag(f.locator('.palette-item[data-item="imu_fake"]'), f.locator('.box-empty'));
    await D.wait(1.5);
    await shot(D, 's03c-a-dropped');
    await D.type('imu');   // the new block's name is being edited
    await D.key('Enter');
    await D.wait(1.5);
    console.log('nodes', await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.dataset.id)));
    const p = f.locator('[data-port="imu.params"]');
    console.log('params port', await p.getAttribute('class'), '|', await p.getAttribute('title'), '|', await p.locator('[title]').evaluateAll((ns) => ns.map((n) => n.title)));
    console.log('problems', await problems(f));
    await p.hover();
    await D.wait(1.5);
    await shot(D, 's03c-b-red-port');
    await connectUri(D, f, 'imu.params', 'config://sensors/imu.yaml');
    await D.wait(1.5);
    await shot(D, 's03c-c-uri');
    await f.locator('.react-flow__node', { hasText: 'config://sensors/imu.yaml' }).first().dblclick();
    await D.wait(2);
    console.log('create?', await toasts(D), await D.page.locator('.monaco-dialog-box').allInnerTexts());
    await shot(D, 's03c-d-create');
    await D.click(D.page.locator('.notification-toast .monaco-button, .monaco-dialog-box .monaco-button', { hasText: 'Create' }).first());
    await D.wait(3);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    await shot(D, 's03c-e-created');
    await palette(D, 'File: Save All Files');
    await D.wait(1);
    code('s3c');
    await palette(D, 'View: Close All Editors');
    await D.wait(1);
    f = await openGraph(D);
    console.log('problems', await problems(f), await f.locator('.banner').allInnerTexts());
    await D.click(f.locator('#run'));
    await D.wait(12);
    await dump(D, f, ['.banner', '.toolbar', '.box-head']);
    console.log('details', await details(D, f, 'imu'));
    await shot(D, 's03c-f-running');
    // The two tap switches of an output: publish needs nothing, record needs the box's tap_record
    const boxes = f.locator('#details input[type="checkbox"]');
    console.log('switches', await boxes.count(), await f.locator('#details label').allInnerTexts());
    await boxes.first().click();
    await D.wait(2);
    console.log('after record', await f.locator('.banner').allInnerTexts(), await toasts(D));
    await shot(D, 's03c-g-record');
    await D.click(f.locator('#stop'));
    await D.wait(6);
  })
};
