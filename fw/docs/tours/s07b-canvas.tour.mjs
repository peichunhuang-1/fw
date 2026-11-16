// Step 7.5: the pose graph's blocks and resource, the TF output, a URI on two ports, state:// and out://; Run
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, drop, connectUri, wire, layout, save, problems, dump, cx, code, palette } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s07b', async (D) => {
    await D.skip(() => waitRemote(D));
    const f = await openGraph(D);
    for (const [item, box, name] of [['Keyframer', 'est', 'kfr'], ['PoseGraphBlock', 'est', 'pg'], ['optimize', 'est', 'opt'], ['tf_maker', 'est', 'tfm'],
      ['nav_tf', 'io', 'tf'], ['ekf_nav/PoseGraph', 'est', 'graph']]) {
      await layout(D, f);
      await drop(D, f, item, box, name);
    }
    await layout(D, f);
    await wire(D, f, 'graph', 'pg.graph');
    await connectUri(D, f, 'kfr.params', 'config://keyframe.yaml');
    await layout(D, f);
    // The same file on a second port: it is in the list now
    await f.locator('[data-port="pg.params"]').click({ button: 'right' });
    await D.wait(0.8);
    await D.click(D.page.locator('.context-view .action-label', { hasText: 'Connect a URI' }));
    await D.wait(1);
    await shot(D, 's07b-a-uri-list');
    console.log('uri list', await D.page.locator('.quick-input-widget:visible .monaco-list-row').allInnerTexts());
    await D.type('config://keyframe.yaml');
    await D.wait(0.7);
    await D.key('Enter');
    await D.wait(1.2);
    for (const [a, b] of [['ekf.state', 'kfr.state'], ['ekf.state', 'tfm.state'], ['kfr.kf', 'pg.kf'], ['pg.problem', 'opt.problem'], ['opt.result', 'pg.result'], ['tfm.tf', 'tf.base']]) {
      await layout(D, f);
      await wire(D, f, a, b);
    }
    await layout(D, f);
    await connectUri(D, f, 'ekf.last', 'state://last_pose');
    await layout(D, f);
    await connectUri(D, f, 'ekf.pose', 'state://last_pose');
    await layout(D, f);
    await connectUri(D, f, 'ekf.pose', 'out://traj/live-{start}.mcap');
    await layout(D, f);
    await save(D);
    console.log('problems', await problems(f));
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8').split('edges:')[1].split('\n').slice(21).join('\n'));
    code('s7c');
    await D.wait(3);
    console.log('problems after the text edit', await problems(f), await f.locator('.banner').allInnerTexts());
    await shot(D, 's07b-b-wired');
    await D.click(f.locator('#run'));
    await D.wait(45);
    await palette(D, 'View: Close Panel');
    await dump(D, f, ['.banner', '.box-head']);
    console.log(cx('fw check graphs/nav.graph.yaml; timeout 8 ros2 topic echo --once /tf | head -12'));
    await D.click(f.locator('#stop'));
    await D.wait(14);
    console.log(cx('ls -la data/graph state out/traj; head -c 300 state/last_pose | strings | head -3'));
  })
};
