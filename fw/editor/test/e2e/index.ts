// The real thing, where it exists: a build with ROS (docker/test_editor.sh). The other suite has stand-ins for it.
import Mocha from "mocha";
import * as path from "node:path";

export function run(): Promise<void> {
  const mocha = new Mocha({ ui: "tdd", timeout: 120_000, color: false, grep: process.env.FW_TEST_GREP });
  mocha.addFile(path.join(__dirname, "e2e.test.js"));
  return new Promise((resolve, reject) => {
    mocha.run((failures) => (failures > 0 ? reject(new Error(`${failures} test(s) failed`)) : resolve()));
  });
}
