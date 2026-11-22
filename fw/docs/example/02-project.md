[fw 教學](../README.md) › [範例教學](README.md) › 2. 建立專案

# 2. 建立專案與第一次執行

這一步完成後，將有一個名為 `ekf_nav` 的空專案：已建置一次，並已在畫布上執行其內附的範例圖。

## 建立專案

在本機的 VS Code 開啟命令面板（`Cmd+Shift+P`），執行 `fw: New project`。指令先詢問專案要建立在哪個資料夾，再詢問專案名稱（小寫字母、數字與底線）；輸入 `ekf_nav`。建立完成後視窗切換到新專案，右下角出現 Dev Containers 的提示：

![建立專案後，右下角提示 Reopen in Container](../img/ui-new-project.png)

按 **Reopen in Container**。首次會依 `.devcontainer/Dockerfile` 建立容器，完成後左下角顯示 `Dev Container: ekf_nav`，fw 的兩個擴充功能與 Claude Code 擴充功能已經安裝在容器內。Claude Code 擴充功能由 VS Code Marketplace 下載，因此首次建立容器時須能連線至網際網路。

不使用介面時，以下列指令建立專案，再用 VS Code 開啟並選擇 **Reopen in Container**：

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work fw-humble:0.1.0 fw new ekf_nav
code ekf_nav
```

只使用終端機時，以下列指令進入容器，參數與專案的 `devcontainer.json` 一致：

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/ekf_nav:/workspaces/ekf_nav" -w /workspaces/ekf_nav fw-humble:0.1.0 bash
```

## 專案裡有什麼

```text
ekf_nav/
├── package.xml, CMakeLists.txt
├── .devcontainer/
├── .claude/skills/fw/SKILL.md                          Claude Code 的 skill（fw docs）
├── drivers/example_count/, drivers/example_pulse/      範例的兩個 driver
├── algorithms/example/example_print.cpp                範例的 algorithm
├── types/, params/                                     空的
├── config/  bags/  data/                               空的
└── graphs/example.graph.yaml, example_job.graph.yaml   兩張範例圖
```

專案是一個 `ament_cmake` package，資料夾本身即 colcon 工作區。`CMakeLists.txt` 裡只有一行 `fw_add_blocks()`，它會收集 `drivers/`、`algorithms/`、`types/`、`params/` 之下所有的 `.cpp`，因此之後新增檔案都不需要修改 CMake。各資料夾的用途見[專案的結構與建置](../concepts/project.md)。

## 第一次建置

開啟 `graphs/example.graph.yaml`，它以畫布顯示。此時畫布上方有一行提示：

```text
fw check did not run: /workspaces/ekf_nav/install/setup.bash does not exist: build the project first (colcon build), or set fw.setupScript
```

畫布需要建置後的 manifest 才知道專案裡有哪些 block。按畫布工具列的 **Build** 建置一次；輸出在 Output 面板的「fw build」頻道。VS Code 的環境裡沒有 `ROS_DISTRO` 時會顯示原因，這時改在終端機（`` Ctrl+Shift+` ``）建置：

```bash
colcon build && source install/setup.bash
```

> **注意** **Build** 只建置這個專案的 package，而且只在圖的畫布上；樹分頁沒有這個按鈕。要在終端機執行 `fw` 或 `ros2` 的命令時，每個新開的終端機都要先 `source install/setup.bash`。

`colcon build` 偶爾顯示 `1 package had stderr output`，內容若只有 `GLOB mismatch!`，表示偵測到新增的檔案，可以忽略。

## 第一次執行

建置完成後橫幅消失，左側的面板列出專案、`fw` 與內建的 block。按工具列的 **Run**：下方開出名為 `fw: example.graph.yaml` 的終端機顯示輸出，工具列顯示 `Running`，框的標題顯示 `active`，每個 block 右上角的圓點表示它的健康狀態。點選一個 block，右側的詳情面板列出每個埠與每個處理函式的頻率、累計次數與執行時間：

![範例圖執行中；點選 print 後的詳情面板](../img/ui-first-run.png)

終端機每 500 ms 出現一行 `example_print: 1 -> 2`。按 **Stop**，框依序停用後工具列回到 `Run`。

在終端機執行相同的操作：

```bash
fw check graphs/example.graph.yaml
fw launch graphs/example.graph.yaml      # Ctrl-C 停止
```

`fw check` 只檢查不執行；`fw launch` 啟動前也會做同一套檢查。

## 確認

- `fw check graphs/example.graph.yaml` 印出 `ok (1 box(es), 2 block(s))`，沒有 `error`。
- 執行時終端機持續印出 `example_print: ...`。

範例的三個 block 之後不會使用。保留它們不影響後續步驟；若要刪除，將 `drivers/example_count/`、`drivers/example_pulse/`、`algorithms/example/` 與兩張範例圖一併刪除後再建置一次。

---

上一步：[1. 準備環境](01-setup.md)　下一步：[3. 第一個 driver](03-first-driver.md)
