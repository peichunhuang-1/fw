# `on_error: stop_box` 的停止執行緒在 `BoxNode` 解構時結束行程

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現並重現。`stop_request` 每次都 `detach()` 上一個停止執行緒再開一個新的，兩者都捕捉 `this`；解構時沒有「不再開始停止」的旗標。停止進行中解構，第 2 輪就 `terminate called without an active exception`（SIGABRT）。改為一次只有一個停止、解構開始後不再開始，執行緒一律 join，不 detach；解構時先停 box 再毀成員。新測試：`audit_ros` 的 `box_stop_box_while_destroyed`。

## 現象

框內 block 報錯（`on_error: stop_box`）後立即銷毀 `BoxNode`，15 輪：第 2 輪即 SIGABRT（exit 134）。

## 原因

- `stop_request` 在 `stopper_mu_` 下 `stopper_.detach()` 再指派新的 `std::thread`；被 detach 的執行緒仍捕捉 `this`。
- 解構時 join `stopper_`，但 join 期間停止流程中的 block 錯誤可再呼叫 `stop_request`，指派給一個仍 joinable 的 `std::thread` 即 `std::terminate`。
- `box_` 的 shutdown 由 `Container` 的解構執行，此時 `BoxNode` 的 publisher 等成員已毀。

## 修正

- 每個節點的 `closing`、`running` 兩個旗標放在檔案範圍的表（`BoxNode` 是公開類別，0.3.x 不改它的佈局）。`closing` 或 `running` 時 `stop_request` 直接返回；上一個已結束的執行緒在鎖外 join。
- 停止執行緒接住 `deactivate()` 丟出的例外並記錄。
- `~BoxNode()`：設 `closing`、join 停止執行緒，再 `box_.shutdown()`、`close_remote()`，最後才讓成員解構。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：ThreadSanitizer 的建置下 `audit_ros` 在 `box_stop_box_while_destroyed` 以 `terminate called without an active exception` 中止；Release 下單獨跑這個案例（`FW_TEST_ONLY`）一次通過，時機沒碰上。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
