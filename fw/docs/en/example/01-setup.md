[fw documentation](../README.md) › [Example tutorial](README.md) › 1. Setting up the environment

# 1. Setting up the environment

After this step, this machine has the base image `fw-humble:0.1.0`, which contains ROS 2 Humble, fw and the two VS Code extensions.

You need Docker, Node.js, VS Code and the Dev Containers extension. fw is built and run inside a container; macOS has no ROS, so `fw launch` always runs in the container.

## Building the image

Run the following in the folder above the fw source; this needs to be done only once:

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)
fw/docker/build_base.sh
```

The last line builds the base image `fw-humble:0.1.0`, which contains ROS 2 Humble, the framework installed in `/opt/fw` (with its documentation in `/opt/fw/share/fw/docs`), and the installers of the two VS Code extensions (`fw/editor/dist/fw-editor.vsix`, `fw/viewer/dist/fw-viewer.vsix`). To verify the environment, also run `fw/docker/accept_base.sh`; it passes when it finally prints `ACCEPTED`.

## Installing the extensions

fw has two VS Code extensions:

| Extension | ID | Purpose | Required environment |
|---|---|---|---|
| fw Graph Editor for ROS 2 | `fw.fw-graph-editor` | Editing graphs and behavior trees on a canvas, running and stopping, changing parameters ([quick reference](../reference/tools.md#fw-editor)) | A project and `fw`; running graphs requires the container |
| fw Recording Viewer for ROS 2 | `fw.fw-recording-viewer` | Playing back `.mcap` files, live viewing ([Recording, playback and replay](../concepts/recording.md)) | Playback alone needs no Docker, ROS or editor; live viewing must be in the container running the graph |

A project created by `fw new` needs no installation: the image's `/usr/local/share/fw/` holds the two `.vsix` files, and the project's `devcontainer.json` installs them when the container is created. To use them outside the container (running `fw: New project` locally, or only playing back recordings), install them with the `code` command; for viewing recordings only, the viewer suffices:

```bash
code --install-extension fw/editor/dist/fw-editor.vsix
code --install-extension fw/viewer/dist/fw-viewer.vsix
```

Other operations:

```bash
# Repackage only, without rebuilding the image; the output is in dist/ as well
(cd fw/editor && npm run package) && (cd fw/viewer && npm run package)

# Update to a newly built version; with an unchanged version number, --force is required; then run Developer: Reload Window
code --install-extension fw/editor/dist/fw-editor.vsix --force
code --install-extension fw/viewer/dist/fw-viewer.vsix --force

# Verify the installation; it should list fw.fw-graph-editor@0.1.0 and fw.fw-recording-viewer@0.1.0
code --list-extensions --show-versions | grep '^fw\.'

# Remove
code --uninstall-extension fw.fw-graph-editor
code --uninstall-extension fw.fw-recording-viewer
```

Extensions inside the container are not updated with the `code` command; rebuild the image and run `Dev Containers: Rebuild Container`. To replace only the extensions, you can also run `Extensions: Install from VSIX...` in the container window. With the viewer installed, selecting an `.mcap` in the Explorer opens it there; with both installed, the tree tab shows node states following the playback cursor.

> **Note** That overwriting the same version with `--force` takes effect after reloading the window has not been tested; the automated tests load the extensions from source or from an unpacked `.vsix`, not through `code --install-extension`.

---

Previous: [0. Design and mathematics](00-math-and-architecture.md) (explanation only; may be skipped)　Next: [2. Creating a project](02-project.md)
