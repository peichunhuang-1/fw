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

刪除 `build/`、`install/`、`log/` 是為了確保沒有任何 `.so` 仍以舊的標頭建置。skill 也可以在 fw editor 更新：**fw Library** 的「…」選單中的 **Update the Claude Code Skill**。`fw packages` 中仍為 `mismatch` 的套件是安裝在其他 prefix（例如 `/opt/ros/humble`）的套件，需要以新版 fw 重新建置並重新打包。

## 開發容器

開發容器（`.devcontainer/`）的基底映像是 fw 該版本的發行映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`，寫在 `.devcontainer/Dockerfile` 的 `FROM`；升級時一併修改那裡的版本並重建容器。要試用本機建置的 fw（`fw/docker/build_base.sh` 產生的 `fw-humble:<版本>`）而不改檔案，在主機設定 `FW_IMAGE=fw-humble:<版本>` 再重建容器：`devcontainer.json` 會把它傳給 Dockerfile。

主機上裝了 fw-host（[開始](../example/a0-start.md)）的話，主機上的 **fw: Upgrade project…** 會幫你改那行 `FROM`；要換到較舊的版本時會先問你。

## 從 0.3 升到 0.4：JSON 以嚴格方式讀取

fw 0.4 把收到的每份 JSON 都當成嚴格的 JSON（RFC 8259）讀取；fw 0.3 會放過一些不嚴格的 JSON。fw、fw editor 和 fw sim 寫出來的本來就是嚴格的，所以專案不需要改。會出現錯誤的是你手寫或用自己的腳本產生的：

- 給 `fw scaffold --spec`、`fw spec apply` 的 spec，以及 `--stdin-files` 的 JSON；
- 自己的程式送給 fw_agent 的訊息；
- 自己的模擬器在 `/fw_sim/*` 上的訊息（[模擬器協定](../reference/sim-protocol.md)）。

註解、結尾多一個逗號、單引號字串和 `NaN` 現在都是錯誤；要求數字的地方給字串（例如 `"5"`）也不會被當成數字讀。spec 裡的數字寫進 C++ 時也改用最短寫法（`1.50` 寫成 `1.5`），值不變。

## 從 0.3 升到 0.4：C++ 自動完成

0.4 的映像內建 clangd，`fw new` 建立的專案會安裝它的擴充套件，所以 VS Code 能自動完成 fw 的函式（[建置與執行](../concepts/project.md#建置與執行)）。較早的 fw 建立的專案，第一次打開 C++ 檔時 fw editor 會問要不要加上它（每個專案只問一次）：按 **Add clangd**，它寫進 `.devcontainer/devcontainer.json` 並當場安裝，再建置一次即可。也可以自己在 `customizations.vscode.extensions` 加上 `"llvm-vs-code-extensions.vscode-clangd"`，執行 **Dev Containers: Rebuild Container** 並建置一次。若也裝了 Microsoft 的 C/C++ 擴充套件，把 `"C_Cpp.intelliSenseEngine"` 設為 `"disabled"`，否則同一份程式會有兩套自動完成。

## 從 0.3 升到 0.4：fw spec apply 拒絕會弄丟 handler 的 spec

只和自己寫 spec 的人或腳本有關；fw editor 送出的 spec 一定寫明 handler。對已有的 class 或 device 套用沒有寫 `handlers` 的 spec，fw 0.3 會把檔案裡的 handler 換成空的，或拿掉只宣告在 `ON(...)` 裡的輸入。fw 0.4 拒絕這樣的修改，檔案不變，並在 `problems` 列出要放進 `handlers` 的內容：補上後再套用一次（[fw spec apply](../reference/spec.md#fw-spec-apply)）。

## 從 0.3 升到 0.4：框架自己的 topic 改為隱藏

`ros2 topic list` 與 `ros2 service list` 不再列出框架自己的名稱（[topic 與 service 的名稱](../concepts/boxes-ros.md#topic-與-service-的名稱)）。圖檔與錄製檔不用改。會受影響的是自己的腳本或程式：

| fw 0.3 | fw 0.4 |
|---|---|
| `/fw/<框>/<block>/<埠>`（跨框連線）、`/fw/<框>/flow` | `/_fw/<框>/<block>/<埠>`、`/_fw/<框>/flow` |
| `/fw/tap/<框>/<block>/_trace`、`_tree_info`、`_checkpoint`（行為樹的 trace 勾了 publish） | `/fw/tap/<框>/<block>/bt/trace`、`bt/tree_info`、`bt/checkpoint` |
| `/fw/tap/<框>/<block>/_key/<鍵>` | `/fw/tap/<框>/<block>/key/<鍵>` |
| `/<框>/get_parameters` 等 ROS 參數的 service | 沒有了；以 `fw params` 修改參數 |

同一張圖的框要用同一個版本的 fw：0.3 與 0.4 的框收不到彼此的資料。

## 從 0.2 升到 0.3：Cyclone DDS

fw 0.3 改用 Cyclone DDS，而不是 ROS 2 Humble 預設的 Fast DDS（[RMW](../concepts/boxes-ros.md#rmw)）。專案的開發容器以 0.3 的映像重建後就會使用它，專案本身不用改。與 fw 交換資料的外部 ROS 節點也要一起換（`RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`），fw sim 的 `fwSim.rmw` 也是：搭配 fw 0.3 的 fw sim 版本起，它預設就是 Cyclone DDS。要繼續用 Fast DDS，在 `devcontainer.json` 的 `containerEnv` 設定 `RMW_IMPLEMENTATION=rmw_fastrtps_cpp`。

## 從 0.2 升到 0.3：共用的 robots 資料夾

fw 0.3 固定把一個資料夾掛到 `/robots`：主機上的 `~/.local/share/fw/assets/robots`，由 fw sim 管理（它的 **Shared robots & worlds** 區塊）。不用設定，`fw robots root <資料夾>` 也拿掉了。fw 0.2 建的專案，掛載那行是註解掉的（或掛著你自己的資料夾），要把 `.devcontainer/devcontainer.json` 更新一次：

- fw-host 的 **Upgrade project…** 換完版本後會直接提議，或
- 在容器裡，graph editor 會提議 **Update .devcontainer…**，或
- 在專案裡跑 `fw robots migrate`，再 **Dev Containers: Rebuild Container**。

遷移是就地修改：你的其他 mounts、註解和 `initializeCommand` 都會保留；它加上掛載，以及在主機建立該資料夾的 `initializeCommand`。專案原本掛的是自己的資料夾的話，那個資料夾之後就不會掛載了：用 fw sim 的 **Import from a folder…** 把裡面的機器人搬進 `~/.local/share/fw/assets/robots`。`.devcontainer` 用 Docker Compose 的專案不會被修改：請自己在 service 的 `volumes` 加上 `${HOME}/.local/share/fw/assets/robots:/robots:ro`，並在 `initializeCommand` 建立該資料夾（`fw robots migrate` 會印出這兩段）。fw sim 現在也不用設定，`fwSim.robotsRoot` 已經拿掉了。
