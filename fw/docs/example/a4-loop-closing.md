[fw 教學](../README.md) › [範例教學](README.md) › A4. Loop closing

# A4. Loop closing

回到走過的地方時，loop closing 認出這個地方，修正累積的漂移，之後再跑一次全域的 BA。這一章把它接到 A3 的圖上，完成整個 SLAM。

ORB-SLAM3 的 loop closing 是第三個執行緒，修正時直接改地圖：它要求 local mapping 停下（`RequestStop`），等它停好，拿 `mMutexMapUpdate` 修正，再放行（`Release`）；全域 BA 則是第四個執行緒，可以被新的 loop 中止。這些握手在 fw 裡都改成了埠上的訊息。

這一章用到這些前面沒有用過的東西：

- **環的規則**：block 之間互相送資料時，什麼樣的環可以成立
- **分步計算**：要算好幾秒、又要能中途停下的計算

## A4.1 只有一個寫入者

A3 中 tracking 只讀 `atlas`，它的變更以 `atlas_edits` 送給 local mapping 寫入。loop closing 沿用同一個模式：

```text
local_mapping ──loop_keyframe──► loop_closing（讀 atlas，偵測）──loop_result (wake)──► local_mapping（修正）
```

- `loop_closing` 是一般的 algorithm class，不是行為樹：它的一輪只是「取一個 keyframe、偵測、送出結果」，沒有要等的東西。偵測的狀態（連續幾次看到同一個地方、候選的 keyframe）是它的成員。
- 它以 `read` 取得 `atlas`。`atlas` 是 `versioned`，偵測時不等任何人，也不擋任何人。
- 偵測到 loop 時，修正所需的一切（對應的 keyframe、修正後的位姿、對上的 map point）放在 `loop_result` 裡送回 local mapping；local mapping 的子樹 `correct_map` 在處理完手上的 keyframe 之後套用。

**`algorithms/orb_loop_closing/loop_closing/loop_closing.cpp`**（節錄）

```cpp
FW_REGISTER_ALGORITHM_CLASS(LoopClosing,
    RESOURCES(("atlas", map::Atlas, read)),
    INPUTS(("params", OrbLoopClosingParams, latest)),
    OUTPUTS(("result", loop_closing::LoopResult)),
    ON(("keyframe", loop_closing::LoopKeyFrame, trigger, QUEUE(16, drop_oldest)), &LoopClosing::on_keyframe,
       USES("params", "atlas"), EMITS("result")));
```

原版的 stop 握手因此不需要了：`atlas` 只有一個寫入者，寫入鎖不會互等；local mapping 自己決定何時停下新的工作、何時修正。

| 原版 | `orb_slam3_fw` |
|---|---|
| loop closing 執行緒拿 `mMutexMapUpdate` 直接改地圖 | `loop_result` 送到 local mapping，由它的葉節點修改 |
| `RequestStop` → 等 `isStopped` → 修正 → `Release` | 有修正待做時 `stop_requested` 成立：不再開始新的 keyframe 與 local BA，手上的處理完就進入修正的分支，完成後 `release_stop` |
| 全域 BA 的執行緒結束時 `RequestStop`、寫回、`Release` | 全域 BA 的結果先存下，local mapping 下次空閒時寫回 |

## A4.2 環

圖上現在有三個環，都經過 `local_mapping`：

| 環 | 回到 `local_mapping` 的輸入 |
|---|---|
| `local_mapping → ba_solver → local_mapping` | `ba_result`（`wake`） |
| `local_mapping → loop_closing → local_mapping` | `loop_result`（`wake`） |
| `local_mapping → gba_solver → local_mapping` | `gba_result`（`wake`） |

資料在環上繞一圈，每經過一個 block 就觸發一次；若環上的輸入都是 `trigger`，一筆資料可能無限地繞下去，資料結束的判定也無法成立（每個 block 都在等環上的上一個結束）。所以 `fw check` 要求每個環上至少有一條連線接到 `latest` 埠（規則 R1）。樹的 `wake` 輸入在這條規則與資料結束的判定中都當作 `latest`，但資料到達時照常 tick：它用來接收回饋。輸入的 `trigger` 都結束之後，樹不再等待 `wake` 上的資料。

規則的全文見[環與回饋](../concepts/feedback.md)。

## A4.3 全域 BA：分段迭代

修正之後的全域 BA 要算數秒。下一個 loop 出現時，原版會中止進行中的全域 BA：g2o 在每次迭代之間檢查旗標 `mbStopGBA`。

fw 的一個 block 的處理函式不會同時執行，也沒有中斷一次呼叫的機制，所以「停止」的訊息在 solver 算完之前收不到。改成每次呼叫只做一次迭代，由 local mapping 決定要不要繼續：

```text
local_mapping                                  gba_solver
  start_global_ba ──gba_problem{seq}──►          建問題，迭代 1 次 ──gba_result{seq, partial}──►
  step_global_ba  ──gba_continue{seq}──►         再迭代 1 次      ──partial──►
  ...
                                                 最後一次         ──gba_result{seq, final}──►
  step_global_ba：存下結果；correct_map 的 apply_global_ba 寫回
```

**`algorithms/ba_solver/gba_solver.cpp`**（節錄）

```cpp
FW_REGISTER_ALGORITHM_CLASS(GbaSolver,
    OUTPUTS(("result", ba::Result)),
    ON(("problem", ba::Problem, trigger, QUEUE(2, drop_oldest)), &GbaSolver::on_problem, EMITS("result")),
    ON(("continue", ba::Continue, trigger, QUEUE(2, drop_oldest)), &GbaSolver::on_continue, EMITS("result")));
```

- 問題留在 `GbaSolver` 的成員裡，跨呼叫保留 LM 的狀態（λ、上一次的 cost）；分段做完的結果與一次做完的相同。
- 中止的粒度是一次迭代，與原版相同。新的 loop 出現時，local mapping 不再送 `continue`；`seq` 對不上的 `continue` 被忽略。
- `gba_solver` 與 A3 的 `ba_solver` 分成兩個 block：全域 BA 要算數秒，同一個 block 的話會擋住 local BA。

長時間計算的兩種寫法（鎖外計算、分段迭代）的一般說明見[共享資源：長時間運算：鎖外計算](../concepts/resources.md#長時間運算鎖外計算)。

## A4.4 放上圖

在畫布上：

1. 從 algorithm 一組拖入 `LoopClosing` 與 `GbaSolver`。
2. 接上 `atlas -> loop_closing.atlas`、`config://orb_loop_closing.yaml -> loop_closing.params`。
3. 接上 `local_mapping` 在 A3 沒接的三個輸出，與兩個 `wake` 輸入。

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
      gba_solver:         { algorithm: GbaSolver }                               # loop closing's global BA, in steps
      loop_closing:       { algorithm: LoopClosing }                             # reads the atlas; its changes go to local mapping
edges:
  - config://euroc_mcap_driver.yaml -> euroc_mcap_driver.params
  - config://orb_extractor.yaml -> orb_extractor.params
  - config://orb_matcher.yaml -> orb_matcher.params
  - config://orb_tracking.yaml -> [tracking.params, local_mapping.params]
  - config://orb_loop_closing.yaml -> loop_closing.params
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
  # global BA, one iteration per step
  - local_mapping.gba_problem -> gba_solver.problem
  - local_mapping.gba_continue -> gba_solver.continue
  - gba_solver.result -> local_mapping.gba_result
  # loop closing
  - local_mapping.loop_keyframe -> loop_closing.keyframe
  - loop_closing.result -> local_mapping.loop_result
  - gpu -> [orb_extractor.gpu, orb_matcher.gpu]
  - atlas -> [tracking.atlas, local_mapping.atlas, loop_closing.atlas]
  - tracker -> tracking.tracker
  - local_mapper -> local_mapping.local_mapper
  - orb_vocabulary://ORBvoc.bin -> [tracking.vocabulary, local_mapping.vocabulary]
taps:
  - { output: euroc_mcap_driver.groundtruth, publish: true }
  - { output: tracking.pose, publish: true }
```

```bash
fw check graphs/my_slam.graph.yaml
```

試著把 `local_mapping.loop_result` 在樹檔中的 `mode` 暫時改成 `trigger`，再執行 `fw check`：

```text
error: R1: cycle without a latest connection (would trigger forever): local_mapping.tick(loop_result) -> loop_closing.on_keyframe -> local_mapping.tick(loop_result); make one connection on the cycle latest
```

改回 `wake`。

## A4.5 執行

按 **Run**，讓資料播完（MH_01_easy 約 3 分鐘）。

- 點選 `loop_closing`，詳情面板列出每個 keyframe 偵測的時間。
- 資料結束時，`loop_closing` 在終端機印出整段的統計。在 MH_01_easy 上（A5 的 lossless 播放）是這樣：

  ```text
  loop_closing: 408 keyframes (49 skipped early), detection 0.5 ms mean, 2.0 p95, 2.9 max; candidates loop 478 merge 0; loops 0 (bad 0), merges 0 (aborted 0); regions lost 0
  ```

  408 個 keyframe 各做一次偵測，平均 0.5 ms，佇列深度 16 綽綽有餘。BoW 找出 478 個候選，但沒有一個通過之後的幾何檢查（連續三次看到同一個地方、RANSAC 與最佳化後的投影），所以這段資料沒有修正。換一段序列（例如 `V1_02_medium`）時，數字會不同。
- `config/orb_loop_closing.yaml` 的 `debug: true` 會在終端機印出每次偵測經過的每一步，用來看候選停在哪一個檢查。
- 偵測到 loop 時，local mapping 停下新的工作、修正地圖，之後在背景跑全域 BA；tracking 的位姿在修正之後跟著地圖走，不必等。

## 確認

- `fw check graphs/my_slam.graph.yaml` 印出 `ok (1 box(es), 9 block(s))`。
- driver 之後的部分已經是整個 SLAM，與專案的子圖 `graphs/subgraphs/stereo_inertial_slam.subgraph.yaml` 的內容相同（A6 把它抽成子圖）。

## 延伸閱讀

- [環與回饋](../concepts/feedback.md)
- [共享資源：長時間運算：鎖外計算](../concepts/resources.md#長時間運算鎖外計算)
- 演算法的設計：`orb_slam3_fw` 的 `algorithms/orb_loop_closing/docs/DESIGN.md`。其中「測試地圖合併：`frame_gate`」一節說明如何以丟掉兩秒的影像讓 tracking 開出第二張地圖，再由 loop closing 合併；對應的圖是 `graphs/slam_merge_job.graph.yaml`，在 A6 之後可以讀懂

---

上一步：[A3. Tracking 與 local mapping](a3-tracking-mapping.md)　下一步：[A5. Job 模式與評估](a5-job-evaluation.md)
