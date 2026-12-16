[fw 教學](../README.md) › [範例教學](README.md) › A6. 子圖與打包

# A6. 子圖與打包

到 A5 為止，SLAM 是 `my_slam` 這張圖的一部分，只能在這個專案裡跑。這一章把 driver 之後的整個 SLAM 抽成一個**子圖**：兩個影像、IMU 與校正進，位姿出。別的專案（例如 B6 的機器人）安裝這個 package 之後，就能以 `pkg://` 引用它，像放一個 block 一樣放進自己的圖，不必知道裡面有八個 block（其中兩個是行為樹）與四個資源。

這一章用到這些前面沒有用過的東西：

- **子圖**：介面（`ports:`）、私有的資源、實例的展開
- **Extract to Subgraph**：把畫布上選取的 block 抽成子圖
- **`fw pack`** 與 **`fw packages`**：打包成 `.deb`、列出已安裝的 package

## A6.1 抽成子圖

開啟 `my_slam_job.graph.yaml`。在畫布上選取 `euroc_mcap_driver` 以外的八個 block（選取範圍裡的資源與 URI 不影響），按右鍵 → **Extract to Subgraph…**。名稱回答 `my_stereo_inertial_slam`，說明回答 `ORB-SLAM3 stereo-inertial; stereo images, IMU and calibration in, the body's pose out`。

編輯器寫出 `graphs/subgraphs/my_stereo_inertial_slam.subgraph.yaml`，並在圖上以一個實例取代這八個 block。跨過選取範圍的每一條連線都成為子圖的一個接腳：

| 原本的連線 | 成為 |
|---|---|
| `euroc_mcap_driver.left`、`.right`、`.imu`、`.calib` 進入 SLAM | 輸入接腳。`calib` 接到三個 block，成為三個接腳 |
| `config://…`、`orb_vocabulary://…` 進入 SLAM | 輸入接腳，母圖從 URI 接到實例 |
| 框的資源 `gpu`、`atlas`、`tracker`、`local_mapper` | 資源接腳，資源本身留在母圖的框裡 |

選取範圍內部的連線搬進子圖。被抽走的 block 上的 tap（包括兩棵樹的 trace tap）也一起刪除：`tracking.pose` 只接到 tap，沒有連線跨出選取範圍，所以子圖還沒有輸出。

這是機械式的結果。作為給別人用的介面，要再改四處：

1. **資源改成子圖私有**。把四個資源的宣告從母圖搬進子圖的 `resources:`，刪除 `ports.resources` 與母圖上對應的連線。地圖是這個 SLAM 自己的狀態：放兩個實例時（例如兩台相機各跑一個 SLAM），每個實例應各有一份 `atlas`，而不是共用。
2. **參數檔與詞彙檔搬進子圖**。刪除這些輸入接腳，把 `config://…` 與 `orb_vocabulary://…` 的連線寫在子圖裡。在這個專案裡放置時，子圖裡的 `config://` 讀專案的 `config/`；別的專案安裝這個 package 後放置它時，讀的是隨 package 安裝的 `config/`（唯讀的預設；放置它的專案以實例的 `config` 接腳接上覆寫檔來改其中的值），詞彙檔則由 `CMakeLists.txt` 的 `install()` 一起安裝（[圖檔：子圖裡的 URI](../reference/graph-file.md)）。使用者不必逐一接線。
3. **三個 `calib` 接腳合成一個**：`calib: { to: [orb_matcher.calib, imu_preintegration.calib, tracking.calib] }`。
4. **加上輸出**：`pose`、`map_to_odom`，以及每幀的追蹤狀態 `status`。

完成後的子圖檔（開頭的註解說明介面，給使用這個子圖的人讀）：

**`graphs/subgraphs/my_stereo_inertial_slam.subgraph.yaml`**

```yaml
# ORB-SLAM3, stereo-inertial: from two images, the IMU and the rig's calibration to the body's pose. Everything after
# the sensors' driver, with the atlas and the trees' state as private resources of each instance.
#   inputs:  left, right  fw/Image (mono8 or rgb8), the stereo pair; one stamp per pair
#            imu          the IMU's samples
#            calib        calib/StereoImuRig: the cameras' models, the rig's extrinsics and the IMU's noise
#   outputs: pose         fw/PoseStamped: the body in the continuous odom frame (for control feedback)
#            map_to_odom  fw/TransformStamped: the map (the atlas's world) to odom, with each pose
#            status       tracking/Status: the tracking state of each frame (ok, lost, a new map, ...)
# A box that places it needs workers: 6 or so (the extractors, tracking and local mapping run at once).
version: 1
description: ORB-SLAM3 stereo-inertial; stereo images, IMU and calibration in, the body's pose out
resources:
  gpu:          { type: gpu/Device }
  atlas:        { type: map/Atlas, policy: versioned }
  tracker:      { type: tracking/Tracker }
  local_mapper: { type: local_mapping/LocalMapper }
blocks:
  orb_extractor:      { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
  orb_matcher:        { algorithm: OrbMatcher }
  imu_preintegration: { algorithm: ImuPreintegration, on_error: stop_box }
  tracking:           { tree: trees/tracking/tracking.tree.yaml }
  local_mapping:      { tree: trees/local_mapping/local_mapping.tree.yaml }
  ba_solver:          { algorithm: BaSolver }
  gba_solver:         { algorithm: GbaSolver }
  loop_closing:       { algorithm: LoopClosing }
edges:
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - config://orb_loop_closing.yaml -> loop_closing.params
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - orb_matcher.stereo -> imu_preintegration.frame
  - imu_preintegration.frame_imu -> tracking.frame
  - tracking.atlas_edits -> local_mapping.atlas_edits
  - tracking.mapper_cmd -> local_mapping.mapper_cmd
  - tracking.tracking -> local_mapping.tracking
  - local_mapping.mapper -> tracking.mapper
  - local_mapping.ba_problem -> ba_solver.problem
  - ba_solver.result -> local_mapping.ba_result
  - local_mapping.gba_problem -> gba_solver.problem
  - local_mapping.gba_continue -> gba_solver.continue
  - gba_solver.result -> local_mapping.gba_result
  - local_mapping.loop_keyframe -> loop_closing.keyframe
  - loop_closing.result -> local_mapping.loop_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas, loop_closing.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
ports:
  inputs:
    left:  { to: orb_extractor.left }
    right: { to: orb_extractor.right }
    imu:   { to: imu_preintegration.imu }
    calib: { to: [orb_matcher.calib, imu_preintegration.calib, tracking.calib] }
  outputs:
    pose:        { from: tracking.pose }
    map_to_odom: { from: tracking.map_to_odom }
    status:      { from: tracking.tracking }
```

母圖只剩 driver 與一個實例。實例名稱改為 `slam`，taps 改寫成實例的接腳：

**`graphs/my_slam_job.graph.yaml`**

```yaml
version: 1
ros_distro: humble
mode: job
use_sim_time: true
boxes:
  main:
    workers: 6
    tap_record: true
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
      slam:              { subgraph: subgraphs/my_stereo_inertial_slam.subgraph.yaml }
edges:
  - config://euroc_eval.yaml -> euroc_mcap_driver.params
  - euroc_mcap_driver.left -> slam.left
  - euroc_mcap_driver.right -> slam.right
  - euroc_mcap_driver.imu -> slam.imu
  - euroc_mcap_driver.calib -> slam.calib
taps:
  - { output: slam.pose, record: true }
  - { output: slam.map_to_odom, record: true }
  - { output: euroc_mcap_driver.groundtruth, record: true }
```

載入時子圖展開成一般的圖：實例 `slam` 的 `tracking` 成為框裡的 `slam__tracking`。所有檢查、排程與執行都與 A5 手寫的那張圖相同，tap 的 topic 則變成 `/fw/tap/main/slam__tracking/pose`。

```bash
fw check graphs/my_slam_job.graph.yaml
fw launch graphs/my_slam_job.graph.yaml && python3 tools/ate.py
```

`fw check` 數到的 block 仍是 9 個（展開後的八個加上 driver）；`tools/ate.py` 認得實例內的 tracking，ATE 與 A5 的相同。

除了實例名稱與註解，這個子圖與專案的 `graphs/subgraphs/stereo_inertial_slam.subgraph.yaml` 相同，母圖與 `graphs/slam_job.graph.yaml` 相同。之後的步驟使用專案的版本；`my_` 開頭的檔案可以刪除。

子圖檔的完整規則見[圖檔](../reference/graph-file.md)的子圖一節。

## A6.2 已安裝的 package 有什麼

`colcon build` 已經把子圖安裝到 `install/orb_slam3_fw/share/orb_slam3_fw/graphs/subgraphs/`，並寫進 package 的 manifest：

```bash
fw packages
```

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…/install/orb_slam3_fw)
```

別的專案以 `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` 放置它（B6）。畫布左側的面板以 package 的名稱為一組，列出已安裝 package 的 block 與子圖，拖入框內即可放置；檔案總管的「fw Library」在 Installed Packages 下也列出它們。

**Probe：放置它的人可能要錄的東西**。安裝 package 的人看到的子圖是唯讀的，也不知道 79 個 block 裡哪些重要。用名字提供給他們：打開 `stereo_inertial_slam.subgraph.yaml`，選一個 block，在它的詳細面板對某個輸出（或行為樹 block 的 trace）按 **+ probe**，取一個新的 probe 名稱或選已有的；也可以選取多個 block、右鍵 **Make Probe from Selection…**，把它們的輸出全部加入。什麼都沒選時，詳細面板列出所有 probe，可以改名、刪除，或拿掉其中一個 tap。它們寫在檔案的 `probes:`：

```yaml
probes:
  tracking: [tracking.pose, tracking.tracking, tracking]   # 位姿、tracking 狀態、tracking 行為樹的 trace
  imu:      [imu_preintegration.frame_imu]
```

放置它的人在實例的詳細面板（**Probes**，record／publish）打開其中一組，會在他們的圖的 `taps:` 寫入 `{ probe: slam/tracking, record: true }`（[圖檔：子圖的 probe](../reference/graph-file.md)）。圖在執行時，雙擊實例會以唯讀方式打開子圖，並顯示這個實例實際在跑的數據：每個內部 block 的頻率與健康狀態；任何內部輸出都可以 tap，可以只開這次執行，或寫進放置它的圖的 `taps:`，寫成 `slam/<block>.<port>`。在其中雙擊行為樹 block（`tracking`）會以唯讀方式在樹編輯器打開安裝的樹，並綁定到實際執行它的 block `slam__tracking`：可以看到哪個節點在跑、哪個失敗，以及每個 key 的值。key 的 tap 可以只開這次執行，或在 **in graph** 打開，寫進放置它的圖，成為 `{ key: slam/tracking/<key>, record: true }`。樹卡在 `initialize` 時，就能在這裡看到是哪個條件一直不成立。

## A6.3 打包成 .deb

在同一個工作區建置是開發時的做法。要交給沒有原始碼的機器（機器人本身、同事），打包成 `.deb`：

```bash
fw pack -o out/
```

```text
fw pack: configuring orb_slam3_fw (Release, prefix=/opt/ros/humble)...
fw pack: building orb_slam3_fw...
fw pack: staging install to /opt/ros/humble...
package: /…/out/ros-humble-orb-slam3-fw_0.0.1_arm64.deb
Depends: fw-humble (>= 0.2.0), fw-humble (<< 0.3~), libc6 (>= 2.35), …, ros-humble-mcap-vendor, …
```

在 8 核心的容器裡約 10 分鐘：Release 從頭建置整個專案。

- `fw pack` 在暫存的資料夾以 Release 從頭建置（與目前的 `build/` 無關），安裝到 `/opt/ros/humble`，打包成 `ros-humble-orb-slam3-fw_<版本>_<架構>.deb`。版本取自 `package.xml`。同時編譯的工作數是 CPU 核心數；記憶體不足、編譯器被終止（`Killed signal terminated program cc1plus`）時，以 `CMAKE_BUILD_PARALLEL_LEVEL=4 fw pack -o out/` 減少。
- 內容包括 block 的函式庫、型別的標頭、子圖、樹檔、根圖與 launch 檔、`config/` 的預設值與型別的文件。
- `package.xml` 的 `maintainer` 或 `license` 還是範本的 `TODO` 時，`fw pack` 拒絕打包。
- 套件的相依寫入建置時的 fw 的**精確版本**：裝了另一版 fw 的機器上，`apt-get install` 直接拒絕，而不是裝上之後載入時失敗（[版本與 ABI](../concepts/versioning.md#deb-套件的相依)）。
- `package.xml` 的相依以 `rosdep` 換成 apt 套件名稱（`eigen` 是 `libeigen3-dev`）。rosdep 還沒初始化時 `fw pack` 會在建置前停下，先執行 `sudo rosdep init`（每台機器一次）與 `rosdep update`。
- `graphs/` 下的檔案以 `pkg://` 或 block 型別用到另一個已安裝的 package，而 `package.xml` 沒有寫它時，`fw pack` 在建置前停下（[.deb 套件的相依](../concepts/versioning.md#deb-套件的相依)）。這個子圖只用 `orb_slam3_fw` 自己的 block。

在另一個容器（或機器）安裝：

```bash
sudo apt-get update      # 新的容器裡 apt 的套件清單是空的
sudo apt-get install ./out/ros-humble-orb-slam3-fw_0.0.1_arm64.deb
source /opt/ros/humble/setup.bash
fw packages
```

```text
AMENT_PREFIX_PATH search order (2 prefixes, highest priority first):
  1. /opt/fw
  2. /opt/ros/humble

Discovered fw packages (2):
  fw                  v0.2.0     abi=ok         blocks=2   types=2   subgraphs=0  trees=0  docs=no  (/opt/fw)
  orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (/opt/ros/humble)
```

與 A6.2 相同的內容，現在來自 `/opt/ros/humble`，而不是工作區的 `install/`。

已安裝的根圖附有 launch 檔，不需要原始碼就能執行：`ros2 launch orb_slam3_fw slam_job.launch.py`。安裝的資料夾是唯讀的，所以執行時寫入的檔案（錄製檔、`data://` 的資料）放在另外的執行期資料夾，預設是 `~/.local/share/fw/orb_slam3_fw`。

## 確認

- `fw check graphs/my_slam_job.graph.yaml` 印出 `ok (1 box(es), 9 block(s))`。
- `fw pack -o out/` 產生 `.deb`；安裝後 `fw packages` 列出 `/opt/ros/humble` 下的 `orb_slam3_fw`。

A 章到此結束。B6 把這個子圖放進雙輪機器人的圖。

## 延伸閱讀

- [圖檔](../reference/graph-file.md)：子圖檔的規則、實例的展開
- [版本與 ABI](../concepts/versioning.md)：`fw packages` 的狀態、`.deb` 的版本綁定
- [指令](../reference/commands.md)：`fw pack` 的選項

---

上一步：[A5. Job 模式與評估](a5-job-evaluation.md)　下一步：[B6. 系統組合](b6-system.md)（需要先完成 B5）
