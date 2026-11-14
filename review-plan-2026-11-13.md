# fw 審視結果與修改計劃（2026-11-13）

狀態：**只審視，未改任何框架程式與既有文件**。每項有編號，請逐點回覆（ok / 不做 / 改法），同意的才寫進 `robot-framework-plan.md` 並實作。

依據：

- 靜態閱讀：`container.cpp` 的排程、資源、EOS、tap、計時器；`agent.cpp`、`fw_agent.cpp`、`stream_queue.hpp`、`tap_recorder.cpp`、`fw.cpp`、`fw_container.cpp`、`file_watch.cpp`、`data_file.cpp`；viewer 的 `agent_stream.ts`、`live.ts`、`replay.ts`、`bt.ts`、`mcap.ts`。
- 動態：`ekf_nav` 範例（4 框 19 block）的長時間測試，寫這份文件時仍在跑（人工建構階段、3 輪循環已完成，長跑進行中）。到目前 123 項檢查通過、2 項失敗（都是 B1）。完整數字等測試結束另出報告。
- 小型實驗：P7 的插樁測試（150 次）、agent 與 viewer 緩衝區的微型 benchmark。

沒有深入看的部分列在第 6 節。

---

## 1. 已證實的 bug

### B1 `fw launch` 收到 SIGHUP 或被 SIGKILL，整張圖留在背景繼續跑

- **證據**：長測人工階段兩項都失敗。關掉終端機（SIGHUP）或 `kill -9` 之後，`ros2 launch` 與 6 個 `fw_container` 行程都還在。
- **原因**：`tools/fw.cpp` 的 `run_launch` 用 `posix_spawn` + `POSIX_SPAWN_SETPGROUP` 把 `ros2 launch` 放進自己的行程群組，只轉送 SIGINT 與 SIGTERM。計劃（約 1678 行）也只寫這兩個訊號。
- **影響**：使用者關掉終端機或 SSH 斷線後，機器人還在動、還在錄；下一次 `fw launch` 會和殘留的那一份同時跑。
- **改法**：
  1. SIGHUP 加進轉送清單（當作 SIGTERM 處理）。
  2. Linux 上改用 `fork` + `prctl(PR_SET_PDEATHSIG, SIGTERM)` + `exec` 啟動 `ros2 launch`，`fw launch` 被 SIGKILL 時子行程也會收到 SIGTERM。macOS 沒有這個機制，維持現狀。
- **可行性**：高，只動 `run_launch` 約 30 行。框的內外層行程已經有同樣的保護（外層死掉內層會停），實測正常。
- **驗證**：把長測的 `launch_sigHUP`、`launch_sigKILL` 兩項搬進 `fw_launch` 測試。

### B2 行程異常結束時，低流量的錄製檔最後一段全部遺失

- **證據**：長測的斷電步驟（跑 30 秒後整組 SIGKILL，再 `fw rec recover`）：
  - `sense`（高流量）救回 6474 筆。
  - `est`（`ekf.status` 50 Hz 加地圖每 5 秒）救回 **0 筆**。
  - `mission`（行為樹 trace 與 `cmd`）救回 **0 筆**。
- **原因**：`tap_recorder.cpp` 用 mcap 預設的 chunk 大小（768 KB，未壓縮），沒有定時收尾。資料量小的框要很久才寫滿一個 chunk，行程一死，還在記憶體裡的那個 chunk 就沒了。計劃 1030 行寫「已寫入的 chunk 可救回」，行為符合文字，但實際效果是：崩潰的那個框，崩潰前的 trace 剛好救不回來。
- **影響**：行為樹 trace 每小時約幾 MB，一個 chunk 可能是好幾分鐘。`on_crash: restart` 的框每次崩潰都會丟掉這一段。
- **改法**：tap 執行緒每隔固定時間（有新資料時）呼叫 `writer.closeLastChunk()` 再 flush 檔案。兩個 mcap 版本（`third_party` 與 Humble 的 `mcap_vendor`）都有這個 API。
- **要你決定**：間隔的預設值與是否給設定鍵。建議預設 1 秒，圖檔可改（例如框層級 `tap_flush: 1s`）。代價是壓縮率略降、chunk index 變多。
- **驗證**：新測試：錄 3 秒低流量資料後 SIGKILL，recover 後至少有前 2 秒的資料。

### B3 `lossless` 重播的資料跨框時靜默丟失，沒有任何警告

- **證據**：bag 放在獨立的框時，GPS 155 筆只處理到 96 筆；`fw check` 與執行期都沒有訊息。把 bag 搬進同一個框後完全吻合（1771 = 1616 + 155）。
- **原因**：`lossless` 的等待只管本框是否處理完，跨框走 ROS topic 沒有背壓。計劃 690 行有記載這個限制，但程式沒有任何提示。
- **改法**：`set_lossless(true)` 時檢查該 driver 的輸出有沒有跨框的連線，有就報出來，訊息寫明哪一條線、該把哪些 block 搬進同一框。
- **要你決定**：警告，還是直接當錯誤拒絕啟動。我建議錯誤：`lossless` 的意義就是一筆不漏，跨框做不到。
- **可行性**：高。`lossless` 是執行期參數，所以檢查放在 `set_lossless`，不是 `fw check`。

---

## 2. 記錄在冊的 P7、P8

### P7 `checkpoints_and_key_resends` 偶發失敗：根因已找到，是測試本身

- **根因**：測試把 `tap_queue` 設成 2，但丟資料後的每個 tick 會送 3 筆（`_key/s`、`_trace`、補送的 RESYNC checkpoint）。checkpoint 永遠是第三筆，只有 tap 執行緒剛好在這幾微秒內取走一筆才擠得進去。擠不進去時旗標保留、下個 tick 再試（符合 S1-4），測試只給 50 個 tick。
- **證據**：在 fwdev 用插樁的測試複本跑 150 次：
  - 平均要 15.3 個 tick 才成功，最多 50。
  - 失敗 6 次（4%），與「每個 tick 成功率約 1/15、50 次都不中」的機率（約 3%）相符，也與記錄的 2/20、1/30 相符。
- **結論**：產品行為正確，不用改執行期。
- **改法**（測試）：丟資料階段結束後先關掉 `nav/s` 的 key tap，每個 tick 只剩 2 筆，checkpoint 一定進得去；或把「50 個 tick」改成「最多等 5 秒」。建議前者，測試變成確定性的。
- 同意後把 §8 的 P7 改成「已查明，測試問題」。

### P8 `simulated_time_runs_and_pauses`：很可能是測試與計時器執行緒的競速，另有一個設計選擇

- **推論**（讀程式得出，尚未用實驗重現）：`process_ticks` 對非 `catchup` 的 tick 用「計時器執行緒當下讀到的 ROS 時間」當 stamp（`container.cpp:4092`）。測試每 1 ms 推一次模擬時鐘，不等計時器執行緒；負載高時計時器晚醒，讀到 11 ms 而不是 10 ms。這符合計劃 302 行「當下的 ROS 時鐘時間」。
- **選項**：
  1. 只改測試：每推一步等框 idle，或斷言改成「落在該週期內」。
  2. 改設計：沒有漏拍時，stamp 用排定的時間（`next_tick_ns`），漏拍才用當下時間。好處是模擬時間下 `PERIOD` 的 stamp 可重現，重播結果不受排程抖動影響。這會改 §4.3 的時間戳記表，需要你同意。
- **建議**：先做選項 1；選項 2 值得考慮，因為可重現的重播是這個框架的賣點。

---

## 3. 效能：改動小、結果完全相同

每項都不改對外行為，只改資料結構或緩衝區用法。

| 編號 | 位置 | 現況 | 改法 | 量測或估計 | 風險 |
|---|---|---|---|---|---|
| E1 | `stream_queue.hpp` `take_message`；`fw_agent.cpp` 的 `read_from`、`write_some`、`flush_lines` | 每取一則訊息就 `buf.erase(0, n)`，緩衝區有 k 則時是 O(k²) | 記讀取位移，整批處理完再 erase 一次 | 100 B 的 frame：207 MB/s 對 14 GB/s，約 70 倍 | 低 |
| E2 | viewer `agent_stream.ts` `FrameParser` | 每收到一塊就 `Buffer.concat` 整個累積區 | 收集 chunk，湊滿一個 frame 才合併一次 | 5 MB 的 frame：13 ms 對 0.35 ms | 低 |
| E3 | viewer `bt.ts` | `stateAt` 每次線性掃全部事件找 `_tree_info`；`completionFrom` 線性且複製陣列；`nextChange` 往後找時從 0 開始 | 預先建 `_tree_info` 的索引並二分搜尋；`completionFrom` 二分；`nextChange` 從目前位置開始 | 長錄製檔拖時間軸時從 O(N) 降到 O(log N) | 低，已有 fixture 可比對輸出 |
| E4 | container `sink()` 與 `write_tap()`（tap 執行緒） | 每筆訊息複製一份 `TapEndpoint`（5 個字串）；每筆新配置一個 `bytes` 向量 | 旗標另外傳，不複製端點；`bytes` 在 tap 執行緒上重用 | 每筆省約 6 次配置 | 低；`tap_sink` 的簽名要多帶旗標 |
| E5 | `agent.cpp` `stream_loop`；`StreamQueue::push` | 每個 frame 一次 `send()`；每筆組一個 group 字串並在 frame 裡再存一份 | 一次取出佇列裡現有的全部再送；group 用 tap 編號當鍵 | 高頻串流時系統呼叫次數降一個量級 | 低 |
| E6 | viewer `live.ts` | 每 500 ms 把所有行為樹時間軸整個重建 | 只把新到的事件接上去 | 與 E3 一起做才有感 | 中，要確認 RESYNC 與重連時仍整個重建 |
| E7 | container 熱路徑的小配置：`take_resources` 的兩個暫存向量、`Work.latest`、被追蹤埠每筆兩個 busy 向量、`push_any` 的暫存向量 | 每次呼叫 handler 約 6 到 8 次配置 | 小向量改放在 block 上重用，或用固定大小陣列 | 200 Hz 時無感，kHz 等級才有差 | 低，但先量再做 |
| E8 | `box_node.cpp` 跨框送出 | CDR 之後再包 envelope，多複製一次 | 預留 envelope 表頭後直接序列化進去 | 大訊息（點雲）每筆省一次複製 | 中，先量 |

需要先量測、不算「小改」的兩項：

- **E9 `eos_eval`**：第一個來源結束後（`eos_any`），之後**每個 handler 跑完**都會拿全域的 `eos_mu`、對所有 block 做不動點掃描。job 模式只影響收尾。但 service 模式下只要有一個來源先結束（bag 播完、其他感測器還在），這個狀態會一直持續，等於每次 handler 完成都串行化一次。建議先寫 benchmark（20 個 block、4 個 worker、一個來源已結束）量吞吐量，有差再設計「只重算受影響的 block」。
- **E10 閒置喚醒**：tap 執行緒在沒資料時每 5 ms 醒一次（每個框每秒 200 次，圖上沒有 tap 也一樣）；`wait_counter_zero` 每 2 ms。程式註解說明這是為了不讓高優先權的送出端拿鎖。可以改成「消費者先標記自己要睡，送出端看到標記才拿鎖通知」，閒置時就能睡久一點。屬於省電與降低排程噪音，不急。

**檢查過、不需要改的**：統計的對數直方圖（`stats.hpp`）、`WorkingSet` 的 LRU（list + splice，O(1)）、`TiledMap`（HAMT）、`TapRing`、viewer 的 mcap 索引讀取與 chunk LRU、檔案監看（監看目錄，rename 存檔沒問題）、store 與 `state://` 的寫入（暫存檔、fsync、rename）、fw_agent 對慢客戶端的緩衝上限。

---

## 4. 易用性

### U1 `ON_EOS is never called` 警告洗版

- 一次 `fw launch`（4 個框）的 50 行輸出裡有 27 行是這個警告：每個框都印整張圖的警告，stderr 與 ROS log 各一次。
- service 模式的圖本來就不會結束，`reset.call`、`state://`、`out://` 都會觸發它。
- **建議**：
  1. 每個框只印屬於自己 block 的警告，而且只走一個管道。
  2. 這個警告只在 `mode: job` 時當警告；service 模式降為 `fw check --verbose` 才顯示。**要你決定**。

### U2 `fw launch` 不顯示錄到哪裡

- 啟動與結束都沒有任何一行提到 session 或 `out/runs/...`。
- **建議**：啟動時印 `recording to out/runs/<session>`，結束時印各檔大小與 `fw rec show <session>` 的提示。

### U3 `fw rec show` 的樹檔顯示成 `trees/trees/mission.tree.yaml`

- attachment 名稱是 `trees/` 加上「相對 `graphs/` 的路徑」，樹檔慣例放在 `graphs/trees/`，所以重複。
- 計劃內部也不一致：S1-11 寫「專案內相對路徑」，2020 行寫「相對 `graphs/` 的路徑」；實作照後者。
- **建議**：檔內名稱不動（已有錄製檔），`fw rec show` 顯示時還原成專案內的路徑 `graphs/trees/...`；計劃 S1-11 改成與 2020 行一致。

### U4 handler 參數順序寫錯的編譯錯誤

- 一個錯誤會觸發 4 個 `static_assert`（輸入、輸出各兩個），後面再跟一大段 `std::function` 的模板錯誤。
- **建議**：第一個斷言失敗後讓後續的實例化短路，只留一則訊息。優先度低。

### U5 文件過時

- `fw/docs/orbslam3_tutorial.md` 1807、1819 行還寫 `out/taps/`，現在是 `out/runs/<session>/`。

---

## 5. 建議順序

1. **B1、B2、B3**：會讓使用者丟資料或留下失控行程，先做。B2、B3 各有一個決定要你先回。
2. **P7 的測試修正、P8 選項 1**：讓全套測試不再偶發失敗。
3. **E1、E2、E3**：最小、有量測數字、有既有測試保護。
4. **U1、U2、U5**：每次啟動都看得到的改善。
5. **E4、E5、E6**，再來 U3、U4。
6. **E7 到 E10**：先寫 benchmark，有數字再決定。

每一步照既有流程：寫進計劃、實作、macOS + TSan + fwdev 全套、回報。

---

## 6. 這次沒有涵蓋的

- editor 的 webview（`main.tsx`、`tree.tsx`）與 P1、P2、P4：沒有新線索，這次沒重看。
- `validate.cpp`、`bt_exec.cpp`、`bt_xml.cpp`、`tf.cpp`、`rec.cpp` 的 prune 邏輯：只看了與上面各項有關的片段。
- 一個讀程式時看到、但沒驗證的疑點：box 端 `AgentLink` 的 `send_mu` 是阻塞送出，fw_agent 卡住（例如被 SIGSTOP）時，從 handler 送參數提案的 worker 可能跟著卡住。需要一個測試確認。
- 記憶體與執行緒數的長期趨勢、長跑中 mission 框定時崩潰重啟的結果：等長測結束的報告。

---

## 7. 實作與量測結果（2026-11-13）

改動都在 worktree `.claude/worktrees/review-fixes`（分支 `review-fixes`），尚未 commit，也還沒搬回主目錄。長測結果另見 `soak-report-2026-11-13.md`。

### 做了的

| 項目 | 狀態 | 結果 |
|---|---|---|
| B1 | 完成 | `fw launch` 把 SIGINT、SIGTERM、SIGHUP 都轉成 SIGINT；Linux 上被 SIGKILL 時圖也會停。`fw_launch` 測試涵蓋三種訊號 |
| B2 | 完成 | chunk 寫滿 768 KB 或開啟超過 1 秒就收尾。實測 kill -9：`est` 0 → 約 1445 筆、`mission` 0 → 約 2895 筆（30 秒的資料幾乎全部）；檔案大 1.5% 到 8% |
| B3 | 警告（定案），含結束時丟失筆數 | `lossless` 的 driver 有輸出跨框時印警告；接收框在跨框輸入結束時報告丟了幾筆（路上遺失、被拒收、各輸入佇列丟棄），測試 `an_ended_remote_input_says_what_it_lost`。跨框背壓決定暫時不做，修正成本太高（計劃 §4.7） |
| P7、P8 | 完成 | 都是測試的問題，測試已改 |
| P9（新） | 完成 | `agent` 測試偶發中止，是測試輔助程式的 `YAML::Node` 參考語意問題，已修。負載下 60/60 |
| P10（新） | 完成 | agent 閒置離開前再看一次等待佇列，有連線就接下來繼續服務；`fw` 的 agent 請求在第一個回覆前被關掉時重連一次。小實驗「連上了卻沒有回覆」：修改前 7/80（main）與 5/200（本 worktree）；修改後 macOS、Linux 各 0/200。新測試以只 listen 不 accept 的假 agent 重現，舊的 `fw` 失敗、新的通過。editor、viewer 沒有改 |
| E1 到 E5 | 完成 | |
| E6 | 完成 | 16 MB 的視窗（約 18 萬筆事件）每次更新約 137 ms → 約 1.7 ms。以隨機事件與 fixture 和整個重建逐項比對；14 個刻意改壞的版本都被測試抓到 |

### 只量測、沒有改的

| 項目 | 量到的 | 建議 |
|---|---|---|
| E7 | 每次呼叫 handler 配置 6 次（有寫入資源時 13 次），每次呼叫 0.4 到 1.1 µs（macOS 0.4、Linux 0.5 到 1.1） | 不做。1 kHz 的 block 一秒也只花約 1 ms |
| E8 | envelope 這一步（配置加複製）：1 KB 0.1 µs、64 KB 1.6 µs、1 MB 24 µs、8 MB 398 µs；在 1 MB 以上約佔「envelope 加 publish」的一半 | 只有 MB 等級的訊息才值得。10 Hz 的 8 MB 點雲一秒省約 4 ms。有這種跨框資料時再做 |
| E9 | 4 個 driver 各接 5 個 block、4 個 worker：沒有來源結束時每秒 20.3 萬筆（Linux；macOS 17.8 萬），一個 driver 結束後剩 5.7 萬（Linux 28%；macOS 36%） | **已做**：(1) handler 完成時只有「可能讓 EOS 前進」的 block 才評估（有輸入已結束，或有 call、serve、資源、sync、行為樹、沒有資料 handler）；(2) 評估時只看剛完成的那個 block（call 結束時看呼叫端和提供者），它有變化才評估整框。`bench_hot eos` 四種圖，有來源結束後相對於沒有來源結束：一般串接鏈 99%（Linux）/ 98%（macOS）、中間是融合 block 94% / 98%、帶資源 97% / 98%、會 call 服務 84–89% / 88–90%（只做 (1) 時後三種是 33–51%）。結束的輸入或來源變多不會更慢（融合 block 5 個輸入中 1 個或 4 個結束：93% 與 94% / 99% 與 98%；另有 1 個或 8 個 driver 結束的 call 圖：84% 與 89% / 90% 與 88%）；同一個框啟用、停用 10 輪，第 10 輪相對第 1 輪 97–112% / 99–100%，不會累積。框閒置時另外整框評估一次當安全網。驗證用 `FW_EOS_CHECK`（跳過整框評估的地方和框閒置時實際評估一次，還能前進就中止）跑全部測試，加隨機圖測試 `eos_fuzz` |
| E10 | 一個閒置的框：Linux 每秒醒 130 次，CPU 0.41% 核；macOS CPU 0.19% 核 | 不急。10 個框約佔 4% 核，在電池供電的機器上才需要處理 |

量測方式：`bench_hot`（`allocs`、`eos`、`idle`）與 `bench_send`，都在 Release 建置下跑，不是 ctest。E8 的數字不含 codec 自己序列化的時間，publish 那一邊是同一行程內一個訂閱者。

### 驗證

| 套件 | 結果 |
|---|---|
| macOS 全套 ctest | 109/109 |
| macOS TSan 全套 | 109/109（在 P9 的測試修正之前跑的） |
| macOS TSan，`agent`（P10 修改後） | 連跑 3 次通過 |
| Linux（fwdev）全套 ctest | 132/132 |
| viewer：型別檢查、單元測試、VS Code suite | 通過、17/17、8 個通過 |
| editor 的 VS Code suite | 沒跑，editor 沒有改動 |

### 新發現、還沒處理的

- **E9**：已做，見上表。過程中找到並修掉五個既有 bug：(a) block 在最後一筆資料出錯並重啟，重啟後佇列是空的，就不會再評估 EOS，永遠不結束；(b) trigger 輸入已結束、佇列裡的資料（或 reply、sync 組）還在等 latest 值時，handler 被當成已完成，輸出先結束、下游跟著結束，之後 latest 到了才處理的資料整批遺失且沒有警告；(c) 重啟到 `max_restarts` 放棄後沒有 instance，佇列裡還有資料時永遠不結束（提供者的 request 現在立刻回 abandoned）；(d) 被擋住的 reply、request 在 latest 值到了之後沒有被標成可執行，另一條執行緒剛好在此時評估就會提早結束輸出；(e) `claim_inner` 在確認沒有重啟之前就讀 instance 指標，和重啟有 data race（隨機圖加上重啟後由 TSan 抓到）。剩下的差距在會 call 服務的圖（87–89%）：每次 call 結束和每個 handler 完成仍各取一次 `eos_mu`。
- **把行為樹、plugin、跨框加進隨機圖後找到的（2026-11-13）**：兩個既有的排程 bug，已修，各有固定的回歸測試（拿掉修正即失敗）：(f) `ON_EOS`、行為樹結束時的 halt、重啟的生命週期回呼在 worker 上等資源，而資源被「已 claim、工作還排在 pool 裡」的 block 持有時，所有 worker 都在等就鎖死（`workers: 1` 必然）。修法：等待的 worker 由 pool 補一條替身執行緒；(g) block 沒有下游可接續時 worker 直接接著跑它自己的下一筆，`Repeat(-1)` 這種每次 tick 都再要一次 tick 的樹會永遠佔住 worker，pool 裡的工作輪不到。修法：連續 16 次且 pool 有工作在等時排到 pool 尾端。`bench_hot eos` 數字不變。(h) 框與框互相有資料往來時的跨框 latest 互等（2026-11-14 修）：接收框原本要等自己所有來源結束才放棄一個跨框 latest 值，其中一個來源在對方框、對方又在等這個框，兩個框都不結束。修法：latest 輸入也跟著對方的 Flow，對方回報該輸出已結束且最後一筆已到（或從沒送過）就放棄；規則見計劃 §4.3。回歸測試 `ros_eos_fuzz` 的 `a_latest_value_never_sent_is_given_up_when_its_output_ends`（job 與 service 各一次，拿掉修正即失敗）。還有一個**規則本身的互等組合，不修、載入時警示**（2026-11-14，code `endless_loop`）：只有 PERIOD 的 block 下游接不停也不等待的迴圈（`Repeat(-1)` 等）；會自己停或中間有等待的迴圈實測正常結束，靜態分不出來，所以是警示不是錯誤，產生器仍避開（計劃 §4.3）。
- **B3 的後半**：結束時報告丟了幾筆已補上；跨框背壓決定暫時不做。
- P10 已在本輪修掉（見上方「做了的」）。
