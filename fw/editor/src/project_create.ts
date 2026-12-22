// Creating a project. The template lives only in fw new: fw's own if it is installed here, else the base image's.
import * as path from "node:path";
import type { FwRun } from "./fw_process";
import { lastLine, runFw } from "./fw_process";

const PULL_TIMEOUT_MS = 10 * 60_000; // docker may first fetch the image

export const packageNameProblem = (name: string): string | null =>
  /^[a-z][a-z0-9_]*$/.test(name) ? null : "Lowercase letters, digits and _, starting with a letter";

// fw's release of this version on the registry, as fw new names it (fw/CMakeLists.txt FW_IMAGE_REPO)
const FW_IMAGE_REPO = "ghcr.io/peichunhuang-1/fw-humble";
export const baseImage = (setting: string, version: string): string => setting.trim() || `${FW_IMAGE_REPO}:${version}`;

// The files must belong to whoever runs this, and not to the container's root
export function dockerNewArgs(
  name: string,
  parent: string,
  image: string,
  ids: { uid: number; gid: number } | null,
): string[] {
  return [
    "run",
    "--rm",
    ...(ids ? ["--user", `${ids.uid}:${ids.gid}`] : []),
    "--volume",
    `${parent}:/w`,
    "--workdir",
    "/w",
    image,
    "fw",
    "new",
    name,
  ];
}

function failure(what: string, run: FwRun): string | null {
  switch (run.kind) {
    case "timeout":
      return `${what} did not finish in time`;
    case "failed":
      return `${what}: ${run.message}`;
    case "not_found":
      return `${what} was not found`;
  }
  if (!run.signal && run.code === 0) return null;
  const why = lastLine(run.stderr); // fw new names itself
  return why.startsWith(what) ? why : `${what}: ${why}`;
}

// The folder made, or why not
export async function createProject(
  name: string,
  parent: string,
  image: string,
): Promise<{ folder: string } | { error: string }> {
  const options = { cwd: parent, env: process.env, signal: new AbortController().signal };
  const local = await runFw(["new", name, "--path", parent], options);
  let error: string | null;
  if (local.kind === "not_found") {
    const ids = process.getuid && process.getgid ? { uid: process.getuid(), gid: process.getgid() } : null;
    const docker = await runFw(dockerNewArgs(name, parent, image, ids), {
      ...options,
      program: "docker",
      timeoutMs: PULL_TIMEOUT_MS,
    });
    error =
      docker.kind === "not_found"
        ? "neither fw nor docker was found on the PATH"
        : failure(`docker run ${image}`, docker);
  } else {
    error = failure("fw new", local);
  }
  return error ? { error } : { folder: path.join(parent, name) };
}
