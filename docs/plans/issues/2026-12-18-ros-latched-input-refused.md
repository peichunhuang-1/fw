# transient_local 的 ROS 輸入在 activate 之前送達而被拒收（`tf_in` 收不到 `/tf_static`）

> 狀態：**已修正（2026-12-18）**。框的 ROS 輸入在 configure 時就訂閱，但框要到 activate 之後才收資料。transient_local 的輸入（`tf_in` 的 `/tf_static`）一配對，就會收到發布者保留的最後幾筆，而且只有這一次。這幾筆若在 configure 與 activate 之間送達，就以 `not_active` 拒收，之後不會再來。改為 transient_local 的 ROS 輸入在 activate 時訂閱、deactivate 時取消，與跨框的 `latest` 輸入相同（§4.3）。

## 現象

**fw 的 PR #15**（2026-12-18，run 50270813188，job 155052494928，`C++ build and tests (amd64)`）：`ros_tf` 的 `tf_in_to_tf_buffer` 失敗，其餘 192 項通過：

```text
/w/tests/test_ros_tf.cpp:185: CHECK(wait_until([&] { std::lock_guard<std::mutex> lk(probe_mu); return !probed.empty(); })) failed
/w/tests/test_ros_tf.cpp:194: CHECK(wait_until([&] { std::lock_guard<std::mutex> lk(probe_mu); return !probed.empty() && probed.back()->lookup("map", "base", fw::Time{0}).ok && probed.back().stamp() == at(2); })) failed
/w/tests/test_ros_tf.cpp:202: CHECK(r.ok && near(r.transform.transform.translation.x, 2.0)) failed
[FAIL] tf_in_to_tf_buffer
```

測試的步驟：

1. 先發布 latched 的 `/tf_static`（map → odom）。
2. 建立框，configure 之後馬上 activate。
3. 等 `tf_buffer` 送出第一個 buffer。

第一項檢查等了 10 s 都沒有 buffer，表示 `/tf_static` 沒有進到 `tf_buffer`。之後發布的 `/tf` 有收到，但查不到 map → base，因為少了 map → odom。

同一個 commit 手動觸發的完整 CI（run 50270818881）在兩個架構都通過。最近 14 次失敗的 CI 中，有 5 次是 ctest 失敗：`threads` 4 次、`fw_sim` 1 次（都已修正），`ros_tf` 只有這一次。

## 原因

- `BoxNode::open_remote()` 在 configure 時建立所有 ROS 輸入的訂閱。`Container::push_ros` 在框 activate 之前（`sources_on` 為 false）回傳 `not_active` 並計數，不交給 block。
- volatile 的輸入不受影響：框啟動前到的資料本來就不收。transient_local 的輸入不同。訂閱一配對，就收到發布者保留的最後幾筆，只有這一次。如果在 configure 與 activate 之間就取出了，這幾筆會被拒收，之後不會再來。
- 這個測試在 configure 之後馬上 activate。通常資料執行緒還沒取出這幾筆，框就已經 activate 了，所以多半會通過。runner 忙的時候兩者順序對調，測試就失敗。
- 實際使用時更容易遇到，而且會一直發生，不只是偶發。lifecycle manager（例如 nav2 的）會先 configure 所有 node，再逐一 activate。fw 的監看程序重啟一個原本停在 inactive 的框時，也只會 configure，要等外部的 lifecycle 呼叫才 activate（`fw_container` 的 target `inactive`）。這段時間足夠完成配對，`tf_in` 於是收不到 `/tf_static`，查 TF 一直缺靜態的 frame。
- 跨框的 `latest` 輸入早就是這樣處理（`on_activate` 才訂閱、`on_deactivate` 時取消，§4.3），但 ROS 邊界的輸入沒有比照。

## 修正

- `fw/src/ros/box_node.cpp`：
  - 建立 ROS 輸入訂閱的程式移到 `subscribe_ros()`。
  - `open_remote()` 只訂閱非 transient_local 的輸入。
  - `on_activate` 在 `box_.activate()` 成功後，訂閱 transient_local 的輸入。
  - `on_deactivate` 在 `box_.deactivate()` 之前取消這些訂閱。
- 每次 activate 都會再收到一次發布者的最後幾筆，與 `latest` 輸入相同。停用期間發布者更新的值因此不會漏掉，sim 的 reset（deactivate 後再 activate）之後也會再收到一次。
- 這類輸入的不相容 QoS 也要等 activate 之後才會回報，因為訂閱到那時才建立。
- `fw/docs/concepts/boxes-ros.md`、`fw/docs/en/concepts/boxes-ros.md`：ROS 輸入的 `topics:` 選項之後補上一段說明。

## 驗證

- 修改 `tf_in_to_tf_buffer`，在 configure 與 activate 之間加入等待：
  1. configure 之後，先等框的 `/tf` 訂閱配對。如果 `/tf_static` 也在 configure 時訂閱，這時它也已配對。
  2. 再最多等 1 s，看 `/tf_static` 是否被拒收（`not_active`）。
  3. 檢查拒收次數為 0，然後 activate。
- 結果：
  - 修正前：6 次全部失敗，失敗的是 `refused() == 0` 與 CI 上的那三項。
  - 修正後：10 次全部通過。
- 完整 193 項通過（本機 amd64）。
