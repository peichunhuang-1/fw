# `out://` 的 .mcap 寫入失敗後檔案描述元沒有關

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現並重現。`OutPlugin` 沒有解構子；`McapFile` 建構時丟例外（寫檔頭 EFBIG、ENOSPC）留下 `fd_`；`close()` 內 `file_->close()` 或 `sync()` 丟例外也留下。補上解構子，`open()` 在 `McapFile` 建構失敗時關閉，`close()` 不論成敗都釋放。新測試：`audit_ros` 的 `out_file_closed_after_write_errors`。

## 現象

`RLIMIT_FSIZE` 降為 16 位元組後寫 6 筆再關框：`/proc/self/fd` 從 4 增為 10，洩漏 6 個。

## 原因

`fw/src/ros/fs_writers.cpp` 的 `OutPlugin`：`open()` 先開 `fd_` 再 `file_.emplace(fd_, ...)`，後者丟例外時 `fd_` 留著，下一筆又開一個；沒有解構子。

## 修正

`open()` 在 `emplace` 失敗時關 `fd_` 再丟出；`close()` 先記下例外，釋放 `file_` 與 `fd_` 之後才丟；新增 `~OutPlugin()` 關 `fd_`（`McapFile` 的解構不寫檔，順序安全）。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：Release 下 `out_file_closed_after_write_errors` 失敗，`open fds before=4 after=10 leaked=6`。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
