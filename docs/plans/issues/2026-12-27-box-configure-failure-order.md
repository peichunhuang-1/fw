# `BoxNode::on_configure` 失敗時先拆掉 recorder 與 tap publisher，tap 執行緒還在用

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現並重現。`open_remote()` 丟例外時，兩個 `catch` 先 `close_remote()`（毀掉 `recorder_`、`tap_pubs_`）才 `box_.cleanup()`（停 tap 執行緒），tap 執行緒在中間用到已釋放的物件。改為先 `box_.cleanup()` 再 `close_remote()`，與 `on_cleanup()` 相同。新測試：`audit_ros` 的 `box_configure_failure_stops_taps_first`。

## 現象

一個 tap 了 filesystem plugin 輸出、而 ROS 邊界的 topic 名稱不合法（`/123invalid`：`fw::validate` 放行，`create_generic_publisher` 丟例外）的框，反覆 configure：Release 0.07 秒內 SIGSEGV（exit 139）；AddressSanitizer 報 `heap-use-after-free`（`McapFile::add_channel`）；ThreadSanitizer 報 `recorder_`、`tap_pubs_` 的 data race。

## 原因

`box_.configure()` 已啟動 tap 執行緒，plugin 的 `ON_CONFIGURE` 也已送出被 tap 的資料；`open_remote()` 之後才丟例外。`catch` 內的順序是 `close_remote()` 再 `box_.cleanup()`。

## 修正

兩個 `catch` 都改為 `box_.cleanup()` 在前。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：Release 下 `audit_ros` 在 `box_configure_failure_stops_taps_first` SegFault；AddressSanitizer 報 `heap-use-after-free`：tap 執行緒在 `TapRecorder::Impl::ensure_open()` 用到 `BoxNode::close_remote()` 已釋放的 recorder。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
