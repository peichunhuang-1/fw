// The host's reading of a project's devcontainer.json and Dockerfile
import * as assert from "node:assert/strict";
import { test } from "node:test";
import { needsRobotsMigrate, readDockerfileFwImage, upgradeDockerfileFwImage } from "../src/versions";

test("needsRobotsMigrate does not take a commented-out robots mount for one", () => {
  const devcontainer = [
    "{",
    "  // legacy note: source=${localEnv:HOME}/.local/share/fw/assets/robots",
    '  "mounts": []',
    "}",
  ].join("\n");
  assert.equal(
    needsRobotsMigrate(devcontainer, "ghcr.io/peichunhuang-1/fw-humble:0.3.0"),
    true,
    "commented-out robots mount should still require migration",
  );
});

test("upgradeDockerfileFwImage reads an fw image of another ROS distribution", () => {
  const dockerfile = "FROM ghcr.io/peichunhuang-1/fw-jazzy:0.4.0\nRUN echo ok\n";
  const upgraded = upgradeDockerfileFwImage(dockerfile, "ghcr.io/peichunhuang-1/fw-jazzy:0.5.0");
  assert.notEqual(upgraded, null, "expected upgradeDockerfileFwImage to match fw-jazzy base image");
});

test("upgradeDockerfileFwImage reads FROM --platform=...", () => {
  const dockerfile = "FROM --platform=linux/amd64 ghcr.io/peichunhuang-1/fw-humble:0.2.0\n";
  const upgraded = upgradeDockerfileFwImage(dockerfile, "ghcr.io/peichunhuang-1/fw-humble:0.3.0");
  assert.notEqual(upgraded, null, "expected upgradeDockerfileFwImage to match FROM --platform=...");
});

test("readDockerfileFwImage takes no other image whose name has fw- in it for fw's", () => {
  assert.equal(readDockerfileFwImage("FROM my-fw-tools:1\n"), null);
  assert.equal(readDockerfileFwImage("FROM ghcr.io/acme/fw-tools:1\n"), null);
  assert.equal(readDockerfileFwImage("FROM ghcr.io/acme/my-fw-humble:0.3.0\n"), null);
  assert.equal(readDockerfileFwImage("FROM fw-humble:0.3.0-rc.2\n"), "fw-humble:0.3.0-rc.2");
  assert.equal(readDockerfileFwImage("FROM fw-humble:0.3\n"), "fw-humble:0.3");
  assert.equal(readDockerfileFwImage("FROM fw-humble:local\n"), "fw-humble:local");
  assert.notEqual(upgradeDockerfileFwImage("FROM fw-humble:local\n", "fw-humble:0.3.0"), null);
  assert.equal(readDockerfileFwImage("FROM fw-humble:dev\n"), "fw-humble:dev");
  assert.equal(
    readDockerfileFwImage("FROM ghcr.io/peichunhuang-1/fw-humble:latest\n"),
    "ghcr.io/peichunhuang-1/fw-humble:latest",
  );
});
