[fw 教學](../README.md) › [範例教學](README.md) › A0. 環境與資料

# A0. 環境與資料

這一章只做準備：建出 fw 的基底映像、安裝兩個 VS Code 擴充功能、取得兩個範例專案，並把 EuRoC 資料集轉成 `orb_slam3_fw` 讀取的 `.mcap`。完成後，A 章與 B 章都可以開始。

需要 Docker、Node.js、git、VS Code 與 Dev Containers 擴充功能。fw 在容器內建置與執行；macOS 上沒有 ROS，因此 `fw launch` 一律在容器裡進行。

## A0.1 建立映像

在 fw 原始碼的上一層資料夾執行下列指令，只需執行一次：

```bash
docker build -t fw-dev:humble fw/docker
(cd fw/editor && npm ci) && (cd fw/viewer && npm ci)
fw/docker/build_base.sh
```

最後一行建出基底映像 `fw-humble:0.1.0`，其中包含 ROS 2 Humble、安裝在 `/opt/fw` 的框架，以及兩個 VS Code 擴充功能的安裝檔（`fw/editor/dist/fw-editor.vsix`、`fw/viewer/dist/fw-viewer.vsix`）。要確認環境正常，可以再執行 `fw/docker/accept_base.sh`，最後印出 `ACCEPTED` 即通過。

## A0.2 擴充功能

| 擴充功能 | ID | 用途 | 需要的環境 |
|---|---|---|---|
| fw Graph Editor for ROS 2 | `fw.fw-graph-editor` | 在畫布上編輯圖與行為樹、執行與停止、修改參數（[操作對照表](../reference/tools.md#fw-editor)） | 專案與 `fw`；要執行圖必須在容器內 |
| fw Recording Viewer for ROS 2 | `fw.fw-recording-viewer` | 回放 `.mcap`、即時檢視（[錄製、回放與重播](../concepts/recording.md)） | 只回放時不需要 Docker、ROS 或 editor；即時檢視要在執行圖的容器內 |

專案的容器裡不需要另外安裝：映像的 `/usr/local/share/fw/` 帶有兩個 `.vsix`，專案的 `devcontainer.json` 會在容器建立時把它們裝上。在容器之外使用時（在本機執行 `fw: New project`，或只回放錄製檔），以 `code` 指令安裝：

```bash
code --install-extension fw/editor/dist/fw-editor.vsix
code --install-extension fw/viewer/dist/fw-viewer.vsix
code --list-extensions --show-versions | grep '^fw\.'     # fw.fw-graph-editor@0.1.0、fw.fw-recording-viewer@0.1.0
```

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
  -u fw -v "$PWD/examples/orb_slam3_fw:/workspaces/orb_slam3_fw" -w /workspaces/orb_slam3_fw fw-humble:0.1.0 bash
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
