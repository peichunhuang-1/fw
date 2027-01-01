// The real thing, where it exists: a build with ROS (docker/test_editor.sh). The other suite has stand-ins for it.
import * as path from "node:path";
import Mocha from "mocha";
import { extensionUnderTest } from "../extension";

export async function run(): Promise<void> {
  const mocha = new Mocha({ ui: "tdd", timeout: 120_000, color: false, grep: process.env.FW_TEST_GREP });
  mocha.addFile(path.join(__dirname, "e2e.test.js"));
  await extensionUnderTest();
  return new Promise((resolve, reject) => {
    mocha.run((failures) => (failures > 0 ? reject(new Error(`${failures} test(s) failed`)) : resolve()));
  });
}
