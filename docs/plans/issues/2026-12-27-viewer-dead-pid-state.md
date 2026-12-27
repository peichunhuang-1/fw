# viewer 一直留著已結束的框的狀態，重新連線時還為它們要串流

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現並重現。`AgentStream` 的 `#watched` 與 `LiveSession` 的 `#watching`、`#byPanel`、`#errors`、`#off` 不清除已結束的 pid；重新連上 `fw_agent` 時對每個死掉的 pid 再送一次 `stream { on: true }`，長時間執行時一直累積。`box_down` 與重新連線的 `subscribe` 回覆時清掉不在的 pid；斷線期間仍存活的框保留使用者的勾選。新測試：viewer 的 `unit_audit_verify.ts`「dead box PIDs are pruned and not re-requested after reconnect」。

## 現象

`box_up`／`box_down` 循環 25 次後斷線重連：`AgentStream` 對 25 個已死的 pid 重送 `stream { on: true }`。

## 原因

`fw/viewer/src/core/agent_stream.ts` 在 `box_down` 只刪 `#boxes`；`live.ts` 的各個表以 `pid\nkind\nname` 為鍵，從不因框結束而刪。

## 修正

`agent_stream.ts`：`box_down` 時刪掉該 pid 的 `#watched`；`subscribe` 回覆的 `boxes` 之外的 pid 也刪。`live.ts`：已連線時，框清單變動就刪掉不在清單上的 pid 的各項。

## 驗證

修正前（還原 `agent_stream.ts`、`live.ts`）：viewer 的單元測試失敗，`leaked 25 dead-PID stream requests on reconnect (expected 0)`。修正後 viewer 37/37、editor 272/272、host 17/17。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
