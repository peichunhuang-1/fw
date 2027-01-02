[fw 教學](../README.md) › [範例教學](README.md) › B6. 系統組合

# B6. 系統組合

這一章把兩條線接起來：雙輪機器人的控制器改以 ORB-SLAM3 的位姿為回饋。ORB-SLAM3 不是複製進來，而是以**已安裝套件的子圖**放進機器人的圖：`orb_slam3_fw` 在 A6 打包成 `.deb`，這裡只引用它。

這一章用到這些前面沒有用過的東西：

- **`pkg://` 子圖**：放置另一個 package 安裝的子圖
- **`systems/`**：組合多個 package 的圖放在這裡，不隨專案安裝
- **只存在於世界的 block 接到 fw 原生型別**

需要先完成 B5，並安裝 `orb_slam3_fw`（A6 的 `.deb`，或在同一個工作區建置後 `source install/setup.bash`）。`fw packages` 應列出它：

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…)
```

版本是你的 `orb_slam3_fw` 的 `package.xml` 裡的版本：A1 由 `fw new` 寫的是 `v0.0.1`；範例的 `.deb` 是 `v0.2.0`。

在 Isaac Sim 中實際走到目標，需要能執行 Isaac Sim 的機器（NVIDIA GPU）。測試世界的影像是合成的圖樣，ORB 追蹤不了：在測試世界中這一章只能做到 `fw check`。

## B6.1 為何放在 systems/

`graphs/` 的根圖在建置時會安裝，並產生 launch 檔（`ros2 launch diffbot_fw diffbot.launch.py`）。產生 launch 檔要讀圖，圖裡的 `pkg://orb_slam3_fw/...` 要找得到，所以若把這張圖放在 `graphs/`，`orb_slam3_fw` 就成了**建置** `diffbot_fw` 的相依：沒有安裝 ORB-SLAM3 的人無法建置雙輪機器人的控制。

組合多個 package 的圖因此放在 `systems/`：不安裝、建置時不產生 launch 檔，只從原始碼以 `fw launch systems/<name>.graph.yaml` 或編輯器的 Run 執行。`fw new` 建立的專案已經有這個資料夾（[專案的結構](../concepts/project.md#專案的結構)）。

`orb_slam3_fw` 因此不是 `diffbot_fw` 的相依，`package.xml` 不寫它。若把這張圖放進 `graphs/`，`fw check` 會警告 `package.xml` 沒有寫 `orb_slam3_fw`（`package_depend`），`fw pack` 也會拒絕打包，因為安裝後的圖會用到它（[.deb 套件的相依](../concepts/versioning.md#deb-套件的相依)）。

## B6.2 圖

把 `graphs/diffbot.graph.yaml` 複製成 `systems/diffbot_slam.graph.yaml`（在 Explorer 中：在 `graphs/diffbot.graph.yaml` 上 **Copy**，在 `systems` 上 **Paste**，這時檔名仍是 `diffbot.graph.yaml`，再把它 **Rename...**），以畫布開啟，切到 **Sim**。畫布重新擺放節點，位置存在 `systems/diffbot_slam.graph.layout.json`（[專案的結構](../concepts/project.md#專案的結構)）。

1. **路徑。** 圖從 `graphs/` 搬到 `systems/`，兩個相對路徑要看一下：`robots:` 的 `path: ../robots/diffbot` 相對於圖檔所在的資料夾，兩處都是上一層，不用改；子圖的 `subgraph: subgraphs/controller.subgraph.yaml` 一律相對於專案的 `graphs/`，也不用改。
2. **ORB-SLAM3。** 按 **New box**，名稱 `slam`（新的框放在其他框的下方：按 **Fit View** 就看得到）。雙擊 `slam` 標題列上的 `workers`，填 `6`（特徵擷取、tracking 與 local mapping 同時執行）：寫入 `workers: 6`，框裡有 block 之後這裡顯示它的執行緒數。畫布左側的面板以 package 的名稱為一組，列出已安裝 package 的 block 與子圖：在 `orb_slam3_fw` 一組中，把 `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` 拖進 `slam`，命名為 `slam`。實例寫成：

   ```yaml
   slam: { subgraph: pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml }
   ```

   節點列出它的接腳：輸入 `left`、`right`（`fw/Image`）、`imu`、`calib`，輸出 `pose`、`map_to_odom`、`status`（排在每個實例都有的 `config` 接腳之後，B6.3 會用到）。

   ![面板的 orb_slam3_fw 一組中的 pkg:// 子圖；slam 框裡的實例 slam，以及文字中的它與 workers: 6](../img/b6-pkg-subgraph.png)
3. **感測器。** 把 robot 節點的 `imu` 拖到 `slam` 框的空白處，建立只存在於世界的 block。它先問 block 輸出的名稱（保留 `imu`），然後為 block 命名 `imu`（一開始是 `imu_1`）。

   ![拖放 robot 節點的 imu：詢問 block 輸出名稱的提示](../img/b6-imu-output.png)

   雙目相機要一個 block 帶四個輸出（兩眼的影像與 `camera_info`）。把 robot 節點的 `cam_left` 拖到 `slam` 的空白處，輸出的名稱回答 `left`，block 命名為 `cameras`。再把 `cam_right`、`cam_left/camera_info` 與 `cam_right/camera_info` 拖到 `cameras` 本身，輸出分別命名為 `right`、`left_info` 與 `right_info`（也可以在它詳情面板 **Sim binding** 下的 **Add an output…** 選擇）。這個 block 寫成：

   ```yaml
         cameras: { sim: { left: cam_left, right: cam_right, left_info: cam_left/camera_info,
                           right_info: cam_right/camera_info }, targets: [sim] }
   ```

4. **相機的校正。** 子圖的 `calib` 是雙目與 IMU 的校正（`calib/StereoImuRig`）。`orb_slam3_fw` 的 `StereoRig` 由兩個 `camera_info` 與參數檔（雙目之間、相機到 IMU 的外參，以及 IMU 的雜訊）產生它。從面板的 `orb_slam3_fw` 一組把 `StereoRig` 拖進 `slam`，命名為 `rig`。
5. 拉線：`cameras.left` → `slam.left`、`cameras.right` → `slam.right`、`imu.imu` → `slam.imu`、`cameras.left_info` → `rig.left_info`、`cameras.right_info` → `rig.right_info`、`rig.calib` → `slam.calib`；`rig.params` 接 `config://stereo_rig.yaml`（在埠上按右鍵 → **Connect a URI...**；檔案在 B6.3 寫）。
6. **回饋。** 刪除 `odom.pose` → `controller.pose`，改拉 `slam.pose` → `controller.pose`。里程計仍然發布 `/odom`；它的 `odom → base_link` 不再送到 `/tf`（刪除 `tf` 與 `odom.tf` → `tf.base`），以免兩個來源爭同一個座標系。
7. 點選 `slam`，在它詳情的 **Startup taps (saved in graph file)** 下勾選 `pose` 的 **record**，之後可以和 `odom.pose`、`truth.pose` 比較。這會寫入 tap `slam.pose`，並在 `slam` 框寫上錄製所需的 `tap_record: true`。少了 `tap_record`，`fw check` 會說 `tap: output 'slam.pose': recording needs tap_record: true, and box 'slam' does not set it`。

`cameras` 與 `imu` 的埠型別：只存在於世界的 block 預設取世界的訊息型別（`sensor_msgs/msg/Image`），但這裡它們接到的輸入都要 fw 的原生型別 `fw::Image`，而 `fw::Image` 的 `.msg` 形式正是 `sensor_msgs/msg/Image`，所以埠取 `fw::Image`，可以直接相接（[模擬](../concepts/sim.md#把-block-綁到世界)）。真的機器人上，這裡會是相機與 IMU 的 driver，綁定寫法相同。

## B6.3 參數

已安裝的子圖讀**自己套件**的檔案：`orb_slam3_fw` 的子圖讀的 `config://orb_extractor.yaml` 等四個檔案與詞彙檔 `orb_vocabulary://ORBvoc.bin`，都是隨 `orb_slam3_fw` 安裝在 `share/orb_slam3_fw/` 的那一份，`diffbot_fw` 不必提供（[圖檔：子圖裡的 URI](../reference/graph-file.md)）。

這些預設是唯讀的。要為這台機器人改其中的值，在 `slam` 的 `config` 接腳（節點上第一個、斜體的接腳）按右鍵選 **Create or Open Config Overrides…**：編輯器寫出 `config/slam.yaml`，列出子圖讀取的每個 config 檔與其預設值（全部註解掉），並接上 `config://slam.yaml -> slam.config`。取消註解並修改要改的值即可，未寫的值沿用預設。這台機器人要改兩個，為了在 Isaac Sim 中執行：`nfeatures`（安裝的預設是每眼 500 個，tracking 要超過 500 個關鍵點才會開始，永遠等不到）與 `init_min_accel`（ORB-SLAM3 要等機體移動才建立地圖，而這裡控制器要等 SLAM 的位姿才會移動）：

```yaml
orb_extractor.yaml:
  nfeatures: 1200
orb_tracking.yaml:
  init_min_accel: 0.0
```

執行中也可以 `fw params set slam:'config://orb_extractor.yaml#/nfeatures' 1000` 試用，`fw params commit` 寫回 `config/slam.yaml`（[參數](../concepts/params.md#執行中調整參數)）。覆寫檔的格式見[圖檔：實例的 config 接腳](../reference/graph-file.md)。

`StereoRig` 的參數檔 `config/stereo_rig.yaml`（B6.2 第 5 步已接到 `rig.params`）寫這台機器人的外參與 IMU 的雜訊。把它寫在專案的 `config/`（在 Explorer 的 `config` 上 **New File...**）：

**`config/stereo_rig.yaml`**

```yaml
# The diffbot's stereo pair and IMU for ORB-SLAM3 (orb_slam3_fw's stereo_rig block): where each sits on base_link
# (robots/diffbot/urdf/diffbot.urdf), and the IMU's noise. Camera frames look along z (x right, y down): from
# base_link (x forward, z up) that is roll -90, yaw -90.
body_frame: base_link
imu_frame: imu_link
left_x: 0.18
left_y: 0.055
left_z: 0.15
left_roll: -90.0
left_yaw: -90.0
right_x: 0.18
right_y: -0.055
right_z: 0.15
right_roll: -90.0
right_yaw: -90.0
imu_z: 0.13
```

接上了而檔案不在，`fw check` 會停下：`error: …/config/stereo_rig.yaml: cannot be read`。沒有接上，`rig.params` 則一聲不吭：`StereoRig` 參數的每個欄位都有預設，block 就用它們執行，兩眼與 IMU 都在 `base_link`，沒有基線。請確認這條線在。

## B6.4 確認

```bash
fw check systems/diffbot_slam.graph.yaml --target sim
```

```text
note: lockstep: box 'slam' reads latest inputs … outside a group with several workers, so within a step it may read the value before or after it is written, and two runs can differ; …
systems/diffbot_slam.graph.yaml: ok (4 box(es), 22 block(s))
```

這則 note 是預期中的。圖沿用 B3 的 `sim: { mode: lockstep }`，而 `slam` 在 6 個 worker 上同時執行它的 block，所以 ORB-SLAM3 兩次 lockstep 執行不一定逐位元相同；B3 的 `drive` 為此設了 `workers: 1`，在這裡會讓 SLAM 太慢。輪速迴圈是一個 group，仍然可重複。

22 個 block：B5 的 12 個，刪掉 `tf`，加上 `cameras`、`imu`、`rig` 與 `slam` 展開後的 8 個。這張圖只用在模擬：`--target real` 時沒有 `cameras` 與 `imu`，`fw check` 會指出 `slam__orb_extractor` 的 `sync` 輸入 `left`、`right` 沒有連接。

`fw check --json` 的 `subgraphs` 列出兩個實例：`controller`（本專案的子圖）與 `slam`（`pkg://orb_slam3_fw/...`）。完成後的圖與範例的 [`systems/diffbot_slam.graph.yaml`](../../examples/diffbot_fw/systems/diffbot_slam.graph.yaml) 相同。

在 Isaac Sim 中：放入 `diffbot`（共用 robot 根目錄 `~/.local/share/fw/assets/robots` 見[模擬](../concepts/sim.md#機器人與世界)），**Run · sim**，送出目標：

```bash
ros2 topic pub --once /goal_pose geometry_msgs/msg/PoseStamped \
    "{header: {frame_id: odom}, pose: {position: {x: 1.0}, orientation: {w: 1.0}}}"
```

ORB-SLAM3 初始化後（雙目的第一個影格），`slam.pose` 開始送出，控制器以它為回饋走向目標。目標的座標系是 ORB-SLAM3 的 `odom`：與輪速里程計相同，原點是機器人出發的位置。比較錄下的 `slam.pose`、`odom.pose` 與 `truth.pose`，可以看到輪速里程計的漂移與 SLAM 的修正。

> **未驗證** 這一節在 Isaac Sim 中的執行尚未做過；`fw check` 在 `fw-humble:0.3.0` 的容器中、兩個專案一起建置後通過。

## 延伸閱讀

- [圖檔](../reference/graph-file.md)：`pkg://` 子圖、已安裝套件子圖中的樹
- [專案的結構與建置](../concepts/project.md)：`systems/`
- [版本與 ABI](../concepts/versioning.md)：`fw packages` 的狀態、`.deb` 的版本綁定

---

上一步：[B5. 控制器的插槽](b5-controller-slot.md)　回到：[範例教學](README.md)
