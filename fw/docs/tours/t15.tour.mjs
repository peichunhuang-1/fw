import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, fit, dump, terminal, palette } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t15', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await D.click(f.locator('#run'));
    await D.wait(10);
    await terminal(D, "source install/setup.bash && fw params set 'config://ekf.yaml#/r_gps' 2.5 && fw params set 'config://keyframe.yaml#/min_dist' 0.8; fw params diff");
    await D.wait(8);
    await shot(D, 't15-a-terminal');
    console.log('toolbar', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`)));
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await fit(D, f);
    const pb = f.locator('#params-button');
    if (await pb.count()) {
      await D.click(pb);
      await D.wait(1.5);
      await shot(D, 't15-b-params');
      await dump(D, f, ['#params-list']);
      console.log('inputs', await f.locator('#params-list input').evaluateAll((is) => is.map((i) => `${i.type}:${i.checked}`)));
      await D.click(f.locator('#params-commit'));
      await D.wait(2.5);
      await shot(D, 't15-c-committed');
      await dump(D, f, ['#params-result', '.banner']);
      console.log('toolbar', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`)));
    } else console.log('!! no params button');
    await D.wait(12);
    const cb = f.locator('#crashes-button');
    if (await cb.count()) {
      await D.click(cb);
      await D.wait(1.2);
      await shot(D, 't15-d-crashes');
      await dump(D, f, ['#crashes-list', '.box-head']);
      await D.click(f.locator('#crashes-clear'));
      await D.wait(1.5);
    } else console.log('!! no crashes button');
    console.log('toolbar', await f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`)));
    await shot(D, 't15-e-after');
    await D.click(f.locator('#stop'));
    await D.wait(8);
  })
};
