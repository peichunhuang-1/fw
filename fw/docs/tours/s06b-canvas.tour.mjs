// Step 6.6: the lidar, the four algorithms and the shared resource on the graph; the text-mode part; Run
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, drop, connectUri, wire, layout, save, problems, dump, cx, code, palette } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s06b', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await layout(D, f);
    await drop(D, f, 'lidar_fake', 'sense', 'lidar');
    await connectUri(D, f, 'lidar.params', 'config://sensors/lidar.yaml');
    for (const [item, name] of [['scan_deskew', 'deskew'], ['scan_match', 'match'], ['grid_update', 'paint'], ['map_export', 'export']]) {
      await layout(D, f);
      await drop(D, f, item, 'est', name);
    }
    await layout(D, f);
    await drop(D, f, 'ekf_nav/Grid', 'est', 'grid');
    await shot(D, 's06b-a-resource');
    await layout(D, f);
    for (const [a, b] of [['grid', 'match.grid'], ['grid', 'paint.grid'], ['grid', 'export.grid'], ['lidar.cloud', 'deskew.cloud'], ['ekf.state', 'deskew.pose'],
      ['deskew.scan', 'match.scan'], ['deskew.scan', 'paint.scan'], ['match.corr', 'ekf.corr'], ['export.map', 'ros.map']]) {
      await wire(D, f, a, b);
      await layout(D, f);
    }
    await save(D);
    console.log('problems', await problems(f));
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8'));
    code('s6c');
    await D.wait(3);
    console.log('problems after the text edits', await problems(f), await f.locator('.banner').allInnerTexts());
    await layout(D, f);
    await shot(D, 's06b-b-wired');
    await D.click(f.locator('#run'));
    await D.wait(20);
    await palette(D, 'View: Close Panel');
    await dump(D, f, ['.banner', '.box-head']);
    console.log(cx('fw check graphs/nav.graph.yaml; timeout 10 ros2 topic echo --once /nav/status | grep corrections; timeout 9 ros2 topic hz /nav/map 2>&1 | head -2'));
    await D.click(f.locator('#stop'));
    await D.wait(8);
  })
};
