// Step 3.1: New block… → parameters → FakeParams
import { inContainer, shot, waitRemote, guarded, openGraph, newStruct, toasts, quickTitle, code } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('s03a', async (D) => {
    await D.skip(() => waitRemote(D));
    const f = await openGraph(D, 'example.graph.yaml');
    await newStruct(D, f, 'parameters', 'FakeParams', [['rate', 'double', ''], ['radius', 'double', '10'], ['speed', 'double', '1'],
      ['noise', 'double', '0.01'], ['points', 'int', '0'], ['dropout_every', 'double', '0']]);
    console.log('left open', await quickTitle(D));
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    console.log('toasts', await toasts(D));
    await shot(D, 's03a-written');
    code('s3a');
  })
};
