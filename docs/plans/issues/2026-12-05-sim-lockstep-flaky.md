# 測試 `fw_sim_lockstep` 間歇失敗（lockstep 下訊息逾時被判為遺失）

> 狀態：**已修正（2026-12-06）**。三個原因，兩個在框架、一個在測試：
>
> 1. **框架**：reset 之後框在舊 epoch 的時間（如 1.206 s）上重新 activate，計時器或 group 的執行緒若在 step 0 之前看了一次時鐘，就記下 `seen = 1.206 s`；`Container::settled(t)` 只比 `seen >= t`，於是新 epoch 的 step 0、step 1 都被當成已處理，框先送出 done，執行緒第一次看到的是 step 2（4 ms），PERIOD 從 4 ms 起算：讀值的時間變成 14、24 ms…，數值也錯開。改為 `seen` 只在 `t <= seen <= 時鐘現在` 時算數（比現在晚的是時鐘倒退前看的）。測試 `period` 的 `settled_after_a_reset_waits_for_the_new_time`。
> 2. **測試**：送出 reset 之前清空收到的讀值，但 rclpy 佇列裡還有 reset 前幾步的讀值沒 spin，清空後才加進來，於是「reset 後的第一筆」是舊 epoch 的（1.212 s），等待條件永遠不成立。改為以時間倒退的第一筆作為新 epoch 的開始。
> 3. **框架（原記錄的「nothing lost」）**：epoch 0 的第一則跨框訊息（`plan` 的 `wave.out` → `ctl`，step 11）送出時，DDS 還沒讓接收框的訂閱與它配對，訊息遺失，世界等滿 `step_timeout` 後判為遺失。lockstep 在第一次 done 之前只等世界的發布者。改為也等這個框送往其他框的連線都已配對（沿用 job 模式開始前的 `BoxNode::receivers_missing()`，DDS 與共享記憶體皆涵蓋；最多 `step_timeout`，逾時印 `lockstep: not connected yet: ...`）。
>
> 修正後 `fw_sim_lockstep` 單獨連跑 12 次通過。

## 現象

`fw/tests/check_fw_sim_lockstep.py`（ctest `fw_sim_lockstep`）在 `fw-dev:humble` 容器內間歇失敗。失敗時的訊息：

```text
FAIL: a: nothing lost:
FAIL: the same readings in both runs:
FAIL: after a reset the world runs as from its start: [(12000000, (0.0, 0.0, 0.0, 0.0)), (22000000, (0.0, 0.0, 0.0, 0.0)), (32000000, (-0.003, -0.003, -0.003, -0.003))] [(12000000, (0.0, 0.0, 0.0, 0.0)), (22000000, (0.0, 0.0, 0.0, 0.0)), (32000000, (0.0, 0.0, 0.0, 0.0))]
```

第一項為第 148 行的檢查：未設定 `--drop` 的執行（run `a`，`reset=True`）中，世界或框的輸出出現 `lost` / `did not arrive`，即某則訊息未在 `step_timeout` 內到達、被當成遺失而繼續步進。後兩項是其結果：遺失使兩次執行的讀值不同，reset 後的讀值也與首次執行不一致。

## 重現與縮小範圍

- 環境：macOS（Apple Silicon）主機上的 Docker Desktop，image `fw-dev:humble`（2026-12-05 依 `fw/docker/Dockerfile` 重建），`docker run --cap-add SYS_NICE --ulimit rtprio=99`。
- 單獨執行 `bash /src/docker/test.sh -R fw_sim_lockstep`：
  - 含本次變更的工作樹：3 次中 2 次失敗。
  - **未修改的 `6b286f0`（HEAD）**，以獨立 worktree 與獨立建置 volume：3 次中 2 次失敗。
- 完整 ctest（`-j6`）中曾連續通過兩次，第三次失敗；與機器負載有關的可能性高。

## 待查

- 失敗時 `<scratch>/a.world.log`、`a.ctl.log`、`a.plan.log` 中是哪一個 topic 未到、等待了多久（訊息格式見 `message(s) on ... did not arrive within ... ms`）。
- 圖的 `step_timeout`（測試圖中設定）在 Docker Desktop 的虛擬機上是否過短；DDS discovery 在首幾步尚未完成時，lockstep 是否應等待而非視為遺失。
- 是否只發生在第一個 run（`a`）的開頭（discovery 期間），或任意時點。
