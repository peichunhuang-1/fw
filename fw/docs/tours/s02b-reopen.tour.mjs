// Step 2: Reopen in Container (the first time builds the container)
import { S, PROJECT, app, shot, guarded, waitRemote } from './lib.mjs';
export default {
  app: app([PROJECT]),
  run: guarded('s02b', async (D) => {
    await D.wait(3);
    await D.click('text=Reopen in Container');
    await D.skip(() => waitRemote(D));
    await D.wait(20);
    await shot(D, 's02b-container');
  })
};
