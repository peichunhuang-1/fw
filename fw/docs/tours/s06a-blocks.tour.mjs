// Step 6.1-6.5: the lidar and Correction by the wizards, the hand-written types, the four algorithms with a resource
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code } from './lib.mjs';
const said = async (D, what) => { await D.wait(3); console.log(what, (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 260), '| open:', await quickTitle(D)); await clearToasts(D); };
export default {
  app: inContainer(),
  run: guarded('s06a', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await newBlock(D, f, 'driver', 'lidar_fake');
    await params(D, 'ekf_nav::FakeParams');
    await port(D, 'Add an output', 'cloud', 'sensor_msgs/msg/PointCloud2');
    await answer(D, 'Done');
    await answer(D, '100ms');
    await said(D, 'lidar_fake');
    await newStruct(D, f, 'type', 'Correction', [['dx', 'double', '0'], ['dy', 'double', '0'], ['dyaw', 'double', '0'], ['hits', 'int', '0']]);
    await said(D, 'Correction');
    code('s6a');
    f = await openGraph(D);
    console.log('built', await build(D, f));

    await newBlock(D, f, 'algorithm', 'scan_deskew');
    await port(D, 'Add an input', 'cloud', 'sensor_msgs/msg/PointCloud2');
    await port(D, 'Add an input', 'pose', 'ekf_nav/EkfState');
    await port(D, 'Add an output', 'scan', 'ekf_nav/Scan');
    await answer(D, 'Done');
    await answer(D, 'trigger');
    await answer(D, 'latest');
    console.log('form?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a function');
    await said(D, 'scan_deskew');

    await newBlock(D, f, 'algorithm', 'scan_match');
    await port(D, 'Add an input', 'scan', 'ekf_nav/Scan');
    await port(D, 'Add a resource', 'grid', 'ekf_nav/Grid');
    await port(D, 'Add an output', 'corr', 'ekf_nav/Correction');
    await shot(D, 's06a-a-resource-port');
    await answer(D, 'Done');
    console.log('access?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'read', 's06a-b-access');
    await answer(D, 'a function');
    await said(D, 'scan_match');

    await newBlock(D, f, 'algorithm', 'grid_update');
    await port(D, 'Add an input', 'scan', 'ekf_nav/Scan');
    await port(D, 'Add a resource', 'grid', 'ekf_nav/Grid');
    await answer(D, 'Done');
    await answer(D, 'write');
    await answer(D, 'a function');
    await said(D, 'grid_update');

    await newBlock(D, f, 'algorithm', 'map_export');
    await port(D, 'Add a resource', 'grid', 'ekf_nav/Grid');
    await port(D, 'Add an output', 'map', 'nav_msgs/msg/OccupancyGrid');
    await answer(D, 'Done');
    await answer(D, 'read');
    console.log('period?', (await quickTitle(D)).slice(0, 70));
    await answer(D, '2s');
    console.log('form?', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a function');
    await said(D, 'map_export');

    code('s6b');
    f = await openGraph(D);
    console.log('built', await build(D, f));
    console.log('palette', (await paletteItems(f)).filter((i) => !i.startsWith('fw/')));
    console.log('ports', await f.locator('[data-port^="ekf."], [data-port^="ros."]').evaluateAll((ns) => ns.map((n) => n.dataset.port)));
  })
};
