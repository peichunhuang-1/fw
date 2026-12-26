[fw documentation](../README.md) › [Example](README.md) › A0. Environment and data

# A0. Environment and data

This chapter only prepares: it gets fw's base image, installs the fw-host extension on your machine, fetches the two example projects, and converts the EuRoC dataset into the `.mcap` that `orb_slam3_fw` reads. After it, both track A and track B can start.

You need Docker, Node.js, git, VS Code and the Dev Containers extension. fw is built and run in a container; macOS has no ROS, so `fw launch` always runs in the container.

## A0.1 The image

Each fw release is a base image on GitHub's container registry, `ghcr.io/peichunhuang-1/fw-humble:<version>` (amd64 and arm64 in one name), and the files of a GitHub Release. The image holds ROS 2 Humble, the framework installed in `/opt/fw`, and the installers of the two VS Code extensions. The image is public: pulling it needs no login. The tutorial names 0.3.0, the release the two example projects are built on (their dev container's `FROM`); a later 0.3 patch release works the same.

```bash
docker pull ghcr.io/peichunhuang-1/fw-humble:0.3.0
```

The two example projects' dev containers start from this image (the `FROM` of their `.devcontainer/Dockerfile`); pulling it now only saves the wait at their first start. The release's page on GitHub has the same fw as files: `fw-humble_0.3.0_amd64.deb` / `_arm64.deb` for a machine without Docker, and the `.vsix` of `fw-editor` and `fw-viewer`, which are in the image already. `gh release download v0.3.0 -R peichunhuang-1/fw` fetches them all. `fw-host`, for your machine, comes from the newest release instead ([A0.2](#a02-the-extensions)).

To try a change of fw itself, build the image from fw's source instead, in the folder above it:

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci) && (cd fw/host && npm ci)
fw/docker/build_base.sh
```

The last line builds `fw-humble:<version>`, a name on this machine only, and the three `.vsix` (`fw/editor/dist/fw-editor.vsix` and `fw/viewer/dist/fw-viewer.vsix`, which go in the image, and `fw/host/dist/fw-host.vsix`, for your machine); `fw/docker/accept_base.sh` checks it and prints `ACCEPTED` at the end. A project's container builds on it instead of the release when `FW_IMAGE=fw-humble:<version>` is set on the host before **Dev Containers: Rebuild Container** ([Upgrading fw](../guides/upgrade-fw.md#the-dev-container)).

## A0.2 The extensions

| Extension | ID | What it is for | What it needs |
|---|---|---|---|
| fw Host Launcher | `fw.fw-host` | Manages multiple fw versions on your host, runs `fw: New project…`, and upgrades projects' base images (lightweight, version-independent: install once) | VS Code, on the machine with Docker: this one, or a host you connect to with Remote SSH |
| fw Graph Editor for ROS 2 | `fw.fw-graph-editor` | Editing graphs and behavior trees on a canvas, running and stopping them, changing parameters ([editor reference](../reference/tools.md#fw-editor)) | Installed automatically inside the dev container; not needed on the host |
| fw Recording Viewer for ROS 2 | `fw.fw-recording-viewer` | Playing back `.mcap` files, live view ([Recording, playback and replay](../concepts/recording.md)) | Installed automatically inside the container; install on the host only if you play back `.mcap` files outside a container |

Nothing needs installing in a project's container: the image's `/usr/local/share/fw/` holds `fw-editor.vsix` and `fw-viewer.vsix`, and the project's `devcontainer.json` installs them when the container is created. On your host VS Code, install the version-independent `fw-host.vsix` (and optionally `fw-viewer.vsix` for host-side `.mcap` playback). It works with every fw version and has a version of its own; fw's releases carry it from 0.3.0 on, so take it from the newest one, whichever fw your projects use:

```bash
gh release download -R peichunhuang-1/fw -p 'fw-host-*.vsix'   # the newest release's; built from source: fw/host/dist/fw-host.vsix
code --install-extension fw-host-*.vsix
code --install-extension fw-viewer-0.3.0.vsix     # optional: host-side .mcap playback (source: fw/viewer/dist/fw-viewer.vsix)
code --list-extensions --show-versions | grep '^fw\.'
```

When the projects and Docker are on a host you connect to with Remote SSH, fw-host goes on that host: run the same `code --install-extension fw-host-*.vsix` in the SSH window's terminal, then **Developer: Reload Window** (it needs fw-host 0.2.0 or later; VS Code refuses the earlier ones there, which run on your own machine only). With it on both, an SSH window uses the host's; with it on your machine only, `fw: New project…` tells you to install it on the host. Dev Containers stays on your machine.

To update to a newly built version, add `--force`, then run **Developer: Reload Window**. The extensions in a container are updated by **Dev Containers: Rebuild Container** after the image is rebuilt.

## A0.3 The two example projects

The two projects are git submodules of the fw repo, each a repository of its own:

```bash
cd fw
git submodule update --init
ls examples/        # orb_slam3_fw  diffbot_fw
```

| Project | License | Depends on |
|---|---|---|
| `orb_slam3_fw` | GPLv3 (the ORB vocabulary it uses comes from ORB-SLAM3; see the project's `NOTICE.md`) | fw; Eigen, OpenCV, mcap; extracts features on the GPU when Vulkan is available |
| `diffbot_fw` | See the project's `package.xml` | fw only |

`diffbot_fw` does not depend on `orb_slam3_fw`: B6's system graph is in `diffbot_fw/systems/`, and needs an installed `orb_slam3_fw` only to run ([Project layout](../concepts/project.md#project-structure)).

**How track A works.** Open `fw/examples/orb_slam3_fw` in VS Code and choose **Reopen in Container**. This project's container also handles the GPU: before the container is created, `.devcontainer/detect_gpu.sh` detects the host's GPU (Raspberry Pi 5, NXP i.MX95). macOS has no usable GPU, and feature extraction uses its CPU implementation instead: the same result, only slower. Every A chapter after this one works in this container.

**How track B works.** B1 creates a new `diffbot_fw` with `fw: New project`; the finished project is the same as `fw/examples/diffbot_fw` (but for a lidar in `robots/diffbot/robot.yaml` and its world-only block `lidar` in `io`, kept for later work, which this tutorial does not use), and you can compare with it at any time.

With a terminal only, enter a project's container with the command below (the GPU setup of `orb_slam3_fw` only takes effect under VS Code's Dev Containers):

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/examples/orb_slam3_fw:/workspaces/orb_slam3_fw" -w /workspaces/orb_slam3_fw ghcr.io/peichunhuang-1/fw-humble:0.3.0 bash
```

## A0.4 The EuRoC dataset

Track A uses the [EuRoC MAV dataset](https://doi.org/10.3929/ethz-b-000690084): a drone flying in a machine hall and a lab, carrying a pair of greyscale cameras (752×480, 20 Hz) and an IMU (200 Hz), with ground truth measured by a motion-capture system.

1. Download `machine_hall.zip` (12.7 GB) from the ETH Research Collection. Each sequence in it has two files: a ROS 1 `.bag` and a `.zip` in the ASL format. Only the ASL `.zip` is needed, for example `machine_hall/MH_01_easy/MH_01_easy.zip`.
2. Convert it to `.mcap` in `orb_slam3_fw`'s container (the downloaded file must be where the container can see it, for example moved into the project's `bags/` first). The tool reads `machine_hall.zip` directly and copies only the chosen sequence's `.zip` to a temporary file:

   ```bash
   python3 tools/euroc_to_mcap.py bags/machine_hall.zip bags/MH_01_easy.mcap --sequence MH_01_easy
   ```

   ```text
   bags/MH_01_easy.mcap: 80569 messages (7364 images, 36820 IMU, 36382 ground truth), 184.1 s
   ```

`.mcap` is ROS 2's recording format; this one holds the PNG images on `/cam0` and `/cam1`, `/imu0`, the two cameras' `camera_info`, `/tf_static` (the extrinsics from the body to each sensor) and `/groundtruth/pose`. `bags/` is the folder `bags://` stands for, and `.mcap` files are not version-controlled. Other sequences (`MH_02_easy` …, and `V1_01_easy` … in `vicon_room1.zip`) are converted the same way.

> **Note** `machine_hall.zip` is large. If you need only one sequence, you can download `vicon_room1.zip` (6 GB) and use its `V1_02_medium`, which A1's parameter file reads by default; or change A1's parameter file to read `MH_01_easy`.

**The ORB vocabulary.** Tracking and loop closing compare images through a vocabulary tree of ORB features (DBoW2). `orb_vocabulary/ORBvoc.bin.tar.gz` is in the repository, and the first build unpacks it into `ORBvoc.bin`.

---

Previous: [Example](README.md)　Next: [A1. Reading a recording](a1-bag-driver.md), or [B1. The robot and the test world](b1-robot-sim.md)
