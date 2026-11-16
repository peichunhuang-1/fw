// Step 8.4: the tree as a behavior block in its own box, the battery, the wires
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, drop, connectUri, wire, layout, save, problems, dump, cx, code, build, palette, toasts, clearToasts, quickTitle, frameWith } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s08c', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await layout(D, f);
    await drop(D, f, 'trees/mission.tree.yaml', 'mission', 'mission');
    await layout(D, f);
    console.log('mission ports', await f.locator('[data-port^="mission."]').evaluateAll((ns) => ns.map((n) => n.dataset.port)));
    await drop(D, f, 'Battery', 'mission', 'bat');
    await layout(D, f);
    await connectUri(D, f, 'bat.params', 'config://mission.yaml');
    for (const [a, b] of [['ekf.pose', 'mission.pose'], ['bat.level', 'mission.battery'], ['mission.charging', 'bat.charging'], ['mission.cmd', 'ros.cmd']]) {
      await layout(D, f);
      await wire(D, f, a, b);
    }
    await save(D);
    code('s8c');
    await D.wait(3);
    console.log('problems', await problems(f));
  })
};
