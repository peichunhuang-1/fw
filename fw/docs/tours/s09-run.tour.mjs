// Step 9: Run with the options in place; the details of a block, the parameters panel, the crash list.
// The run is left to record for a while: step 10 replays it.
import { inContainer, shot, waitRemote, guarded, canvas, only, layout, fit, dump, cx, code, palette, details } from './lib.mjs';
const buttons = (f) => f.locator('.toolbar button').evaluateAll((bs) => bs.map((b) => `${b.id}:${b.innerText}`));
export default {
  app: inContainer(),
  run: guarded('s09', async (D) => {
    await D.skip(() => waitRemote(D));
    code('s9');   // 9.1 the options, in text: they are in place before Run
    await D.wait(3);
    await only(D, 'nav.graph.yaml');
    const f = await canvas(D);
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.wait(1);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await layout(D, f);
    await dump(D, f, ['.toolbar']);
    await shot(D, 'ui-canvas-full');
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
    await D.click(f.locator('#run'));
    await D.wait(16);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await fit(D, f);
    // Crashes of an earlier run are still listed: cleared, so the picture shows this run only
    if (await f.locator('#crashes-button').count()) { await D.click(f.locator('#crashes-button')); await D.wait(0.8); await D.click(f.locator('#crashes-clear')); await D.wait(0.8); }
    await dump(D, f, ['.banner', '.toolbar', '.box-head']);
    console.log('details', (await details(D, f, 'ekf')).slice(0, 500));
    await D.wait(1);
    await shot(D, 'ui-run-details');
    await f.locator('.react-flow__pane').click({ position: { x: 20, y: 400 } });
    // 9.3: two values tried from a terminal, then the panel
    console.log(cx("fw params set 'config://ekf.yaml#/r_gps' 2.0 && fw params set 'config://keyframe.yaml#/min_dist' 0.8; fw params diff"));
    await D.wait(4);
    console.log('toolbar', await buttons(f));
    await D.click(f.locator('#params-button'));
    await D.wait(1.5);
    await shot(D, 'ui-params-panel-full');
    await f.locator('#params-list').screenshot({ path: (await shot(D, 's09-x')).replace('s09-x', 'ui-params-panel') }).catch((e) => console.log('!! panel shot', e.message));
    await dump(D, f, ['#params-list']);
    await D.click(f.locator('.params-file-name input').first());
    await D.wait(0.6);
    await D.click(f.locator('#params-commit'));
    await D.wait(2.5);
    await dump(D, f, ['#params-list']);
    await D.click(f.locator('.params-file-name input').first());
    await D.wait(0.5);
    await D.click(f.locator('#params-discard'));
    await D.wait(2.5);
    console.log('toolbar', await buttons(f), cx('cat config/ekf.yaml config/keyframe.yaml; git -C . status 2>/dev/null | head -0'));
    code('ekf_yaml');   // the tried value is not kept: the file goes back to the tutorial's
    // 9.4: the box that crashes and comes back
    console.log(cx("printf 'crash_after_s: 12\\n' > config/chaos.yaml && cat config/chaos.yaml"));   // written in the container, as a save in the editor is: the box watches the file
    await D.wait(50);
    console.log('toolbar', await buttons(f));
    await dump(D, f, ['.box-head']);
    await D.click(f.locator('#crashes-button'));
    await D.wait(1.2);
    await shot(D, 'ui-crash-list-full');
    await f.locator('#crashes-list').screenshot({ path: (await shot(D, 's09-y')).replace('s09-y', 'ui-crash-list') }).catch((e) => console.log('!! crash shot', e.message));
    await dump(D, f, ['#crashes-list']);
    await D.click(f.locator('#crashes-clear'));
    cx("printf 'crash_after_s: 0\\n' > config/chaos.yaml");
    await D.wait(40);   // a stretch of the run without crashes, for the recording
    await D.click(f.locator('#stop'));
    await D.wait(22);
    console.log(cx('fw rec list | tail -4; ls out/runs/* | tail -8'));
  })
};
