// Step 11.1-11.4: DriveParams, the sampler wheel_encoder, the algorithm SpeedPid and the effector WheelMotors by the wizards
import { S, inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code, cx } from './lib.mjs';
const said = async (D, what) => { await D.wait(3); console.log(what, (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 260), '| open:', await quickTitle(D)); await clearToasts(D); };
// The question alone, as the tutorial's other wizard figures are: the quick input's box
async function question(D, name) {
  const b = await D.page.locator('.quick-input-widget:visible').boundingBox();
  await D.page.screenshot({ path: `${S}/ui/shots/${name}.png`, clip: { x: b.x - 1, y: b.y - 1, width: b.width + 2, height: b.height + 2 } });
}
export default {
  app: inContainer(),
  run: guarded('s11a', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await newStruct(D, f, 'parameters', 'DriveParams', [['wheel_radius', 'double', '0.1'], ['track', 'double', '0.5'], ['max_speed', 'double', '30'],
      ['tau', 'double', '0.08'], ['kp', 'double', '0.6'], ['ki', 'double', '4']]);
    await said(D, 'DriveParams');
    code('s11a');
    f = await openGraph(D);
    console.log('built', await build(D, f));

    // 11.2 the sampler
    await newBlock(D, f, 'sampler', 'wheel_encoder');
    await params(D, 'ekf_nav::DriveParams');
    await port(D, 'Add a resource', 'motors', 'ekf_nav/Motors');
    await port(D, 'Add an output', 'speeds', 'ekf_nav/WheelSpeeds');
    await answer(D, 'Done');
    console.log('access?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'write');
    console.log('period?', (await quickTitle(D)).slice(0, 110));
    await D.wait(0.5);
    await question(D, 's11a-a-sampler-period');
    await answer(D, '');
    console.log('form?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a function');
    await said(D, 'wheel_encoder');

    // 11.3 the speed controller
    await newBlock(D, f, 'algorithm', 'SpeedPid');
    await port(D, 'Add an input', 'speeds', 'ekf_nav/WheelSpeeds');
    await port(D, 'Add an input', 'target', 'geometry_msgs/msg/Twist');
    await params(D, 'ekf_nav::DriveParams');
    await port(D, 'Add an output', 'cmd', 'ekf_nav/WheelSpeeds');
    await answer(D, 'Done');
    console.log('role?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'trigger');
    await answer(D, 'latest');
    console.log('form?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a class');
    await said(D, 'SpeedPid');

    // 11.4 the effector: its ports offer an emergency input, and a command's watchdog is asked
    await newBlock(D, f, 'effector', 'WheelMotors');
    await params(D, 'ekf_nav::DriveParams');
    await port(D, 'Add a resource', 'motors', 'ekf_nav/Motors');
    await port(D, 'Add an input', 'cmd', 'ekf_nav/WheelSpeeds');
    await D.wait(0.5);
    await question(D, 's11a-b-effector-ports');
    await port(D, 'Add an emergency input', 'estop', 'std_msgs/msg/Bool');
    await answer(D, 'Done');
    console.log('watchdog?', (await quickTitle(D)).slice(0, 110));
    await D.type('50ms');
    await D.wait(0.7);
    await question(D, 's11a-c-watchdog');
    await D.key('Enter');
    await D.wait(1.2);
    console.log('access?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'write');
    await said(D, 'WheelMotors');
    console.log(cx('ls samplers/wheel_encoder effectors/WheelMotors algorithms/SpeedPid; grep -n std_msgs CMakeLists.txt package.xml'));

    code('s11b');
    f = await openGraph(D);
    console.log('built', await build(D, f));
    console.log('palette', (await paletteItems(f)).filter((i) => /wheel_encoder|SpeedPid|WheelMotors|estop_in|Motors/.test(i)));
    await shot(D, 's11a-d-built');
  })
};
