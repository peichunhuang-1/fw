import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, quickTitle, fit, addBlock, rename, connect, connectUri, blocksOf, problems, only } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t09', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(5);
    const f = await canvas(D);
    await rename(D, f, 'imu_sim_1', 'imu');
    await addBlock(D, f, 'wheel_sim', 'sense', 'wheel');
    await addBlock(D, f, 'gps_sim', 'sense', 'gps');
    await shot(D, 't09-a-sense');
    await addBlock(D, f, 'Ekf', 'est', 'ekf');
    await shot(D, 't09-b-est');
    await addBlock(D, f, 'nav_reset_in', 'est', 'reset');
    await addBlock(D, f, 'nav_ros_out', 'io', 'ros', [1250, 300]);
    console.log('blocks', await blocksOf(f));
    await f.locator('#auto-layout, button:has-text("Auto layout")').first().click();
    await D.wait(1.5);
    await fit(D, f);
    await shot(D, 't09-c-blocks');
    await connectUri(D, f, 'imu.params', 'config://sensors/imu.yaml');
    await shot(D, 't09-d-uri');
    await connectUri(D, f, 'wheel.params', 'config://sensors/wheel.yaml');
    await connectUri(D, f, 'gps.params', 'config://sensors/gps.yaml');
    await connectUri(D, f, 'ekf.params', 'config://ekf.yaml');
    await fit(D, f);
    await connect(D, f, 'imu.imu', 'ekf.imu');
    await connect(D, f, 'wheel.odom', 'ekf.odom');
    await connect(D, f, 'gps.fix', 'ekf.gps');
    await connect(D, f, 'ekf.pose', 'ros.pose');
    await connect(D, f, 'ekf.status', 'ros.status');
    await connect(D, f, 'reset.call', 'ekf.reset');
    await D.wait(1);
    await f.locator('button:has-text("Auto layout")').first().click();
    await D.wait(1.5);
    await fit(D, f);
    await D.wait(1.5);
    await shot(D, 't09-e-wired');
    console.log('problems', await problems(f));
    console.log('banner', await f.locator('.banner').allInnerTexts());
    await D.key('Meta+S');
    await D.wait(1.5);
  })
};
