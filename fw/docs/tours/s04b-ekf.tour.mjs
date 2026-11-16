// Step 4.1-4.6: the hand-written files and the message, Build, the Ekf wizard, its body, Build
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code } from './lib.mjs';
const quick = (D) => D.page.locator('.quick-input-widget:visible');
export default {
  app: inContainer(),
  run: guarded('s04b', async (D) => {
    await D.skip(() => waitRemote(D));
    code('s4a');
        const g = await openGraph(D);
    console.log('built with the message', await build(D, g));
    // 4.5: Ekf
    await newBlock(D, g, 'algorithm', 'Ekf');
    await params(D, 'ekf_nav::EkfParams');
    await port(D, 'Add an input', 'imu', 'sensor_msgs/msg/Imu');
    await port(D, 'Add an input', 'odom', 'nav_msgs/msg/Odometry');
    await port(D, 'Add an input', 'gps', 'sensor_msgs/msg/NavSatFix');
    await port(D, 'Add an output', 'state', 'ekf_nav/EkfState');
    await port(D, 'Add an output', 'pose', 'geometry_msgs/msg/PoseWithCovarianceStamped');
    await answer(D, 'Add an output');
    await answer(D, 'status');
    await D.type('ekf_nav/msg/EkfStatus');   // the project's own message: listed once it is built
    await D.wait(0.8);
    console.log('EkfStatus rows', (await quick(D).locator('.monaco-list-row').allInnerTexts()).map((r) => r.replace(/\n/g, ' | ')));
    await shot(D, 's04b-a-own-msg');
    await D.key('Enter');
    await D.wait(1.2);
    await shot(D, 's04b-b-ports');
    await answer(D, 'Done');
    for (const i of ['imu', 'odom', 'gps']) { console.log('role', (await quickTitle(D)).slice(0, 40)); await answer(D, 'trigger', i === 'imu' ? 's04b-c-role' : undefined); }
    await D.wait(4);
    console.log('left', await quickTitle(D));
    console.log('Ekf', (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 400));
    await shot(D, 's04b-d-written');
    code('s4b');
    const h = await openGraph(D);
    console.log('built', await build(D, h));
    console.log('palette', (await paletteItems(h)).filter((i) => !i.startsWith('fw/')));
  })
};
