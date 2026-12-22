# On your own computer: a new project, and an old one to the new fw

**Lab.** `ui-lab/lab.sh up --host 0.3.0-rc.1`; then, for the second part, a project made by the earlier release:
`cd ~/fw-ui-lab/host/projects && docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w ghcr.io/peichunhuang-1/fw-humble:0.2.1 fw new oldbot`

**Goal.** VS Code on your computer has the fw Host Launcher. Make a new fw project with version 0.3.0-rc.1 in the
`projects` folder. Then bring the project `oldbot`, which is there already and was made with fw 0.2.1, to 0.3.0-rc.1.

**Start.** An empty VS Code window on your computer.

**Done when.** The new project is there and opened, `oldbot` uses 0.3.0-rc.1, and you can say what is left to do for it.

**Limits.** About 40 actions. No terminal.
