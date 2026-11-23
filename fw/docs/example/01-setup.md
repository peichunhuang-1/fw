[fw 教學](../README.md) › [範例教學](README.md) › 1. 準備環境

# 1. 準備環境

這一步完成後，本機有基底映像 `fw-humble:0.1.0`，其中包含 ROS 2 Humble、fw 與兩個 VS Code 擴充功能。

需要 Docker、Node.js、VS Code 與 Dev Containers 擴充功能。fw 在容器內建置與執行；macOS 上沒有 ROS，因此 `fw launch` 一律在容器裡進行。

## 建立映像

在 fw 原始碼的上一層資料夾執行下列指令，只需執行一次：

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)
fw/docker/build_base.sh
```

最後一行建出基底映像 `fw-humble:0.1.0`，其中包含 ROS 2 Humble、安裝在 `/opt/fw` 的框架，以及兩個 VS Code 擴充功能的安裝檔（`fw/editor/dist/fw-editor.vsix`、`fw/viewer/dist/fw-viewer.vsix`）。要確認環境正常，可以再執行 `fw/docker/accept_base.sh`，最後印出 `ACCEPTED` 即通過。

## 安裝擴充功能

fw 有兩個 VS Code 擴充功能：

| 擴充功能 | ID | 用途 | 需要的環境 |
|---|---|---|---|
| fw Graph Editor for ROS 2 | `fw.fw-graph-editor` | 在畫布上編輯圖與行為樹、執行與停止、修改參數（[操作對照表](../reference/tools.md#fw-editor)） | 專案與 `fw`；要執行圖必須在容器內 |
| fw Recording Viewer for ROS 2 | `fw.fw-recording-viewer` | 回放 `.mcap`、即時檢視（[錄製、回放與重播](../concepts/recording.md)） | 只回放時不需要 Docker、ROS 或 editor；即時檢視要在執行圖的容器內 |

在 `fw new` 建立的專案中不需要安裝：映像的 `/usr/local/share/fw/` 帶有兩個 `.vsix`，專案的 `devcontainer.json` 會在容器建立時把它們裝上。在容器之外使用時（在本機執行 `fw: New project`，或只回放錄製檔），以 `code` 指令安裝；只檢視錄製檔時安裝 viewer 即可：

```bash
code --install-extension fw/editor/dist/fw-editor.vsix
code --install-extension fw/viewer/dist/fw-viewer.vsix
```

其餘的操作如下：

```bash
# 只重新打包、不重建映像；產出同樣在 dist/
(cd fw/editor && npm run package) && (cd fw/viewer && npm run package)

# 更新到新建置的版本；版本號未變時必須加 --force，之後執行 Developer: Reload Window
code --install-extension fw/editor/dist/fw-editor.vsix --force
code --install-extension fw/viewer/dist/fw-viewer.vsix --force

# 確認已安裝，應列出 fw.fw-graph-editor@0.1.0 與 fw.fw-recording-viewer@0.1.0
code --list-extensions --show-versions | grep '^fw\.'

# 移除
code --uninstall-extension fw.fw-graph-editor
code --uninstall-extension fw.fw-recording-viewer
```

容器內的擴充功能不以 `code` 指令更新，而是重建映像後執行 `Dev Containers: Rebuild Container`；只需替換擴充功能時，也可以在容器視窗執行 `Extensions: Install from VSIX...`。安裝 viewer 之後，在檔案總管點選 `.mcap` 就會以它開啟；兩個都安裝時，樹分頁會依回放的游標顯示節點狀態。

> **注意** 以 `--force` 覆蓋相同版本後重新載入視窗即生效，這一點未經實測；自動測試是從原始碼或解開的 `.vsix` 載入擴充功能，沒有經過 `code --install-extension`。

---

上一步：[0. 設計與數學](00-math-and-architecture.md)（只有說明，可以略過）　下一步：[2. 建立專案](02-project.md)
