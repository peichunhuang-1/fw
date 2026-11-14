import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, answer, quickTitle } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t08', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    console.log('palette:', (await f.locator('.palette').innerText()).replace(/\n/g, ' | '));
    await f.locator('.box-name', { hasText: 'main' }).dblclick();
    await D.wait(0.8);
    await D.key('Meta+A');
    await D.type('sense');
    await D.key('Enter');
    await D.wait(1.5);
    await shot(D, 't08-a-renamed');
    await D.drag(f.locator('.palette-item[data-item="imu_sim"]'), f.locator('.box-empty'));
    await D.wait(2);
    console.log('q', await quickTitle(D));
    await shot(D, 't08-b-dropped');
    console.log(await f.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.outerHTML.replace(/style="[^"]*"/g, '').slice(0, 2500))));
    await D.key('Meta+S');
    await D.wait(1);
  })
};
