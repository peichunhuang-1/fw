[fw 教學](../README.md) › [範例教學](README.md) › A3. Tracking 與 local mapping

# A3. Tracking 與 local mapping

這一章把 SLAM 的核心接到 A2 的匹配之後：IMU 預積分、tracking 與 local mapping。完成後圖會輸出機體的位姿，可以在 viewer 中即時看到。

ORB-SLAM3 的 tracking 與 local mapping 各是一個執行緒，執行緒之間以共用的地圖物件與一堆旗標溝通（`mbStopRequested`、`mbAbortBA`、`mbAcceptKeyFrames` …），每個物件各有自己的 mutex。`orb_slam3_fw` 把兩者各改寫成一棵**行為樹**：原本函式裡的 `if`、`while` 成了樹的節點，每一步成了一個葉節點；執行緒之間的溝通改成埠上的訊息與**共享資源**。

這一章用到這些前面沒有用過的東西：

- **行為樹**：tree block、樹檔、葉節點（BT algorithm）、鍵、子樹
- **共享資源的 `versioned` 策略**：讀取者從不等待寫入者
- **鎖外計算**：長時間的最佳化不持有資源
- **`wake` 輸入**與 **`fs` plugin**（`orb_vocabulary://`）
- **`on_error`**：block 進入 error 時的處置

## A3.1 IMU 預積分

雙目＋IMU 的 tracking 需要每一幀與上一幀之間的 IMU 預積分。ORB-SLAM3 在 tracking 裡做（`PreintegrateIMU`）；這裡把它移到 tracking 之前的一個 block `ImuPreintegration`，tracking 收到的幀已經帶著預積分。

**`algorithms/imu_preintegration/imu_preintegration.cpp`**（節錄）

```cpp
FW_REGISTER_ALGORITHM_CLASS(ImuPreintegration,
    INPUTS(("calib", calib::StereoImuRig, latest)),
    OUTPUTS(("frame_imu", orb::StereoFrame)),
    ON(("imu", fw::Imu, trigger, QUEUE(2000, drop_oldest)), &ImuPreintegration::on_imu, EMITS("frame_imu"),
       MAX_WAIT(fw::unbounded)),
    ON(("frame", orb::StereoFrame, trigger, QUEUE(16, drop_oldest)), &ImuPreintegration::on_frame, USES("calib"),
       EMITS("frame_imu")),
    ...);
```

兩個 `trigger` 輸入各有自己的處理函式，同一個 block 的處理函式不會同時執行，所以兩者共用的成員（等待中的幀、IMU 樣本）不必加鎖。這裡不用 A2 的 `sync`：一幀要等到它之後的 IMU 樣本到了才能積分，配對的條件不是時間戳記相近，而是由 block 自己判斷。

- `imu` 的佇列深度 2000：IMU 是 200 Hz，影像處理較慢時，樣本先在佇列裡等，不能丟。
- `MAX_WAIT(fw::unbounded)`：樣本在佇列裡等很久是正常的（等下一幀），不要為此警告（[等待時間的偵測](../concepts/algorithm-class.md#等待時間的偵測)）。
- 健康狀態：IMU 中斷（太多幀等不到樣本）或樣本之間有缺口時回報 `error`。這兩種情形下預積分是錯的，之後的軌跡也不可信。

圖上這個 block 加上 `on_error: stop_box`：進入 `error` 時停止整個框，而不是帶著錯誤的預積分繼續跑（[on_error](../concepts/health.md#on_error進入-error-之後)）。

## A3.2 tracking 的行為樹

在畫布的面板中，「tree」一組列出專案 `graphs/` 下的樹檔。雙擊 `trees/tracking/tracking.tree.yaml` 開啟樹分頁。

樹檔的上半部是樹的介面，下半部是樹本身：

**`graphs/trees/tracking/tracking.tree.yaml`**（節錄）

```yaml
version: 1
inputs:
  frame:  { type: orb/StereoFrame, mode: trigger, queue: { depth: 8, policy: drop_oldest } }
  calib:  { type: calib/StereoImuRig }              # latest
  params: { type: OrbTrackingParams }               # latest
  mapper: { type: tracking/MapperStatus }           # latest; local_mapping
  vocabulary: { type: map/Vocabulary }              # latest
outputs:
  pose:        { type: fw/PoseStamped }             # body in odom (continuous), per tracked frame
  map_to_odom: { type: fw/TransformStamped }
  tracking:    { type: tracking/Status }            # per frame: state, inliers, map / keyframe counts
  atlas_edits: { type: tracking/AtlasEdits }        # tracking's atlas changes -> local_mapping
  mapper_cmd:  { type: tracking/MapperCommand }     # interrupt BA
resources:
  atlas:      { type: map/Atlas }
  tracker:    { type: tracking/Tracker }
blackboard:
  state:    { type: tracking/State, init: NO_IMAGES_YET }   # Tracking::mState
  inertial: { type: fw/bool, init: false }
root:
  Sequence:
    children:
      - sync_atlas: {}
      - apply_pending_reset: { state: "{state}", atlas_edits: "{atlas_edits}" }
      - make_frame: { frame: "{frame}", calib: "{calib}", params: "{params}", inertial: "{inertial}",
                      atlas_edits: "{atlas_edits}" }
      - apply_mapper_update: { mapper: "{mapper}", state: "{state}" }
      - IfThenElse:
          children:
            - frame_discontinuity: { state: "{state}", mapper: "{mapper}" }
            - handle_discontinuity: { state: "{state}", mapper: "{mapper}", atlas_edits: "{atlas_edits}" }
            - SubTree: { tree: trees/tracking/track_frame.tree.yaml, name: track_frame, ... }
```

- **`inputs`、`outputs`、`resources`** 是 tree block 在圖上的埠。`frame` 是 `trigger`：每來一幀，整棵樹 tick 一次，相當於原版的一次 `Track()`。其餘輸入是 `latest`，只更新值。
- **鍵**：樹內的資料放在鍵上。樹的輸入與輸出本身就是鍵，`blackboard:` 另外宣告內部的鍵。`state` 就是原版的 `mState`，跨幀保留。
- **葉節點**的每個埠接到一個鍵：`"{state}"` 表示接到鍵 `state`。
- **`SubTree`** 引用另一個樹檔。`track_frame.tree.yaml` 是原版 `Track()` 的主體（初始化、依運動模型或參考 keyframe 追蹤、重定位、局部地圖、是否插入 keyframe），它又引用 `initialize`、`estimate_pose`、`track` 等子樹。一個樹檔太長時就這樣切開；子樹的 `inputs` 與 `outputs` 是它的介面。

在樹分頁的控制視圖可以展開子樹，看到 `Track()` 的整個流程；資料視圖顯示每個鍵被哪些節點讀寫。樹分頁的操作見[編輯器的操作對照表](../reference/tools.md#fw-editor)。

## A3.3 葉節點

樹的每個葉節點是一個 BT algorithm，放在 `algorithms/orb_tracking/` 下，一個子資料夾一個。最短的一個是每幀開頭的 `sync_atlas`：

**`algorithms/orb_tracking/sync_atlas/sync_atlas.cpp`**（節錄）

```cpp
fw::bt::Status sync_atlas(fw::Read<map::Atlas> atlas, fw::Write<tracking::Tracker> tracker) {
    tracking::Tracker& t = *tracker;
    const std::uint64_t applied = atlas->tracking_seq;
    t.pending.erase(std::remove_if(t.pending.begin(), t.pending.end(),
                                   [applied](const auto& e) { return e->seq <= applied; }),
                    t.pending.end());
    t.view = *atlas;
    for (const auto& e : t.pending) orb_tracking::applyToView(t, *e);
    return fw::bt::Status::SUCCESS;
}

FW_REGISTER_BT_ACTION(sync_atlas, RESOURCES(("atlas", map::Atlas, read), ("tracker", tracking::Tracker, write)));
```

葉節點與一般的 algorithm 有幾個不同：

- 它由樹的 tick 呼叫，不由資料觸發；回傳 `SUCCESS`、`FAILURE`（stateful 的還可以回傳 `RUNNING`）。
- 輸入只能是 `latest` 或 `inout`。`inout` 讀取並改寫同一個鍵，例如許多葉節點的 `("state", tracking::State, inout)`。
- 只讀的判斷寫成 `FW_REGISTER_BT_CONDITION`（如 `frame_discontinuity`），有動作的寫成 `FW_REGISTER_BT_ACTION`。

規則的全文見[行為樹：BT algorithm](../concepts/behavior-tree.md#bt-algorithm)。新的葉節點可以在樹分頁面板的 `New block…` 建立，或 `fw scaffold <名稱> --kind bt_action|bt_stateful|bt_condition`。

### 原版的成員變數放在哪裡

`Tracking` 類別有上百個成員。改寫時依它們的性質分到三個地方：

| 放在 | 內容 | 例子 |
|---|---|---|
| 樹的鍵 | 葉節點之間傳遞、樹的邏輯要判斷的小值 | `state`、`inertial`、這一幀的 `pose` |
| 資源 `tracker` | 只有 tracking 用、跨幀保留的大物件 | 上一幀、運動模型、局部地圖、IMU 的狀態 |
| 資源 `atlas` | 與 local mapping 共用的地圖 | keyframe、map point、BoW 索引 |

`tracker` 只有 tracking 一個使用者，放在資源而不是鍵，是因為鍵存的值要能複製，而這些物件很大，葉節點只要取得參考。

## A3.4 兩棵樹共用地圖：versioned

tracking 與 local mapping 都要用 `atlas`。若用預設的鎖策略 `writer_pref`，local mapping 每次寫入（一次 local BA 的寫回、一個 keyframe 的處理）期間 tracking 都要等；tracking 是 20 Hz，等不起。

所以 `atlas` 宣告為 `policy: versioned`：

- **讀取者從不等待**，取得最近一個完整的版本。tracking 只在每幀開頭的 `sync_atlas` 讀一次，這一幀其餘的葉節點都用 `tracker.view` 裡這份。
- **寫入者修改副本**，完成後才發布。`map::Atlas` 是 copy-on-write 型別：keyframe 與 map point 存放在 `fw::TiledMap` 的區塊裡，一次寫入只複製被改到的區塊，所以副本很便宜。

**tracking 不寫 `atlas`**。tracking 產生的變更（新的 keyframe、新的 map point、重設）以 `atlas_edits` 送給 local mapping，由它寫入；tracking 自己的變更在 local mapping 寫入之前，由 `sync_atlas` 套用在自己的 `view` 上。這樣地圖只有一個寫入者，兩棵樹不必互相等待。

`versioned` 的完整規則與 COW 型別的寫法見[共享資源：versioned 與 copy-on-write 型別](../concepts/resources.md#versioned-與-copy-on-write-型別)與[分塊地圖](../concepts/tiled-map.md)。

## A3.5 local mapping 與鎖外計算

雙擊 `trees/local_mapping/local_mapping.tree.yaml`。它的輸入有三種 tick 的來源：

```yaml
inputs:
  atlas_edits: { type: tracking/AtlasEdits, mode: trigger, queue: { depth: 16, policy: drop_oldest } }
  mapper_cmd:  { type: tracking/MapperCommand, mode: trigger, queue: { depth: 8, policy: drop_oldest } }
  ba_result:   { type: ba/Result, mode: wake, queue: { depth: 2, policy: drop_oldest } }
  loop_result: { type: loop_closing/LoopResult, mode: wake, queue: { depth: 16, policy: drop_oldest } }
  gba_result:  { type: ba/Result, mode: wake, queue: { depth: 2, policy: drop_oldest } }
  ...
```

`wake` 與 `trigger` 一樣每筆 tick 一次，差別是它不算資料流的一部分：用來接收回饋（自己送出的計算的結果），不計入環的規則，也不影響資料結束的判定。`loop_result` 與 `gba_result` 是 A4 的 loop closing 用的，這一章先不接。

樹的根是 `ReactiveSequence`：每次 tick 都從第一個子節點重新執行，所以即使後面的處理停在 `RUNNING`，新的 `atlas_edits` 每次都先被收下。

**鎖外計算**。behavior block 每個 tick 持有它用到的所有資源，直到 tick 結束。local BA 一次約 20–60 ms，IMU 初始化的 BA 可達一秒；若在 tick 內計算，這段時間 local mapping 收不到新的 keyframe，A4 的 loop closing 也無法寫入 `atlas`。所以最佳化拆成三段：

```text
local_mapping (tick N, 持有 atlas)      ba_solver (不持有資源)       local_mapping (tick N+k, 持有 atlas)
  ON_START: 建問題（複本）─ba_problem─►   解      ─ba_result─►        ON_RUNNING: 依 id 寫回
            回傳 RUNNING                                                         回傳 SUCCESS
```

`local_bundle_adjustment` 是 stateful 的葉節點：

**`algorithms/orb_local_mapping/local_bundle_adjustment/local_bundle_adjustment.cpp`**（節錄）

```cpp
class LocalBundleAdjustment {
public:
    Status start(const bool& inertial, fw::Optional<const tracking::Status&> tracking, fw::Write<map::Atlas> atlas,
                 fw::Write<local_mapping::LocalMapper> mapper, fw::Optional<ba::Problem>& ba_problem,
                 fw::Optional<tracking::MapperStatus>& status) {
        ...
        p->seq = m.next_seq++;
        m.pending.waiting = local_mapping::Waiting::local_ba;
        m.pending.seq = p->seq;
        ba_problem = std::move(*p);          // a copy: no pointer into the atlas
        return Status::RUNNING;
    }

    Status running(fw::Optional<const ba::Result&> ba_result, fw::Write<map::Atlas> atlas,
                   fw::Write<local_mapping::LocalMapper> mapper) {
        local_mapping::LocalMapper& m = *mapper;
        if (!ba_result.has_value() || ba_result->seq != m.pending.seq) return Status::RUNNING;
        if (... && ba_result->ok) orb_local_mapping::applyLocalBA(*atlas, m.pending.map, *ba_result);
        m.pending = local_mapping::PendingOptimization{};
        return Status::SUCCESS;
    }

    void halted() {}
};

FW_REGISTER_BT_ACTION_CLASS(LocalBundleAdjustment,
    INPUTS(("inertial", bool, latest), ("tracking", tracking::Status, latest), ("ba_result", ba::Result, latest)),
    RESOURCES(("atlas", map::Atlas, write), ("local_mapper", local_mapping::LocalMapper, write)),
    OUTPUTS(("ba_problem", ba::Problem), ("mapper", tracking::MapperStatus)),
    ON_START(&LocalBundleAdjustment::start, USES("inertial", "tracking", "atlas", "local_mapper"),
             EMITS("ba_problem", "mapper")),
    ON_RUNNING(&LocalBundleAdjustment::running, USES("ba_result", "atlas", "local_mapper")),
    ON_HALTED(&LocalBundleAdjustment::halted));
```

- `ON_START` 從地圖建出最佳化問題的**複本**（位姿、點、觀測），送到 `ba_problem`，回傳 `RUNNING`，tick 結束，鎖放開。
- 解問題的 `BaSolver` 是一般的 algorithm，不宣告任何資源：

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(BaSolver,
      OUTPUTS(("result", ba::Result)),
      ON(("problem", ba::Problem, trigger, QUEUE(2, drop_oldest)), &BaSolver::on_problem, EMITS("result")));
  ```

- 結果經 `wake` 輸入 `ba_result` 回到樹，樹再 tick；`ON_RUNNING` 依 id 寫回。計算期間 tracking 可能加入了新的 keyframe、也可能重設了地圖，所以只寫回問題裡有、而且還在原來地圖上的 id。
- 每個問題帶序號 `seq`。被中止之後才到的結果對不上序號，直接丟棄。

這個模式的一般寫法見[共享資源：長時間運算：鎖外計算](../concepts/resources.md#長時間運算鎖外計算)。

## A3.6 詞彙檔：fs plugin

tracking 的重定位與 local mapping 的 BoW 都需要 ORB 詞彙（約 100 萬個字，載入要數秒）。它是唯讀的，以**讀取檔案的 plugin** 提供：

```cpp
FW_REGISTER_FS_PLUGIN(OrbVocabularyPlugin, PREFIX("orb_vocabulary"),
    OUTPUTS(("vocabulary", map::Vocabulary, GUARANTEED)),
    ON_CONFIGURE(&OrbVocabularyPlugin::on_configure),
    ONE_INSTANCE);
```

圖上寫 `orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]`，用法與 `config://` 相同。`ONE_INSTANCE` 讓同一個框裡的讀取者共用同一份。plugin 的寫法見[檔案與 URI：讀取檔案的 plugin](../concepts/files.md#讀取檔案的-plugin)。

## A3.7 放上圖

在畫布上：

1. 從面板的 algorithm 一組拖入 `ImuPreintegration` 與 `BaSolver`；從 tree 一組拖入兩個樹檔，實例名稱改為 `tracking`、`local_mapping`。
2. 從 resource 一組拖入 `map/Atlas`、`tracking/Tracker`、`local_mapping/LocalMapper` 三個資源。點選 `atlas`，在詳情面板把 `policy` 設為 `versioned`。
3. 點選 `imu_preintegration`，把 `on_error` 設為 `stop_box`。
4. 依下面的圖檔接線。`config://orb_tracking.yaml` 同時接到兩棵樹的 `params`。

完成後的圖檔：

**`graphs/my_slam.graph.yaml`**

```yaml
version: 1
ros_distro: humble
use_sim_time: true
boxes:
  main:
    workers: 6
    resources:
      gpu:          { type: gpu/Device }
      atlas:        { type: map/Atlas, policy: versioned }   # written by local mapping; tracking reads it without waiting
      tracker:      { type: tracking/Tracker }               # the tracking tree's own state
      local_mapper: { type: local_mapping/LocalMapper }      # the local mapping tree's own state
    blocks:
      euroc_mcap_driver:  { driver: euroc_mcap_driver }
      orb_extractor:      { algorithm: OrbStereoExtractor, queue: { left: 3, right: 3 } }
      orb_matcher:        { algorithm: OrbMatcher }
      imu_preintegration: { algorithm: ImuPreintegration, on_error: stop_box }   # IMU stalled or a gap: the run is no good
      tracking:           { tree: trees/tracking/tracking.tree.yaml }
      local_mapping:      { tree: trees/local_mapping/local_mapping.tree.yaml }
      ba_solver:          { algorithm: BaSolver }                                # no resource: the optimizations outside the lock
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - euroc_mcap_driver.left -> orb_extractor.left
  - euroc_mcap_driver.right -> orb_extractor.right
  - euroc_mcap_driver.calib -> [orb_matcher.calib, imu_preintegration.calib, tracking.calib]
  - euroc_mcap_driver.imu -> imu_preintegration.imu
  - orb_extractor.left_features -> orb_matcher.left
  - orb_extractor.right_features -> orb_matcher.right
  - orb_matcher.stereo -> imu_preintegration.frame
  - imu_preintegration.frame_imu -> tracking.frame
  # tracking <-> local mapping
  - tracking.atlas_edits -> local_mapping.atlas_edits
  - tracking.mapper_cmd -> local_mapping.mapper_cmd
  - tracking.tracking -> local_mapping.tracking
  - local_mapping.mapper -> tracking.mapper
  # local BA / IMU initialization outside the lock
  - local_mapping.ba_problem -> ba_solver.problem
  - ba_solver.result -> local_mapping.ba_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
  - { output: tracking.pose, publish: true }
```

`workers: 6`：框的執行緒預設 2 個。這張圖有兩棵樹、兩個擷取與匹配、一個解 BA 的 block，2 個執行緒時擷取要等 tracking 與 local mapping 讓出執行緒，影像就在佇列裡被丟掉。

圖上有兩個環：`tracking` 與 `local_mapping` 互相送資料（`atlas_edits` 與 `mapper`），`local_mapping` 與 `ba_solver` 也是。前者的 `mapper` 是 `latest` 輸入，後者的 `ba_result` 是 `wake` 輸入，兩者都不會造成 tick 的循環，`fw check` 接受（[環與回饋](../concepts/feedback.md)）。

```bash
fw check graphs/my_slam.graph.yaml
```

`local_mapping` 的 `loop_keyframe`、`gba_problem`、`gba_continue` 還沒有接，`loop_result`、`gba_result` 兩個 `wake` 輸入也沒有；它們在 A4 接上。沒有人收的輸出、沒有資料的 `wake` 輸入都不是錯誤。

機器的核心少於 10 個時，`fw check` 另有一則警告 `box 'main' needs 10 threads (...) more than the N cores of this machine`：6 個 worker，加上 block 自己的執行緒（擷取的 `THREADS`、driver 的迴圈）。它只是提醒，在較少的核心上照樣能跑，只是較慢。

## A3.8 執行

按 **Run**。

- 雙擊 `tracking` 開啟樹分頁：節點依最近一次 tick 的結果著色。開始時是 `stereo_initialization` 的分支，之後主要是 `track_with_motion_model` 與 `track_local_map`。
- 點選 `tracking`，詳情面板列出每幀 tick 的時間；點選 `ba_solver`，看到每次 local BA 的時間。`local_bundle_adjustment` 等待 BA 的結果時，`local_mapping` 的根節點是 `RUNNING`，畫布上 `local_mapping` 的標題顯示它已經 `RUNNING` 的時間。
- 在 fw viewer 的 **Live** 中加入 `tracking.pose` 與 `euroc_mcap_driver.groundtruth`，對兩者的 `position.x` 按 `plot`，兩條曲線一起前進。兩者的原點與朝向不同：tracking 以第一幀為原點，真值以 Vicon 的座標為原點。A5 對齊之後才能比較。

啟動時終端機印出兩個 block 的健康狀態：`orb_vocabulary://ORBvoc.bin` 載入的詞彙數，以及 `orb_matcher` 把相機模型擬合成 `plumb_bob` 的誤差與雙目的基線（MH_01 約 110 mm）。

## 確認

- `fw check graphs/my_slam.graph.yaml` 印出 `ok (1 box(es), 7 block(s))`（以及核心數的警告，視機器而定）。
- 執行中 `/fw/tap/main/tracking/pose` 有資料。

## 延伸閱讀

- [行為樹](../concepts/behavior-tree.md)：樹檔、鍵、BT algorithm、behavior block 的行為
- [共享資源](../concepts/resources.md)：`versioned`、鎖外計算
- [分塊地圖：fw::TiledMap](../concepts/tiled-map.md)
- [環與回饋](../concepts/feedback.md)：`wake`、環的規則
- 演算法的設計：`orb_slam3_fw` 的 `algorithms/orb_tracking/docs/DESIGN.md`、`algorithms/orb_local_mapping/docs/DESIGN.md`、`types/map/docs/DESIGN.md`

---

上一步：[A2. 特徵擷取與匹配](a2-features.md)　下一步：[A4. Loop closing](a4-loop-closing.md)
