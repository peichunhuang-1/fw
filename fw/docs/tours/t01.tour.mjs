import { S, app, shot, palette } from './lib.mjs';
export default {
  app: app([`${S}/ui/ws`]),
  async run(D) {
    await D.wait(2);
    await shot(D, 't01-a-empty');
    await palette(D, 'fw: New project');
    await D.wait(1.5);
    await shot(D, 't01-b-after-command');
    await D.wait(1);
  }
};
