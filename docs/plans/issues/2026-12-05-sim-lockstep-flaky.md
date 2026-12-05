# 測試 `fw_sim_lockstep` 間歇失敗（lockstep 下訊息逾時被判為遺失）

> 狀態：**未處理（2026-12-05 記錄）**。已確認在本次變更前即存在，與 UX Phase 2A／Benchmark Phase 0 無關；尚未定位原因。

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
