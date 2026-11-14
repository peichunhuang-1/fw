import { S, inContainer, shot, quickOpen, frameWith, waitRemote } from './lib.mjs';
export default {
  app: inContainer(),
  async run(D) {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'example.graph.yaml');
    await D.wait(6);
    await shot(D, 't04-a-graph');
    console.log(D.page.frames().map((f) => f.url().slice(0, 90)));
    const f = await frameWith(D, '.toolbar');
    console.log('toolbar:', await f.locator('.toolbar').innerText());
    console.log('banners:', await f.locator('.banner').allInnerTexts());
    console.log('palette:', await f.locator('.palette').innerText());
  }
};
