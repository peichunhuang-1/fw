import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, answer, quickTitle, addPort, fit, connectUri, problems, blocksOf } from './lib.mjs';
const toasts = (D) => D.page.locator('.notification-toast').allInnerTexts();
export default {
  app: inContainer(),
  run: guarded('t14', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await fit(D, f);
    // 1. a second port on a URI that is already on the canvas
    console.log('problems before', await problems(f));
    await connectUri(D, f, 'pg.params', 'config://keyframe.yaml');
    await D.wait(1.5);
    await shot(D, 't14-a-uri');
    console.log('problems after', await problems(f));
    // 2. Replace block
    await f.locator('.react-flow__node[data-id="gps"] .block-type').click({ button: 'right' });
    await D.wait(0.8);
    console.log('block menu', await D.page.locator('.context-view .action-label').allInnerTexts());
    await shot(D, 't14-b-menu');
    await D.click(D.page.locator('.context-view .action-label', { hasText: 'Replace block' }));
    await D.wait(1.5);
    console.log('replace', await quickTitle(D));
    await shot(D, 't14-c-replace');
    await D.key('Escape');
    await D.wait(0.5);
    // 3. New block with Build now
    await D.click(f.locator('#new-block'));
    await D.wait(1.5);
    await answer(D, 'algorithm');
    await answer(D, 'cmd_limit');
    await D.wait(1.5);
    await addPort(D, 'Add an input', 'cmd', 'geometry_msgs/msg/Twist');
    await addPort(D, 'Add an output', 'out', 'geometry_msgs/msg/Twist');
    await answer(D, 'Done');
    console.log('form', await quickTitle(D));
    await answer(D, 'a function');
    await D.wait(4);
    console.log('toasts', await toasts(D));
    await shot(D, 't14-d-offer');
    const build = D.page.locator('.notification-toast .monaco-button', { hasText: 'Build now' });
    if (!(await build.count())) { console.log('!! no Build now'); return; }
    await D.click(build.first());
    await D.wait(3);
    await shot(D, 't14-e-building');
    console.log('toasts building', await toasts(D));
    const t0 = Date.now();
    await D.skip(async () => {
      for (let i = 0; i < 600; i++) {
        const t = (await toasts(D)).join(' ');
        if (!t.includes('Building')) break;
        await D.page.waitForTimeout(1000);
      }
    });
    console.log('build took s', (Date.now() - t0) / 1000);
    await D.wait(4);
    console.log('after build', await quickTitle(D), await toasts(D));
    await shot(D, 't14-f-built');
    if ((await quickTitle(D)) !== '(no quick input)') { await answer(D, 'io'); await D.wait(2); }
    console.log('blocks', await blocksOf(f));
    console.log('banner', await f.locator('.banner').allInnerTexts());
    await fit(D, f);
    await shot(D, 't14-g-placed');
    await D.key('Meta+S');
    await D.wait(1);
  })
};
