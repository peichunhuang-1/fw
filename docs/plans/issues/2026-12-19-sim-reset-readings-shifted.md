# 測試 `fw_sim_lockstep` 偶發失敗：到達先計數、工作後送出，done 早了一步

> 狀態：**已修正（2026-12-19）**。框架的 race：`Container::push_remote`（跨框訊息）與 `push_ros`（ROS 輸入）先把訊息計為已到達，才送出它觸發的工作。lockstep 的執行緒若剛好在兩者之間看，會看到「已到達」而且「沒有進行中的工作」，就送出 done：框 `ctl` 說收到了 `plan` 的命令，自己送往世界的命令卻還沒送出，世界前進，那個命令晚一步才作用。改為工作送出之後才計數。新測試：`ros_io` 的 `a_ros_arrival_is_counted_once_its_work_is_seen`、`boxes` 的 `a_remote_arrival_is_counted_once_its_work_is_seen`。

## 現象

**fw 的 CI**（2026-12-19，PR #20 合併後 `main` 的 push，`f33f088`；run 50481299116，`C++ build and tests (arm64)`，job 155767515981）。193 項中只有 `fw_sim_lockstep` 失敗：

```text
171/193 Test #171: fw_sim_lockstep .....................................***Failed   44.43 sec
FAIL: the same readings after the reset in both runs: [((592000000, (-0.003, -0.003, -0.003, -0.003)), (592000000, (-0.0018, -0.0018, -0.0018, -0.0018))), ((602000000, (-0.006, -0.006, -0.006, -0.006)), (602000000, (-0.0048, -0.0048, -0.0048, -0.0048))), ...]
```

印出的是 reset 之後 run `a` 與 run `b`（慢而不均的機器：`FW_SIM_TEST_JITTER`，世界以 realtime 開啟）讀值不同的前五對。時間戳記相同，run `b` 從 592 ms 起每一筆都比 run `a` 大 0.0012；之前的讀值相同，也沒有任何遺失的回報。前一個 commit（`89cc817`）的同一個 job 通過。不同於 [2026-12-19-group-read-lost-to-a-write](2026-12-19-group-read-lost-to-a-write.md)（那次少了一筆讀值、整串錯開）。

## 原因

- **讀值的差**：`plan` 的 `JsWave` 每 20 ms 送一次輪速命令，`v = 0.1 × ((n % 7) − 3)`，reset 後從 22 ms 起。582 ms 是第 28 次（`n % 7 = 0`），輪速從 +0.3 變成 −0.3。mock 世界的 `joint_velocity` 直接採用命令的速度，所以這個命令晚一步（2 ms）作用，之後每筆位置都差 0.6 × 0.002 = 0.0012；下一筆讀值在 592 ms。與 CI 的數字完全相符。
- **世界為何沒等**：lockstep 下世界前進前，要等每個框都送出這一步的 done、跨框連線的送出與收到相等、收到的命令不少於框在 done 裡報的數量（`cmds`）。`ctl` 的 done 若在「`plan` 的訊息算已到達」之後、「`act` 處理它並送出命令」之前送出，連線數相等、命令數也相等（少的那個還沒計入），世界就前進了。
- **done 為何早了**：框送 done 的條件（`fw/src/ros/sim_world.cpp` `SimWorld::Impl::lockstep`）是邊界上的計數（`Container::flow_counts`）改變之後，框 `settled`，也就是沒有進行中的工作（`wait_quiescent`）。但 `Container::push_remote`（`fw/src/container.cpp`）在 gate 的鎖下先 `count(&RemoteInRt::received)`，再 `deliver_and_post`；工作要到 `deliver_and_post` 才計入進行中（`outstanding`）。lockstep 的執行緒在兩者之間看，就會看到計數已變、沒有進行中的工作。`push_ros`（世界的感測器資料）也是先 `received.add()` 再 `emit_source`。
- ROS 輸入的 ingress lane 早已照另一個順序做（`IngressLane::post`：「before it is visible: quiescence never misses it」），這兩處沒有。
- 空隙只有幾個指令；在 2 核、加上 jitter 的 run `b`，偶爾被搶占在中間。

## 重現

- `fw_sim_lockstep` 本身：本機 2 核未修改的 `f33f088` 跑 7 次沒有出現這個症狀（同時出現的是另一個 race：[2026-12-19-sim-first-data-before-match](2026-12-19-sim-first-data-before-match.md)）。
- 直接測這個空隙：一條執行緒逐筆推訊息並等 quiescent，另一條不停地讀計數、看 quiescent、再看工作的結果；若 quiescent 之後的結果少於之前的計數，就是「計數先於工作」。本機 `--cpuset-cpus 4-5`：
  - 未修正：`ros_io` 第 3 筆、`boxes` 第 2 筆就抓到（每次都是第一次執行就失敗）。

## 修正

- `fw/src/container.cpp` `Container::push_remote`：先 `deliver_and_post`，再計 `received`（仍在 gate 的鎖下）。
- `Container::push_ros`：先 `emit_source`（或 sim device bridge 的 `store`），再 `received.add()`。拒收（未 active、stamp 為 0、舊 epoch 等）的計數不變：它們沒有工作。
- 範圍：GitNexus 對 `push_remote`、`push_ros`、`settled` 的 impact 都是 CRITICAL（每個跨框訊息、每個 ROS 輸入都經過）。改的只是計數與送出工作的先後；計數的值、拒收的處理不變，計數只會晚到一點。

## 驗證

- 新測試，`--cpuset-cpus 4-5`，各跑 20 次：
  - `ros_io` 的 `a_ros_arrival_is_counted_once_its_work_is_seen`：未修正第 1 次就失敗（3 筆訊息、1 次早算）；修正後 20 次全部通過（每次約 55–63 萬筆訊息、800 多萬次查看、0 次早算）。
  - `boxes` 的 `a_remote_arrival_is_counted_once_its_work_is_seen`：未修正第 1 次就失敗（2 筆、2 次早算）；修正後 20 次全部通過（每次 20 萬筆、約 360 萬次查看、0 次早算）。
- 壓測：見 [2026-12-19-sim-first-data-before-match](2026-12-19-sim-first-data-before-match.md) 的驗證（兩個修正一起）。
