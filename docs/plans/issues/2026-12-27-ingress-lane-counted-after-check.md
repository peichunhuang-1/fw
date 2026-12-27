# `IngressLane` 先看 `sources_on` 才計數：deactivate 判為靜止後仍有工作進來

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現，以壓力測試重現。`post()`、`enter()` 不在 `ingress_mu` 之下，先讀 `sources_on` 再加 `outstanding`；deactivate 在這兩步之間關掉 `sources_on` 並看到 `outstanding == 0`，就判為靜止，之後那份工作仍被執行（cleanup 期間），或留下計數使下一次 deactivate 逾時。改為先計數、再讀 `sources_on`（兩者 seq_cst，與 `ask_tree` 同一個配對），不收時扣回。新測試：`audit_core` 的 `ingress_lane_never_runs_after_deactivate`。

## 現象

壓力測試：兩個執行緒反覆 `post_ingress`、兩個反覆 `enter_ingress`，同時 deactivate 與 cleanup，150 輪。Release 下 `entered_during_cleanup=2`；ThreadSanitizer 下 `ran_during_cleanup=2`。

## 原因

`fw/src/container.cpp` 的 `IngressLane::post()` 與 `enter()`：`if (!c.sources_on) return false;` 之後才在 lane 的鎖下 `c.outstanding.fetch_add(1)`。ROS 訂閱的輸入走這條路，不經 `ingress_mu`，所以 deactivate 拿到 `ingress_mu` 也擋不住它們。這是「計數晚於它代表的工作被看見」這一類（CONTRIBUTING.md「Problems that came back」的 Counted before its work 的反面）。

## 修正

先 `outstanding.fetch_add(1, seq_cst)`，再 `sources_on.load(seq_cst)`：deactivate 先關 `sources_on`（seq_cst）再等靜止，所以兩邊至少有一邊看得到對方。不收、佇列滿取代最舊的一筆、或 lane 已在執行時以 `finished_one()` 扣回。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：Release 下 `audit_core` 的 `ingress_lane_never_runs_after_deactivate` 失敗，`entered_during_cleanup=1`。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
