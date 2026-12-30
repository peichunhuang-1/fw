# best_effort 的跨框連線傳大訊息：整則遺失，一則都沒收到時 fw 不出聲

> 狀態：**已修正（2026-12-30），做法 2**。查 benchmark 的記憶體時發現。傳送的框每秒發布一次流程狀態，接收的框拿其中的序號與收到的比，把沒到的計為 `lost`，大部分沒到時警告一次（`BoxNode::count_unarrived`）。`receive()` 的缺口與 EOS 的計數不重複計入。新測試：`ros_boxes` 的 `what_never_arrives_counts_as_lost`，沒有修正時在 `lost() == 7` 失敗。同一個分支也讓編輯器能看與改每條跨框連線的 QoS（block 的 details、`fw check --json` 的 `connections`）。文件：`concepts/boxes-ros.md`、`reference/commands.md`，兩種語言。

## 現象

`bench_crossbox` 的 `size_6mb_30hz`（sensor_msgs/Image 6 MB、30 Hz，`link: ros`）在設了 `MALLOC_TRIM_THRESHOLD_=131072` 時一則都沒收到，連跑 3 次都一樣：送出 120–180 則，收到 0 則。這時接收的 box 正常啟用，沒有任何警告，遠端輸入的 `lost` 也是 0。

## 原因

- **連線是 best_effort。** 案例的上游是一般輸出（不是 `STREAM`），接到 `QUEUE(8)`，依推導規則（`fw/src/model.hpp` 的 `connection_qos`）是 best_effort、深度 8。
- **一個片段遺失，整則就遺失。** DDS 把 6 MB 拆成上百個 UDP 片段；best_effort 遺失任一片段，整則就沒了，也不重送。
- **socket 緩衝區滿了就丟片段。** 接收端 socket 的緩衝區滿時，kernel 會丟片段，記在 `/proc/net/snmp` 的 `Udp: RcvbufErrors`。
- **這個變數讓接收端變慢。** 設了它，`keep_freed_memory()` 就不再設定配置器，每則 6 MB 都向系統重新要記憶體，接收的執行緒因而變慢，緩衝區就滿了。這一點是推論：沒有量 page fault，只量到結果。
- **一則都沒收到時，fw 無從計數。** fw 只在收到的兩則之間發現序號缺口時記 `lost`，或在 EOS 時與傳送端報的最後序號比對。所以一則都沒收到，或只收到第一則時，什麼也記不到。

這不是 fw 獨有的問題：plain rclcpp 用同樣的 QoS 結果相同。

| 4 s，6 MB、30 Hz | `ros` reliable | rclcpp reliable | `ros` best_effort | rclcpp best_effort | RcvbufErrors |
|---|---|---|---|---|---|
| 預設 | p50 2.6 ms，沒遺失 | p50 2.5 ms，沒遺失 | p50 2.8 ms，沒遺失 | p50 3.4 ms，沒遺失 | +2,787 |
| `MALLOC_TRIM_THRESHOLD_=131072` | p50 29 ms，遺失 1.7% | p50 43 ms，沒遺失 | **0 則** | **0 則** | +737,063 |
| 同上，Cyclone 的 `SocketReceiveBufferSize min="4MB"` | p50 8.9 ms，沒遺失 | p50 7.0 ms，沒遺失 | — | — | +0 |

（最後一列是更早一次的量測，當時 fw 的連線仍是 best_effort，rclcpp 是 reliable。）在預設環境下，Fast DDS 用 best_effort 傳 6 MB，也有 72% 遺失（`size_6mb_30hz_best_effort_rclcpp_fastdds`）。

## 重現

```bash
docker run --rm --shm-size=1g -v <cache>:/cache fw-dev:humble bash -c '
  source /opt/ros/humble/setup.bash; source /cache/ws/install/setup.bash; cd /cache/b
  MALLOC_TRIM_THRESHOLD_=131072 ./bench_crossbox --cases size_6mb_30hz_best_effort --transports ros,rclcpp --seconds 4'
```

## 影響

使用者用 `link: ros`、預設 QoS 跨框傳影像或點雲時，接收端一忙就可能大量遺失，甚至全部遺失。全部遺失時，fw 的統計與 log 什麼都看不出來，只會覺得「下游沒動」。

## 可選的做法（選了 2）

1. **只靠文件**：維持現狀，也就是現在的做法。
2. **執行時提醒**：best_effort 的遠端輸入在一段時間內收到的則數，遠少於傳送端在流程狀態中報告的序號時，記為 `lost` 並警告一次。流程狀態（`publish_flow`）已經帶著每個輸出的 `seq`，但目前只在 configure、新的一輪開始、輸出結束時才送出。這個做法需要它在執行中也定期送出。細節見下一節。
3. **看 kernel 的計數**：box 定期讀 `RcvbufErrors`，有增加時警告一次。但這是整台機器的計數，分不出是哪條連線，也可能是別的程式造成的。
4. **載入時提醒**：已知為大型的型別（`sensor_msgs/Image`、`PointCloud2`……）走 best_effort 的 `link: ros` 時給 warning。但型別的大小在執行時才知道，清單也不完整。
5. **改預設**：跨框一律 reliable。這會改變既有圖的行為：慢的接收端會讓傳送端排隊。按 RELEASING.md 的規則，這屬於圖檔行為的變更，要在 minor 版本做。

### 做法 2 為什麼比得到，以及要處理的細節

收到的資料一則都沒有時，只看資料本身確實無從比較。做法 2 比的是傳送端自己報的計數，而它走的是另一條 topic：

- 有跨框輸出的 box 會發布 `/fw/<box>/flow`，QoS 是 reliable、transient_local、`KeepLast(1)`（`box_node.cpp` 的 `open_remote()` 建立 `flow_pub_`）。
- 每則流程狀態只有幾十個 bytes，帶著每個輸出的 `seq`；它不會拆成片段，掉了也會重送。
- 所以資料連線全掉時，接收端仍知道「傳送端已送到第 N 則」，N 減去自己收到的就是遺失數。

EOS 已經這樣做（`check_eos_deadlines()` 中 `eos_target->seq - seen`，記為 `lost`），只是在結束時算一次。做法 2 是讓傳送端在執行中定期發布，例如每秒一次，接收端每次收到就比一次。要處理的細節：

1. **基準點**：接收端訂閱配對之前送出的訊息不算遺失。以第一次收到的流程狀態的 `seq`（同一個 run）為起點，傳送端重啟（run 改變）時重新取。
2. **還在路上的訊息**：傳送端報 N 時，有幾則還沒到。只把落後超過一個發布間隔（或超過佇列深度）的部分記為 `lost`，並且只記增加的部分，不要重複計數。
3. **提醒的方式**：best_effort 本來就容許遺失，所以一律計入 `lost` 統計，只在一段時間內一則都沒收到，或遺失超過一定比例時，警告一次（log 與 diagnostics）。
4. **代價**：每個 box 每秒多發一則幾十個 bytes 的訊息。流程狀態的格式不變（`seq` 已在其中）；改的是發布的時機，以及接收端的比對。
5. **不屬於這裡的情況**：流程狀態本身也收不到時，兩邊根本沒連上，已由 connect_timeout 與 `receivers_missing` 回報。
6. **與 `latest` 輸入**：`latest` 跳過的不算遺失（與 `receive()` 相同），不做這個比對。

### 結論與測試

做法 2 能直接解決「一則都沒收到時不出聲」，和既有的 `lost`、EOS 機制一致，而且不用改格式。不論選哪一種，修正都要附上一個沒有修正就失敗的測試。例如在 `ros_boxes` 中，用小的 socket 緩衝區（Cyclone 的 `SocketReceiveBufferSize`）與 best_effort 傳大訊息，要求 `lost` 大於 0 並出現警告。

## 修正

- **傳送端**：`diag_timer_`（每秒）也呼叫 `publish_flow()`。
- **接收端**：`on_flow` 在 `flow_mu_` 下呼叫 `count_unarrived()`。
  - 以同一個 run 第一次收到的流程狀態為起點；之後每則狀態到時，比的是**上一則**狀態的序號，而且要相隔至少 500 ms，讓還在路上的有時間到。
  - 比的對象是 `receive()` 記下的最高序號。
  - 遺失數一律記入；遺失超過那段時間所送的一半時，警告一次（每次訂閱一次）。
  - `subscribe()` 時重設；`latest` 輸入與已結束的輸入不算。
- **不重複計數**：`receive()` 的序號缺口扣掉 `count_unarrived()` 已計的部分；EOS 的 `check_eos_deadlines()` 也一樣。
- **已知的極端情況**：被計為遺失的訊息若隔了一秒多才到，會被多算（計數只會增加）。

## 驗證

- `ros_boxes`、`ros_boxes_shm` 通過。
- 只把 `box_node.cpp`／`.hpp` 還原、保留新測試時，`what_never_arrives_counts_as_lost` 失敗（`lost() == 7`）。
- 完整 ctest 與壓力測試的結果見 PR。

## 修正中發現的錯誤（壓力測試，2026-12-30）

`fw/docker/stress.sh 50 -R '^(ros_boxes|...)$'` 中，`ros_boxes` 與 `ros_boxes_shm` 的 `eos_late_receiver_gets_the_current_state` 失敗：`lost` 為 0，應為 5。

- **原因**：`Expect::counted` 同時當作起點（訂閱前送的，不計）與「已計為遺失」。
  - 傳送端在接收端訂閱前就已結束時，第一則流程狀態把 `counted` 設成 5。
  - EOS 的 `check_eos_deadlines()` 就把這 5 則當作已計，不再計入。
  - `receive()` 扣除缺口時也一樣：最後收到的那則在起點之前時，會多扣。
- **只在負載下出現的原因**：要等接收的框已啟用之後，第一則流程狀態才到，`count_unarrived` 才會設起點。
- **修正**：起點另存為 `base`，只扣與 (base, counted] 重疊的部分。
- **測試**：`ros_boxes` 的 `what_was_sent_before_the_first_state_counts_at_the_end`。它用 raw publisher 決定流程狀態的時機，沒有修正時必定失敗。
