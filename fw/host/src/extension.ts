// fw Host Launcher (zero runtime dependencies).
// Lives on the machine with Docker, never in a project's container: this computer, or one worked on over SSH
// (extensionKind ["workspace", "ui"]: where it is installed, the window's machine first), decoupled from any single fw release: creates projects with any fw version via Docker,
// manages local fw-humble images, and upgrades existing projects' .devcontainer/Dockerfile base image.
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import * as vscode from "vscode";
import { dockerNewArgs, packageNameProblem } from "../../shared/new_project";
import { fetchText, lastLine, runDocker } from "./docker";
import type { LocalImage, RemoteRelease, SelfUpdateInfo, VersionChoice } from "./versions";
import {
  containersOfArgs,
  DEFAULT_IMAGE_REPO,
  dockerMigrateArgs,
  EDITOR_ID,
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
} from "./versions";

const DEV_CONTAINERS_ID = "ms-vscode-remote.remote-containers";
const PULL_TIMEOUT_MS = 10 * 60_000;
const SELF_UPDATE_INTERVAL_MS = 7 * 24 * 60 * 60 * 1000;
const LAST_CHECK_KEY = "fwHost.lastSelfUpdateCheck";
const DISMISSED_VER_KEY = "fwHost.dismissedUpdateVersion";

interface HostSettings {
  imageRepo: string;
  releasesApi: string;
  includePrereleases: boolean;
  checkSelfUpdates: boolean;
}

function readSettings(): HostSettings {
  const cfg = vscode.workspace.getConfiguration("fwHost");
  return {
    imageRepo: (cfg.get<string>("imageRepo", DEFAULT_IMAGE_REPO) || DEFAULT_IMAGE_REPO).trim(),
    releasesApi: cfg
      .get<string>("releasesApi", "https://api.github.com/repos/peichunhuang-1/fw/releases?per_page=30")
      .trim(),
    includePrereleases: cfg.get<boolean>("includePrereleases", false),
    checkSelfUpdates: cfg.get<boolean>("checkSelfUpdates", true),
  };
}

async function discoverVersions(settings: HostSettings): Promise<{
  local: LocalImage[];
  remote: RemoteRelease[];
  latestHost: SelfUpdateInfo | null;
  dockerMissing: boolean;
}> {
  const [dockerRes, remoteJson] = await Promise.all([
    runDocker(["images", "--format", "{{.Repository}}\t{{.Tag}}\t{{.Size}}\t{{.CreatedSince}}"], { timeoutMs: 15_000 }),
    settings.releasesApi ? fetchText(settings.releasesApi) : Promise.resolve(null),
  ]);
  const local = dockerRes.ok ? parseLocalImages(dockerRes.stdout, settings.imageRepo) : [];
  const { releases: remote, latestHost } = remoteJson
    ? parseGitHubReleases(remoteJson, settings.imageRepo, settings.includePrereleases)
    : { releases: [], latestHost: null };
  return { local, remote, latestHost, dockerMissing: dockerRes.notFound === true };
}

function formatChoiceItem(c: VersionChoice): vscode.QuickPickItem & { image: string } {
  const badges: string[] = [];
  if (c.latest) badges.push("latest");
  if (c.localBuild) badges.push("local build");
  if (c.installed) badges.push(c.size ? `installed · ${c.size}` : "installed");
  else badges.push("pull on create");
  if (c.prerelease) badges.push("pre-release");
  return {
    label: c.localBuild ? `fw-humble:${c.version}` : `fw ${c.version}`,
    description: badges.join(" · "),
    detail: c.image,
    image: c.image,
  };
}

async function pickVersion(title: string, settings: HostSettings): Promise<string | undefined> {
  const discovered = await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: "fw: Discovering available versions…" },
    () => discoverVersions(settings),
  );
  if (discovered.dockerMissing) {
    void vscode.window.showErrorMessage(
      "fw: Docker was not found on PATH. Install Docker to create or run fw projects.",
    );
    return undefined;
  }
  const choices = mergeVersionChoices(discovered.local, discovered.remote, settings.imageRepo);
  const CUSTOM = "\0custom";
  const items: (vscode.QuickPickItem & { image: string })[] = [
    ...choices.map(formatChoiceItem),
    {
      label: "$(edit) Custom image or tag…",
      description: `e.g. 0.3.0 or ${settings.imageRepo}:0.3.0-rc.1`,
      image: CUSTOM,
    },
  ];
  const picked = await vscode.window.showQuickPick(items, { title, placeHolder: "Select an fw version" });
  if (!picked) return undefined;
  if (picked.image !== CUSTOM) return picked.image;
  const raw = await vscode.window.showInputBox({
    title,
    prompt: `Enter an fw version tag (expanded with ${settings.imageRepo}:<tag>) or a full Docker image name`,
    placeHolder: "0.3.0",
    validateInput: (v) => (v.trim() ? null : "Enter a version tag or image name"),
  });
  if (!raw) return undefined;
  const trimmed = raw.trim();
  return trimmed.includes(":") ? trimmed : `${settings.imageRepo}:${trimmed.replace(/^v/, "")}`;
}

/** Says so and returns true when this window's folders are not on the machine fw-host runs on. */
function onWrongMachine(runsHere: boolean): boolean {
  const why = wrongMachine(runsHere, vscode.env.remoteName);
  if (why) void vscode.window.showErrorMessage(`fw: ${why}`);
  return why !== null;
}

async function newProjectCommand(runsHere: boolean): Promise<void> {
  if (onWrongMachine(runsHere)) return;
  const settings = readSettings();
  const image = await pickVersion("New fw Project — Select fw Version", settings);
  if (!image) return;

  const pickedFolders = await vscode.window.showOpenDialog({
    canSelectFolders: true,
    canSelectFiles: false,
    canSelectMany: false,
    title: "Where to create the fw project",
    openLabel: "Create here",
  });
  const parent = pickedFolders?.[0]?.fsPath;
  if (!parent) return;

  const name = await vscode.window.showInputBox({
    title: "New fw Project — Project Name",
    prompt: "Project name (a ROS package name: lowercase letters, digits and _, starting with a letter)",
    validateInput: packageNameProblem,
  });
  if (!name) return;

  const folder = path.join(parent, name);
  const isNew = !fs.existsSync(folder);
  const ids = process.getuid && process.getgid ? { uid: process.getuid(), gid: process.getgid() } : null;
  const res = await vscode.window.withProgress(
    {
      location: vscode.ProgressLocation.Notification,
      title: `Creating '${name}' with ${image} (pulling image if needed)…`,
    },
    () => runDocker(dockerNewArgs(name, parent, image, ids), { cwd: parent, timeoutMs: PULL_TIMEOUT_MS }),
  );

  if (!res.ok) {
    const why = res.notFound
      ? "docker was not found on PATH"
      : res.timedOut
        ? "docker timed out while pulling or running the image"
        : lastLine(res.stderr) || `docker exited with code ${res.code}`;
    void vscode.window.showErrorMessage(`fw: New project failed: ${why}`);
    return;
  }

  if (isNew) await offerOldContainersRemoval(folder);
  const uri = vscode.Uri.file(folder);
  const openContainer = "Open in Container";
  const openLocal = "Open Folder";
  const action = await vscode.window.showInformationMessage(
    `Created fw project '${name}' (${image}).`,
    openContainer,
    openLocal,
  );
  if (action === openContainer) {
    await openInContainer(uri);
  } else if (action === openLocal) {
    await vscode.commands.executeCommand("vscode.openFolder", uri);
  }
}

/** The dev containers of a deleted project whose path the new one has: they show that one's folder, which is empty now. */
async function offerOldContainersRemoval(folder: string): Promise<void> {
  const res = await runDocker(containersOfArgs(folder));
  const old = res.ok ? parseContainers(res.stdout) : [];
  if (old.length === 0) return;
  const list = old.map((c) => c.name + (c.running ? " (running)" : "")).join(", ");
  const remove = "Remove Old Container";
  const pick = await vscode.window.showWarningMessage(
    `An earlier project in ${folder} was deleted, and its dev container is still there: ${list}.`,
    {
      modal: true,
      detail:
        "The new project would open in that container and show no files. Removing it also removes what was installed " +
        "or saved only inside it. If you keep it, run Dev Containers: Rebuild Container after opening the project.",
    },
    remove,
  );
  if (pick !== remove) return;
  const removed = await runDocker(["rm", "--force", ...old.map((c) => c.id)]);
  if (!removed.ok)
    void vscode.window.showErrorMessage(`fw: The old container was not removed: ${lastLine(removed.stderr)}`);
}

/** Opens the project in its dev container. Without the Dev Containers extension it offers to install it: opened on
 *  this computer instead, the project has no fw and nothing says why. */
async function openInContainer(uri: vscode.Uri): Promise<void> {
  const open = () => vscode.commands.executeCommand("remote-containers.openFolder", uri);
  const openLocal = "Open Folder Here";
  let why: string;
  try {
    await open();
    return;
  } catch (e) {
    why = e instanceof Error ? e.message : String(e);
  }
  // Over SSH Dev Containers runs on the other side, where getExtension does not see it: its command says
  const missing = !vscode.extensions.getExtension(DEV_CONTAINERS_ID) && /command .* not found/i.test(why);
  const install = "Install Dev Containers";
  const pick = await vscode.window.showWarningMessage(
    missing
      ? "The project opens in its container with the Dev Containers extension, which is not installed. fw is in the " +
          "container: opened on this computer, the project has no fw."
      : `The project did not open in its container: ${why}`,
    { modal: true },
    ...(missing ? [install, openLocal] : [openLocal]),
  );
  if (pick === openLocal) {
    await vscode.commands.executeCommand("vscode.openFolder", uri);
  } else if (pick === install) {
    try {
      await vscode.window.withProgress(
        { location: vscode.ProgressLocation.Notification, title: "Installing Dev Containers…" },
        () => vscode.commands.executeCommand("workbench.extensions.installExtension", DEV_CONTAINERS_ID),
      );
      await open();
    } catch (e) {
      void vscode.window.showErrorMessage(
        `fw: ${e instanceof Error ? e.message : String(e)}. Install the Dev Containers extension (${DEV_CONTAINERS_ID}), ` +
          `then open ${uri.fsPath} and run Dev Containers: Reopen in Container.`,
      );
    }
  }
}

async function manageVersionsCommand(): Promise<void> {
  const settings = readSettings();
  const discovered = await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: "fw: Checking local and remote images…" },
    () => discoverVersions(settings),
  );
  if (discovered.dockerMissing) {
    void vscode.window.showErrorMessage("fw: Docker was not found on PATH.");
    return;
  }
  const choices = mergeVersionChoices(discovered.local, discovered.remote, settings.imageRepo);
  const items = choices.map((c) => ({ ...formatChoiceItem(c), choice: c }));
  const picked = await vscode.window.showQuickPick(items, {
    title: "fw Versions & Docker Images",
    placeHolder: "Select a version to pull or remove",
  });
  if (!picked) return;

  const actions: string[] = picked.choice.installed
    ? picked.choice.localBuild
      ? ["Remove local image"]
      : ["Re-pull image", "Remove local image"]
    : ["Pull image"];
  const action = await vscode.window.showQuickPick(actions, {
    title: picked.choice.image,
    placeHolder: "Choose an action",
  });
  if (!action) return;

  if (action === "Pull image" || action === "Re-pull image") {
    const res = await vscode.window.withProgress(
      { location: vscode.ProgressLocation.Notification, title: `Pulling ${picked.choice.image}…` },
      () => runDocker(["pull", picked.choice.image], { timeoutMs: PULL_TIMEOUT_MS }),
    );
    if (!res.ok) void vscode.window.showErrorMessage(`Pull failed: ${lastLine(res.stderr)}`);
    else void vscode.window.showInformationMessage(`Pulled ${picked.choice.image}.`);
  } else if (action === "Remove local image") {
    const confirm = await vscode.window.showWarningMessage(
      `Remove local Docker image ${picked.choice.image}?`,
      { modal: true },
      "Remove",
    );
    if (confirm !== "Remove") return;
    const res = await runDocker(["rmi", picked.choice.image]);
    if (!res.ok) void vscode.window.showErrorMessage(`Remove failed: ${lastLine(res.stderr)}`);
    else void vscode.window.showInformationMessage(`Removed ${picked.choice.image}.`);
  }
}

async function upgradeProjectCommand(runsHere: boolean): Promise<void> {
  if (onWrongMachine(runsHere)) return;
  const settings = readSettings();
  // Default to the current workspace folder if it has a .devcontainer/Dockerfile
  let projectDir = vscode.workspace.workspaceFolders
    ?.map((f) => f.uri.fsPath)
    .find((d) => fs.existsSync(path.join(d, ".devcontainer", "Dockerfile")));

  if (!projectDir) {
    const picked = await vscode.window.showOpenDialog({
      canSelectFolders: true,
      canSelectFiles: false,
      canSelectMany: false,
      title: "Select an fw project folder to upgrade",
      openLabel: "Select Project",
    });
    projectDir = picked?.[0]?.fsPath;
  }
  if (!projectDir) return;

  const dockerfile = path.join(projectDir, ".devcontainer", "Dockerfile");
  if (!fs.existsSync(dockerfile)) {
    void vscode.window.showErrorMessage(`No .devcontainer/Dockerfile found in ${projectDir}.`);
    return;
  }
  const text = fs.readFileSync(dockerfile, "utf8");
  const current = readDockerfileFwImage(text);
  if (!current) {
    void vscode.window.showErrorMessage(`${dockerfile} does not pin an fw-humble base image.`);
    return;
  }

  const target = await pickVersion(`Upgrade ${path.basename(projectDir)} (currently ${current})`, settings);
  if (!target || target === current) return;
  if (isDowngrade(current, target)) {
    const go = await vscode.window.showWarningMessage(
      `${target} is older than ${current}: the project may use what ${current} added, and its build/ install/ ` +
        "were built by the newer fw. Go back anyway?",
      { modal: true },
      "Downgrade",
    );
    if (go !== "Downgrade") return;
  }

  const updated = upgradeDockerfileFwImage(text, target);
  if (!updated) {
    void vscode.window.showErrorMessage(`Could not update FROM line in ${dockerfile}.`);
    return;
  }
  fs.writeFileSync(dockerfile, updated, "utf8");
  let migrated = "";
  const dcFile = path.join(projectDir, ".devcontainer", "devcontainer.json");
  const dcText = fs.existsSync(dcFile) ? fs.readFileSync(dcFile, "utf8") : null;
  if (needsRobotsMigrate(dcText, target)) {
    const run: vscode.MessageItem = { title: "Update devcontainer.json" };
    const later: vscode.MessageItem = { title: "Later", isCloseAffordance: true };
    // modal: a notification hides itself after some seconds, with the version changed and the mount not
    const pick = await vscode.window.showInformationMessage(
      `${target} mounts the shared robots folder (~/.local/share/fw/assets/robots) at /robots: ` +
        `${path.basename(projectDir)}'s devcontainer.json does not yet, or only for reading. Update it now with fw robots migrate ` +
        "(your other settings stay)?",
      { modal: true },
      run,
      later,
    );
    if (pick === run) {
      const ids = process.getuid && process.getgid ? { uid: process.getuid(), gid: process.getgid() } : null;
      const res = await vscode.window.withProgress(
        { location: vscode.ProgressLocation.Notification, title: `fw robots migrate with ${target}…` },
        () => runDocker(dockerMigrateArgs(projectDir, target, ids), { timeoutMs: PULL_TIMEOUT_MS }),
      );
      migrated = res.ok
        ? " devcontainer.json now mounts the shared robots folder."
        : ` fw robots migrate failed (${lastLine(res.stderr) || `exit ${res.code}`}): run it in the container.`;
    } else {
      migrated = " Run 'fw robots migrate' in the container for the shared robots folder (then Rebuild again).";
    }
  }
  void vscode.window.showInformationMessage(
    `Updated ${path.basename(projectDir)} to ${target}.${migrated} Next: Rebuild Container, remove build/ install/ log/, rebuild with colcon build, and run 'fw skill --update'.`,
  );
}

async function maybeCheckSelfUpdate(context: vscode.ExtensionContext): Promise<void> {
  const settings = readSettings();
  if (!settings.checkSelfUpdates || !settings.releasesApi) return;
  const last = context.globalState.get<number>(LAST_CHECK_KEY, 0);
  if (Date.now() - last < SELF_UPDATE_INTERVAL_MS) return;
  await context.globalState.update(LAST_CHECK_KEY, Date.now());

  const currentVersion = String((context.extension.packageJSON as { version?: string }).version ?? "0.0.0");
  const body = await fetchText(settings.releasesApi, 5_000);
  if (!body) return;
  const { latestHost } = parseGitHubReleases(body, settings.imageRepo, false);
  if (!latestHost || !isNewerSelfUpdate(currentVersion, latestHost)) return;
  if (context.globalState.get<string>(DISMISSED_VER_KEY) === latestHost.version) return;

  const open = "Open Release";
  const skip = "Skip this version";
  const choice = await vscode.window.showInformationMessage(
    `fw Host Launcher ${latestHost.version} is available (installed: ${currentVersion}).`,
    open,
    skip,
  );
  if (choice === open && latestHost.releaseUrl) {
    await vscode.env.openExternal(vscode.Uri.parse(latestHost.releaseUrl));
  } else if (choice === skip) {
    await context.globalState.update(DISMISSED_VER_KEY, latestHost.version);
  }
}

export function activate(context: vscode.ExtensionContext): void {
  const runsHere = context.extension.extensionKind === vscode.ExtensionKind.UI;
  context.subscriptions.push(
    vscode.commands.registerCommand("fwHost.newProject", () => newProjectCommand(runsHere)),
    vscode.commands.registerCommand("fwHost.manageVersions", () => manageVersionsCommand()),
    vscode.commands.registerCommand("fwHost.upgradeProject", () => upgradeProjectCommand(runsHere)),
  );
  // the graph editor's own New project hides while fw-host's is here (its package.json's commandPalette)
  void vscode.commands.executeCommand("setContext", "fwHost.active", true);
  void maybeCheckSelfUpdate(context);
  void offerOldEditorRemoval(context, runsHere);
}

function hasLocalFwInstall(): boolean {
  const prefix = process.env.FW_PREFIX || "/opt/fw";
  return fs.existsSync(path.join(prefix, "setup.bash")) || fs.existsSync("/opt/fw/setup.bash");
}

/** An fw editor from before 0.3 installed on this machine: offered for removal, once per its version. */
async function offerOldEditorRemoval(context: vscode.ExtensionContext, runsHere: boolean): Promise<void> {
  if (!oldEditorIsLeftover(runsHere, vscode.env.remoteName, hasLocalFwInstall())) return;
  const editor = vscode.extensions.getExtension(EDITOR_ID);
  const version = String((editor?.packageJSON as { version?: string } | undefined)?.version ?? "");
  if (!editor || !isOldLocalEditor(version)) return;
  // What is kept is kept on the user's own computer, for every machine: over SSH, asked per machine
  const key = `fwHost.oldEditorAsked.${version}${vscode.env.remoteName ? `@${os.hostname()}` : ""}`;
  if (context.globalState.get<boolean>(key)) return;
  await context.globalState.update(key, true);
  const remove = "Uninstall it";
  const pick = await vscode.window.showInformationMessage(
    `fw editor ${version} is installed on ${vscode.env.remoteName ? os.hostname() : "this computer"}. From fw 0.3 the editor comes with each project's dev ` +
      "container, and fw: New project… here is fw-host's (so it shows twice). Uninstall that editor?",
    remove,
    "Keep it",
  );
  if (pick === remove) await vscode.commands.executeCommand("workbench.extensions.uninstallExtension", EDITOR_ID);
}

export function deactivate(): void {}
