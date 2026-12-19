# `v0.2.1-rc.1` 的 release 失敗：ABI 檢查沒有執行權限，0.2.1 也確實破壞了 ABI

> 狀態：**已修正（2026-12-19）**。`fw/docker/abi_check.sh` 在 git 裡是 100644，release.yml 直接執行它，`Permission denied`（exit 126）。這是第一次 patch release，檢查從沒跑過。補上執行權限後在本機跑，0.2.1 對 0.2.0 不相容：`libfw_ros.so` 少了 4 個符號，其中 2 個是 fw 的（lockstep 修正改了 `SimWorld::start_lockstep` 與 `SimWorld::Impl::lockstep` 的參數），2 個是 rclcpp 的 inline 函式；另外 `BoxNode` 多了成員（.deb 沒有 debug info，abidiff 看不到 layout）。改為不破壞 ABI 的寫法，檢查只算 fw 自己的符號。

## 現象

**release**（2026-12-19，tag `v0.2.1-rc.1` = `9451c98`；run 50504660604，`.deb and image (amd64), tested`）：

```text
fw/docker/abi_check.sh: Permission denied
##[error]Process completed with exit code 126.
```

arm64 的 job 隨之取消，publish 跳過：沒有發布任何東西。

## 原因

- `abi_check.sh` 自 `39b7381` 起是 100644；release.yml 以 `fw/docker/abi_check.sh …` 執行，只在 patch release（`vX.Y.Z`，Z > 0）跑，所以 0.2.0 的 release 沒碰到。同樣是 100644 的 `compat.sh`、`test_editor.sh` 都以 `bash …` 執行，沒有問題。
- 補上權限後，本機以 v0.2.0 的 amd64 .deb 對 `9451c98` 建的 .deb：
  - `SimWorld::start_lockstep(…, links_missing)`：[2026-12-19-sim-first-data-before-match](2026-12-19-sim-first-data-before-match.md) 加了參數 `input_publishers`，舊的符號不見了。
  - `SimWorld::Impl::lockstep(…)`：同上；`Impl` 定義在 .cpp，外面呼叫不到，但符號是 export 的。
  - `rclcpp::PublisherOptionsBase::PublisherOptionsBase()`（C1、C2）：rclcpp 標頭裡的 inline 建構子，0.2.0 的建置剛好產生了一份 out-of-line 的弱符號。不是 fw 的 ABI：用到它的程式都有自己的一份。
  - abidiff 看不到的：`BoxNode` 多了成員 `ros_ins_mu_`，類別大小改變。
- 這些都在合併前的 CI 看不到：CI 不跑 ABI 檢查。

## 修正

- `fw/docker/abi_check.sh`：加上執行權限；只把 fw 自己的符號（`2fw`、`fw::`、`fw_msgs`）被移除或改變算作不相容，其他函式庫的 inline 符號只列出數量。
- `fw/include/fw/ros/sim_world.hpp`、`fw/src/ros/sim_world.cpp`：`start_lockstep` 保留 0.2.0 的版本，`input_publishers` 改為另一個 overload；`Impl::lockstep` 保留 0.2.0 的參數，`input_publishers` 改存在 `Impl` 的成員（在 stepper 啟動前設定）。
- `fw/include/fw/ros/box_node.hpp`、`fw/src/ros/box_node.cpp`：mutex 改為 `box_node.cpp` 檔案層級、所有 `BoxNode` 共用的一把，`BoxNode` 的 layout 與 0.2.0 相同。新增的 `ros_input_publishers` 是新符號，允許。

## 驗證

- 本機 `abi_check.sh`（Ubuntu 22.04 的 abigail-tools）：
  - 0.2.0 → 本修正建的 0.2.1（amd64）：全部 compatible，`libfw_ros.so` 只有 2 個 rclcpp 的 inline 符號不同。
  - 反向 0.2.1 → 0.2.0（fw 的符號被移除）：`libfw_ros.so: incompatible`，exit 1：檢查仍會擋下 fw 的破壞。
- 完整 ctest（依序執行，獨立的 docker network）193/193 通過；`fw/docker/stress.sh 10 -R '^(fw_sim_lockstep|fw_sim|boxes|ros_io)$'`（2 核）40 次全部通過。
- 之後的 rc 用 `v0.2.1-rc.2`（RELEASING：release 在 publish 前失敗，修正後打新的 tag）。`v0.2.1-rc.1` 的 tag 留著，沒有對應的 release。
