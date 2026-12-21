[fw 教學](../README.md) › 操作指南

# 升級 fw

把專案換到新版的 fw：重建專案、確認套件與圖、更新開發容器。哪些升級需要重建、`.deb` 能裝在哪些版本上，規則見[版本與 ABI](../concepts/versioning.md)。

升級要做哪些，看版本：

| 升級 | 專案 | 專案的 `.deb` |
|---|---|---|
| 修補版（`0.2.0` → `0.2.1`） | 不改也能建置與執行；重建仍是最簡單的確認方式 | 仍可安裝 |
| 次版（`0.2` → `0.3`） | 重建（下面），再照 `fw check` 指出的修改 | 以新版 fw 重新打包 |

## 重建專案

在專案資料夾中，以新的環境重新建置：

```bash
source /opt/ros/humble/setup.bash
source /opt/fw/setup.bash
rm -rf build install log
colcon build
source install/setup.bash
fw packages          # 每個套件都應是 ok
fw check graphs/<graph>.graph.yaml
fw skill --update    # 更新 .claude/skills/fw/SKILL.md，使它指向新版的文件
```

刪除 `build/`、`install/`、`log/` 是為了確保沒有任何 `.so` 仍以舊的標頭建置。`fw packages` 中仍為 `mismatch` 的套件是安裝在其他 prefix（例如 `/opt/ros/humble`）的套件，需要以新版 fw 重新建置並重新打包。

## 開發容器

開發容器（`.devcontainer/`）的基底映像是 fw 該版本的發行映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`，寫在 `.devcontainer/Dockerfile` 的 `FROM`；升級時一併修改那裡的版本並重建容器。要試用本機建置的 fw（`fw/docker/build_base.sh` 產生的 `fw-humble:<版本>`）而不改檔案，在主機設定 `FW_IMAGE=fw-humble:<版本>` 再重建容器：`devcontainer.json` 會把它傳給 Dockerfile。

主機上裝了 fw-host（[開始](../example/a0-start.md)）的話，主機上的 **fw: Upgrade project…** 會幫你改那行 `FROM`；要換到較舊的版本時會先問你。

## 從 0.2 升到 0.3：Cyclone DDS

fw 0.3 改用 Cyclone DDS，而不是 ROS 2 Humble 預設的 Fast DDS（[RMW](../concepts/boxes-ros.md#rmw)）。專案的開發容器以 0.3 的映像重建後就會使用它，專案本身不用改。與 fw 交換資料的外部 ROS 節點也要一起換（`RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`），fw sim 的 `fwSim.rmw` 也是：搭配 fw 0.3 的 fw sim 版本起，它預設就是 Cyclone DDS。要繼續用 Fast DDS，在 `devcontainer.json` 的 `containerEnv` 設定 `RMW_IMPLEMENTATION=rmw_fastrtps_cpp`。

## 從 0.2 升到 0.3：共用的 robots 資料夾

fw 0.3 固定把一個資料夾掛到 `/robots`：主機上的 `~/.local/share/fw/assets/robots`，由 fw sim 管理（它的 **Shared robots & worlds** 區塊）。不用設定，`fw robots root <資料夾>` 也拿掉了。fw 0.2 建的專案，掛載那行是註解掉的（或掛著你自己的資料夾），要把 `.devcontainer/devcontainer.json` 更新一次：

- fw-host 的 **Upgrade project…** 換完版本後會直接提議，或
- 在容器裡，graph editor 會提議 **Update .devcontainer…**，或
- 在專案裡跑 `fw robots migrate`，再 **Dev Containers: Rebuild Container**。

遷移是就地修改：你的其他 mounts、註解和 `initializeCommand` 都會保留；它加上掛載，以及在主機建立該資料夾的 `initializeCommand`。專案原本掛的是自己的資料夾的話，那個資料夾之後就不會掛載了：用 fw sim 的 **Import from a folder…** 把裡面的機器人搬進 `~/.local/share/fw/assets/robots`。`.devcontainer` 用 Docker Compose 的專案不會被修改：請自己在 service 的 `volumes` 加上 `${HOME}/.local/share/fw/assets/robots:/robots:ro`，並在 `initializeCommand` 建立該資料夾（`fw robots migrate` 會印出這兩段）。fw sim 現在也不用設定，`fwSim.robotsRoot` 已經拿掉了。
