// Step 4.7: the two drivers and the EKF on the graph, their parameter files, the wires; Run and a tap
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, drop, connectUri, connect, layout, save, problems, details, dump, cx, palette } from './lib.mjs';
import fs from 'node:fs';
export default {
  app: inContainer(),
  run: guarded('s04c', async (D) => {
    await D.skip(() => waitRemote(D));
    const f = await openGraph(D);
    await layout(D, f);
    await drop(D, f, 'wheel_fake', 'sense', 'wheel');
    await drop(D, f, 'gps_fake', 'sense', 'gps');
    await drop(D, f, 'Ekf', 'est', 'ekf');
    await shot(D, 's04c-a-blocks');
    await layout(D, f);
    await connectUri(D, f, 'wheel.params', 'config://sensors/wheel.yaml');
    await connectUri(D, f, 'gps.params', 'config://sensors/gps.yaml');
    await connectUri(D, f, 'ekf.params', 'config://ekf.yaml');
    await layout(D, f);
    await connect(D, f, 'imu.imu', 'ekf.imu');
    await connect(D, f, 'wheel.odom', 'ekf.odom');
    await connect(D, f, 'gps.fix', 'ekf.gps');
    await layout(D, f);
    await save(D);
    console.log('problems', await problems(f), await f.locator('.banner').allInnerTexts());
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8'));
    await shot(D, 's04c-b-wired');
    await D.click(f.locator('#run'));
    await D.wait(14);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await dump(D, f, ['.banner', '.box-head']);
    console.log('details', await details(D, f, 'ekf'));
    // publish on the output status: the second switch of its row
    const row = f.locator('#details .stat-row', { hasText: 'status' });
    console.log('rows with status', await row.count(), await f.locator('#details label').allInnerTexts());
    const pub = f.locator('#details label', { hasText: 'publish' }).last();
    await pub.click();
    await D.wait(3);
    await shot(D, 's04c-c-tap');
    console.log(cx('ros2 topic list | grep -E "tap|sense"; timeout 10 ros2 topic echo --once /fw/tap/est/ekf/status'));
    await D.click(f.locator('#stop'));
    await D.wait(6);
  })
};
