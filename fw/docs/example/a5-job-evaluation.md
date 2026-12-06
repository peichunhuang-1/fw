[fw 教學](../README.md) › [範例教學](README.md) › A5. Job 模式與評估

# A5. Job 模式與評估

A4 的圖依錄製的速度播放，處理不及的影格依佇列的規則丟掉，與機器人上的情形相同。評估演算法時要的則是：每一幀都處理、結果不受機器快慢的影響、播完自己結束，然後與真值比較。這一章做一張評估用的圖，算出 ATE（absolute trajectory error），並在 fw viewer 中回放。

這一章用到這些前面沒有用過的東西：

- **lossless 播放**與 **`mode: job`**
- **錄製**：`tap_record`、`record: true`、`fw rec`
- **fw viewer** 的回放與 `fw bt trace`

## A5.1 評估用的圖

另存一張圖 `graphs/my_slam_job.graph.yaml`：在檔案總管複製 `my_slam.graph.yaml` 並改名，或在終端機 `cp`。修改四處：

**`graphs/my_slam_job.graph.yaml`**（只列出與 `my_slam.graph.yaml` 不同的部分）

```yaml
version: 1
ros_distro: humble
mode: job              # ends by itself at the end of the bag
use_sim_time: true
boxes:
  main:
    workers: 6
    tap_record: true   # the trajectory and the ground truth for tools/ate.py (out/runs/<session>/main-*.mcap)
    ...
edges:
  - config://euroc_eval.yaml -> euroc_mcap_driver.params
  ...
taps:
  - { output: tracking.pose, record: true }
  - { output: tracking.map_to_odom, record: true }
  - { output: euroc_mcap_driver.groundtruth, record: true }
  - { trace: tracking, record: true }        # the trees, for replay (A5.4)
  - { trace: local_mapping, record: true }
```

以及 driver 的另一份參數：

**`config/euroc_eval.yaml`**

```yaml
file: bags://MH_01_easy.mcap
rate: 0           # as fast as the box can process
lossless: true    # evaluation: no frame is dropped
```

- **`lossless: true`**：driver 每送出一筆，就等框把它處理完才送下一筆（A1 的 `ctx.wait_idle()`），一幀都不丟。這項保證只及於 driver 所在的框，所以整個 SLAM 與 driver 放在同一個框。
- **`rate: 0`**：不依錄製的時間等待，速度只受處理的速度限制。
- **`mode: job`**：資料結束（driver 呼叫 `eos()`）之後，結束的訊號沿著 `trigger` 連線往下游傳；每個 block 處理完佇列中剩下的資料、呼叫自己的 `ON_EOS` 後結束。所有 block 都結束後，框自己停止，`fw launch` 返回。
- **`tap_record: true`** 與 taps 的 **`record: true`**：框把這些 tap 寫進 `out/runs/<時間>_<圖名>/main-<run>.mcap`。
- **`trace: <block>`** 的 tap：錄下 behavior block 每個 tick 的節點狀態變化，供 A5.4 回放樹。樹的 trace 只在有這種 tap 時錄製，`tap_record` 本身不會錄。

另存一張圖而不是修改 `my_slam`，是因為兩者的用途不同：`my_slam` 用來即時觀察與調整，`my_slam_job` 用來評估。圖名以 `_slam_job` 結尾，下一節的 `tools/ate.py` 不加參數就會找到它的 session。

A4 的圖裡有兩個 `wake` 的環。`wake` 不計入資料結束的判定，所以這張圖在 job 模式下能結束：輸入的 `trigger` 都結束之後，樹不再等待 `loop_result` 與 `gba_result`。細節見[行為樹：EOS 之後](../concepts/behavior-tree.md#eos-之後)。

## A5.2 執行

```bash
fw launch graphs/my_slam_job.graph.yaml
```

播完之後各 block 依序結束，終端機的最後幾行：

```text
[fw_container_main-1] orb_matcher: 3682 pairs, 68.8 matches / pair, 0.569 ms / pair (sub-pixel 0.247), max 1.597 ms
...
[fw_container_main-1] [INFO] [...] [main]: box 'main': every block has ended (EOS)
[fw_container_main-1] loop_closing: 408 keyframes (49 skipped early), detection 0.5 ms mean, 2.0 p95, 2.9 max; candidates loop 478 merge 0; loops 0 (bad 0), merges 0 (aborted 0); regions lost 0
[INFO] [fw_container_main-1]: process has finished cleanly [pid ...]
```

`fw launch` 以結束碼 0 返回。MH_01_easy 有 184 秒的資料，在 8 核心、沒有 GPU 的容器裡約 2 分鐘跑完；比即時快，是因為 `rate: 0` 不等錄製的時間。3682 對影像全部處理，沒有一對被丟掉。

## A5.3 ATE

```bash
python3 tools/ate.py
```

```text
out/runs/<session>/main-<run>.mcap (odom)
poses 3660, ground truth 36382 (1403636580.84–1403636762.74 s), paired 3638, span 0.0–181.9 s
latency sensor stamp -> pose recorded: median 0.0 ms, p95 0.0, max 0.0 (0 in lossless playback, which runs in lockstep)
ATE SE3 : rmse 0.2013 m, mean 0.1863, median 0.1598, max 0.3094
step error: median 1.4 mm, p99 12.3, max 31.9 (at 159.87 s); steps > 10 mm: 54, > 20 mm: 7
ATE Sim3: rmse 0.1573 m, mean 0.1400, median 0.1255, max 0.3711, scale 1.0301
```

- `poses`：讀到的位姿數；`paired`：其中在 `--max-dt`（預設 10 ms）之內找得到真值的。
- `ATE SE3`：以剛體轉換對齊之後，位置誤差的 RMSE 約 20 cm。雙目＋IMU 的尺度可觀測，所以 SE3 是主要的數字；`Sim3` 另外估一個尺度（1.03），僅供參考。
- `step error`：相鄰兩幀的移動與真值的差，用來找位姿的跳動。

`tools/ate.py` 讀錄製檔中的 `tracking/pose` 與真值，依時間配對，以 Umeyama 對齊（SE3；Sim3 僅供參考），印出位置誤差的 RMSE。它只用 Python 的標準函式庫（zstd 的解壓經由系統的 libzstd），不依賴 fw 與 ROS：錄製檔是標準的 mcap，CDR 的解碼也寫在這個檔案裡。

**同樣的輸入，同樣的結果**。lossless 播放時，每一幀都在框閒置之後才送出，處理的順序由資料決定而不是由執行緒的時序決定。再執行一次 `fw launch` 與 `tools/ate.py`，數字完全相同。改了演算法之後再跑一次，差異就只來自演算法本身。機器的負載也不影響結果：在另外 16 個佔滿 CPU 的迴圈下，執行慢了約 6 倍，數字仍然完全相同。

同一台電腦上要同時跑兩個評估時，讓它們在不同的 ROS domain，例如另一個終端機用 `ROS_DOMAIN_ID=1 fw launch graphs/my_slam_job.graph.yaml`。兩個 `use_sim_time` 的 job 在同一個 domain 時，都會收到對方發布的 `/clock`；實測兩者各少處理了約 860 對影像，ATE 也與單獨執行時不同。

## A5.4 錄製檔

```bash
fw rec list
fw rec show <session>
```

```text
session  <session>
graph    my_slam_job
state    done
git      … (with uncommitted changes)
fw       0.1.0, ABI 12/arm64, sim time
size     3.6 MB

recordings:
  main-<run>.mcap  box main  run <run>  3.6 MB  3m04s  done
      /fw/tap/main/euroc_mcap_driver/groundtruth       36382
      /fw/tap/main/local_mapping/_checkpoint           60
      /fw/tap/main/local_mapping/_trace                1233
      /fw/tap/main/local_mapping/_tree_info            1
      /fw/tap/main/tracking/_checkpoint                62
      /fw/tap/main/tracking/_trace                     3682
      /fw/tap/main/tracking/_tree_info                 1
      /fw/tap/main/tracking/map_to_odom                3678
      /fw/tap/main/tracking/pose                       3678

graph and trees (against the project now):
  graph/my_slam_job.graph.yaml                     same
  trees/trees/local_mapping/correct_map.tree.yaml  same
  ...
```

長度 `3m04s` 是錄製檔的時間（模擬時間，即資料的時間），不是實際跑了多久。錄製檔附帶當時的圖檔、樹檔與 git commit；`graph and trees` 一段比對它們與專案現在的檔案，改過之後這裡會標出 `changed`。

`_` 開頭的三個 channel 是 trace tap 錄下的：

- `_trace`：每個 tick 一筆，記錄這個 tick 中狀態有變化的節點與被 tick 的節點。tracking 每對影像一個 tick（3682）；local_mapping 只在輸入喚醒它時才 tick：新的 keyframe、BA 與 loop closing 送回的結果（1233）。
- `_checkpoint`：每隔一段時間（模擬時間）一筆整棵樹的狀態。回放時從最近的 checkpoint 開始套用 trace，不必從頭重建；中間遺失 trace 時，也從下一個 checkpoint 接續。
- `_tree_info`：樹的結構（節點名稱、種類、父子關係）。

加上 trace tap 之後，ATE 與執行時間都沒有改變。

沒有圖形介面時，`fw bt trace` 從錄製檔重建一棵樹在某一時刻的狀態：

```bash
fw bt trace out/runs/<session>/main-*.mcap --block local_mapping --at 60
```

```text
main/local_mapping  tick 453  stamp 1403636639.463555584 (+59.700000000 s)  activate 1 of 1
tree trees/local_mapping/local_mapping.tree.yaml
NODE                                           KIND                       STATUS  RESULT   LAST TICK
ReactiveSequence                               ReactiveSequence           IDLE    SUCCESS  453        *
  receive_inputs                               SubTree                    IDLE    SUCCESS  453        *
    Sequence                                   Sequence                   IDLE    SUCCESS  453        *
      read_params                              read_params                IDLE    SUCCESS  453        *
      ForceSuccess                             ForceSuccess               IDLE    SKIPPED  453        *
        SkipUnlessUpdated                      SkipUnlessUpdated          IDLE    SKIPPED  453        *
          apply_tracking_edits                 apply_tracking_edits       IDLE    SUCCESS  451
      ...
      ForceSuccess_3                           ForceSuccess               IDLE    SUCCESS  453        *
        SkipUnlessUpdated_3                    SkipUnlessUpdated          IDLE    SUCCESS  453        *
          apply_loop_result                    apply_loop_result          IDLE    SUCCESS  453        *
      ...
  ForceSuccess                                 ForceSuccess               IDLE    SUCCESS  453        *
    Repeat                                     Repeat                     IDLE    FAILURE  453        *
      Sequence                                 Sequence                   IDLE    FAILURE  453        *
        has_new_keyframe                       has_new_keyframe           IDLE    FAILURE  453        *
        process_keyframe                       SubTree                    IDLE    SUCCESS  452
          ...
                    local_bundle_adjustment    LocalBundleAdjustment      IDLE    SUCCESS  452
          ...
                    initialize_imu             InitializeImu              IDLE    SUCCESS  31
          ...
```

- `--at 60` 是從這棵樹第一筆 trace 起算的秒數（模擬時間）；顯示的是不晚於該時刻的最後一個 tick，這裡是第 453 個 tick。
- `STATUS` 是 tick 結束時節點的狀態，`RESULT` 是它最後一次被 tick 時回傳的結果，`LAST TICK` 是那一次的 tick 序號；`*` 標出這個 tick 有被 tick 的節點。
- 第 453 個 tick 是 loop closing 的結果（`loop_result`）喚醒的：`apply_loop_result` 這一支執行了，`has_new_keyframe` 失敗，所以 `process_keyframe` 沒有被 tick，它的節點停留在第 452 個 tick 的結果（`local_bundle_adjustment` 在第 452 個 tick 收到 BA 的結果，回傳 `SUCCESS`）。`initialize_imu` 最後一次執行在第 31 個 tick：IMU 初始化之後，`is_inertial_uninitialized` 就一直失敗。

不加 `--at` 時顯示最後一個 tick；不加 `--block` 時顯示錄製檔中每一棵樹。

## A5.5 在 fw viewer 中回放

在檔案總管下方的「fw recordings」點選這次的 session，viewer 以回放模式開啟：

- 每棵樹一條時間軸。拖動時間軸，`◀ tick`、`tick ▶` 前後一個 tick。
- 標題列的 `Open tree` 在編輯器中開啟樹檔並綁定這次回放：樹分頁變成唯讀，依游標所在的時刻為節點著色。例如在 `local_mapping` 的時間軸上逐 tick 前進：`local_bundle_adjustment` 在一個 tick 把 BA 的問題送給 `ba_solver`、回傳 `RUNNING`；結果送回來時樹再被 tick，它才回傳 `SUCCESS`。這兩個 tick 中 `receive_inputs` 子樹都照常執行（`ReactiveSequence` 每個 tick 都從第一個子節點開始）。lossless 播放時 driver 等框閒置才送下一筆，所以每次 `RUNNING` 都只持續一個 tick。
- 在「Panels」加入 `/fw/tap/main/tracking/pose`，在 `pose.position.x` 按 `plot` 畫出曲線。

viewer 的完整操作見[錄製、回放與重播：fw viewer](../concepts/recording.md#fw-viewer)。

## 確認

- `fw launch graphs/my_slam_job.graph.yaml` 自己結束，結束碼 0。
- `python3 tools/ate.py` 的 `ATE SE3` 與本章的數字相同。

## 延伸閱讀

- [錄製、回放與重播](../concepts/recording.md)：tap、錄製檔、`fw rec`、viewer、離線評估與 job 模式
- [Driver：每筆都不能遺失的資料](../concepts/driver.md#每筆都不能遺失的資料)

---

上一步：[A4. Loop closing](a4-loop-closing.md)　下一步：[A6. 子圖與打包](a6-subgraph-package.md)
