import { S, app, shot, palette } from './lib.mjs';
export default {
  app: app([`${S}/ui/ws/ekf_nav`]),
  async run(D) {
    await D.wait(3);
    await D.click('text=Reopen in Container');
    await D.skip(async () => {
      await D.page.waitForTimeout(60000);
    });
    await shot(D, 't03-a-container');
    const pages = D.page.context().pages();
    console.log('pages', pages.length, await Promise.all(pages.map((p) => p.title())));
    await D.wait(1);
  }
};
