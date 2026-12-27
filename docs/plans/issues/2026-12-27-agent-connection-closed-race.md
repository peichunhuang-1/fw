# `AgentConnection::closed_` 跨執行緒讀寫沒有同步

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現，以 ThreadSanitizer 重現。斷線時 worker 的 `send_raw()` 寫 `closed_`，`fw:agent` 執行緒的 `receive()`／`closed()` 同時讀寫。`closed_` 留在原處（公開類別的佈局不變），讀寫改為 `__atomic_load_n`／`__atomic_store_n`（acquire／release）。新測試：`audit_core` 的 `agent_connection_closed_across_threads`（只有 ThreadSanitizer 看得到）。

## 現象

對端在傳送途中重設連線，一個執行緒 `send_raw()`、另一個 `receive()` 與 `closed()`：ThreadSanitizer 報 data race（exit 66）。

## 原因

`fw/include/fw/agent.hpp` 的 `bool closed_` 是一般的 `bool`，`AgentLink` 的 worker（`propose` → `send_raw`）與 `fw:agent` 執行緒都會讀寫它，沒有共同的鎖。

## 修正

0.3.x 是 patch 版，`closed_` 的型別與位置不變；`closed()`（標頭內的 inline）與 `agent.cpp` 的三處寫入改用 GCC 的 `__atomic` 內建函式。舊的、以 0.3.0 標頭編譯的程式仍以一般讀取呼叫 `closed()`：它們讀的仍是同一個位元組，行為與以前相同。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：ThreadSanitizer 報 data race，`AgentConnection::send_raw`（agent.cpp:166）對 `receive`（agent.cpp:194）。Release 下這個案例通過：沒有斷言看得到這個競態。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
