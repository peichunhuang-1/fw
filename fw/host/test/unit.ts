import * as assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { dockerNewArgs, packageNameProblem } from "../../shared/new_project";
import { redirectTarget } from "../src/docker";
import {
  compareSemver,
  containersOfArgs,
  DEFAULT_IMAGE_REPO,
  dockerMigrateArgs,
  imageTag,
  isDowngrade,
  isNewerSelfUpdate,
  isOldLocalEditor,
  mergeVersionChoices,
  needsRobotsMigrate,
  oldEditorIsLeftover,
  parseContainers,
  parseGitHubReleases,
  parseLocalImages,
  readDockerfileFwImage,
  upgradeDockerfileFwImage,
  wrongMachine,
} from "../src/versions";

test("compareSemver orders finals after rcs and sorts numerically", () => {
  assert.ok(compareSemver("0.10.0", "0.2.1") > 0);
  assert.ok(compareSemver("0.3.0", "0.3.0-rc.2") > 0);
  assert.ok(compareSemver("0.3.0-rc.2", "0.3.0-rc.1") > 0);
  assert.equal(compareSemver("v0.2.1", "0.2.1"), 0);
});

test("parseLocalImages extracts registry and local fw-humble builds and skips unrelated repos", () => {
  const stdout = [
    `${DEFAULT_IMAGE_REPO}\t0.2.1\t1.2GB\t2 days ago`,
    `${DEFAULT_IMAGE_REPO}\tlatest\t1.2GB\t2 days ago`,
    `fw-humble\t0.3.0\t1.3GB\t1 hour ago`,
    `fw-dev\thumble\t2.0GB\t3 days ago`,
    `${DEFAULT_IMAGE_REPO}\t<none>\t1.2GB\t4 days ago`,
  ].join("\n");
  const imgs = parseLocalImages(stdout);
  assert.equal(imgs.length, 3);
  assert.equal(imgs[0]?.image, `${DEFAULT_IMAGE_REPO}:0.2.1`);
  assert.equal(imgs[0]?.localBuild, false);
  assert.equal(imgs[2]?.image, "fw-humble:0.3.0");
  assert.equal(imgs[2]?.localBuild, true);
});

test("parseGitHubReleases parses versions, prerelease filtering, and fw-host self-update assets", () => {
  const json = JSON.stringify([
    {
      tag_name: "v0.3.0-rc.1",
      prerelease: true,
      draft: false,
      html_url: "https://example/rc1",
      assets: [{ name: "fw-host-0.2.0.vsix", browser_download_url: "https://example/fw-host-0.2.0.vsix" }],
    },
    {
      tag_name: "v0.2.1",
      prerelease: false,
      draft: false,
      html_url: "https://example/021",
      assets: [{ name: "fw-host-0.1.5.vsix", browser_download_url: "https://example/fw-host-0.1.5.vsix" }],
    },
    { tag_name: "v0.2.0", prerelease: false, draft: true, html_url: "https://example/draft" },
  ]);
  const stable = parseGitHubReleases(json, DEFAULT_IMAGE_REPO, false);
  assert.deepEqual(
    stable.releases.map((r) => r.version),
    ["0.2.1"],
  );
  assert.equal(stable.latestHost?.version, "0.1.5");
  assert.equal(isNewerSelfUpdate("0.1.0", stable.latestHost), true);
  assert.equal(isNewerSelfUpdate("0.1.5", stable.latestHost), false);

  const all = parseGitHubReleases(json, DEFAULT_IMAGE_REPO, true);
  assert.deepEqual(
    all.releases.map((r) => r.version),
    ["0.3.0-rc.1", "0.2.1"],
  );
});

test("mergeVersionChoices merges local and remote, marks latest and installed, and handles offline fallback", () => {
  const local = parseLocalImages(
    [
      `${DEFAULT_IMAGE_REPO}\t0.2.1\t1.2GB\t1d`,
      `${DEFAULT_IMAGE_REPO}\tlatest\t1.2GB\t1d`,
      `fw-humble\t0.3.0\t1.3GB\t1h`,
    ].join("\n"),
  );
  const remote = [
    {
      tag: "v0.3.0",
      version: "0.3.0",
      image: `${DEFAULT_IMAGE_REPO}:0.3.0`,
      prerelease: false,
      publishedAt: "",
      url: "",
    },
    {
      tag: "v0.2.1",
      version: "0.2.1",
      image: `${DEFAULT_IMAGE_REPO}:0.2.1`,
      prerelease: false,
      publishedAt: "",
      url: "",
    },
  ];
  const merged = mergeVersionChoices(local, remote);
  assert.deepEqual(
    merged.map((c) => [c.image, c.latest, c.installed, c.localBuild]),
    [
      [`${DEFAULT_IMAGE_REPO}:0.3.0`, true, false, false],
      [`${DEFAULT_IMAGE_REPO}:0.2.1`, false, true, false],
      ["fw-humble:0.3.0", false, true, true],
    ],
  );
  const offline = mergeVersionChoices([], []);
  assert.equal(offline.length, 1);
  assert.equal(offline[0]?.image, `${DEFAULT_IMAGE_REPO}:latest`);
});

test("packageNameProblem and dockerNewArgs", () => {
  assert.equal(packageNameProblem("diffbot_fw"), null);
  assert.notEqual(packageNameProblem("Bad-Name"), null);
  assert.notEqual(packageNameProblem("1bot"), null);
  assert.deepEqual(dockerNewArgs("demo", "/tmp/w", "ghcr.io/x/fw-humble:0.3.0", { uid: 1000, gid: 1000 }), [
    "run",
    "--rm",
    "--user",
    "1000:1000",
    "--volume",
    "/tmp/w:/w",
    "--workdir",
    "/w",
    "ghcr.io/x/fw-humble:0.3.0",
    "fw",
    "new",
    "demo",
  ]);
});

test("readDockerfileFwImage and upgradeDockerfileFwImage keep user layers intact", () => {
  const df = [
    "# comment",
    "ARG FW_IMAGE",
    "FROM ${FW_IMAGE:-ghcr.io/peichunhuang-1/fw-humble:0.2.1}",
    "RUN apt-get update",
  ].join("\n");
  assert.equal(readDockerfileFwImage(df), "ghcr.io/peichunhuang-1/fw-humble:0.2.1");
  const next = upgradeDockerfileFwImage(df, "ghcr.io/peichunhuang-1/fw-humble:0.3.0");
  assert.ok(next);
  assert.equal(readDockerfileFwImage(next), "ghcr.io/peichunhuang-1/fw-humble:0.3.0");
  assert.ok(next.includes("RUN apt-get update"));
});

test("Upgrade: a downgrade is told; fw robots migrate is offered to a project without the fixed robots root", () => {
  const r = "ghcr.io/o/fw-humble";
  assert.equal(imageTag(`${r}:0.3.0`), "0.3.0");
  assert.equal(imageTag("localhost:5000/fw-humble"), "");
  assert.equal(isDowngrade(`${r}:0.3.0`, `${r}:0.2.1`), true);
  assert.equal(isDowngrade(`${r}:0.2.1`, `${r}:0.3.0`), false);
  assert.equal(isDowngrade(`${r}:0.3.0`, "fw-humble:local"), false, "a local build is not a version");
  const old = '{\n  // "mounts": ["source=<host folder>,target=/robots,type=bind,readonly"],\n}\n';
  const readOnly =
    '{ "mounts": ["source=${localEnv:HOME}/.local/share/fw/assets/robots,target=/robots,type=bind,readonly"] }';
  const fixed = readOnly.replace(",readonly", "");
  assert.equal(needsRobotsMigrate(old, `${r}:0.3.0`), true);
  assert.equal(needsRobotsMigrate(old, `${r}:0.2.1`), false, "0.2 has no fixed root");
  assert.equal(needsRobotsMigrate(old, "fw-humble:local"), true);
  assert.equal(needsRobotsMigrate(fixed, `${r}:0.3.0`), false);
  assert.equal(needsRobotsMigrate(fixed, `${r}:0.4.0`), false);
  assert.equal(needsRobotsMigrate(readOnly, `${r}:0.3.1`), false, "0.3 only reads it");
  assert.equal(needsRobotsMigrate(readOnly, `${r}:0.4.0`), true, "fw robots sync writes there");
  assert.equal(needsRobotsMigrate(`// ${fixed}\n${readOnly}`, `${r}:0.4.0`), true, "a comment is no mount");
  assert.equal(needsRobotsMigrate(null, `${r}:0.3.0`), false);
  assert.deepEqual(dockerMigrateArgs("/p/demo", `${r}:0.3.0`, { uid: 1000, gid: 1000 }), [
    "run",
    "--rm",
    "--user",
    "1000:1000",
    "--volume",
    "/p/demo:/w",
    `${r}:0.3.0`,
    "fw",
    "robots",
    "migrate",
    "--root",
    "/w",
  ]);
});

test("a redirect: relative or absolute, https only, at most 5 hops", () => {
  const api = "https://api.github.com/repos/o/fw/releases";
  assert.equal(redirectTarget(api, "/repositories/1/releases", 5), "https://api.github.com/repositories/1/releases");
  assert.equal(redirectTarget(api, "https://example.org/x", 1), "https://example.org/x");
  assert.equal(redirectTarget(api, "http://example.org/x", 5), null, "not down to http");
  assert.equal(redirectTarget(api, "https://example.org/x", 0), null, "no hop left");
});

test("packageNameProblem: assets is taken (the shared robots' and worlds' folder)", () => {
  assert.match(packageNameProblem("assets") ?? "", /taken/);
  assert.equal(packageNameProblem("assets_bot"), null);
});

test("an fw editor from before 0.3 on this computer is offered for removal; 0.3 and its rcs are not", () => {
  assert.equal(isOldLocalEditor("0.2.1"), true);
  assert.equal(isOldLocalEditor("0.3.0-rc.1"), false);
  assert.equal(isOldLocalEditor("0.3.0"), false);
  assert.equal(isOldLocalEditor("dev"), false);
});

test("where fw-host runs: beside the window's folders, else it says to install it there", () => {
  assert.equal(wrongMachine(true, undefined), null); // this computer's own window
  assert.equal(wrongMachine(false, "ssh-remote"), null); // installed on the machine worked on
  assert.match(wrongMachine(true, "ssh-remote")!, /Install it there/);
  assert.match(wrongMachine(true, "dev-container")!, /inside a container/);
  const kinds = JSON.parse(readFileSync(join(__dirname, "../../package.json"), "utf8")).extensionKind;
  assert.deepEqual(kinds, ["workspace", "ui"]); // ui alone: VS Code refuses it on an SSH machine; ui first: the wrong one runs
});

test("the old editor is offered for removal where it is a leftover", () => {
  assert.equal(oldEditorIsLeftover(true, undefined, false), true);
  assert.equal(oldEditorIsLeftover(false, "ssh-remote", false), true);
  assert.equal(oldEditorIsLeftover(false, "ssh-remote", true), false); // a robot with fw's .deb works with it
  assert.equal(oldEditorIsLeftover(false, "dev-container", false), false);
  assert.equal(oldEditorIsLeftover(true, "ssh-remote", false), false);
});

test("the dev containers a deleted project left at a new one's path are found by its label", () => {
  assert.ok(containersOfArgs("/home/u/my project").includes("label=devcontainer.local_folder=/home/u/my project"));
  assert.ok(containersOfArgs("/p").includes("--all"), "a stopped one is started again by Dev Containers");
  assert.deepEqual(parseContainers("ab12\tcalm_cohen\trunning\ncd34\told\texited\n"), [
    { id: "ab12", name: "calm_cohen", running: true },
    { id: "cd34", name: "old", running: false },
  ]);
  assert.deepEqual(parseContainers(""), []);
});
