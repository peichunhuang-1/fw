[fw 教學](../README.md) › [範例教學](README.md) › A0. 環境與資料

# A0. 環境與資料

這一章只做準備：取得 fw 的基底映像、在本機安裝 fw-host 擴充功能、取得兩個範例專案，並把 EuRoC 資料集轉成 `orb_slam3_fw` 讀取的 `.mcap`。完成後，A 章與 B 章都可以開始。

需要 Docker、Node.js、git、VS Code 與 Dev Containers 擴充功能。fw 在容器內建置與執行；macOS 上沒有 ROS，因此 `fw launch` 一律在容器裡進行。

## A0.1 映像

fw 的每個發行版都是 GitHub 容器 registry 上的基底映像 `ghcr.io/peichunhuang-1/fw-humble:<版本>`（同一個名稱涵蓋 amd64 與 arm64），以及 GitHub Release 上的檔案。映像包含 ROS 2 Humble、安裝在 `/opt/fw` 的框架，以及兩個 VS Code 擴充功能的安裝檔。映像是公開的，不需要登入。教學寫的是 0.3.0，也就是兩個範例專案所用的發行版（它們開發容器的 `FROM`）；之後的 0.3 修補版用法相同。

```bash
docker pull ghcr.io/peichunhuang-1/fw-humble:0.3.0
```

兩個範例專案的開發容器以這個映像為基底（`.devcontainer/Dockerfile` 的 `FROM`）；現在先拉下來，只是省去第一次啟動時的等待。同一版在 GitHub 的 Release 頁面也有檔案形式的 fw：給沒有 Docker 的機器用的 `fw-humble_0.3.0_amd64.deb`／`_arm64.deb`，以及 `fw-editor`、`fw-viewer` 的 `.vsix`（映像裡已經有）。`gh release download v0.3.0 -R peichunhuang-1/fw` 可一次下載全部。裝在本機的 `fw-host` 則從最新的發行版下載（[A0.2](#a02-擴充功能)）。

要試用 fw 本身的修改時，改從 fw 原始碼建出映像，在 fw 原始碼的上一層資料夾執行：

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci) && (cd fw/host && npm ci)
fw/docker/build_base.sh
```

最後一行建出只存在於本機的 `fw-humble:<版本>`，以及三個 `.vsix`（放進映像的 `fw/editor/dist/fw-editor.vsix`、`fw/viewer/dist/fw-viewer.vsix`，與裝在本機的 `fw/host/dist/fw-host.vsix`）；`fw/docker/accept_base.sh` 會檢查它，最後印出 `ACCEPTED` 即通過。在主機設定 `FW_IMAGE=fw-humble:<版本>` 再執行 **Dev Containers: Rebuild Container**，專案的容器就改以它為基底，而不是發行版（[升級 fw](../guides/upgrade-fw.md#開發容器)）。

## A0.2 擴充功能

| 擴充功能 | ID | 用途 | 需要的環境 |
|---|---|---|---|
| fw Host Launcher | `fw.fw-host` | 在本機管理多版本 fw 映像、執行 `fw: New project…` 與升級專案版本（極輕量、不綁定特定 fw 版本，裝一次即可） | VS Code，裝在有 Docker 的那台機器：本機，或以 Remote SSH 連線的主機 |
| fw Graph Editor for ROS 2 | `fw.fw-graph-editor` | 在畫布上編輯圖與行為樹、執行與停止、修改參數（[操作對照表](../reference/tools.md#fw-editor)） | 隨專案容器自動安裝，本機不需要手動裝 |
| fw Recording Viewer for ROS 2 | `fw.fw-recording-viewer` | 回放 `.mcap`、即時檢視（[錄製、回放與重播](../concepts/recording.md)） | 隨專案容器自動安裝；只在本機回放 `.mcap` 時才需另外裝 |

專案的容器裡不需要另外安裝：映像的 `/usr/local/share/fw/` 帶有 `fw-editor.vsix` 與 `fw-viewer.vsix`，專案的 `devcontainer.json` 會在容器建立時把它們裝上。在本機 VS Code 上，只需安裝輕量、跨版本通用的 `fw-host.vsix`（以及若想在容器外回放錄製檔，可選裝 `fw-viewer.vsix`）。它適用於每個 fw 版本，有自己的版本號；fw 從 0.3.0 起的發行版才附帶它，所以不論專案用哪一版 fw，都從最新的發行版下載：

```bash
gh release download -R peichunhuang-1/fw -p 'fw-host-*.vsix'   # 最新發行版的；由原始碼建置的是 fw/host/dist/fw-host.vsix
code --install-extension fw-host-*.vsix
code --install-extension fw-viewer-0.3.0.vsix     # 選用：容器外直接回放 .mcap（原始碼：fw/viewer/dist/fw-viewer.vsix）
code --list-extensions --show-versions | grep '^fw\.'
```

專案與 Docker 在以 Remote SSH 連線的主機上時，fw-host 要裝在那台主機：在 SSH 視窗的終端機執行同一行 `code --install-extension fw-host-*.vsix`，再執行 **Developer: Reload Window**（需要 fw-host 0.2.0 以上；更早的版本只能裝在本機，VS Code 會拒絕）。本機與主機都裝時，SSH 視窗使用主機上的那一份；只裝在本機時，`fw: New project…` 會提示你裝到主機。Dev Containers 仍裝在本機。

更新到新建置的版本時加上 `--force`，再執行 **Developer: Reload Window**。容器內的擴充功能以重建映像後的 **Dev Containers: Rebuild Container** 更新。

## A0.3 兩個範例專案

兩個專案是 fw repo 的 git submodule，各自是獨立的 repo：

```bash
cd fw
git submodule update --init
ls examples/        # orb_slam3_fw  diffbot_fw
```

| 專案 | 授權 | 依賴 |
|---|---|---|
| `orb_slam3_fw` | GPLv3（它使用的 ORB 詞彙檔來自 ORB-SLAM3，見該專案的 `NOTICE.md`） | fw；Eigen、OpenCV、mcap；有 Vulkan 時以 GPU 擷取特徵 |
| `diffbot_fw` | 見該專案的 `package.xml` | 只有 fw |

`diffbot_fw` 不依賴 `orb_slam3_fw`：B6 的系統組合圖放在 `diffbot_fw/systems/`，執行時才需要已安裝的 `orb_slam3_fw`（[專案的結構](../concepts/project.md#專案的結構)）。

**A 章的工作方式。** 以 VS Code 開啟 `fw/examples/orb_slam3_fw`，選擇 **Reopen in Container**。這個專案的容器另外處理 GPU：`.devcontainer/detect_gpu.sh` 在建立容器前偵測主機的 GPU（Raspberry Pi 5、NXP i.MX95）。macOS 上沒有可用的 GPU，特徵擷取改用 CPU 的實作：結果相同，只是較慢。之後的 A 章都在這個容器裡。

**B 章的工作方式。** B1 以 `fw: New project` 建立一個新的 `diffbot_fw`，完成後的專案與 `fw/examples/diffbot_fw` 相同（除了 `robots/diffbot/robot.yaml` 的一個 lidar，以及 `io` 中它的世界端 block `lidar`：留給之後的工作，本教學不使用），可以隨時對照。

只使用終端機時，以下列指令進入一個專案的容器（`orb_slam3_fw` 的 GPU 設定只在 VS Code 的 Dev Containers 下生效）：

```bash
docker run --rm -it --network=host --ipc=host --cap-add=SYS_NICE --cap-add=SYS_PTRACE --ulimit rtprio=99 \
  -u fw -v "$PWD/examples/orb_slam3_fw:/workspaces/orb_slam3_fw" -w /workspaces/orb_slam3_fw ghcr.io/peichunhuang-1/fw-humble:0.3.0 bash
```

## A0.4 EuRoC 資料集

A 章使用 [EuRoC MAV 資料集](https://doi.org/10.3929/ethz-b-000690084)：一架無人機在機房與實驗室裡飛行，帶著一對灰階相機（752×480，20 Hz）與 IMU（200 Hz），並有動作捕捉系統量測的真值。

1. 從 ETH Research Collection 下載 `machine_hall.zip`（12.7 GB），其中每個序列有兩個檔案：ROS 1 的 `.bag` 與 ASL 格式的 `.zip`。只需要 ASL 格式的 `.zip`，例如 `machine_hall/MH_01_easy/MH_01_easy.zip`。
2. 在 `orb_slam3_fw` 的容器裡轉成 `.mcap`（下載的檔案要在容器看得到的地方，例如先移到專案的 `bags/`）。工具直接讀 `machine_hall.zip`，只把指定序列的 `.zip` 複製到暫存檔：

   ```bash
   python3 tools/euroc_to_mcap.py bags/machine_hall.zip bags/MH_01_easy.mcap --sequence MH_01_easy
   ```

   ```text
   bags/MH_01_easy.mcap: 80569 messages (7364 images, 36820 IMU, 36382 ground truth), 184.1 s
   ```

`.mcap` 是 ROS 2 的錄製格式，內容為 `/cam0`、`/cam1` 的 PNG 影像、`/imu0`、兩部相機的 `camera_info`、`/tf_static`（機體到各感測器的外參）與 `/groundtruth/pose`。`bags/` 是 `bags://` 對應的資料夾，`.mcap` 不進版本控制。其他序列（`MH_02_easy` …、`vicon_room1.zip` 裡的 `V1_01_easy` …）以同樣的方式轉換。

> **注意** `machine_hall.zip` 很大。只需要一個序列時，可以先下載 `vicon_room1.zip`（6 GB）的 `V1_02_medium`，A1 的參數檔預設讀它；或改 A1 的參數檔讀 `MH_01_easy`。

**ORB 詞彙檔。** tracking 與 loop closing 以 ORB 特徵的詞彙樹（DBoW2）比對影像。`orb_vocabulary/ORBvoc.bin.tar.gz` 在 repo 裡，第一次建置時自動解壓成 `ORBvoc.bin`。

---

上一步：[範例教學](README.md)　下一步：[A1. 讀取錄製檔](a1-bag-driver.md)，或 [B1. 機器人與測試世界](b1-robot-sim.md)
