# 測試 `fw_sim_lockstep` 偶發失敗：世界的第一筆資料在 DDS 配對前送出

> 狀態：**已修正（2026-12-19）**。lockstep 的第 1 步帶著 epoch 的第一筆感測器資料。框在第一次 done 之前，只確認世界的發布者出現在 ROS graph 上；但 graph（`ros_discovery_info`）可能比 DDS 的配對更早知道對方，兩端也各自完成配對。配對前世界送出的那筆 reliable、volatile 訊息會遺失，框等滿 `step_timeout`（2 s）後回報遺失，這次執行不再確定。改為兩端都等 DDS 配對：框等自己的訂閱配對到世界的發布者，世界在第 1 步之前等它的發布者配對到 graph 上看得到的每個訂閱。新測試：`fw_sim_lockstep` 的 run `e`。

## 現象

**本機壓測**（2026-12-19，`main` 的 `f33f088`，`fw/docker/stress.sh 60 -R '^fw_sim_lockstep$'`，2 核）：第 7 次失敗。

```text
FAIL: a: nothing lost:
[fw_sim_mock t=0.000s k=0 epoch=0] hello from lockstep-a/ctl (1/2 of its launch)
[fw_sim_mock t=0.000s k=0 epoch=0] hello from lockstep-a/plan (2/2 of its launch)
[fw_sim_mock t=0.002s k=1 epoch=0] lockstep-a/ctl lost {'/r1/joints': 1} at step 1 (this run is not deterministic)
```

`ctl` 的紀錄：`lockstep: step 1: 1 message(s) on /r1/joints did not arrive within 2000 ms; going on without them`。CI 尚未出現這個症狀（同一天 CI 上的 `fw_sim_lockstep` 失敗是另一個原因：[2026-12-19-sim-reset-readings-shifted](2026-12-19-sim-reset-readings-shifted.md)）。

## 原因

- sim-protocol.md 的 lockstep：第 0 步不帶資料，讓框先 activate、訂閱好；資料從第 1 步開始。世界收齊第 0 步的 done 才送第 1 步。
- 框的第一次 done 之前（`fw/src/ros/sim_world.cpp` `SimWorld::Impl::lockstep`），對每個世界的感測器 topic 只檢查 `node->count_publishers(topic) > 0`，也就是 ROS graph 上有發布者。
- graph 的資訊來自 rmw 的 `ros_discovery_info`，與 DDS 端點的配對（SEDP）是兩條路。graph 看得到，不表示框的訂閱已配對到世界的發布者；而世界的發布者配對到框的訂閱又是另一件事（DDS 兩端各自配對）。`receivers_missing`（框之間的連線）早已為此另外檢查 `get_subscription_count()`。
- 世界的感測器 topic 是 reliable、volatile：寫入時還沒配對的 reader 收不到，之後也不補送。第 1 步的 `/r1/joints` 就這樣遺失，框等滿 `step_timeout` 才回報。
- 兩個世界都沒有等配對：`tools/fw_sim_mock.py` 收齊 done 就發布；協定也沒有要求外部世界這麼做。

## 重現

- 本機 amd64，`fw-dev:humble`，`--cpuset-cpus 0-1`：未修改的 `f33f088` 單跑 `fw_sim_lockstep`，第 7 次失敗（見上）。
- 確定的重現：測試節點對 `/r1/joints` 開一個要求 transient_local 的訂閱。它出現在 graph 上，卻永遠配對不到世界的 volatile 發布者，等同「graph 知道、DDS 還沒配對」一直不結束。

## 修正

- **框**（`fw/src/ros/sim_world.cpp`、`fw/include/fw/ros/sim_world.hpp`、`fw/tools/fw_container.cpp`）：`start_lockstep` 多一個 overload，帶 `input_publishers`，回答框的某個 ROS 輸入的訂閱已配對到幾個發布者（`BoxNode::ros_input_publishers`，`GenericSubscription::get_publisher_count()`）。第一次 done 前等到每個世界 topic 在 graph 上有發布者、且訂閱已配對（合計最多 `step_timeout`）。
- **`BoxNode`**（`fw/src/ros/box_node.cpp`）：每個 `RosIn` 的 `sub` 會在 configure、activate、deactivate、cleanup 時設定或釋放，現在由 lockstep 的執行緒讀取，所以加上一把 mutex 保護（`box_node.cpp` 裡所有 `BoxNode` 共用的一把，不是成員）；釋放的訂閱在鎖外解構。
- **ABI**：最初的版本在 `start_lockstep` 加參數、在 `BoxNode` 加成員，破壞了 0.2.0 的 ABI，到 `v0.2.1-rc.1` 的 release 才被 `abi_check.sh` 擋下（[2026-12-19-release-abi-check-never-ran](2026-12-19-release-abi-check-never-ran.md)）。改為 overload、`Impl` 的成員、檔案層級的 mutex。
- **done 的 `ins`**：框在一個 epoch 看到的第一步的 done 多一個欄位 `ins`，列出它訂閱的世界 topic（訂閱已配對之後才送）。只看 graph 不夠：世界的 graph 也可能比 DDS 晚知道框的訂閱，第一版只看 graph 的修正在壓測第 1 次就漏了。
- **世界**（`tools/fw_sim_mock.py`）：lockstep 下每個 epoch 的第 1 步之前，等每個資料 topic 的發布者 `get_subscription_count()` 不少於「第 0 步的 done 在 `ins` 列出它的框數」與「graph 上的訂閱數」兩者中較大的，最多 `step_timeout`，之後照樣前進並記一行 `not matched: …`。
- **附帶修正 mock**：同一個 launch 的框若有一個還沒送 hello，世界原本在第 0 步發布 `step_timeout` 之後就當成遺失、照樣前進（少了那個框）。框在世界開啟很久之後才來時就會發生；測試 run `e` 讓框晚 1 秒來，因而碰到。改為缺 hello、缺 done 都一直等（框不見了由節點離開 graph 處理）；只有跨框連線或命令的計數不足才在逾時後前進。
- **協定**（`fw/docs/reference/sim-protocol.md`、`fw/docs/en/reference/sim-protocol.md`）：lockstep 寫明這兩個要求，外部世界也要照做。
- 範圍：GitNexus 對 `start_lockstep`、`SimWorld::Impl::lockstep`、`advance_lockstep` 的 impact 都是 CRITICAL（每個 sim 執行都經過）。改動只是在第一次 done 之前、每個 epoch 的第 1 步之前多等配對；配好之後的步進不變。

## 驗證

- 新的 run `e`（`fw/tests/check_fw_sim_lockstep.py`）：加上配對不到的訂閱（等世界在 graph 上看到它 1 秒後才啟動框），檢查世界記下 `not matched: /r1/joints`、照樣前進、讀值與 run `a` 相同；其他 run 則不得出現這一行。
  - 沒有修正（只還原程式，保留測試）：失敗，`e: the world waits for its publishers to match before its first data`。
  - 修正後：通過。
- 壓測：修正後 `fw/docker/stress.sh 60 -R '^fw_sim_lockstep$'`（2 核）：60 次全部通過（48 分鐘）；修正前同樣的條件第 7 次就失敗。
- 兩個修正（本筆與 [2026-12-19-sim-reset-readings-shifted](2026-12-19-sim-reset-readings-shifted.md)）一起：`fw/docker/stress.sh 10`（50 個 timing 測試各 10 次，2 核，`-j2`）500 次全部通過（28 分鐘）；完整 ctest（依序執行，如 CI）193/193 通過。
