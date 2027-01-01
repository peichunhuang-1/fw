import * as path from "node:path";
import Mocha from "mocha";
import { extensionUnderTest } from "../extension";

export async function run(): Promise<void> {
  const mocha = new Mocha({ ui: "tdd", timeout: 60_000, color: false, grep: process.env.FW_TEST_GREP });
  mocha.addFile(path.join(__dirname, "editor.test.js"));
  mocha.addFile(path.join(__dirname, "tree.test.js"));
  mocha.addFile(path.join(__dirname, "replay.test.js"));
  mocha.addFile(path.join(__dirname, "spec.test.js"));
  await extensionUnderTest();
  return new Promise((resolve, reject) => {
    mocha.run((failures) => (failures ? reject(new Error(`${failures} test(s) failed`)) : resolve()));
  });
}
