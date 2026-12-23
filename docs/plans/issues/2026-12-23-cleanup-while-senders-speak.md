# box 清理時，資料執行緒還在讀它的輸入（釋放後使用）

> 狀態：**已修正（2026-12-23）**。是框架的錯，不是測試的。

## 現象

全專案健康檢查時第一次用 ThreadSanitizer 跑整套 ctest（`fw/docker/sanitize.sh thread`），`ros_eos_fuzz` 有時報告：

```text
WARNING: ThreadSanitizer: data race
  Write of size 8 by main thread:
    fw::ros::BoxNode::close_remote()          src/ros/box_node.cpp:938   (ins_.clear())
    fw::ros::BoxNode::on_shutdown(...)
  Previous read of size 1 by thread T50 (mutexes: write M69494):
    fw::ros::BoxNode::check_eos_deadlines()   src/ros/box_node.cpp:552   (for (auto& in : ins_))
```

## 原因

跨 box 輸入的清單 `ins_` 由資料執行緒讀（收到上游的 flow 狀態、每 50 ms 看一次結束期限），讀的時候拿著 `flow_mu_`；shm 執行緒則拿著 `shm_mu_`。`close_remote()` 在做狀態轉換的執行緒上清掉它，兩個鎖都沒拿。`flow_subs_` 雖然先清掉，但已經開始執行的回呼會繼續跑完。

共享記憶體連線（prod profile）更糟：`attach_shm()` 沒拿鎖就用 `bell_`，`close_remote()` 同時把它放掉，是真的釋放後使用（heap-use-after-free），關機時可能當掉。

上下游 box 一起關機時最容易碰到：上游結束時會送出最後的 flow 狀態，下游正好在清理。

## 重現與修正

- **重現：** 新測試 `ros_boxes` 的 `a_box_is_cleaned_up_while_its_senders_speak`：上游每 0.2 ms 送一次狀態，box 反覆設定、啟動、清理。修正前在 ThreadSanitizer 的建置每次都報告（prod 有釋放後使用）；一般建置跑 120 次沒有當過，所以一直沒被發現。
- **修正：** `close_remote()` 拿著兩個鎖把清單換走再清；`bell_` 只在 `shm_mu_` 下讀取與放掉，用它的人自己留一份。順便把「上一筆的序號」從輸入搬到訂閱自己身上：重新訂閱時不必從另一個執行緒歸零。
- **驗證：** 修正後同一個測試在 ThreadSanitizer 下六次都沒有報告（dev、prod 各三次）。

## 同一次檢查找到的另外兩個

新測試 `lifecycle`（box 反覆設定、啟動、停止、清理，同時有七個執行緒在推資料、讀統計、開關 tap 與串流、等它閒下來）在 ThreadSanitizer 下每次都報告兩處，實際上不會出錯，一併修正：

- `configure()` 建好 block 之後才看 `taps` 是不是空的，這時別的執行緒已經可以用 `set_tap()` 加一個。改成在建 block 的鎖裡看。
- `start_groups()` 沒拿 group 的鎖就重設它的狀態，`next_due()`、`settled()` 可能同時在讀。改成拿著鎖重設。
