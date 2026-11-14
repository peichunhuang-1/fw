import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, quickTitle, fit, addBlock, wire, connectUri, blocksOf, problems, addNode, layout } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t10', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await layout(D, f);
    await shot(D, 't10-a-start');
    await addBlock(D, f, 'lidar_sim', 'sense', 'lidar');
    for (const [item, name] of [['scan_deskew', 'deskew'], ['scan_match', 'match'], ['grid_update', 'paint'], ['Keyframer', 'kfr'],
      ['PoseGraphBlock', 'pg'], ['optimize', 'opt'], ['map_export', 'export'], ['tf_maker', 'tfm']]) {
      await fit(D, f);
      await addBlock(D, f, item, 'est', name);
    }
    await fit(D, f);
    await addNode(D, f, 'nav/Grid', 'est', 'grid');
    await shot(D, 't10-b-resource');
    await fit(D, f);
    await addNode(D, f, 'nav/PoseGraph', 'est', 'graph');
    await fit(D, f);
    await addBlock(D, f, 'Battery', 'mission', 'bat', [1050, 250]);
    await fit(D, f);
    await addBlock(D, f, 'trees/mission.tree.yaml', 'mission', 'mission');
    await addBlock(D, f, 'Chaos', 'mission', 'chaos');
    await fit(D, f);
    await addBlock(D, f, 'nav_tf', 'io', 'tf');
    console.log('blocks', await blocksOf(f));
    await layout(D, f);
    await shot(D, 't10-c-blocks');
    console.log(await f.locator('.react-flow__node:not(.react-flow__node-block):not(.react-flow__node-box)').evaluateAll((ns) => ns.slice(-2).map((n) => n.outerHTML.replace(/style="[^"]*"/g, '').slice(0, 900))));
    await D.key('Meta+S');
    await D.wait(1.5);
  })
};
