// Pure multi-version fw discovery, Dockerfile upgrade, and Docker command builders (zero vscode dependencies).

export const DEFAULT_IMAGE_REPO = "ghcr.io/peichunhuang-1/fw-humble";
const LOCAL_IMAGE_REPO = "fw-humble";

export interface LocalImage {
  image: string; // full repo:tag
  repo: string;
  tag: string;
  size: string;
  created: string;
  localBuild: boolean; // true for local `fw-humble:<tag>`, false for registry `<imageRepo>:<tag>`
}

export interface RemoteRelease {
  tag: string; // git tag, e.g. "v0.3.0"
  version: string; // image tag, e.g. "0.3.0" or "0.3.0-rc.1"
  image: string; // `<imageRepo>:<version>`
  prerelease: boolean;
  publishedAt: string;
  url: string;
}

export interface SelfUpdateInfo {
  version: string;
  downloadUrl: string;
  releaseUrl: string;
}

export interface VersionChoice {
  version: string;
  image: string;
  installed: boolean;
  localBuild: boolean;
  prerelease: boolean;
  latest: boolean;
  size?: string;
}

/** `docker run` of `fw robots migrate` on a project with the image it upgrades to (the fixed robots root, fw 0.3). */
export function dockerMigrateArgs(
  projectDir: string,
  image: string,
  ids: { uid: number; gid: number } | null,
): string[] {
  return [
    "run",
    "--rm",
    ...(ids ? ["--user", `${ids.uid}:${ids.gid}`] : []),
    "--volume",
    `${projectDir}:/w`,
    image,
    "fw",
    "robots",
    "migrate",
    "--root",
    "/w",
  ];
}

/** The tag of an image reference (fw-humble:0.3.0 -> 0.3.0), "" when it has none. */
export function imageTag(image: string): string {
  const colon = image.lastIndexOf(":");
  return colon > image.lastIndexOf("/") ? image.slice(colon + 1) : "";
}

/** Going from `current` to `target` is to an older fw (both tags versions; a local build is neither). */
export function isDowngrade(current: string, target: string): boolean {
  const a = imageTag(current);
  const b = imageTag(target);
  return parseSemver(a) !== null && parseSemver(b) !== null && compareSemver(b, a) < 0;
}

/** Strip JSONC line (`//`) and block (`/* ... *\/`) comments while preserving string literals. */
function stripJsoncComments(text: string): string {
  let out = "";
  for (let i = 0; i < text.length;) {
    const c = text[i];
    const next = text[i + 1];
    if (c === '"') {
      out += c;
      i++;
      while (i < text.length) {
        const ch = text[i++];
        out += ch;
        if (ch === "\\" && i < text.length) out += text[i++];
        else if (ch === '"') break;
      }
    } else if (c === "/" && next === "/") {
      i += 2;
      while (i < text.length && text[i] !== "\n") i++;
    } else if (c === "/" && next === "*") {
      i += 2;
      while (i + 1 < text.length && !(text[i] === "*" && text[i + 1] === "/")) i++;
      i += 2;
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

/** The project's devcontainer.json does not mount the fixed robots root as fw at the target version has it (fw robots
 *  migrate does it): not at all, or read-only, where fw robots sync cannot write; null: there is no such file. */
export function needsRobotsMigrate(devcontainerText: string | null, target: string): boolean {
  if (devcontainerText === null) return false;
  const mount = /"[^"]*\.local\/share\/fw\/assets\/robots,target=[^"]*"/.exec(
    stripJsoncComments(devcontainerText),
  )?.[0];
  const since = mount === undefined ? 3 : 4; // fw 0.3 has the fixed root, fw 0.4 writes to it
  if (mount !== undefined && !/,(readonly|ro)\b/.test(mount)) return false;
  const tag = parseSemver(imageTag(target));
  return tag === null || tag.major > 0 || tag.minor >= since; // a local build: likely
}

/** The fw graph editor's id: before fw 0.3 it was installed on the host too; now it runs in the dev container. */
export const EDITOR_ID = "fw.fw-graph-editor";

/** An fw editor this old, installed on this computer, only doubles fw: New project… (fw-host's here). */
export function isOldLocalEditor(version: string): boolean {
  return parseSemver(version) !== null && compareSemver(version, "0.3.0-rc.0") < 0;
}

interface ParsedSemver {
  major: number;
  minor: number;
  patch: number;
  rc: number | null; // null means final release (sorts AFTER any -rc.N)
}

function parseSemver(raw: string): ParsedSemver | null {
  const m = raw
    .trim()
    .replace(/^v/, "")
    .match(/^(\d+)\.(\d+)\.(\d+)(?:-rc\.(\d+))?$/);
  if (!m) return null;
  return {
    major: Number(m[1]),
    minor: Number(m[2]),
    patch: Number(m[3]),
    rc: m[4] === undefined ? null : Number(m[4]),
  };
}

/** Descending-friendly SemVer comparator: returns > 0 when a > b, < 0 when a < b, 0 when equal. */
export function compareSemver(a: string, b: string): number {
  const pa = parseSemver(a);
  const pb = parseSemver(b);
  if (pa && pb) {
    if (pa.major !== pb.major) return pa.major - pb.major;
    if (pa.minor !== pb.minor) return pa.minor - pb.minor;
    if (pa.patch !== pb.patch) return pa.patch - pb.patch;
    if (pa.rc === null && pb.rc === null) return 0;
    if (pa.rc === null) return 1;
    if (pb.rc === null) return -1;
    return pa.rc - pb.rc;
  }
  if (pa) return 1;
  if (pb) return -1;
  return a.localeCompare(b);
}

/** Parses `docker images --format "{{.Repository}}\t{{.Tag}}\t{{.Size}}\t{{.CreatedSince}}"` output. */
export function parseLocalImages(stdout: string, imageRepo = DEFAULT_IMAGE_REPO): LocalImage[] {
  const repo = imageRepo.trim() || DEFAULT_IMAGE_REPO;
  const out: LocalImage[] = [];
  const seen = new Set<string>();
  for (const line of stdout.split(/\r?\n/)) {
    if (!line.trim()) continue;
    const [r = "", tag = "", size = "", created = ""] = line.split("\t");
    if (!tag || tag === "<none>") continue;
    const localBuild = r === LOCAL_IMAGE_REPO;
    if (!localBuild && r !== repo) continue;
    const image = `${r}:${tag}`;
    if (seen.has(image)) continue;
    seen.add(image);
    out.push({ image, repo: r, tag, size: size.trim(), created: created.trim(), localBuild });
  }
  out.sort((a, b) => {
    if (a.localBuild !== b.localBuild) return a.localBuild ? 1 : -1;
    return compareSemver(b.tag, a.tag);
  });
  return out;
}

/** Parses GitHub Releases JSON into fw versions and optional newer fw-host .vsix metadata. */
export function parseGitHubReleases(
  jsonText: string,
  imageRepo = DEFAULT_IMAGE_REPO,
  includePrereleases = false,
): { releases: RemoteRelease[]; latestHost: SelfUpdateInfo | null } {
  const repo = imageRepo.trim() || DEFAULT_IMAGE_REPO;
  let parsed: unknown;
  try {
    parsed = JSON.parse(jsonText);
  } catch {
    return { releases: [], latestHost: null };
  }
  if (!Array.isArray(parsed)) return { releases: [], latestHost: null };

  const releases: RemoteRelease[] = [];
  let latestHost: SelfUpdateInfo | null = null;

  for (const item of parsed) {
    if (!item || typeof item !== "object") continue;
    const rec = item as Record<string, unknown>;
    if (rec.draft === true) continue;
    const tag = typeof rec.tag_name === "string" ? rec.tag_name.trim() : "";
    const prerelease = rec.prerelease === true || /-rc\./.test(tag);
    const url = typeof rec.html_url === "string" ? rec.html_url : "";
    const publishedAt = typeof rec.published_at === "string" ? rec.published_at : "";

    // Check bundled fw-host-<ver>.vsix in non-prerelease releases for optional self-update hints
    if (!prerelease && Array.isArray(rec.assets)) {
      for (const a of rec.assets) {
        if (!a || typeof a !== "object") continue;
        const asset = a as Record<string, unknown>;
        const name = typeof asset.name === "string" ? asset.name : "";
        const dl = typeof asset.browser_download_url === "string" ? asset.browser_download_url : "";
        const m = name.match(/^fw-host-(\d+\.\d+\.\d+)\.vsix$/);
        const ver = m?.[1];
        if (ver && dl && (!latestHost || compareSemver(ver, latestHost.version) > 0)) {
          latestHost = { version: ver, downloadUrl: dl, releaseUrl: url };
        }
      }
    }

    const version = tag.replace(/^v/, "");
    if (!parseSemver(version)) continue;
    if (prerelease && !includePrereleases) continue;
    releases.push({ tag, version, image: `${repo}:${version}`, prerelease, publishedAt, url });
  }

  releases.sort((a, b) => compareSemver(b.version, a.version));
  return { releases, latestHost };
}

/** Merges remote releases and local Docker images into a deduplicated, sorted choice list. */
export function mergeVersionChoices(
  local: LocalImage[],
  remote: RemoteRelease[],
  imageRepo = DEFAULT_IMAGE_REPO,
): VersionChoice[] {
  const repo = imageRepo.trim() || DEFAULT_IMAGE_REPO;
  const byImage = new Map<string, VersionChoice>();
  const latestStable = remote.find((r) => !r.prerelease)?.version ?? null;

  for (const r of remote) {
    byImage.set(r.image, {
      version: r.version,
      image: r.image,
      installed: false,
      localBuild: false,
      prerelease: r.prerelease,
      latest: r.version === latestStable,
    });
  }

  for (const img of local) {
    // Skip redundant moving alias tags when the exact version is already present
    if (!img.localBuild && (img.tag === "latest" || /^\d+\.\d+$/.test(img.tag)) && byImage.size > 0) continue;
    const hit = byImage.get(img.image);
    if (hit) {
      hit.installed = true;
      hit.size = img.size;
    } else {
      byImage.set(img.image, {
        version: img.tag,
        image: img.image,
        installed: true,
        localBuild: img.localBuild,
        prerelease: /-rc\./.test(img.tag),
        latest: false,
        size: img.size,
      });
    }
  }

  const out = [...byImage.values()];
  out.sort((a, b) => {
    if (a.latest !== b.latest) return a.latest ? -1 : 1;
    if (a.localBuild !== b.localBuild) return a.localBuild ? 1 : -1;
    return compareSemver(b.version, a.version);
  });

  // Offline & no local images yet: always offer `latest` as a usable fallback
  if (out.length === 0) {
    out.push({
      version: "latest",
      image: `${repo}:latest`,
      installed: false,
      localBuild: false,
      prerelease: false,
      latest: true,
    });
  }
  return out;
}

const DOCKERFILE_FROM_RE = /^(FROM\s+(?:--\S+\s+)*\$\{FW_IMAGE:-)([^}\s]+)(\}.*)$/m;
// An fw image's last path segment is fw-<ROS distribution>; its tag is any (a release's version, or a local build's)
const DOCKERFILE_PLAIN_FROM_RE = /^(FROM\s+(?:--\S+\s+)*)((?:\S*\/)?fw-(?:humble|iron|jazzy|kilted|rolling):\S+)(.*)$/m;

/** Reads the base fw image pinned by `.devcontainer/Dockerfile`, or null if not recognized. */
export function readDockerfileFwImage(text: string): string | null {
  const m = text.match(DOCKERFILE_FROM_RE) ?? text.match(DOCKERFILE_PLAIN_FROM_RE);
  return m?.[2] ?? null;
}

/** Replaces the base fw image pinned in `.devcontainer/Dockerfile`, keeping comments and user layers intact. */
export function upgradeDockerfileFwImage(text: string, targetImage: string): string | null {
  if (DOCKERFILE_FROM_RE.test(text)) {
    return text.replace(DOCKERFILE_FROM_RE, `$1${targetImage}$3`);
  }
  if (DOCKERFILE_PLAIN_FROM_RE.test(text)) {
    return text.replace(DOCKERFILE_PLAIN_FROM_RE, `$1${targetImage}$3`);
  }
  return null;
}

export function isNewerSelfUpdate(currentVersion: string, candidate: SelfUpdateInfo | null): boolean {
  if (!candidate) return false;
  return compareSemver(candidate.version, currentVersion) > 0;
}

/** Why projects cannot be made or changed from here, or null. fw-host runs where it is installed (extensionKind
 *  workspace, else ui): on this computer in a window of another machine, the folders are that machine's and Docker
 *  is this one's. */
export function wrongMachine(runsHere: boolean, remoteName: string | undefined): string | null {
  if (!runsHere || !remoteName) return null;
  if (remoteName === "dev-container" || remoteName === "attached-container")
    return "This window is inside a container, and fw-host works on the machine that runs it: run the command in a window of that machine (File > Close Remote Connection).";
  return (
    "This window's folders are on another machine, and fw-host is installed on this computer only. Install it there " +
    "too: in this window's terminal, code --install-extension fw-host-<version>.vsix (Docker must be on that machine)."
  );
}

// Dev Containers finds a project's container by the folder's path (this label). When the folder was deleted and made
// again, the container of the deleted one still has that one mounted: the new project opens in it with no files.
export const containersOfArgs = (folder: string): string[] => [
  "ps",
  "--all",
  "--filter",
  `label=devcontainer.local_folder=${folder}`,
  "--format",
  "{{.ID}}\t{{.Names}}\t{{.State}}",
];

export function parseContainers(stdout: string): { id: string; name: string; running: boolean }[] {
  return stdout
    .split(/\r?\n/)
    .map((l) => l.trim().split("\t"))
    .filter((c): c is [string, string, string] => c.length === 3)
    .map(([id, name, state]) => ({ id, name, running: state === "running" }));
}

/** Whether an old fw editor beside fw-host is a leftover: not in a container (its editor is the project's), and not
 *  where fw itself is installed (the .deb: a machine without Docker works with that editor). */
export function oldEditorIsLeftover(runsHere: boolean, remoteName: string | undefined, nativeFw: boolean): boolean {
  if (nativeFw) return false;
  return !remoteName || (!runsHere && (remoteName === "ssh-remote" || remoteName === "wsl" || remoteName === "tunnel"));
}
