// Step 8.1-8.2: MissionParams, Battery and Goal on the graph tab; a tree file; the four leaves on the tree tab
import { inContainer, shot, waitRemote, guarded, openGraph, newBlock, newStruct, answer, params, port, build, toasts, clearToasts, quickTitle, paletteItems, code, frameWith, quickOpen } from './lib.mjs';
const said = async (D, what) => { await D.wait(3); console.log(what, (await toasts(D)).join(' ').replace(/\n/g, ' ').slice(0, 200), '| open:', await quickTitle(D)); await clearToasts(D); };
async function leaf(D, t, kind, name) {
  await D.click(t.locator('#new-block'));
  await D.wait(1.5);
  await answer(D, kind);
  console.log(`  ${name}: ${(await quickTitle(D)).slice(0, 50)}`);
  await answer(D, name);
  await D.wait(1.2);
}
export default {
  app: inContainer(),
  run: guarded('s08a', async (D) => {
    await D.skip(() => waitRemote(D));
    let f = await openGraph(D);
    await newStruct(D, f, 'parameters', 'MissionParams', [['drain_per_s', 'double', ''], ['charge_per_s', 'double', '']]);
    await said(D, 'MissionParams');
    code('s8a');
    await newBlock(D, f, 'algorithm', 'Battery');
    await params(D, 'ekf_nav::MissionParams');
    await port(D, 'Add an input', 'charging', 'fw/bool');
    await port(D, 'Add an output', 'level', 'fw/float64');
    await answer(D, 'Done');
    console.log('Battery asks', (await quickTitle(D)).slice(0, 50));
    await answer(D, 'latest');
    console.log('Battery asks', (await quickTitle(D)).slice(0, 60));
    await answer(D, '500ms');
    console.log('Battery asks', (await quickTitle(D)).slice(0, 50));
    await answer(D, 'a class');
    await said(D, 'Battery');
    await newStruct(D, f, 'type', 'Goal', [['x', 'double', '0'], ['y', 'double', '0']]);
    await said(D, 'Goal');
    // 8.3's first move, made here: a tree file gives the tree tab, whose New block… writes BT algorithms
    await quickOpen(D, 'nav.graph.yaml');
    await D.wait(3);
    await D.click(f.locator('#new-block'));
    await D.wait(1.5);
    await answer(D, 'tree');
    console.log('tree asks', (await quickTitle(D)).slice(0, 80));
    await answer(D, 'dock');
    await D.wait(5);
    console.log('tabs', await D.page.locator('.tab').allInnerTexts());
    const t = await frameWith(D, '#view-control');
    await shot(D, 's08a-a-empty-tree');
    console.log('tree palette', await t.locator('.palette-item').evaluateAll((ns) => ns.map((n) => n.dataset.item)));

    await leaf(D, t, 'condition', 'battery_ok');
    await port(D, 'Add an input', 'level', 'fw/float64');
    await port(D, 'Add an input', 'min', 'fw/float64');
    await answer(D, 'Done');
    await answer(D, 'a function');
    await said(D, 'battery_ok');

    await leaf(D, t, 'action', 'next_goal');
    await port(D, 'Add an inout', 'index', 'fw/int32');
    await port(D, 'Add an output', 'goal', 'ekf_nav/Goal');
    await answer(D, 'Done');
    console.log('next_goal asks', (await quickTitle(D)).slice(0, 50));
    await answer(D, 'a function');
    await said(D, 'next_goal');

    await leaf(D, t, 'stateful action', 'GoTo');
    await port(D, 'Add an input', 'pose', 'geometry_msgs/msg/PoseWithCovarianceStamped');
    await port(D, 'Add an input', 'goal', 'ekf_nav/Goal');
    await port(D, 'Add an output', 'cmd', 'geometry_msgs/msg/Twist');
    await answer(D, 'Done');
    await said(D, 'GoTo');

    await leaf(D, t, 'stateful action', 'Charge');
    await port(D, 'Add an input', 'level', 'fw/float64');
    await port(D, 'Add an output', 'charging', 'fw/bool');
    await answer(D, 'Done');
    await said(D, 'Charge');

    code('s8b');
    f = await openGraph(D);
    console.log('built', await build(D, f));
    console.log('palette', (await paletteItems(f)).filter((i) => !i.startsWith('fw/')));
  })
};
