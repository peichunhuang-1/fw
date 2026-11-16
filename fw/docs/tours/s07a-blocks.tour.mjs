// Step 7.1-7.4: KeyframeParams by the wizard, the hand-written types, the four algorithms, the TF output, Ekf's last edits
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code } from './lib.mjs';
const said = async (D, what) => { await D.wait(3); console.log(what, (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 260), '| open:', await quickTitle(D)); await clearToasts(D); };
export default {
  app: inContainer(),
  run: guarded('s07a', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await newStruct(D, f, 'parameters', 'KeyframeParams', [['min_dist', 'double', '1.0'], ['loop_every', 'int', '40']]);
    await said(D, 'KeyframeParams');
    code('s7a');

    await newBlock(D, f, 'algorithm', 'Keyframer');
    await params(D, 'ekf_nav::KeyframeParams');
    await port(D, 'Add an input', 'state', 'ekf_nav/EkfState');
    await port(D, 'Add an output', 'kf', 'ekf_nav/KeyPose');
    await answer(D, 'Done');
    console.log('Keyframer asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'trigger');
    console.log('Keyframer asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, 'a class');
    await said(D, 'Keyframer');

    await newBlock(D, f, 'algorithm', 'PoseGraphBlock');
    await params(D, 'ekf_nav::KeyframeParams');
    await port(D, 'Add an input', 'kf', 'ekf_nav/KeyPose');
    await port(D, 'Add an input', 'result', 'ekf_nav/LoopResult');
    await port(D, 'Add a resource', 'graph', 'ekf_nav/PoseGraph');
    await port(D, 'Add an output', 'problem', 'ekf_nav/LoopProblem');
    await answer(D, 'Done');
    await answer(D, 'trigger');
    await answer(D, 'trigger');
    await answer(D, 'write');
    await said(D, 'PoseGraphBlock');

    await newBlock(D, f, 'algorithm', 'optimize');
    await port(D, 'Add an input', 'problem', 'ekf_nav/LoopProblem');
    await port(D, 'Add an output', 'result', 'ekf_nav/LoopResult');
    await answer(D, 'Done');
    await answer(D, 'a function');
    await said(D, 'optimize');

    await newBlock(D, f, 'algorithm', 'tf_maker');
    await port(D, 'Add an input', 'state', 'ekf_nav/EkfState');
    await port(D, 'Add an output', 'tf', 'geometry_msgs/msg/TransformStamped');
    await answer(D, 'Done');
    await answer(D, 'a function');
    await said(D, 'tf_maker');

    code('s7b');
    f = await openGraph(D);
    console.log('built', await build(D, f));
    console.log('palette', (await paletteItems(f)).filter((i) => !i.startsWith('fw/')));
  })
};
