# `BoxNode::publish_clock` 的函式內 `static` 在同一行程的兩個框間競爭

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現，以 ThreadSanitizer 重現。「另一個節點也發 `/clock`」的警告以函式內的 `static next_look`、`static said` 節流，同一行程兩個重播中的框同時寫它們。改為 `std::atomic`（以 CAS 決定誰去查）。新測試：`audit_ros` 的 `two_replaying_boxes_publish_clock`（只有 ThreadSanitizer 看得到）。

## 現象

同一行程兩個 `BoxNode` 同時重播跨越 2 秒的 .mcap：ThreadSanitizer 報 `next_look` 與 `said` 兩處 data race（exit 66）。

## 原因

註解原本寫「一個行程一個框」，但測試與 `fw_container` 以外的嵌入方式可在一個行程放多個 `BoxNode`。

## 修正

`next_look_ns`（`std::atomic<std::int64_t>`）以 `compare_exchange_strong` 讓一個框去查；`said` 以 `exchange` 保證只說一次。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：ThreadSanitizer 下 `two_replaying_boxes_publish_clock` 報 `publish_clock` 的兩處 data race（box_node.cpp:219、229，exit 66）。Release 下這個案例通過：沒有斷言看得到這個競態。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
