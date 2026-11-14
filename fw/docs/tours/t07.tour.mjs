import { S, inContainer, shot, canvas, waitRemote, quickOpen, guarded, answer, quickTitle, addPort } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t07', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(4);
    const f = await canvas(D);
    await D.click(f.locator('#new-block'));
    await D.wait(1.5);
    await answer(D, 'algorithm');
    await answer(D, 'Ekf');
    await D.wait(1.5);
    await addPort(D, 'Add an input', 'params', 'nav/EkfParams', true);
    await addPort(D, 'Add an input', 'imu', 'sensor_msgs/msg/Imu');
    await addPort(D, 'Add an input', 'odom', 'nav_msgs/msg/Odometry');
    await addPort(D, 'Add an input', 'gps', 'sensor_msgs/msg/NavSatFix');
    await addPort(D, 'Add an output', 'pose', 'geometry_msgs/msg/PoseWithCovarianceStamped');
    await addPort(D, 'Add an output', 'status', 'ekf_nav/msg/EkfStatus');
    console.log('a', await quickTitle(D));
    await shot(D, 't07-a-ports');
    await answer(D, 'Done');
    for (const role of ['latest', 'trigger', 'trigger', 'trigger']) {
      console.log('role', await quickTitle(D));
      await answer(D, role, role === 'latest' ? 't07-b-role' : undefined);
    }
    await D.wait(4);
    console.log('end', await quickTitle(D));
    await shot(D, 't07-c-written');
    console.log('notifications:', await D.page.locator('.notification-toast').allInnerTexts());
    // What the canvas is made of, for the next tours
    await quickOpen(D, 'example.graph.yaml');
    await D.wait(4);
    const g = await canvas(D);
    console.log(await g.locator('.react-flow__node').evaluateAll((ns) => ns.map((n) => n.outerHTML.replace(/style="[^"]*"/g, '').slice(0, 1500))));
    console.log(await g.locator('.palette-item').first().evaluate((n) => n.outerHTML));
  })
};
