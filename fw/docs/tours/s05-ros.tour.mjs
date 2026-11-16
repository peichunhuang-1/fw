// Step 5: the ROS boundary by hand, Build, the two blocks with the names they ask for, the wires; Run and the ROS side
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, drop, connect, layout, save, problems, dump, cx, build, code, paletteItems, palette } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s05', async (D) => {
    await D.skip(() => waitRemote(D));
    code('s5');
    const f = await openGraph(D);
    console.log('built', await build(D, f));
    console.log('ekf ports', await f.locator('[data-port^="ekf."]').evaluateAll((ns) => ns.map((n) => n.dataset.port)));
    console.log('palette', (await paletteItems(f)).filter((i) => i.startsWith('nav_')));
    await layout(D, f);
    await drop(D, f, 'nav_reset_in', 'est', 'reset', { asks: ['/nav/reset', '2s'] });
    await drop(D, f, 'nav_ros_out', 'io', 'ros', { asks: ['/nav/pose', '/nav/status'] });
    await layout(D, f);
    await connect(D, f, 'ekf.pose', 'ros.pose');
    await connect(D, f, 'ekf.status', 'ros.status');
    await connect(D, f, 'reset.call', 'ekf.reset');
    await layout(D, f);
    await save(D);
    console.log('problems', await problems(f), await f.locator('.banner').allInnerTexts());
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8'));
    await shot(D, 's05-a-wired');
    await D.click(f.locator('#run'));
    await D.wait(14);
    await palette(D, 'View: Close Panel');
    await dump(D, f, ['.banner', '.box-head']);
    console.log(cx('timeout 8 ros2 topic hz /nav/pose 2>&1 | head -3; timeout 10 ros2 topic echo --once /nav/status; timeout 15 ros2 service call /nav/reset std_srvs/srv/Trigger'));
    await D.click(f.locator('#stop'));
    await D.wait(6);
    console.log(cx('fw check graphs/nav.graph.yaml; diff <(fw launch graphs/nav.graph.yaml --no-run -o /tmp/a.py >/dev/null; echo) /dev/null; cp graphs/nav.graph.yaml /tmp/step1.yaml'));
  })
};
