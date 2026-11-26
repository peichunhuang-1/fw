// Step 11.5: the box drive, its blocks and ROS input; the wires; New group; Run, the group's, the actuator's and the device's
// details, and the emergency stop from ROS
import { PROJECT, inContainer, shot, waitRemote, guarded, openGraph, only, canvas, drop, connectUri, wire, layout, fit, save, problems, dump, cx, code, palette, details, answer, quickTitle, frameWith } from './lib.mjs';
import fs from 'node:fs';
// Blocks selected as a person does: a click on the empty canvas (top left: the zoom controls are at the bottom left), then Cmd-clicks
async function select(D, f, blocks) {
  await f.locator('.react-flow__pane').click({ position: { x: 20, y: 20 } });
  await D.wait(0.4);
  for (const [i, b] of blocks.entries()) {
    await f.locator(`.react-flow__node[data-id="${b}"] .block-type`).click(i === 0 ? {} : { modifiers: ['Meta'] });
    await D.wait(0.4);
  }
}
// The canvas dragged until a box is left of the middle: the details panel a click opens is at the top right, where the
// layout may have put the box. The drag starts on the empty canvas just below the box, so no node moves.
async function centre(D, f, sel) {
  const bb = await f.locator(sel).boundingBox();
  const fr = await (await f.frameElement()).boundingBox();
  const x = bb.x + bb.width / 2, y = Math.min(bb.y + bb.height + 25, fr.y + fr.height - 10);
  const empty = await f.evaluate(([px, py]) => !!document.elementFromPoint(px, py)?.classList.contains('react-flow__pane'), [x - fr.x, y - fr.y]);
  if (!empty) { console.log('centre: no empty canvas below', sel); return; }
  await D.page.mouse.move(x, y);
  await D.page.mouse.down();
  await D.page.mouse.move(fr.x + fr.width * 0.4, fr.y + fr.height * 0.5 + bb.height / 2 + 25, { steps: 12 });
  await D.page.mouse.up();
  await D.wait(0.5);
}
// The secondary side bar closed if it is open: a newer VS Code opens its chat view there by itself, after the
// profile's defaultVisibility: hidden
async function noSideBar(D) {
  const bar = D.page.locator('.part.auxiliarybar');
  if (!(await bar.isVisible().catch(() => false))) return;
  await D.key('Meta+Alt+B');
  await D.wait(1);
  console.log('secondary side bar closed:', !(await bar.isVisible().catch(() => false)));
}
export default {
  app: inContainer(),
  run: guarded('s11b', async (D) => {
    await D.skip(() => waitRemote(D));
    await only(D, 'nav.graph.yaml');
    let f = await canvas(D);
    await layout(D, f);
    // 1. the box, its blocks and the ROS input; a rerun after a failure later on starts at 3
    if (!(await f.locator('[data-box="drive"]').count())) {
    await D.click(f.locator('#new-box'));
    await D.wait(1);
    await answer(D, 'drive');
    await D.wait(1.5);
    console.log('box drive on the canvas', await f.locator('[data-box="drive"]').count());
    for (const [item, name, asks] of [['WheelBus', 'wheels', []], ['SpeedPid', 'speed', []], ['WheelMotors', 'motors', []],
      ['estop_in', 'estop', ['/nav/estop']]]) {
      await layout(D, f);
      await drop(D, f, item, 'drive', name, { asks });
    }
    // 2. the wires
    await layout(D, f);
    for (const [a, b] of [['wheels.speeds', 'speed.speeds'], ['speed.cmd', 'motors.cmd'], ['motors.out', 'wheels.cmd'],
      ['mission.cmd', 'speed.target'], ['estop.stop', 'motors.estop']]) {
      await wire(D, f, a, b);
      await layout(D, f);
    }
    for (const p of ['wheels.params', 'speed.params', 'motors.params']) {
      await connectUri(D, f, p, 'config://drive.yaml');
      await layout(D, f);
    }
    await save(D);
    }
    console.log('problems', await problems(f));
    // 3. a selection that cannot be a group says why; then the three, New group. The box drive away from where the
    // details panel the first click opens will be. A rerun after a failure at Run starts there: the group and the
    // text edit once only
    if (!fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8').includes('drive_loop')) {
    await palette(D, 'View: Close Primary Side Bar');
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await fit(D, f);
    await centre(D, f, '[data-box="drive"]');
    await select(D, f, ['speed', 'motors']);
    await D.click(f.locator('#new-group'));
    await D.wait(1.5);
    console.log('without the device', await f.locator('#edit-error').allInnerTexts(), '| open:', await quickTitle(D));
    await shot(D, 's11b-a-no-device');
    await select(D, f, ['wheels', 'speed', 'motors']);
    await D.click(f.locator('#new-group'));
    await D.wait(1.2);
    await answer(D, 'drive_loop');
    await answer(D, '10ms');
    await answer(D, '');
    await answer(D, '');
    await answer(D, '');
    await D.wait(2);
    await save(D);   // the group is in the file before the text edit: else the editor keeps its own unsaved copy
    await D.wait(2);
    // 11.5's text edit (code.py s11c), made in the container: from the Mac, a file that grows can reach VS Code in the
    // container with its old length, cut short
    console.log(cx(String.raw`sed -i -e 's/^cores: 8$/cores: 10/' -e 's/^  drive:$/  drive:\n    workers: 1/' graphs/nav.graph.yaml && grep -n -A1 '^cores\|^  drive:' graphs/nav.graph.yaml`));
    await D.wait(3);
    }
    await layout(D, f);
    console.log('problems', await problems(f), await f.locator('.banner').allInnerTexts());
    console.log(fs.readFileSync(`${PROJECT}/graphs/nav.graph.yaml`, 'utf8').split('\n').filter((l) => /cores|drive|wheels|speed\.|motor|estop|groups:/.test(l)).join('\n'));
    console.log(cx('fw check graphs/nav.graph.yaml 2>&1 | tail -4'));
    // The box drive close up, its group's outline around the three
    await palette(D, 'View: Close Primary Side Bar');  // closed whatever a run that failed left it as
    await D.wait(1);
    await layout(D, f);
    await shot(D, 's11b-b-group-full');
    await f.locator('.react-flow__pane').click({ position: { x: 20, y: 20 } });
    await f.locator('[data-box="drive"]').scrollIntoViewIfNeeded().catch(() => {});
    await D.page.mouse.move(700, 450);
    const box = await f.locator('[data-box="drive"]').boundingBox();
    const frame = await (await f.frameElement()).boundingBox();
    console.log('drive box at', box, 'frame', frame);
    await shot(D, 's11b-c-group');

    // Run: the group's cycles, the actuator's and the device's state, then /nav/estop
    await D.click(f.locator('#run'));
    await D.wait(18);
    await palette(D, 'View: Close Panel');
    await D.wait(1);
    await fit(D, f);
    await dump(D, f, ['.banner', '.box-head', '.block-loop .block-head']);
    // The group is one node on the graph: a click, its details; a double-click, its tab with its blocks
    const loopNode = f.locator('.react-flow__node[data-id="loop:drive_loop"]');
    await loopNode.locator('.block-head').click();
    await D.wait(2);
    console.log('group details', (await f.locator('#details').innerText().catch(() => '(none)')).replace(/\n/g, ' | '));
    await noSideBar(D);
    await shot(D, 'ui-run-group');
    await loopNode.locator('.block-head').dblclick();
    await D.wait(3);
    const g = await frameWith(D, '.group-frame');
    await D.click(g.locator('#auto-layout'));  // the group's blocks, placed for its tab, with its pins on the outline's sides
    await D.wait(2);
    await fit(D, g);
    console.log('motors details', (await details(D, g, 'motors')).slice(0, 400));
    await shot(D, 's11b-d-motors');
    console.log('wheels details', (await details(D, g, 'wheels')).slice(0, 400));
    await shot(D, 's11b-e-wheels-opened');
    console.log(cx('timeout 10 ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}" 2>&1 | tail -2'));
    await D.wait(4);
    await dump(D, f, ['.box-head']);
    // The details panel of before is over motors in this narrow tab: a click on the empty canvas closes it
    await g.locator('.react-flow__pane').click({ position: { x: 20, y: 20 } });
    await D.wait(0.5);
    console.log('motors after estop', (await details(D, g, 'motors')).slice(0, 500));
    await noSideBar(D);
    await shot(D, 'ui-run-estop');
    await D.click(f.locator('#stop'));
    await D.wait(22);
    await palette(D, 'View: Toggle Primary Side Bar Visibility');
  })
};
