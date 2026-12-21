import * as assert from "node:assert/strict";
import { test } from "node:test";
import {
  compareSemver,
  DEFAULT_IMAGE_REPO,
  dockerNewArgs,
  isNewerSelfUpdate,
  mergeVersionChoices,
  packageNameProblem,
  parseGitHubReleases,
  parseLocalImages,
  readDockerfileFwImage,
  upgradeDockerfileFwImage,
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
  assert.equal(imgs[0].image, `${DEFAULT_IMAGE_REPO}:0.2.1`);
  assert.equal(imgs[0].localBuild, false);
  assert.equal(imgs[2].image, "fw-humble:0.3.0");
  assert.equal(imgs[2].localBuild, true);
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
    [`${DEFAULT_IMAGE_REPO}\t0.2.1\t1.2GB\t1d`, `${DEFAULT_IMAGE_REPO}\tlatest\t1.2GB\t1d`, `fw-humble\t0.3.0\t1.3GB\t1h`].join("\n"),
  );
  const remote = [
    { tag: "v0.3.0", version: "0.3.0", image: `${DEFAULT_IMAGE_REPO}:0.3.0`, prerelease: false, publishedAt: "", url: "" },
    { tag: "v0.2.1", version: "0.2.1", image: `${DEFAULT_IMAGE_REPO}:0.2.1`, prerelease: false, publishedAt: "", url: "" },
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
  assert.equal(offline[0].image, `${DEFAULT_IMAGE_REPO}:latest`);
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
