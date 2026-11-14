import { S, PROJECT, inContainer, shot, canvas, waitRemote, palette, guarded, answer, quickTitle } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t06', async (D) => {
    await D.skip(() => waitRemote(D));
    await palette(D, 'fw: New empty graph');
    await D.wait(2);
    await D.key('Meta+A');
    await answer(D, '/workspaces/ekf_nav/graphs/nav');
    await D.wait(4);
    await shot(D, 't06-b-newgraph-after');
    const f = await canvas(D);
    await D.click(f.locator('#new-block'));
    await D.wait(1.5);
    await answer(D, 'driver');
    await answer(D, 'imu_sim');
    await D.wait(1.5);
    await answer(D, 'Add parameters');
    await D.type('Other');
    await D.wait(1);
    console.log('3', await quickTitle(D));
    await D.key('Enter');
    await D.wait(1.5);
    console.log('4', await quickTitle(D));
    await answer(D, 'nav/SimParams', 't06-c-other');
    console.log('5', await quickTitle(D));
    await answer(D, 'Add an output');
    console.log('6', await quickTitle(D));
    await answer(D, 'imu');
    console.log('7', await quickTitle(D));
    await answer(D, 'sensor_msgs/msg/Imu', 't06-d-type');
    console.log('8', await quickTitle(D));
    await shot(D, 't06-e-ports');
    await answer(D, 'Done');
    console.log('9', await quickTitle(D));
    await answer(D, '10ms');
    await D.wait(4);
    console.log('10', await quickTitle(D));
    await shot(D, 't06-f-written');
    console.log('notifications:', await D.page.locator('.notification-toast, .monaco-dialog-box').allInnerTexts());
  })
};
