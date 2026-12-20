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
