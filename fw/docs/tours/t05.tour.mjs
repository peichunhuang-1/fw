import { S, PROJECT, inContainer, shot, quickOpen, canvas, waitRemote, until, exists, dump, guarded, terminal } from './lib.mjs';
export default {
  app: inContainer(),
  run: guarded('t05', async (D) => {
    await D.skip(() => waitRemote(D));
    await quickOpen(D, 'example.graph.yaml');
    await D.wait(3);
    await terminal(D, 'colcon build && source install/setup.bash');
    await D.wait(3);
    await shot(D, 't05-0-terminal');
    await D.skip(() => until(D, () => exists(`${PROJECT}/install/setup.bash`)));
    await D.wait(6);
    await shot(D, 't05-a-built');
    let f = await canvas(D);
    await dump(D, f, ['.banner', '.palette', '.toolbar']);
    await D.click(f.locator('#run'));
    await D.wait(8);
    await shot(D, 't05-b-running');
    f = await canvas(D);
    await dump(D, f, ['.banner', '.toolbar', '.run-note']);
    await D.click(f.locator('.block-name', { hasText: 'print' }));
    await D.wait(2);
    await shot(D, 't05-c-details');
    await dump(D, f, ['.details']);
    await D.click(f.locator('#stop'));
    await D.wait(5);
    await shot(D, 't05-d-stopped');
    await dump(D, f, ['.banner', '.toolbar']);
  })
};
