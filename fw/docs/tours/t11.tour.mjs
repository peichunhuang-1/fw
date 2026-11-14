import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, quickTitle, fit, rename, wire, connectUri, problems, layout, moveTo } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t11', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await layout(D, f);
    for (const n of ['kfr', 'pg', 'opt', 'export', 'tfm', 'grid_1', 'pose_graph_1']) {
      await moveTo(D, f, n, 'est');
      await layout(D, f);
    }
    await shot(D, 't11-a-moved');
    await rename(D, f, 'grid_1', 'grid');
    await rename(D, f, 'pose_graph_1', 'graph');
    for (const [port, uri] of [['lidar.params', 'config://sensors/lidar.yaml'], ['kfr.params', 'config://keyframe.yaml'], ['bat.params', 'config://mission.yaml'],
      ['chaos.params', 'config://chaos.yaml'], ['ekf.last', 'state://last_pose'], ['ekf.pose', 'state://last_pose'], ['ekf.pose', 'out://traj/live-{start}.mcap']]) {
      await connectUri(D, f, port, uri);
    }
    await layout(D, f);
    await shot(D, 't11-b-uris');
    const edges = [['config://keyframe.yaml', 'pg.params'], ['lidar.cloud', 'deskew.cloud'], ['ekf.state', 'deskew.pose'], ['ekf.state', 'kfr.state'], ['ekf.state', 'tfm.state'],
      ['ekf.pose', 'mission.pose'], ['deskew.scan', 'match.scan'], ['deskew.scan', 'paint.scan'], ['match.corr', 'ekf.corr'],
      ['grid', 'match.grid'], ['grid', 'paint.grid'], ['grid', 'export.grid'], ['graph', 'pg.graph'], ['kfr.kf', 'pg.kf'], ['pg.problem', 'opt.problem'],
      ['opt.result', 'pg.result'], ['export.map', 'ros.map'], ['tfm.tf', 'tf.base'], ['bat.level', 'mission.battery'], ['mission.charging', 'bat.charging'], ['mission.cmd', 'ros.cmd']];
    for (const [a, b] of edges) {
      if (a.includes('://')) {
        const u = f.locator('.react-flow__node', { hasText: a }).locator('.react-flow__handle').first();
        if (await u.count()) { await D.drag(u, f.locator(`[data-port="${b}"] .react-flow__handle`)); await D.wait(0.8); } else console.log('!! no uri node', a);
      } else await wire(D, f, a, b);
    }
    await layout(D, f);
    await D.wait(1);
    await shot(D, 't11-c-wired');
    console.log('problems', await problems(f));
    await D.key('Meta+S');
    await D.wait(1.5);
  })
};
