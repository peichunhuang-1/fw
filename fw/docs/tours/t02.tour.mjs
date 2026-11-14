import { S, app, shot, palette } from './lib.mjs';
export default {
  app: app([`${S}/ui/ws`]),
  async run(D) {
    await D.wait(2);
    await palette(D, 'fw: New project');
    await D.wait(1.5);
    await D.key('Enter');
    await D.wait(1.5);
    await shot(D, 't02-a-name');
    await D.type('ekf_nav');
    await D.wait(0.5);
    await shot(D, 't02-b-typed');
    await D.key('Enter');
    await D.wait(8);
    await shot(D, 't02-c-after');
    const pages = D.page.context().pages();
    console.log('pages', pages.length, await Promise.all(pages.map((p) => p.title())));
    let i = 0;
    for (const p of pages) await p.screenshot({ path: `${S}/ui/shots/t02-d-page${i++}.png` });
    await D.wait(1);
  }
};
