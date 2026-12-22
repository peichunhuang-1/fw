# UI exploration: On your own computer: a new project, and an old one to the new fw
Date: 2026-12-22. fw: the released 0.3.0-rc.1 (e4b88e7), fw-host-0.1.0.vsix from its GitHub Release. Mission: ui-lab/missions/09-host-new-upgrade.md.
Operated by the main session directly, not by fw-tester and fw-mentor: it checks that the flow works, not what a first-time user makes of it.
Trace: ~/fw-ui-lab/out/trace-2026-12-21T03-37-04-158Z.jsonl

Done. New project: the versions listed (releases without pre-releases, local builds, what is installed), a wrong name refused, the image pulled, `fw new` run, the files the user's, `FROM` at rc.1 and the robots mount there. Upgrade: `FROM` moved, `fw robots migrate` run, everything else in the project unchanged (`diff -r`).

## Findings

### F1. Upgrade: the question about devcontainer.json goes away by itself, with the upgrade half done
- Kind: ux
- Where: Upgrade Project's fw Version, after the version is picked; trace lines 26-36
- Seen / expected: the question ("…Update it now with fw robots migrate?") is a notification, which VS Code hides after some seconds. By then the Dockerfile names the new version and devcontainer.json is not updated; the last message, which says what to do next (rebuild the container, remove build/ install/ log/), waits for the answer and is not shown. Only the bell in the status bar still has the question. Answered from there, everything works. Expected: a question that stays until it is answered.
- Screens: ![27: the question](09-host-new-upgrade/0027-wait.jpg) ![30: seconds later](09-host-new-upgrade/0030-wait.jpg)
- Cause: fw/host/src/extension.ts, upgradeProjectCommand: `showInformationMessage` without `modal: true`; the Dockerfile is written before the question.
- Fixed on fix/fw-host-prompts (fw-host 0.1.1): the question is a dialog. Tried here with that build: after 30 s it is still there, and the message with the next steps follows the answer.
- What softens it: in the container, the graph editor offers the same update.
- To test it again: upgrade a 0.2 project and wait 30 s at the question.

### F2. Open in Container without the Dev Containers extension opens the folder on the computer, and says nothing
- Kind: ux
- Where: after New project; trace lines 39-40
- Seen / expected: the window opens the project locally: no fw, no editor, no message why. Expected: say that Dev Containers (`ms-vscode-remote.remote-containers`) is needed and offer to install it. The docs do list it (A0).
- Screens: ![40: the project, opened locally](09-host-new-upgrade/0040-wait.jpg)
- Cause: fw/host/src/extension.ts, newProjectCommand: the `catch` of `remote-containers.openFolder` falls back to `vscode.openFolder` silently; package.json has no `extensionDependencies` or `extensionPack`.
- Fixed on fix/fw-host-prompts (fw-host 0.1.1): a dialog says it and offers **Install Dev Containers**. Tried here with that build: it installed the extension and opened the new project in its container.
- To test it again: the lab's `--host` has no Dev Containers.

### F3. A0 gets fw-host from a release that does not have it
- Kind: docs
- Seen / expected: A0.1 names release 0.2.0 (`gh release download v0.2.0`) and A0.2 installs `fw-host-0.1.0.vsix` "from the release". v0.2.0 has no fw-host; 0.3.0-rc.1 is the first with it. The tutorial's versions move with the example projects' releases, but the documentation inside 0.3.0 is what its tag has.
- Where: fw/docs/example/a0-start.md, fw/docs/en/example/a0-start.md
- Fixed on fix/fw-host-prompts: A0.2 takes fw-host from the newest release.

Small: the version list says "pull on create" in Upgrade too, where nothing is created.

Opening the project in its container, with the fixed build: `initializeCommand` made the shared folders, the window is in the container, the fw editor and viewer 0.3.0 are installed in it, `fw robots root` says `/robots` is mounted read-only.
