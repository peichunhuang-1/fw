[fw 教學](../README.md) › [範例教學](README.md) › A1. 讀取錄製檔

# A1. 讀取錄製檔

A 章在完成的 `orb_slam3_fw` 裡逐章組一張自己的圖 `graphs/my_slam.graph.yaml`：每章加入一段 SLAM，執行並觀察，最後與專案的 `graphs/slam_job.graph.yaml` 相同。演算法本身的程式不在本教學的範圍；文中只導讀與 fw 有關的部分，演算法的設計見各 block 資料夾下的 `docs/`。

這一章完成後，專案已經建置，並有一張只放了 driver 的圖：它把 EuRoC 的錄製檔依原本的速度送進圖裡，雙目影像、IMU 與真值都可以在圖外看到。

這一章用到這些前面沒有用過的東西：

- **專案的結構**與建置
- **driver**：主動產生資料的 block，自己跑迴圈
- **參數結構**與 `config://`、`bags://`
- **tap**：把圖內的資料發布成 ROS topic

## A1.1 建置

在 `orb_slam3_fw` 的容器裡（[A0.3](a0-start.md#a03-兩個範例專案)），開啟任一張圖，按畫布工具列的 **Build**；或在終端機：

```bash
colcon build && source install/setup.bash
```

第一次建置需要數分鐘：約兩萬行 C++，Vulkan 的 shader，以及 `ORBvoc.bin` 的解壓。`CMakeLists.txt` 預設 `CMAKE_BUILD_TYPE=Release`：沒有最佳化時 tracking 與 local mapping 慢上百倍。

建置後確認專案的內容：

```bash
fw packages
```

```text
orb_slam3_fw        v0.0.1     abi=ok         blocks=79  types=37  subgraphs=1  trees=9  docs=yes  (…/install/orb_slam3_fw)
```

## A1.2 專案裡有什麼

```text
orb_slam3_fw/
├── drivers/euroc_mcap_driver/     讀 EuRoC 的 .mcap（本章）
├── algorithms/
│   ├── orb_extractor/, orb_matcher/          特徵擷取與雙目匹配（A2）
│   ├── imu_preintegration/                   IMU 預積分（A3）
│   ├── orb_tracking/, orb_local_mapping/     行為樹的葉節點，每個子資料夾一個（A3）
│   ├── ba_solver/                            BA 與位姿圖最佳化，在鎖外計算（A3、A4）
│   ├── orb_loop_closing/                     迴圈偵測與修正（A4）
│   └── stereo_rig/                           由 camera_info 產生雙目的校正（B6）
├── types/                         地圖、keyframe、特徵、相機模型、GPU 資源 …
├── libs/nls/                      非線性最小平方法，與 fw 無關，可單獨測試
├── graphs/
│   ├── slam_job.graph.yaml                   完成後的圖（A5）
│   ├── subgraphs/stereo_inertial_slam.subgraph.yaml   整個 SLAM 的子圖（A6）
│   └── trees/tracking/, trees/local_mapping/ 行為樹（A3）
├── config/                        各 block 的參數檔
├── bags/                          錄製檔（A0）
├── orb_vocabulary/                ORB 詞彙檔
├── tools/                         euroc_to_mcap.py、ate.py（A5）
└── tests/                         各演算法對照 ORB-SLAM3 的單元測試
```

各資料夾的用途見[專案的結構與建置](../concepts/project.md)。`libs/nls` 是一般的 CMake 函式庫，以 `fw_add_blocks(LIBRARIES nls ...)` 連結：與 fw 無關的演算法核心放在這裡，block 只是一層轉接，核心因而可以單獨測試。

## A1.3 driver：euroc_mcap_driver

driver 是自己跑迴圈、主動送出資料的 block：讀感測器、讀檔案、接網路。它只有一個函式，框架在自己的執行緒上呼叫一次，函式返回即結束。`drivers/euroc_mcap_driver/euroc_mcap_driver.cpp` 的骨幹：

```cpp
void euroc_mcap_driver(fw::DriverContext& ctx) {
    auto p = ctx.params<EurocMcapParams>();
    // ... open the .mcap
    bool lossless = p->lossless;
    ctx.set_lossless(lossless);

    const Calibration cal = read_calibration(reader, *p);
    ctx.publish_clock(cal.stamp);
    ctx.emit("calib", cal.rig, cal.stamp);

    Pacer pacer;
    for (const auto& v : reader.readMessages(throw_on_problem, opts)) {
        p = ctx.params<EurocMcapParams>();  // rate and lossless follow hot reloads
        if (p->lossless != lossless) ctx.set_lossless(lossless = p->lossless);
        if (!pacer.wait(ctx, v.message.logTime, p->rate)) return;
        if (lossless && !ctx.wait_idle()) return;
        ctx.publish_clock(fw::Time{static_cast<std::int64_t>(v.message.logTime)});
        // ... decode the message, then for an image:
        ctx.emit(port, decode_image(m), stamp_of(m.header.stamp, v.message.logTime));
    }
    ctx.eos();
}

FW_REGISTER_DRIVER(euroc_mcap_driver,
    PARAMS(EurocMcapParams),
    OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", fw::Imu), ("groundtruth", fw::PoseStamped),
            ("calib", calib::StereoImuRig)));
```

| 呼叫 | 作用 |
|---|---|
| `ctx.params<T>()` | 目前的參數。參數檔存檔後立即換成新值，所以迴圈裡每次重新取得：播放速度可以在執行中調整 |
| `ctx.emit(port, value, stamp)` | 送出一筆資料，附上時間戳記。影像的時間戳記是相機的，而不是讀出的時刻 |
| `ctx.sleep_for`、`ctx.ok()` | 等待；停止時立即返回 `false`，函式應該隨之返回 |
| `ctx.set_lossless`、`ctx.wait_idle()` | **lossless**：每送出一筆前等框把前一筆處理完，資料一筆都不丟。離線評估（A5）用它；即時播放時不用，處理不及的影格依佇列的規則丟棄 |
| `ctx.publish_clock(t)` | 發布 `/clock`。錄製檔的時間是 2014 年，圖以 `use_sim_time: true` 讓所有 block 用錄製檔的時間 |
| `ctx.eos()` | 資料結束。下游的 block 依序收到結束的通知；job 模式的圖在全部處理完後自行結束（A5） |

`calib` 只在開始時送一次：兩部相機的內參、機體到感測器的外參與 IMU 的雜訊，合成一個 `calib::StereoImuRig`。它是專案自己的型別（`types/calib/stereo_imu_rig.hpp`），沒有 `.msg` 形式，所以只能在同一個框內傳遞，也不能 tap。

driver 的完整規則見 [Driver](../concepts/driver.md)。

## A1.4 參數

`params/euroc_mcap_driver_params.hpp` 宣告參數結構，`FW_PARAMS` 給每個欄位預設值、範圍、說明與分組：

```cpp
FW_PARAMS(EurocMcapParams,
    GROUP("play",
          FIELD(file, DEFAULT(std::string("bags://V1_02_medium.mcap")),
                DESC("the .mcap: bags://x.mcap (<project>/bags/x.mcap), a path relative to the project, or absolute")),
          FIELD(rate, DEFAULT(1.0), RANGE(0.0, 1000.0), DESC("playback speed (1: as recorded, 0: as fast as possible)")),
          FIELD(lossless, DEFAULT(false), DESC("wait for the box to be idle before each message: nothing is dropped"))),
    GROUP("topics", ...),
    GROUP("imu_noise", ...));
```

值寫在 `config/euroc_mcap_driver.yaml`，圖以 `config://euroc_mcap_driver.yaml -> <block>.params` 接上。`bags://x.mcap` 是專案的 `bags/x.mcap`（[檔案與 URI](../concepts/files.md)）。把 `file` 改成 A0 轉出的序列：

```yaml
file: bags://MH_01_easy.mcap
rate: 1.0         # 0: as fast as possible
lossless: false
```

參數的完整規則見[參數](../concepts/params.md)。

## A1.5 自己的圖

在 `graphs/` 新增 `my_slam.graph.yaml`，以畫布開啟：

1. 按 **New box**，名稱 `main`。從左側面板把 `euroc_mcap_driver` 拖進去，名稱用預設的 `euroc_mcap_driver`。
2. 在 `euroc_mcap_driver.params` 上按右鍵 → **Connect a URI...**，選 `config://euroc_mcap_driver.yaml`。
3. 點選 `euroc_mcap_driver`，在詳情面板的 **Startup taps (saved in graph file)** 勾選 `left`、`imu`、`groundtruth` 的 **publish**。`calib` 那一列沒有勾選框，旁邊說明它不能 tap 的原因。
4. 點畫布的空白處，讓什麼都沒有選取，打開右上角的 **Details** 列（這時寫著 `Graph`），勾選 `use_sim_time`。

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    blocks:
      euroc_mcap_driver: { driver: euroc_mcap_driver }
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
taps:
  - { output: euroc_mcap_driver.left, publish: true }
  - { output: euroc_mcap_driver.imu, publish: true }
  - { output: euroc_mcap_driver.groundtruth, publish: true }
```

`calib` 還沒有接到任何地方：沒有人收的輸出不是錯誤，`fw check` 也不警告。A2、A3 會接上。

## A1.6 執行

按 **Run**（等同於 `fw launch graphs/my_slam.graph.yaml`）。在另一個終端機：

```bash
ros2 topic hz /fw/tap/main/euroc_mcap_driver/imu            # 約 200
ros2 topic echo --once /fw/tap/main/euroc_mcap_driver/groundtruth --field pose.position
```

在畫布上點選 `euroc_mcap_driver`，詳情面板列出每個輸出的頻率與累計次數：`left`、`right` 約 20 Hz，`imu` 約 200 Hz。

**即時檢視。** 在 fw viewer 的「fw recordings」面板展開 **Live**，點選執行中的 `my_slam`，開啟即時面板：勾選 `euroc_mcap_driver.left` 看到左眼的影像；在 `groundtruth` 的訊息樹中，對 `pose.position.x` 按 `plot` 畫出無人機的位置。資料由框經 `fw_agent` 串流而來，不需要 tap 的 `publish`（[fw viewer](../concepts/recording.md#fw-viewer)）。

**調整播放速度。** 執行中把 `config/euroc_mcap_driver.yaml` 的 `rate` 改成 `2.0` 並存檔：`imu` 的頻率變成約 400。driver 每送出一筆前重新取得參數，所以不需要重新啟動。

播完一遍後 driver 送出資料結束，框保持執行；按 **Stop** 停止。

## 確認

- `fw check graphs/my_slam.graph.yaml` 印出 `ok (1 box(es), 1 block(s))`。
- 執行中 `/fw/tap/main/euroc_mcap_driver/imu` 約 200 Hz。

## 延伸閱讀

- [Driver](../concepts/driver.md)：DriverContext、每筆都不能遺失的資料、資料的結束
- [參數](../concepts/params.md)、[檔案與 URI](../concepts/files.md)
- [錄製、回放與重播](../concepts/recording.md)：tap、fw viewer

---

上一步：[A0. 環境與資料](a0-start.md)　下一步：[A2. 特徵擷取與匹配](a2-features.md)
