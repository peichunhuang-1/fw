# 設計與分期計畫：以子專案（git submodule）重建範例

> 狀態：2026-12-05 草案。依使用者 2026-12-05 的決定：範例改為數個獨立的 fw 專案，各自是一個 GitHub repo，以 git submodule 掛在 `fw/examples/` 下；`orb_slam3_fw` 採用使用者既有、已基本驗證的專案（`git@github.com:peichunhuang-1/orb_slam3_fw.git`），資料沿用它的 `bags://` EuRoC／TUM-VI mcap；新建雙輪機器人控制專案；`ekf_nav` 在遷移完成後刪除。本計畫取代 [UX 與打包計畫](2026-12-03-plan-ux-and-packaging.md) Phase 4 第 3 項（`ekf_nav` 的 `drive_loop`），該計畫 Phase 4 的其餘項目（recipes、試點指南、雙語文件）改以這裡的範例為素材。

## 1. 為什麼改

- `ekf_nav` 是一個把所有機制塞進同一個專案的範例：假感測器、圓周軌跡、玩具 EKF 與地圖。它示範了每個機制，卻沒有示範**一個真實演算法如何變成 fw 專案**，也沒有示範**專案之間如何重用**（子圖、`.deb`、`pkg://`）——而這正是 UX 計畫 Phase 1–3 做出來的能力。
- 真實的機器人系統是幾個團隊各自維護的元件組成的：感知（SLAM）不碰機器人，控制碰馬達。範例應該照這個切分，各自可以單獨建置、測試、打包，再在系統層組合。

## 2. 範例的組成

| 子專案 | repo | 角色 | 示範的重點 |
|---|---|---|---|
| `orb_slam3_fw` | `peichunhuang-1/orb_slam3_fw`（既有） | 基礎教學；機器人系統中的**回饋來源** | 讀 mcap、執行演算法（driver、algorithm、自訂型別、資源、行為樹、job 模式、tap、離線評估），最後把演算法**匯出成子圖**並打包 |
| `diffbot_fw` | `peichunhuang-1/diffbot_fw`（新建） | 雙輪機器人的控制 | 模擬給的介面是兩顆馬達（`joint_effort`）與幾個感測器（馬達的 encoder 由 `joint_state` 提供、IMU、相機）；自己實作到**馬達轉速的 PID**；外部回饋（ORB 的位姿、地圖）由輸入埠接入；進階控制以**子圖插槽**保留 |

兩者以 submodule 掛在 `fw/examples/orb_slam3_fw`、`fw/examples/diffbot_fw`，各自固定在一個 commit。fw 的測試與教學以 submodule 的固定 commit 為準。

### 2.1 `orb_slam3_fw` 的範圍

既有的內容（截至 4bdafa6）：EuRoC mcap driver、ORB 特徵擷取（含 GPU）、雙目匹配、IMU 預積分、tracking 與 local mapping 的行為樹、BA／全域 BA、loop closing、`map/Atlas` versioned 資源、`slam_job.graph.yaml`（job 模式，tap 錄下軌跡與真值）、`tools/ate.py`（ATE 評估）、單元測試、效能文件。

要補的：

1. **對齊目前的 fw**：manifest v2、ABI 12、device 取代 effector（若有用到）、`fw check` 無錯誤、在 `fw-dev` 映像內建置（它的相依：OpenCV、Eigen、`mcap_vendor`、GPU 為選用）。
2. **匯出子圖** `graphs/subgraphs/stereo_inertial_slam.subgraph.yaml`：把 extractor 到 loop closing 收進子圖（可用編輯器的 Extract to Subgraph…）。介面：
   - `inputs`：`left`、`right`（影像）、`imu`、`calib`；
   - `outputs`：`pose`（機體在地圖座標的位姿，供控制回饋）、`map`（地圖點的快照，供規劃）、`status`（tracking 狀態：ok／lost／relocalized）；
   - 子圖內的 `atlas`、`gpu` 等資源為私有資源。
   `slam_job.graph.yaml` 改為 mcap driver ＋ 一個子圖實例，結果（ATE）與改寫前相同。
3. **打包**：`package.xml` 的 maintainer／license 填好（見 §6 待決），`fw pack --verify` 產生 `.deb`，安裝後 `fw packages` 列出它的子圖與型別、`fw docs show` 有型別文件。
4. **資料**：`bags/` 不進 git；README 與教學給出下載與轉換的指令（EuRoC 的官方 bag 轉 mcap、`tools/tumvi_to_mcap.py`），教學只用 `MH_01_easy`（約 1.5 GB 原始資料）。ORB 字典維持 `.tar.gz` 進 git、建置時解開。

### 2.2 `diffbot_fw` 的設計

**機器人（`robots/diffbot/robot.yaml`，給模擬與實機共用）**：

| 項目 | kind | 說明 |
|---|---|---|
| `motors` | `joint_effort`，joints `[left, right]` | 兩顆馬達的力矩命令 |
| `encoders` | `joint_state`，joints `[left, right]` | 輪子的角度與角速度（encoder） |
| `imu` | `imu` | |
| `cam_left`、`cam_right` | `camera` | 給 ORB 用（只在 Isaac Sim 有意義的影像） |
| `hardware` | | 輪半徑、輪距、馬達力矩上限、encoder 解析度、最高轉速 |

**資料流**（一個 box `drive`，一個 group `wheel_loop`）：

```
目標 / 進階規劃（子圖插槽）
        │ cmd (v, ω)
   ┌────▼─────┐   wheel setpoints   ┌──────────── group wheel_loop（500 Hz）────────────┐
   │ kinematics├───────────────────►│ encoder → 速度估測 → PID（每輪一個）→ motors device │
   └────▲─────┘                     └───────────────────────┬────────────────────────────┘
        │ pose（回饋）                                        │ wheel speeds
   ┌────┴─────────┐                                   ┌───────▼──────┐
   │ pose_select  │◄── ORB 子圖的 pose（外部回饋）       │ wheel_odom   │
   └──────────────┘◄── 輪速里程計 ──────────────────────┘              │
```

- **motors（device）**：寫兩顆馬達的力矩；`SAFE_STOP` 送 0；`WATCHDOG` 每個命令埠；`estop` 輸入。
- **wheel_loop（group）**：固定頻率依序讀 encoder、估測轉速（差分＋低通）、每輪一個 PID（含抗積分飽和、力矩限幅）、寫 motors。PID 參數走 `config://`，可執行中調整。這是本專案的核心教學。
- **kinematics**：`(v, ω)` → 左右輪轉速設定值（硬體參數經 `robot://diffbot/hardware`）。
- **wheel_odom**：輪速 → 里程計位姿。
- **回饋**：控制器的 `pose` 輸入是一個普通的輸入埠：預設接輪速里程計；系統圖（§2.3）改接 ORB 子圖的 `pose`。也接受地圖（`map`）給規劃用。
- **控制器與子圖插槽**：`graphs/subgraphs/controller.subgraph.yaml` 定義控制器的介面（`inputs: pose, map, goal`；`outputs: cmd`），內附一個簡單的 go-to-goal（比例控制）實作。進階的控制（類似 nav2 的 costmap、全域規劃、局部規劃，但以 fw 的 block 與子圖實作，不是 ROS topic）以**符合同一介面的另一個子圖**替換，不需要改圖的其他部分。本計畫只實作簡單版本並寫出介面契約；nav2 式的進階版本列為後續範例。
- **行為樹**（選用，教學最後一章）：巡航點任務，示範 BT 與子樹。

**模擬**：
- Isaac Sim：完整（相機影像可供 ORB）。
- `fw_sim_mock.py`（自動測試用）：目前的 `joint_effort` 是無摩擦的單位慣量。要加入**馬達模型**（轉動慣量、黏滯阻尼、庫倫摩擦、力矩上限、encoder 量化），並以 `--diff-drive` 由左右輪推動車體，讓 PID 的調整有實際意義。mock 的相機影像是合成的，ORB 不能在 mock 上跑。

### 2.3 系統組合（兩個專案一起）

`diffbot_fw/graphs/diffbot_slam.graph.yaml`：放置 `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml`（由安裝的 `.deb` 或 overlay 提供），由模擬的雙目相機與 IMU 餵入（`rgb8` → `mono8` 的轉換 block 在 diffbot 端），子圖的 `pose` 接到控制器的回饋。這同時是 UX 計畫的驗收情境「打包 → 安裝 → 獨立 `ros2 launch` → 跨專案重用」。

## 3. 教學的新結構（`fw/docs/example/`，中英文）

| 章 | 專案 | 內容 | 首次使用的機制（對照 `ekf_nav` 教學，確保不遺漏） |
|---|---|---|---|
| A0 | — | 環境、兩個子專案的關係、資料下載 | 映像、擴充功能、submodule |
| A1 | orb | 建立專案、mcap driver 讀 EuRoC | 專案結構、driver、參數、`config://`、`bags://` |
| A2 | orb | 特徵擷取與匹配 | 自訂型別、class 形式 algorithm、`sync`、GPU 資源 |
| A3 | orb | tracking、local mapping | 行為樹、BT algorithm、versioned 資源、`VIEW`、鎖外計算（BA） |
| A4 | orb | loop closing、全域 BA | 回饋（環）、資源存檔、`state://` |
| A5 | orb | job 模式、tap、ATE 評估、fw viewer | 錄製、重播、離線評估 |
| A6 | orb | 匯出子圖、打包 `.deb` | 子圖、Extract to Subgraph、`fw pack`、`fw packages`、型別文件 |
| B1 | diffbot | 機器人描述、模擬、在 mock 上跑起來 | `robots:`、sim target、`FW_HARDWARE`、`robot://` |
| B2 | diffbot | 馬達 device、緊急停止 | device、`SAFE_STOP`、watchdog |
| B3 | diffbot | 轉速 PID 的控制迴圈 | group、抖動統計、參數熱更新與執行中調整 |
| B4 | diffbot | 運動學、輪速里程計、ROS 邊界（`/odom`、`/tf`、`/cmd_vel`、`/estop`） | ROS 邊界、分框、service、TF |
| B5 | diffbot | 控制器子圖與插槽 | 子圖介面、Expose、替換實作 |
| B6 | 系統 | 接上 ORB 的回饋（Isaac Sim） | `pkg://` 子圖、跨專案重用、安裝的套件 |
| B7 | diffbot | （選用）巡航任務的行為樹 | 子樹、`SubTree` |

每章結束時專案都能建置與執行；`fw/docs/tours/` 的腳本隨章節改寫。

## 4. 分期

| Phase | 內容 | 驗證 |
|---|---|---|
| **E0** | 建立 `diffbot_fw` GitHub repo（`fw new` 的骨架）；兩個 submodule 掛到 `fw/examples/`；`docker/test.sh` 與 CI 取得 submodule；`.gitmodules` | `git submodule update --init` 後兩個專案在 `fw-dev` 內 `colcon build` 成功 |
| **E1** | `orb_slam3_fw` 對齊目前的 fw；匯出子圖；`slam_job` 改用子圖；打包 | `fw check` 無錯誤；`MH_01_easy` 的 ATE 與改寫前相同（容許誤差記入報告）；`.deb` 安裝後 `fw packages`、`fw docs list` 列出它的內容 |
| **E2** | `fw_sim_mock.py` 的馬達模型；`diffbot_fw` 的 robot.yaml、motors device、wheel_loop PID、運動學、里程計、ROS 邊界、控制器子圖 | mock 上：階躍響應的上升時間／超越量／穩態誤差在門檻內；`/estop` 在一個週期內讓力矩歸零；go-to-goal 到達目標；`fw check --target real|sim` 皆無錯誤 |
| **E3** | 系統組合 `diffbot_slam.graph.yaml` | 自動：`fw check` 通過（ORB 子圖來自安裝的 `.deb`）；手動：Isaac Sim 上以 ORB 回饋完成 go-to-goal |
| **E4** | 教學改寫（中英文）、tours 腳本、`fw/docs/README.md` 的連結 | 依文字從空資料夾做一遍；`check_fw_docs.py` 的連結檢查 |
| **E5** | 刪除 `ekf_nav`：把依賴它的測試（`CMakeLists.txt` 的整合測試、`check_fw_spec_*.py`、`check_fw_docs.py`、編輯器的 unit／e2e、`docker/package.sh`、`doc_engine` 的 fixture）改用新範例或專用的小 fixture；84 個文件頁的連結改指新章節 | 全部 Docker 測試、編輯器測試通過；`grep -r ekf_nav` 只剩歷史計畫文件 |

E1 與 E2 互不相依，可並行；E3 需要兩者；E5 在 E4 之後。

## 5. 對其他計畫的影響

- UX 計畫 Phase 4：第 2 項（recipes、試點指南）以這裡的範例為素材，在 E4 之後寫；第 3 項由本計畫 E1＋E3 取代。
- 框架計畫：範例的規則（範例以 submodule 管理、測試以固定 commit 為準）在實作後寫回。

## 6. 待決

1. **授權**：`orb_slam3_fw` 已定為 GPL-3.0（db5d222，因為 ORB 詞彙檔）。`diffbot_fw` 的授權待定（`fw pack` 要求 `package.xml` 填寫）。fw 本身目前沒有 LICENSE 檔。
2. **Isaac Sim 的驗證**：E3 的手動驗證需要能執行 Isaac Sim 的機器；本機（Docker Desktop on macOS）只能用 mock。
3. **`orb_slam3_fw` 未提交的修改**：`config/euroc_mcap_driver.yaml` 的 `lossless: false`，由使用者決定是否保留。

## 7. 進度紀錄

- **E0**（2026-12-05）：`.gitmodules` 與兩個 submodule（a589f06）；`docker/package.sh` 排除它們。以當時的 fw `.deb` 建置：`diffbot_fw` 骨架通過；`orb_slam3_fw` 失敗於 `install(EXPORT)`：`fw_add_blocks(LIBRARIES nls …)` 把專案自己的靜態函式庫 `nls` 連到匯出的 `<pkg>_fw_types`，而 `nls` 不在任何 export set。修正在 fw 的 `FwBlocks.cmake`：`LIBRARIES` 中專案自己的（非 imported）目標以 `$<BUILD_INTERFACE:…>` 連到 types 函式庫。之後 `orb_slam3_fw` 仍在 `fw manifest` 時失敗：`types/gpu/context.cpp` 以 `ORB_HAVE_VULKAN` 保護，manifest v2 把 `types/*.cpp` 建進 types 函式庫，而 Vulkan 的定義與連結只加在 blocks 上；`orb_slam3_fw` e76aa7d 在 types 函式庫上也加。兩個專案現在都以目前的 fw 建置成功，`slam_job`、`slam_merge_job` 的 `fw check` 皆 ok（`fw packages`：78 blocks、35 types、abi ok）。GitHub 上的 `peichunhuang-1/diffbot_fw` 尚待使用者建立並 push（本機無 GitHub 認證）。
- **E2**（2026-12-05）：
  - fw：`fw_sim_mock.py` 的 `--motor`、`--encoder-cpr`、`--diff-drive` 左右輪（32b6162）；mock 隨 fw 安裝為 `fw_sim_mock`，文件（`concepts/sim.md` 中英文）列出選項。
  - `diffbot_fw`（9b6c8a5）：`robots/diffbot/`（robot.yaml、URDF；硬體項目 `wheel_radius`、`track`、`max_speed`、`max_torque`、`encoder_cpr`）；型別 `WheelAngles`／`WheelSpeeds`／`WheelTorques`，各以 `JointState` 的 position／velocity／effort 為 `.msg` 形式；device `Motors`（實機目標下是與 mock 相同的馬達模型）；group `wheel_loop`（2 ms：`motors` → `SpeedEstimator` → `WheelPid`）；`WheelPid` 是寫 device 的 actuator（PI＋量測的 D＋摩擦前饋、抗積分飽和、力矩限幅、`/estop`、watchdog 50 ms；設定值過期視為停止）；`kinematics`、`WheelOdom`；控制器子圖 `controller.subgraph.yaml`（`GoToGoal`）；圖 `drive.graph.yaml`（`/cmd_vel`）與 `diffbot.graph.yaml`（`/goal_pose`）。
  - 介面調整：控制器子圖的介面先定為 `pose`、`goal` → `cmd`；`map` 留待進階版本（nav2 式）加入時再定，避免簡單版本帶一個不用的輸入。
  - 驗證（`tests/check_wheel_loop.py`，mock lockstep）：兩個圖 `fw check` 皆 ok；0.4 m/s 的階躍：上升 0.062 s、超越 8.4%、穩態誤差 0.00%；`/estop` 後送出 0 力矩且之後不再送出、車體靜止；go-to-goal 在 4.3 s（模擬時間）停在距目標 0.048 m。
- **E1**（2026-12-06，部分）：`orb_slam3_fw` 8109792：`graphs/subgraphs/stereo_inertial_slam.subgraph.yaml`（`left`、`right`、`imu`、`calib` → `pose`、`map_to_odom`、`status`；`gpu`、`atlas`、`tracker`、`local_mapper` 為私有資源）；`slam_job`、`slam_merge_job` 改為 driver ＋ 子圖實例；`tools/ate.py` 也讀實例的 tap topic（`/fw/tap/main/slam__tracking/pose`）。MH_01_easy、lossless（rate 0）：改寫前後 ATE SE3 rmse 皆為 0.2013 m、3660 個位姿，步進誤差相同。
  - 介面調整：子圖沒有 `map` 輸出（目前沒有地圖快照的 block）；有 `map_to_odom`。
  - 未做：`fw pack`（`package.xml` 的 maintainer／license 待使用者決定，§6）；舊的 `slam_job.graph.layout.json` 已刪，編輯器會重新排版。
- **E3**（2026-12-06，自動部分）：
  - `orb_slam3_fw` c3c5396：`StereoRig`（`algorithms/stereo_rig`）由兩個 `camera_info` 與參數（外參、IMU 雜訊）產生 `calib/StereoImuRig`，供模擬器或相機 driver 餵入子圖。
  - `diffbot_fw` 5660159、14de398：`systems/diffbot_slam.graph.yaml`（不是 `graphs/`：`graphs/` 的圖會安裝並在建置時產生 launch 檔，會使 `orb_slam3_fw` 成為建置相依）；`stereo_camera`、`imu` driver（型別為 `fw::Image`／`fw::CameraInfo`／`fw::Imu`，以 `sim:` 綁到世界）；SLAM 的參數由放置的專案提供（`config/orb_*.yaml`、`stereo_rig.yaml`，自 `orb_slam3_fw` 複製）。
  - fw 的修正（c758850）：已安裝套件的子圖中，相對於 `graphs/` 的 `tree:` 與其 `SubTree` 讀該套件的樹（`pkg://<pkg>/<rel>`），而非放置它的專案的。
  - 發現但未改 fw：只存在於世界的 block（不寫 kind）的埠是世界的訊息型別，與 fw 原生型別（`fw/Image` 等）的輸入不相容（同框或跨框皆是精確比對），所以這裡改用有型別的 driver ＋ `sim:`。是否讓相同 `.msg` 形式的連線相容，留待決定。
  - 驗證：兩個專案一起建置（orb 79 blocks、37 types、1 子圖、9 樹；diffbot 13 blocks），`fw check systems/diffbot_slam.graph.yaml` 兩個目標皆 ok（4 框、20 blocks）。Isaac Sim 上以 ORB 回饋完成 go-to-goal 的手動驗證待有 Isaac Sim 的機器。

- **E1 完成**（2026-12-06）：`orb_slam3_fw` db5d222 授權 GPL-3.0（ORB 詞彙檔來自 ORB-SLAM 的發行，`NOTICE.md`）、maintainer；c8df5e7 `tools/euroc_to_mcap.py`（EuRoC 的 zip 轉成 driver 讀的 mcap；MH_01_easy 的 topic、筆數、校正與舊的 bag 相同，ATE 同為 0.2013 m）。`fw pack` 在 Docker（14 GB、8 核）內原本因記憶體不足失敗：`cmake --build --parallel` 不帶數字即 `make -j` 不設上限；fw 94900b0 改為核心數（`CMAKE_BUILD_PARALLEL_LEVEL` 可覆寫）。之後 `fw pack` 約 10 分鐘產生 `ros-humble-orb-slam3-fw_0.0.1_arm64.deb`，安裝後 `fw packages` 列出 `/opt/ros/humble` 下的 orb_slam3_fw（79 blocks、37 types、1 子圖、9 樹）與 fw v0.1.0（adc3a8c 之前顯示為 `v?`）。fw 2cede8f：不再對 fw 自己的相依（rclcpp 等 21 個）提出「implicit runtime dependency」警告。
- **E4**（2026-12-06，文字部分）：
  - `fw/docs/example/` 新章節（中英文）：A0 開始、A1–A6（orb_slam3_fw：driver、特徵、tracking 與 local mapping、loop closing、job 與評估、子圖與打包）、B1–B6（diffbot_fw：機器人與模擬、馬達、輪速迴路、里程計與 ROS、控制器子圖、系統組合）；`fw/docs/README.md`、`example/README.md` 改為新的目錄。舊的 00–12 章仍在，E5 刪除。
  - 驗證：B 線在 fw-dev 容器內依文字從空資料夾做一遍（E2、E3 的數字）。A 線每章的圖寫出後 `fw check`（A1–A4 的 block 數、A4 的 R1 錯誤訊息）；A3 即時執行 100 s；A5 job 模式自己結束、ATE SE3 0.2013 m、兩次相同；在 16 個忙迴圈的負載下（慢 6 倍）結果仍完全相同；A6 抽成子圖後 ATE 相同；`fw pack`、安裝與 `fw packages`。B6 以 f4deeaf 與 c8df5e7 一起建置後 `fw check --target sim`：4 框、22 blocks（原文的 21 少算了 `/reset_odom` 的 block）；`--target real` 因相機與 IMU 只存在於世界而報錯，B6 已說明。
  - 驗證時找到並修正的：`fw bt trace` 與 viewer 的回放把「decorator 先設 RUNNING、再回 SKIPPED」重建成 RUNNING，local_mapping 每個 checkpoint 都不符（94900b0，執行器在 trace 加 SKIPPED 項目，M9 S1b-2 補記）；編輯器刪除或抽出 block 時沒有刪掉它的 trace／key tap（94900b0）；`fw pack` 的平行度與警告（見 E1）；只存在於世界的 block 的型別（25bade3）；fw 自己的 manifest 沒有版本（adc3a8c）；`systems/`（945ae32）。文字中原本不實的敘述（未連接輸出的警告、A3 的 IMU 初始化記錄、A2 的 GPU、A5「tap_record 會錄 trace」）都依實測改寫。
  - 發現但未改 fw：同一個 ROS domain 同時跑兩個 `use_sim_time` 的 job，兩者都少了約 860 對影像、ATE 不同（兩邊都發布並訂閱 `/clock`）。各用一個 `ROS_DOMAIN_ID` 時兩者都與單獨執行完全相同。A5 加了一段說明。使用者決定這不是 bug：fw 075d8a2 在框發布 `/clock` 時，若同一 domain 上另有節點發布它，警告一次（`concepts/recording.md` 中英文）。
  - 未做：VS Code 自動化（tours）與截圖；Isaac Sim 上的 B6。
- **E5**（2026-12-06）：`fw/examples/ekf_nav` 移到 `fw/tests/fixtures/ekf_nav`（使用者決定：範例中不留舊的教學，測試仍用它）；`check_fw_spec_show`／`spec_diff`／`spec_apply`、`check_fw_docs.py`、`docker/package.sh`、編輯器 unit／e2e 改用新路徑。刪除舊教學 `example/00–12`（中英文）與其 tour 腳本（`docs/tours/s*.tour.mjs` 等）；`tours/` 的執行器改以 `FW_TOUR_PROJECT` 指定專案（預設 diffbot_fw）。`README`、`reference/limits.md`、`tools.md`、`concepts/tiled-map.md` 改指 A、B 章；概念篇的程式片段仍取自 ekf_nav，`README` 的概念一節說明它是測試專案、不是教學。`diffbot_fw` 6b06403 授權 GPL-3.0、maintainer。驗證：連結檢查 0 個問題；`fw_docs` 與 spec 測試 9 個通過；編輯器 unit 202 個通過。
