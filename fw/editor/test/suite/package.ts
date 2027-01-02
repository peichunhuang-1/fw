// An installed package as a build leaves it, with a manifest and no library: fw manifest lists its blocks, nothing can
// run them
import * as fs from "node:fs";
import * as path from "node:path";

export const manifestBlock = (name: string, kind: string, more: object = {}): object => ({
  name,
  kind,
  source: null,
  inputs: [],
  outputs: [],
  calls: [],
  resources: [],
  serves: [],
  handlers: [],
  options: {},
  prefix: null,
  one_instance: false,
  ros: null,
  ...more,
});

export function installPackage(
  prefix: string,
  name: string,
  blocks: object[],
  params: object[] = [],
  types: object[] = [],
) {
  const sample = path.join(process.env.FW_TEST_SAMPLE!, "share/fw_sample/fw_manifest.json");
  const { abi } = JSON.parse(fs.readFileSync(sample, "utf8")) as { abi: unknown };
  const index = path.join(prefix, "share", "ament_index", "resource_index", "fw_blocks", name);
  const share = path.join(prefix, "share", name);
  const manifest = path.join(share, "fw_manifest.json");
  for (const dir of [path.dirname(index), share]) fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(index, "");
  fs.writeFileSync(
    manifest,
    JSON.stringify({ fw_manifest: 1, package: name, abi, libraries: [], types, blocks, params }),
  );
  const remove = () => {
    fs.rmSync(share, { recursive: true, force: true });
    fs.rmSync(index, { force: true });
  };
  return { manifest, remove };
}
