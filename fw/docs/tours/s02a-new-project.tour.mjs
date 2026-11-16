// Step 2: fw: New project, in a local window; the folder dialog is VS Code's own (files.simpleDialog.enable)
import { S, app, shot, palette, guarded, quickTitle } from './lib.mjs';
export default {
  app: app([`${S}/ui/ws`]),
  run: guarded('s02a', async (D) => {
    await D.wait(2);
    await palette(D, 'fw: New project');
    await D.wait(1.5);
    console.log('where', await quickTitle(D));
    await D.key('Enter');
    await D.wait(1.5);
    console.log('name', await quickTitle(D));
    await D.type('ekf_nav');
    await D.wait(0.5);
    await D.key('Enter');
    await D.wait(9);
    for (const p of D.page.context().pages()) {
      if (!(await p.title()).includes('ekf_nav')) continue;
      console.log('toasts', await p.locator('.notification-toast').allInnerTexts());
      await p.screenshot({ path: `${S}/ui/shots/ui-new-project.png` });
    }
    console.log('pages', await Promise.all(D.page.context().pages().map((p) => p.title())));
  })
};
