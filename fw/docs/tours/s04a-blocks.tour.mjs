// Step 4.1-4.3: two more drivers, the state type and the EKF's parameters, by the wizards
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code } from './lib.mjs';
const quick = (D) => D.page.locator('.quick-input-widget:visible');
export default {
  app: inContainer(),
  run: guarded('s04a', async (D) => {
    await D.skip(() => waitRemote(D));
    const f = await openGraph(D);
    for (const [name, out, type, period] of [['wheel_fake', 'odom', 'nav_msgs/msg/Odometry', '20ms'], ['gps_fake', 'fix', 'sensor_msgs/msg/NavSatFix', '200ms']]) {
      await newBlock(D, f, 'driver', name);
      await answer(D, 'Add parameters');
      await D.type('ekf_nav::FakeParams');
      await D.wait(0.8);
      if (name === 'wheel_fake') await shot(D, 's04a-a-built-group');
      await D.key('Enter');
      await D.wait(1.2);
      await port(D, 'Add an output', out, type);
      await answer(D, 'Done');
      await answer(D, period);
      await D.wait(3.5);
      console.log(name, (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 300));
      await clearToasts(D);
    }
    await newStruct(D, f, 'type', 'EkfState', [['x', 'double', '0'], ['y', 'double', '0'], ['yaw', 'double', '0'], ['v', 'double', '0']]);
    console.log('EkfState', (await toasts(D)).join(' ').replace(/\n/g, ' '));
    await clearToasts(D);
    await newStruct(D, f, 'parameters', 'EkfParams', [['q_pos', 'double', ''], ['q_yaw', 'double', ''], ['r_odom', 'double', ''], ['r_gps', 'double', ''], ['corr_gain', 'double', '0.2']]);
    console.log('EkfParams', (await toasts(D)).join(' ').replace(/\n/g, ' '));
    await clearToasts(D);
  })
};
