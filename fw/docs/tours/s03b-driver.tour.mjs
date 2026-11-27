// Step 3.3: New block… → driver → imu_fake; the screenshots of the port menu and of the type list
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, answer, pickType, toasts, quickTitle, code } from './lib.mjs';
const quick = (D) => D.page.locator('.quick-input-widget:visible');
export default {
  app: inContainer(),
  run: guarded('s03b', async (D) => {
    await D.skip(() => waitRemote(D));
    const f = await openGraph(D, 'example.graph.yaml');
    await newBlock(D, f, 'driver', 'imu_fake');
    await answer(D, 'Add parameters');
    console.log('types', (await quickTitle(D)).slice(0, 400));
    await D.type('FakeParams');
    await D.wait(0.8);
    console.log('FakeParams rows', (await quick(D).locator('.monaco-list-row').allInnerTexts()).map((r) => r.replace(/\n/g, ' | ')));
    await shot(D, 's03b-params-type');
    await D.key('Enter');
    await D.wait(1.2);
    await answer(D, 'Add an output');
    await answer(D, 'imu');
    await D.type('sensor_msgs/msg/Imu');
    await D.wait(0.8);
    await quick(D).screenshot({ path: (await shot(D, 's03b-type-full')).replace('s03b-type-full', 'ui-wizard-type') });
    await D.key('Enter');
    await D.wait(1.2);
    await quick(D).screenshot({ path: (await shot(D, 's03b-ports-full')).replace('s03b-ports-full', 'ui-wizard-ports') });
    await answer(D, 'Done');
    console.log('period', await quickTitle(D));
    await answer(D, '10ms');
    await D.wait(4);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    console.log('toasts', await toasts(D));
    await shot(D, 's03b-written');
    code('s3b');
  })
};
