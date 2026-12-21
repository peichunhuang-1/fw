[fw documentation](../README.md) › Guides

# Upgrading fw

Moving a project to a new fw: rebuild it, check its packages and graphs, and update its dev container. Which upgrades need a rebuild, and which fw versions a `.deb` installs on, are in [Versions and the ABI](../concepts/versioning.md).

Which steps an upgrade needs depends on the version:

| Upgrade | The project | Its `.deb` |
|---|---|---|
| A patch (`0.2.0` → `0.2.1`) | Builds and runs as it is; rebuilding is still the simplest way to be sure | Still installs |
| A minor version (`0.2` → `0.3`) | Rebuild (below), then follow what `fw check` reports | Pack again with the new fw |

## Rebuild the project

In the project folder, rebuild with the new environment:

```bash
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash
rm -rf build install log
colcon build
source install/setup.bash
fw packages          # every package should be ok
fw check graphs/<graph>.graph.yaml
fw skill --update    # renews .claude/skills/fw/SKILL.md to point at the new version's documentation
```

`build/`, `install/` and `log/` are removed so that no `.so` is left built with the old headers. A package still `mismatch` in `fw packages` is one installed under another prefix (`/opt/ros/humble`, say): it has to be rebuilt and packed again with the new fw.

## The dev container

The development container's base image (`.devcontainer/`) is fw's release of a version, `ghcr.io/peichunhuang-1/fw-humble:<version>`, named in `FROM` in `.devcontainer/Dockerfile`: when upgrading, change the version there too and rebuild the container. To try an fw built on this machine (`fw-humble:<version>`, from `fw/docker/build_base.sh`) without changing the file, set `FW_IMAGE=fw-humble:<version>` on the host and rebuild the container: `devcontainer.json` passes it to the Dockerfile.

With fw-host installed ([Getting started](../example/a0-start.md)), **fw: Upgrade project…** on the host changes that `FROM` line for you. It asks before going to an older version.

## From 0.2 to 0.3: Cyclone DDS

fw 0.3 uses Cyclone DDS instead of Fast DDS, ROS 2 Humble's default ([The RMW](../concepts/boxes-ros.md#the-rmw)). A project gets it when its dev container is rebuilt on the 0.3 image: nothing in the project changes. ROS nodes outside fw that exchange data with it should switch too (`RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`), and so does fw sim's `fwSim.rmw`, whose default is Cyclone DDS from the version that goes with fw 0.3. To keep Fast DDS, set `RMW_IMPLEMENTATION=rmw_fastrtps_cpp` in `devcontainer.json`'s `containerEnv`.

## From 0.2 to 0.3: the shared robots folder

fw 0.3 mounts one fixed folder at `/robots`: `~/.local/share/fw/assets/robots` on the host, which fw sim manages (its **Shared robots & worlds** section). Nothing needs setting, and `fw robots root <folder>` is gone. A project made by fw 0.2 has the mount commented out (or mounts a folder of your own), so update its `.devcontainer/devcontainer.json` once:

- fw-host's **Upgrade project…** offers it right after changing the version, or
- the graph editor offers **Update .devcontainer…** in the container, or
- run `fw robots migrate` in the project, then **Dev Containers: Rebuild Container**.

The migration edits the file in place: your other mounts, comments and `initializeCommand` stay. It adds the mount and an `initializeCommand` that makes the folder on the host. If the project mounted a folder of its own, that folder is no longer mounted: bring its robots into `~/.local/share/fw/assets/robots` with fw sim's **Import from a folder…**. A project whose `.devcontainer` uses Docker Compose is not changed: add `${HOME}/.local/share/fw/assets/robots:/robots:ro` to the service's `volumes` yourself, and make the folder in its `initializeCommand` (`fw robots migrate` prints both). fw sim also needs no setting now: `fwSim.robotsRoot` is gone.
