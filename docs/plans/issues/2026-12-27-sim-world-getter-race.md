# `SimWorld::world()` 交出被 ROS 執行緒改寫中的字串；`tsan.supp` 把它遮住了

> 狀態：**已修正（2026-12-27）**。2026-12-27 全庫審查時發現。`world()` 不上鎖就回傳 `impl_->world` 的參考，ROS 執行緒收到新的 `/fw_sim/world` 時改寫它。ThreadSanitizer 原本沒有報：`fw/tests/tsan.supp` 的 `race:rclcpp::Executor::execute_subscription` 遮住了所有在訂閱 callback 內的競態，包括 fw 自己的。`world()` 改為在鎖下複製到每個執行緒的一份再回傳（簽名不變），新增回傳副本的 `world_json()`；抑制規則縮到 rclcpp 釋放訊息的那幾個函式。新測試：`audit_ros` 的 `sim_world_read_while_replaced`（只有 ThreadSanitizer 看得到）。

## 現象

一個執行緒反覆讀 `SimWorld::world()`，另一個節點同時連續發布 `/fw_sim/world`：預設的 `tsan.supp` 下 0 個報告；拿掉 `race:rclcpp::Executor::execute_subscription` 後立即報 data race（exit 66）。

## 原因

- `fw/src/ros/sim_world.cpp` 的 `world()` 不取 `impl_->mu`。
- 那條抑制規則的本意是 rclcpp 釋放 fw 已放掉的訊息（計數是 rclcpp 內的 atomic）；但它以函式名稱比對，`execute_subscription` 之下呼叫的 fw callback 都被遮住。

## 修正

- `world()` 的回傳型別是 `const std::string&`，patch 版不改簽名：在鎖下複製到 `thread_local` 的字串再回傳。同一個執行緒再呼叫 `world()`（任何一個 `SimWorld`）前，參考有效；標頭註明。新增 `std::string world_json() const`，回傳自己的副本。
- `tsan.supp`：改列 `rclcpp::SerializedMessage::~SerializedMessage`、`rclcpp::SubscriptionBase::return_serialized_message`、`std::_Sp_counted_ptr<rclcpp::SerializedMessage*::_M_dispose`。

## 驗證

修正前（一棵樹同時還原 `container.cpp`、`box_node.cpp`、`agent.hpp`、`agent.cpp`、`fs_writers.cpp`、`sim_world.cpp` 為 `main`，測試與 `tsan.supp` 用修正後的）：ThreadSanitizer 下 `sim_world_read_while_replaced` 報 3 個 data race（exit 66），在讀 `world()` 的字串與 `char_traits::copy`。

修正後（分支 `fix/audit-p0-p4` 的工作樹，fw-dev:humble）：完整 ctest 221/221（Release）、`fw/docker/sanitize.sh thread` 與 `address` 各 221/221 且沒有任何報告、`fw/docker/stress.sh`（67 個 `timing` 測試，2 顆 CPU、兩個並行，各 10 次）全數通過。macOS 未測。在分支最後的狀態（加上 CMake 在 `ROS_DISTRO` 未設定時設定失敗、`-Woverloaded-virtual` 只用於 fw 自己的建置、三個 TS 套件共用的 tsconfig）同一組檢查再跑一次，結果相同。
