# §7–§8 風險、待決事項與已知問題

> fw 框架計畫 · [目錄](README.md)

## 7. 風險與對策

| 風險 | 影響 | 對策 |
|---|---|---|
| 自有排程器需自行維護 | 開發與除錯成本增加 | M1 即以實測驗證；執行統計協助定位問題 |
| 框內連線不可被 ROS 工具觀察 | 除錯不便 | tap 機制可選擇發佈至 ROS 2 或錄製 mcap |
| 跨行程仍需序列化 | 大資料跨行程延遲高 | 行程切分原則；後期評估支援共享記憶體的 RMW（rmw_zenoh、iceoryx 系列）。2026-12-21 試過 Cyclone 與 zenoh 下的全套測試：zenoh 沒有 QoS 不相容、要 router，暫不支援（[2026-12-21-other-rmw](../issues/2026-12-21-other-rmw.md)） |
| `fw::Shared<T>` 鎖爭用 | 長時間演算法拖慢其他存取者 | 屬使用者責任，框架不阻擋；區域鎖介面；`versioned` 或非阻塞讀取保護即時讀取端；優先使用快照 |
| 排程不保證確定性 | 重播結果可能不完全一致 | 非目標：實際運行本身就不是確定性的，重播用於重現輸入資料，不保證逐訊息一致 |
| rclcpp 額外開銷 | 跨框的高頻連線不適合 | 高頻路徑放同一行程框，必要時用編譯期融合 |
| Humble 於 2027-05 EOL | 之後無安全更新 | 遷移成本主要在 CMake、套件版本、少量 rclcpp / rosbag2 API；ROS 依賴集中在邊界層與 mcap driver，控制遷移範圍 |
| 常見 C++ YAML 函式庫寫回時遺失註解 | 使用者的設定檔格式被破壞 | 寫回時只修改對應 key 的文字；M4 先驗證可行性 |
| C++ ABI 相容性 | 使用者端崩潰難除錯 | 固定工具鏈；描述子 ABI 版本檢查，不符即明確報錯 |
| 巨集與模板推導複雜 | 錯誤訊息難讀 | 以 `static_assert` 提供清楚錯誤；保持巨集表面簡單 |

---

## 8. 待決事項

- [ ] arm64 具體板子（Jetson / RK3588）與對應的壓力測試計畫
- [x] RMW 選擇：預設改為 Cyclone DDS（2026-12-21，分支 `feat/default-cyclonedds`）。Humble 的 Fast DDS 2.6 有拆除時的崩潰，上游不修（[2026-12-21-job-box-crashes-after-eos](../issues/2026-12-21-job-box-crashes-after-eos.md)）
- [x] 圖描述檔格式與版本管理：YAML，頂層必填 `version: 1`（M3 定案，附錄 B）
- [x] 編輯器技術選型：VS Code extension + React Flow（M6 定案，§4.9）
- [ ] 基底映像的 registry 與 extension 上架方式（預計供內部團隊使用，是否對外未定）
- [ ] 後期是否自訂 IDL（自訂、FlatBuffers 或持續沿用 `.msg`）
- [ ] `fw::Shared<T>` 區域鎖介面的設計
- [ ] 錯誤處理後期項目：watchdog、deadline
- [ ] 硬即時：PREEMPT_RT 核心實測（併入 arm64 板子的壓力測試；在板子上以 `bench/bench_fusion` 重量 M7 S0 的項目，含 `realtime` 行程框下 `PERIOD` 的抖動與裸 OS 迴圈的比較）、處理路徑不配置記憶體、支援優先權繼承的鎖
- [ ] `fw freeze` 編譯期融合（原 M7，2026-11-11 移來）：M7 S0 量得框內每條邊 0.3–0.75 µs，成本主要在執行緒交接與平台計時器，freeze 省不到；目標板實測後若邊的成本成為瓶頸再評估（設計待決：產生器如何取得處理函式的原始碼、凍結框支援的語意範圍、產物與載入方式、圖 hash 一致性）
- [ ] 是否需要 Python 撰寫 algorithm 的支援
- [ ] **（TODO，待討論後實作）編輯器內的資料可視化**（tap 內容的檢視與行為樹回放已移到 §6 M9，2026-11-11；以下 gRPC / WebSocket adapter 與 IDL 仍在此）：tap 已能錄製 / 發布（§4.10），但在 VS Code 內看不到內容。方向是結合 Foxglove，盡量重用其官方套件，在 extension 內另開一個 webview 顯示圖表或其他面板；原則是「能 tap 的就要能看」。待討論：重用哪些套件（授權、是否能脫離 Foxglove app 單獨嵌入）、資料來源（即時 `publish` 的 topic 或錄下的 `.mcap`）、webview 與 extension host 之間怎麼傳資料（沿用 §4.9 不開網路埠的原則）、型別解碼（`ros2msg` schema 已寫入 mcap）。同時討論原 M7 的 gRPC / WebSocket adapter 與自訂 IDL 產生器（2026-11-11 移來）：WebSocket 與 Foxglove 的資料通道重疊，對外網路埠的綁定與認證、序列化方式（rosidl introspection 轉 JSON / protobuf 或 IDL 產生）、慢客戶端的佇列一併決定
- [x] behavior block（行為樹子系統）：設計定案於 §4.13（2026-11-10），實作排在 M8（§6）
- [ ] behavior block 後續：`ThreadedAction`、BT action 宣告 `CALLS`、`Script` 系列是否要做
- [ ] 已存在 block 的介面修改（用 UI 加埠、改埠型別）：改的是 C++ 原始碼的埠宣告，屬於 code 的事，M6 / M8 補充 B5 決定不做（2026-11-12）；有需要再討論
- [x] Atlas 改成 COW 的風險 1（計算期間地圖已變）與風險 3（暫存欄位搬錯不易察覺）：對策定案於附錄 E.7（2026-11-10）

### 審視留下的小項（2026-11-13 提出，尚未處理）

介面（編輯器與 viewer）的缺口另記於附錄 F（[appendix-f-ui-improvement.md](appendix-f-ui-improvement.md)，2026-11-14），其中 B14、B15 即下表的 U1、U2。

| 編號 | 內容 | 狀態 |
|---|---|---|
| U1 | 載入警示洗版：每個框各印一次整張圖的警示，stderr 與 ROS log 各一次（4 個框的 `nav_live` 啟動時約一半的輸出是 `ON_EOS is never called`）。建議每個框只印屬於自己 block 的、只走一個管道；`ON_EOS is never called` 在 service 模式是否降為 `fw check --verbose` 才顯示，待決定 | 部分完成（2026-11-16）：由 `fw launch` 啟動的框（環境變數 `FW_LAUNCH_PID` 存在）只印與自己有關的警示，因為 `fw launch` 啟動前已印過整張圖的；單獨執行 `fw_container` 時照舊全印，錯誤一律全印。判斷依診斷的 `Where`：提到本框的 block（含埠、連線的任一端）、本框、本框的資源，或本框有行為樹時的樹檔診斷；什麼都沒指到的算整張圖的，只由 `fw launch` 印；分不清的 URI 算自己的（寧可多印）。跨框連線兩端的框各印一次、指到所有框的（執行緒總數）每框都印。測試 `boxes` 的 `a_launched_box_repeats_only_its_own_warnings`。**2026-12-06**：`fw_container` 不再自己把整張圖的警示印到 stderr（`validate()` 只印錯誤；圖檔解析的警示在 `fw launch` 啟動時不印），警示只由 `configure` 經框的 log 說一次。**尚未決定**：`ON_EOS is never called` 是否降級 |
| U2 | `fw launch` 啟動與結束時都不顯示錄到哪個 session。建議啟動時印 `recording to out/runs/<session>`，結束時印各檔大小與 `fw rec show` 的提示 | 已做（2026-12-06）：產生的 launch 檔在建立 session 時印 `fw: session <id>, recording to <dir>`，結束時若有錄到東西印總大小與 `fw rec show <id>`（空的 session 照舊刪除、不印）。`check_fw_job.py` 檢查兩行 |
| U3 | `fw rec show` 把樹檔顯示成 `trees/trees/mission.tree.yaml`：attachment 名稱是 `trees/` 加上相對 `graphs/` 的路徑（M9 S1-11），而樹檔慣例放在 `graphs/trees/`。建議檔內名稱不動，顯示時還原成專案內的路徑 `graphs/trees/...` | 已做（2026-12-06）：`fw rec show` 的文字輸出把 `trees/<x>` 顯示為 `graphs/<x>`；`--json` 與檔內名稱不變 |
| U4 | 處理函式參數順序寫錯時，一個錯誤觸發 4 個 `static_assert` 與一長串樣板訊息。建議第一個斷言失敗後讓後續的實例化短路 | 未做，優先度低 |
| E7、E8、E10 | 處理函式每次呼叫的小配置、跨框信封的多一次複製、閒置喚醒 | 已量測，暫不處理（§6「審視與長測」） |
| — | `PERIOD` 的時間戳記：沒有漏拍時是否改用排定的時間，讓模擬時間下的結果可重現（P8 的另一個選項，會改 §4.3 的時間戳記表） | 待決 |
| — | box 端 `AgentLink` 的 `send_mu` 是阻塞送出；`fw_agent` 卡住（例如被 SIGSTOP）時，從處理函式送參數提案的 worker 可能跟著卡住 | 讀程式時的疑點，未驗證，需要一個測試確認 |
| — | `mission` 框的記憶體在不注入崩潰的情況下是否成長 | 需要一次不注入崩潰的長跑 |
| — | 跨框背壓 | 決定暫時不做（§4.7）；`lossless` 的保證只及於 driver 所在的框 |

### 可能的 bug（偶發、未重現或根因未查明；2026-11-11 建立）

看過一兩次、之後沒再出現，或修了測試但沒證實根因的問題。再出現時先保留輸出（`ctest --output-on-failure`，或重跑前先複製 `Testing/Temporary/LastTest.log`），不要當成雜訊略過。

| # | 現象 | 出現條件 / 頻率 | 目前狀態與線索 |
|---|---|---|---|
| P1 | 樹分頁單擊節點，細節面板有時很晚才出現（大圖亦同，2026-11-15） | 使用者實機偶發（2026-11-11）；2026-11-15 以腳本重現兩種：點擊時位移超過 3 px 被當成拖動；雙擊（含改名）的第二下把詳情壓到下一次按下 | 2026-11-15 已改：容許位移 8 px、改名的雙擊不壓。**2026-11-20 使用者回報仍偶發，再改**：第二下按下（`detail >= 2`）不再直接壓到下一次按下，和第一下一樣最多等 200 ms；只有真的發生 `dblclick`（第二下放開）才壓。系統算成雙擊、卻沒有變成雙擊的第二下（太慢、滑成拖動）原本會讓細節一直不出現，看起來就是「單擊很慢」。樹分頁的細節改成浮在畫布上，出現時畫布不再變窄。未以真滑鼠驗證，待使用者確認。雙擊開檔後仍壓到下一次按下（原設計）。先前的紀錄：未修改。懷疑 `editor/webview/click_wait.ts`：按下時 `detail >= 2` 就把細節壓到下一次按下；可能的修法是最多等 200 ms，且只在真的 dblclick 後才壓。待使用者記下卡片種類、前一個動作、延遲多久 |
| P2 | 樹分頁從 palette 拖進節點時，所有卡片消失（黑屏），只剩放置標記 | 使用者實機偶發（2026-11-11），未在測試重現 | 已改：`tree.tsx` 的 `merge` / `keepDataState` 重新排版時保留 React Flow 量到的 `measured`（大圖 `main.tsx` 本來就這樣做）。沒有自動測試能證明，待實機確認不再出現 |
| P3 | macOS 全套 `ctest -j4` 1/42 失敗，測試名稱遺失 | M3 S2（2026-11-03），背景同時在跑 Docker Linux 建置；之後 16 次未再出現 | 未查明，推測是負載下的計時型測試逾時 |
| P4 | VS Code suite 的合成拉線沒寫入檔案，`until` 逾時（`a wire writes an edge...`、`a resource from the palette, wired...`） | 全套約 1/10，單跑 6/6 通過（2026-11-05 起） | 未查明；不知道真的滑鼠會不會遇到。單次失敗不要當成新的回歸 |
| P5 | `threads` 測試失敗：macOS `process_check_catches_later_threads`（thread-budget log 計數）、Linux `threads_created_at_configure_are_named`（`configure_created == 2`） | 都只在 `ctest -j6` 全套時各一次（2026-11-11），單跑皆通過。2026-11-16 在每個核心都有一個忙碌迴圈的情況下以 `--repeat until-fail:20` 重現：Linux 是 `process_check_catches_later_threads`（預期的 `3 thread(s) more` 沒有出現，`current - baseline` 也不是 3），macOS 是 `threads_created_at_configure_are_named`（`configure_created` 不是 2）；同樣條件下 Linux 另一次 20/20 通過，沒有額外負載時全套連跑（macOS 6 輪、Linux 5 輪）都通過 | **推定為量測方式對負載敏感（2026-11-16，讀程式得出，未以實驗證實）**：兩處都是「前後各讀一次整個行程的執行緒數再相減」（`configure_created`、`thread_baseline`），而同一個測試行程裡前一個案例的執行緒在 `join` 之後，核心端還要一小段時間才從計數中消失；負載高時這段時間落進量測區間，差值就少算。執行期的影響限於這兩項診斷訊息在啟動當下少算或沒印，不影響排程。沒有改程式也沒有改測試；要修的話，測試可以在每個案例開始前等執行緒數穩定 |
| P6 | `fw_launch` 只列出 `front` 一個框（資料其實已流經 front 與 back） | Linux 全套一次（2026-11-11），單跑 20/20 | 測試端已改（自己的 `XDG_RUNTIME_DIR` + `FW_AGENT_BIN`，15 s 內重新 subscribe 到兩框都出現），但根因未證實：可能是共用 agent，或 back 的 AgentLink hello 與 agent 啟動競速。2026-11-16：CPU 全滿下 `fw_launch` 20/20 通過，沒有再出現 |
| P7 | `behavior` 的 `checkpoints_and_key_resends` 在 `test_behavior.cpp:757` `CHECK(resync)` 失敗：佇列滿丟資料後，50 個 tick 內沒收到 RESYNC checkpoint | Linux 全套一次（M9 S3，2026-11-11）；fwdev 單跑 2/20、再 1/≤30 失敗；macOS 全套通過 | **已查明，測試本身的問題（2026-11-13）**：`tap_queue` 是 2，丟資料後每個 tick 送 3 筆（`_key/s`、`_trace`、補送的 checkpoint），checkpoint 只在 tap 執行緒恰好於其間取走一筆時才進得去；旗標保留、下個 tick 再試（符合 S1-4），測試只給 50 個 tick。fwdev 插樁實測 150 次：平均 15.3 個 tick 才成功，失敗 6 次（4%）。執行期不用改。測試已改：補送階段先關掉 `nav/s` 的 key tap，每個 tick 只剩 2 筆；修改後 fwdev 連跑 100/100 通過 |
| P8 | `period` 的 `simulated_time_runs_and_pauses` 在 `test_period.cpp:128` 失敗：模擬時鐘以 1 ms 步進推 100 ms 時，10 ms `PERIOD` 的 10 筆都有，但 stamp 不是 10 ms 的整數倍 | macOS `ctest -j8` 全套一次（M9 S6，2026-11-12）；單跑 5/5、隨後全套 109/109 皆過 | **推定為測試與計時器執行緒的競速（2026-11-13，未以實驗重現）**：非 `catchup` 的 tick 以計時器執行緒當下讀到的 ROS 時間為 stamp（§4.3），測試每 1 ms 推一次時鐘且不等該執行緒，負載高時讀到的是後面幾步。測試已改為斷言 stamp 落在該週期內。另一個選項（未採用，待決）：沒有漏拍時 stamp 用排定時間，讓模擬時間下的 `PERIOD` 可重現 |
| P9 | `agent` 測試中止（Subprocess aborted）：`a_viewer_watches_a_stream_while_anybody_watches` 一開始丟出未攔截的 `YAML::InvalidNode: first invalid key: "boxes"` | macOS 與 Linux 都有，機器忙時較常見：負載下新版 5/51、長測結束時的 Linux 全套 1 次（舊版程式） | **已查明並修正，測試輔助程式的問題（2026-11-13）**：`Viewer::reply()` 以 `r = *it` 取出回覆後 `lines.erase(it)`；`YAML::Node` 是參考語意，`erase` 把下一行指定到被刪的位置時連 `r` 一起改掉，所以 agent 的推送（`box_up`、`tappable`）剛好緊跟在回覆後面時，回傳的是那則推送。診斷輸出 4 次都印出帶 `op` 的推送，連線未關。改為 `YAML::Clone(*it)`，沒有回覆時印出原因；修改後負載下 60/60、fwdev 全套 132/132 通過。執行期不用改 |
| P10 | `fw_agent` 閒置到期離開的瞬間連進來的客戶端：連線成功，但沒有任何回覆（讀到 EOF） | 小實驗（2026-11-13）：閒置 1 秒的 agent，在到期前後 10 ms 內連線，舊版 7/80、新版 5/200 | **已修（2026-11-13）**：原因是 `Agent::run` 在最後一次 `poll` 回來後判定閒置就返回，之後才關監聽 socket，這段時間進到 backlog 的連線被丟掉。修法見 §4.11「結束條件」：agent 離開前再看一次 backlog，`fw` 的 agent 請求在第一個回覆前被關掉時重連一次。驗證：同一個小實驗 macOS 與 Linux 各 0/200；新測試 `fw_asks_again_when_the_agent_leaves_with_its_connection_unread`（假的 agent 只 listen 不 accept，等 `fw params diff` 進 backlog 後關掉），舊的客戶端失敗、新的通過。editor、viewer 沒有改 |
| P11 | `period` 的 `a_fixed_rate_holds_in_wall_time`（`test_period.cpp:253–254`）：200 Hz 跑 1 秒，`PERIOD` 只觸發 170–179 次（下限是 90%），macOS 上 `sleep_period` 也只有 184 次（下限 95%） | 2026-11-16，只在每個核心都有一個忙碌迴圈、同時 `ctest -j6` 時出現：macOS 1 次、Linux 2 次（都在 20 輪之內）；沒有額外負載時全套連跑（macOS 6 輪、Linux 5 輪）都通過。同日再一次：macOS TSan 全套與 Linux 的建置同時進行時（`sleep_period` 190、`PERIOD` 137），沒有 race 警告，之後單獨連跑 3 次通過 | **測試的門檻在 CPU 全滿時不成立，執行期照規則運作**：`PERIOD` 落後一整個週期（5 ms）就跳過那一拍（§4.3），CPU 被占滿時晚醒超過 5 ms 的次數超過一成；`sleep_period` 在 Linux 仍有 197–199 次。沒有改。這個測試是 `e7763bb` 加入的，門檻以一般負載為準；在很忙的機器上單次失敗不要當成回歸 |

## 問題報告

使用者回報的問題，原文（環境、最小重現、縮小範圍的結果）放在 `docs/plans/issues/`，一個問題一個檔，檔名 `<日期>-<主題>.md`。處理完要在報告開頭寫上狀態，並在本表記下結果。

| 報告 | 現象 | 狀態 |
|---|---|---|
| [2026-11-20-tree-eos-reader-hang](../issues/2026-11-20-tree-eos-reader-hang.md) | job 模式中，讀資源 R 的行為樹經 `trigger` 送資料給 R 的寫入者時，框不結束；`fw check` 回報 ok | 已修正（2026-11-20）：§6「樹的 EOS 狀態機」 |
| [2026-12-05-sim-lockstep-flaky](../issues/2026-12-05-sim-lockstep-flaky.md) | 測試 `fw_sim_lockstep` 間歇失敗：lockstep 下某則訊息未在 `step_timeout` 內到達，被判為遺失，兩次執行讀值不同；未修改的 HEAD 同樣重現（單獨執行 3 次失敗 2 次） | 已修正（2026-12-06）：三個原因（reset 後 `settled` 認了舊 epoch 的時間、第一則跨框訊息在 DDS 配對前送出、測試收到 reset 前的讀值），見報告 |
| [2026-12-05-ros-boundary-qos-flaky](../issues/2026-12-05-ros-boundary-qos-flaky.md) | 測試 `ros_boundary` 的 `qos_mismatch_is_reported` 間歇失敗：`qos_incompatible` 已計入後，block 健康狀態尚未轉為 `degraded`；完整 ctest（`-j6`）中失敗 1 次，單獨執行 8 次皆通過 | 已修正（2026-12-06）：框架先計數後設健康狀態，見報告 |
| [2026-12-18-sim-first-done-lost](../issues/2026-12-18-sim-first-done-lost.md) | lockstep 的世界停在 step 0：框的第一個 done 在世界的訂閱配對前送出而遺失（diffbot_fw `v0.1.0-rc.2` arm64 的 `wheel_loop`）；`fw_sim` 的世界收不到只送一次的命令（fw CI arm64） | 已修正（2026-12-18）：第一次 done 前也等世界對 done 與命令 topic 的訂閱；`fw_sim_lockstep` 的 run `d`（世界晚訂閱）重現，見報告 |
| [2026-12-18-ros-latched-input-refused](../issues/2026-12-18-ros-latched-input-refused.md) | 測試 `ros_tf` 的 `tf_in_to_tf_buffer` 間歇失敗（fw PR #15 amd64）：`tf_in` 收不到 latched 的 `/tf_static`；它在框 configure 之後、activate 之前送達，以 `not_active` 拒收，之後不再送 | 已修正（2026-12-18）：transient_local 的 ROS 輸入改在 activate 時訂閱、deactivate 時取消，與 `latest` 輸入相同；測試在 configure 與 activate 之間等待，修正前每次都失敗，見報告 |
| [2026-12-19-group-read-lost-to-a-write](../issues/2026-12-19-group-read-lost-to-a-write.md) | 測試 `fw_sim_lockstep` 偶發失敗（fw CI arm64，PR #15 合併後的 `main`）：reset 後兩次執行的讀值錯開一筆，run `a` 少了 622 ms 那筆；未修改的程式單獨跑 30 次皆通過 | 已修正（2026-12-19）：group 讀 device 時遇到 group 外的寫入，要不要等改在 claim 的同一把鎖下判斷（原本寫入剛好在兩次上鎖之間結束時，這個週期不讀就結束）；寫入結束時叫醒等它的 group。`device` 的 `a_read_waits_for_a_write_that_ends` |
| [2026-12-19-sim-reset-stop-check-races-ready](../issues/2026-12-19-sim-reset-stop-check-races-ready.md) | 測試 `fw_sim` 偶發失敗（fw CI arm64，PR #16 合併後的 `main`）：`SAFE_STOP at the reset` 在 ready 之後看不到 0；本機 2 核 20 次失敗 5、6 次（有無 group 讀取的修正皆然） | 已修正（2026-12-19）：測試的 race。0 與 ready 在不同 topic，0 排在積著的命令後面，ready 先被取出；改為等 0 到達（最多 5 s） |
| [2026-12-19-thread-names-checked-before-they-run](../issues/2026-12-19-thread-names-checked-before-they-run.md) | 測試 `bench_common` 的 `fw_threads_carry_their_role_names` 偶發失敗（本機 2 核壓測，CI 尚未出現）：沒有名為 `fw:timer` 的執行緒；單獨跑 300 次失敗 84 次 | 已修正（2026-12-19）：測試的 race。fw 的執行緒開始執行時才命名，計時器與沒接到訊息的 worker 可能還沒被排到 CPU；改為等名稱出現（最多 5 s） |
| [2026-12-19-health-reader-never-ran](../issues/2026-12-19-health-reader-never-ran.md) | 測試 `container` 的 `health_written_while_read` 偶發失敗（本機 2 核壓測，CI 尚未出現）：`CHECK(consistent && reads > 0)`；診斷版 240 次失敗 45 次，都是 `reads=0`，沒有讀到不一致 | 已修正（2026-12-19）：測試的 race。讀取執行緒在負載下還沒被排到，寫入就做完、`stop` 也設了；改為等它讀到第一次才開始寫入 |
| [2026-12-19-sim-reset-readings-shifted](../issues/2026-12-19-sim-reset-readings-shifted.md) | 測試 `fw_sim_lockstep` 偶發失敗（fw CI arm64，PR #20 合併後的 `main`）：reset 後 run `b` 從 592 ms 起每筆讀值多 0.0012，沒有遺失回報；582 ms 的命令晚一步作用 | 已修正（2026-12-19）：框架的 race。`push_remote`、`push_ros` 先計為已到達才送出工作，lockstep 在兩者之間看到「已到達、沒有進行中的工作」就送 done；改為送出工作後才計數。新測試 `ros_io`、`boxes` 各一（未修正第 1 次就失敗） |
| [2026-12-19-sim-first-data-before-match](../issues/2026-12-19-sim-first-data-before-match.md) | 測試 `fw_sim_lockstep` 偶發失敗（本機 2 核壓測，第 7 次）：第 1 步的 `/r1/joints` 沒到，框等滿 2 s 回報遺失 | 已修正（2026-12-19）：框只看 ROS graph 上有世界的發布者，DDS 未必已配對。框改為等自己的訂閱配對；第 0 步的 done 以 `ins` 列出它訂閱的世界 topic，世界（mock）在第 1 步前等發布者配對到這些與 graph 上的訂閱；協定文件同步。附帶修正 mock 在缺 hello 時 2 s 後照樣前進。新測試：`fw_sim_lockstep` 的 run `e` |
| [2026-12-19-release-abi-check-never-ran](../issues/2026-12-19-release-abi-check-never-ran.md) | `v0.2.1-rc.1` 的 release 失敗：`abi_check.sh` 沒有執行權限（第一次 patch release）；補上後 0.2.1 對 0.2.0 不相容（lockstep 修正改了 `start_lockstep` 的參數、`BoxNode` 的成員；另有 rclcpp 的 inline 符號） | 已修正（2026-12-19）：加上權限；改為 overload、`Impl` 成員、檔案層級的 mutex；檢查只算 fw 自己的符號。CI 不跑 ABI 檢查，合併前看不到（待討論） |
| [2026-12-20-sim-lockstep-readings-late](../issues/2026-12-20-sim-lockstep-readings-late.md) | 測試 `fw_sim_lockstep` 偶發失敗（fw CI amd64，PR #22 合併後的 `main`）：run `e` 收到的讀值從 1392 ms 開始，整段晚了 138 筆；世界與框沒有回報遺失 | 已修正（2027-01-01）：測試的節點是旁聽者，lockstep 不等它，會漏收開頭的讀值（2026-12-29 本機壓測 run `b` 的第二次出現就是如此；第一次說得通但沒有證據）。見 [2027-01-01-sim-observer-misses-first-messages](../issues/2027-01-01-sim-observer-misses-first-messages.md) |
| [2026-12-21-job-box-crashes-after-eos](../issues/2026-12-21-job-box-crashes-after-eos.md) | 測試 `fw_job` / `fw_job_shm` 偶發失敗：box `front` 印出全部 block EOS 之後被 SIGSEGV 殺掉，job 以非 0 結束 | 原因已找到（2026-12-21）：box 結束時 `node.reset()` 刪除 DDS reader，同時對方 box 離開，Fast DDS 2.6 的 `EDP::unpairWriterProxy` 存取正在刪除的 reader（gdb backtrace 見報告）；本機全套 ctest 約 1/10。先 `rclcpp::shutdown()` 再 `node.reset()` 無效、`_Exit` 會漏 `/dev/shm`（只用 rclcpp 的重現，見報告）。Fast DDS 的已知 bug（#3303），2.14、3.x 已修，上游拒絕 backport 到 2.6.x；官方 demo node 的 `ros2 launch` 按 Ctrl-C 也會崩。預設 RMW 改為 Cyclone DDS（2026-12-21，分支 `feat/default-cyclonedds`） |
| [2026-12-21-other-rmw](../issues/2026-12-21-other-rmw.md) | 換 RMW 的實驗：裝了 Cyclone DDS 時 `fw_scaffold`、`fw_spec_show`／`diff`／`apply` 編譯失敗（測試把 `include/dds/` 加進 `-I`，它的 `features.h` 蓋過系統的）；zenoh 下 QoS 不相容的兩項失敗；Cyclone 很多行程同時啟動時偶爾建立 domain 失敗（實驗用了 domain 102：port 落在暫用範圍） | 測試的 include 路徑已修正（2026-12-21）；zenoh 暫不支援；Cyclone 啟動失敗是實驗自己的 domain 超出 0–101，fw 的測試不受影響 |
| [2026-12-21-sim-mock-start-logged-late](../issues/2026-12-21-sim-mock-start-logged-late.md) | 測試 `fw_sim` 偶發失敗（本機 2 核壓測，Cyclone DDS，第 8 次）：`FAIL: the world started`。mock 世界先送出 `op start` 才寫 `start` 到 log，框已經重新開始、測試讀 log 時還沒有那行 | 已修正（2026-12-21）：先寫 log 再宣告；在兩步之間插入 0.3 s 延遲時，修正前必定失敗、修正後通過 |
| （對 Isaac 實測發現，2026-12-21） | `check_fw_isaac.py` 的 s1 從 85fe765（2026-11-28）起必定失敗：它的圖不綁定任何東西，沒有 sim target，`fw check --target sim` 拒絕。這些階段只在手動對 fw_sim 的 Isaac 世界跑（`docker/isaac_smoke.sh`），ctest 沒有它們，三週沒人發現 | 已修正（2026-12-21，分支 `test/isaac-stages-in-ctest`）：s1 的圖寫 `sim: {}`（[sim.md](../../../fw/docs/concepts/sim.md)，編輯器也這樣留）；s1–s7 對 mock 世界加進 ctest（`fw_isaac_mock.<stage>`，各自的 DDS domain 63–68）。修正前 s1 在 mock 與 Isaac 上都失敗，修正後都通過 |
| [2026-12-21-isaac-s7-last-command-unread](../issues/2026-12-21-isaac-s7-last-command-unread.md) | 測試 `fw_isaac_mock.s7` 偶發失敗（本機 2 核壓測 20 次，Cyclone DDS，第 12 次）：`epoch 1: one command per truth step (... 1 without one, [12.0])`。測試到 12 s 就停止讀取，lockstep 下已送出的最後一個命令還排在 truth 後面 | 已修正（2026-12-21）：s7 停止讀取前先讀到最後一個 epoch 的命令都到了（最後一步除外，最多 5 s）；命令每則扣留 3 次 `spin_once` 時，修正前必定失敗、修正後通過。之後壓測又找到第二個原因：reset 的停止值以框的時鐘蓋時間戳，lockstep 下可能早一步，測試誤切 epoch；改為倒退超過 1 s 才算新 epoch，停止值的時間戳減一步時修正前必定失敗、修正後通過。修正後 `stress.sh 40 -R '^fw_isaac_mock'` 全部通過。框架這一側也已修正（2026-12-21）：停止值的時間戳不早於致動者 activate 以來處理過的最後一筆命令，測試 `the_stop_value_is_not_stamped_before_the_last_command` |
| [2026-12-23-latest-skips-over-shm](../issues/2026-12-23-latest-skips-over-shm.md) | 測試 `ros_boxes_shm` 偶發失敗（未最佳化的建置）：`latest_skips_are_not_loss` 要求送到 `latest` 輸入的 99 筆一定有被跳過的，但共享記憶體由 box 自己的執行緒讀取，讀得比送得快時一筆都不會跳過（`received 100, lost 0`） | 已修正（2026-12-23）：是測試的假設錯；走共享記憶體時只要求沒有遺失。未最佳化的建置 320 次修正前失敗 19 次、修正後全部通過 |
| [2026-12-23-period-timer-looks-by-itself](../issues/2026-12-23-period-timer-looks-by-itself.md) | 測試 `period` 偶發失敗：`settled_after_a_reset_waits_for_the_new_time` 把時鐘撥回 0 但不通知 box，要求 `settled(0)` 為假；計時執行緒可能還有一次先前留下的喚醒，自己看到了新的時間 | 已修正（2026-12-23）：是測試的假設錯，改成檢查 box 的執行緒在那之後有沒有讀過時鐘。1920 次修正前失敗 3 次、修正後全部通過 |
| [2026-12-23-job-tests-share-an-agent](../issues/2026-12-23-job-tests-share-an-agent.md) | 測試 `fw_job_shm` 偶發失敗：和同時在跑的 `fw_job` 共用一個 `fw_agent`、圖檔同名，訂閱到對方快要結束的 box | 已修正（2026-12-23）：每個會啟動 box 的測試都有自己的 `XDG_RUNTIME_DIR`，也就是自己的 `fw_agent` |
| [2026-12-23-cleanup-while-senders-speak](../issues/2026-12-23-cleanup-while-senders-speak.md) | ThreadSanitizer 跑 `ros_eos_fuzz` 時報告：box 清理時清掉輸入清單，資料執行緒還在讀；共享記憶體連線有釋放後使用，關機時可能當掉 | 已修正（2026-12-23）：清單與門鈴都在讀取者拿的鎖下換走。測試 `a_box_is_cleaned_up_while_its_senders_speak` 修正前在 `fw/docker/sanitize.sh thread` 下每次失敗 |
| [2026-12-23-lockstep-reset-holes](../issues/2026-12-23-lockstep-reset-holes.md) | lockstep 的協定用 TLA+ 模型檢查（`fw/docker/check_model.sh`）：reset 有四個洞（輸入整個 epoch 收不到資料、舊的感測器資料算成新的、舊的跨框訊息用在新的 epoch、連續兩次 reset 等滿 10 s），done 有一個競速（讀筆數與確認閒置之間到的訊息，工作還沒執行就算收到） | fw 端已修正（2026-12-23）：reset 帶 `sent`、ready 帶 `links`（`proto_minor` 2），`Container::settled_counts`；測試 `fw_sim_lockstep` 的 run `f`、`boxes`、`sim`、`sim_mock_reset`。`fw_sim` 的世界要跟著改 |
| [2026-12-23-received-counted-after-the-handler](../issues/2026-12-23-received-counted-after-the-handler.md) | 測試 `ros_boxes` 偶發失敗：`large_messages_stream_without_loss` 等處理函式收到最後一筆就讀統計，但交付的執行緒把工作交出去之後才計數，讀到 `received 19, lost 0`（50 ms 後是 20） | 已修正（2026-12-23）：是測試的假設錯，沒有訊息遺失。測試等計數到齊再檢查，另外五個同樣寫法的案例一併改掉 |
| [2026-12-23-eos-fuzz-ticks-before-go](../issues/2026-12-23-eos-fuzz-ticks-before-go.md) | 測試 `ros_eos_fuzz` 高負載下偶發失敗（種子 1012）：`1 messages were lost between the boxes`。週期送出的訊息不等「大家都接好」的旗標，另一個 box 還沒啟用，照設計拒收 | 已修正（2026-12-23）：是測試的假設錯，rc.4 也一樣。`ZTick` 在旗標之前不送 |
| [2026-12-23-isaac-s7-last-step-unanswered](../issues/2026-12-23-isaac-s7-last-step-unanswered.md) | 測試 `fw_isaac_mock.s7` 偶發失敗（0.3.0-rc.7 前的壓測，8 核、8 個並行）：`epoch 0: one command per truth step (... 1 without one, [12.002])`。reset 比最後一步的 truth 早到框，那一步沒有命令；協定允許 | 已修正（2026-12-23）：測試太嚴格，不是框架漏送。每個 epoch 的最後一步可以沒有命令；停止值改以標記辨認。新測試 `fw_isaac_mock.s7_unseen` 每次都製造這個順序，修正前必定失敗 |
| [2026-12-25-pin-lines-gone-after-auto-layout](../issues/2026-12-25-pin-lines-gone-after-auto-layout.md) | 編輯器：群組分頁快速連按 Auto layout，接到接腳的線有時消失，切換 target 才恢復；整張圖上則是 fit view 失效（使用者實測 0.3.0-rc.8） | 已修正（2026-12-25）：外框每次重做都沒帶 `measured`，React Flow 丟掉量到的接腳位置，下一個物件來得太快就不再量。外框改為一併給大小；單元測試未修時必定失敗 |
| [2026-12-27-ingress-lane-counted-after-check](../issues/2026-12-27-ingress-lane-counted-after-check.md) | `IngressLane::post()`／`enter()` 先看 `sources_on` 才計數（不在 `ingress_mu` 下）：deactivate 判為靜止後仍有 ROS 輸入的工作被執行（全庫審查，壓力測試重現） | 已修正（2026-12-27）：先計數再讀 `sources_on`（seq_cst），不收時扣回。測試 `audit_core` 的 `ingress_lane_never_runs_after_deactivate` |
| [2026-12-27-box-configure-failure-order](../issues/2026-12-27-box-configure-failure-order.md) | `BoxNode::on_configure` 失敗時先 `close_remote()` 才停 tap 執行緒：Release SIGSEGV、ASan use-after-free（全庫審查重現） | 已修正（2026-12-27）：先 `box_.cleanup()`。測試 `audit_ros` 的 `box_configure_failure_stops_taps_first` |
| [2026-12-27-agent-connection-closed-race](../issues/2026-12-27-agent-connection-closed-race.md) | `AgentConnection::closed_` 由 worker 與 `fw:agent` 執行緒同時讀寫（TSan 重現） | 已修正（2026-12-27）：佈局不變，改用 `__atomic` 讀寫。測試 `audit_core` 的 `agent_connection_closed_across_threads`（TSan） |
| [2026-12-27-box-stopper-on-destroy](../issues/2026-12-27-box-stopper-on-destroy.md) | `on_error: stop_box` 的停止執行緒被 detach 且捕捉 `this`，與 `~BoxNode()` 同時發生時 `std::terminate`（重現） | 已修正（2026-12-27）：一次一個停止、解構後不再開始、一律 join；解構時先停 box。測試 `audit_ros` 的 `box_stop_box_while_destroyed` |
| [2026-12-27-out-plugin-fd-leak](../issues/2026-12-27-out-plugin-fd-leak.md) | `out://` 的 .mcap 寫入失敗時洩漏檔案描述元（`RLIMIT_FSIZE` 下重現） | 已修正（2026-12-27）：補上解構子，失敗路徑也關閉。測試 `audit_ros` 的 `out_file_closed_after_write_errors` |
| [2026-12-30-best-effort-large-messages-lost-silently](../issues/2026-12-30-best-effort-large-messages-lost-silently.md) | best_effort 的跨框連線傳大訊息（6 MB 影像）：一個 UDP 片段遺失就整則遺失；接收端 socket 緩衝區滿時（例如設了 `MALLOC_TRIM_THRESHOLD_`）一則都收不到，fw 的 `lost` 與 log 什麼也沒有（bench 重現；plain rclcpp 同 QoS 也一樣） | 已修正（2026-12-30）：傳送的框每秒發布流程狀態，接收的框把沒到的計為 `lost`，大部分沒到時警告一次。測試 `ros_boxes` 的 `what_never_arrives_counts_as_lost` |
| [2027-01-02-editor-type-menu-stale](../issues/2027-01-02-editor-type-menu-stale.md) | VS Code 測試 `a menu of types has those of the files as they are when it is opened` 偶發失敗（本機，機器忙時一次）：剛寫好的型別不在 block 編輯器的選單裡 | 已修正（2027-01-03，PR #67）：編輯器的競態，重讀型別時共用了寫檔之前就開始的那次 `fw types`；現在等它結束再重讀一次 |
| [2027-01-01-sim-observer-misses-first-messages](../issues/2027-01-01-sim-observer-misses-first-messages.md) | 測試 `fw_isaac_mock.s7_unseen` 偶發失敗（本機 2 核壓測，10 次中 1 次）：`epoch 0: one command per truth step (... 1 without one, [0.002])`，但世界的 truth 逐步相同，世界有收到那個命令 | 已修正（2027-01-01）：是測試的假設錯，框架沒有漏送。lockstep 不等旁聽者，框開頭的幾則約每 100 次啟動漏收一次（量了 4400 次，世界 0 次）；就算兩端都已配對，Cyclone DDS 仍可能丟掉第一則。s7 先聽到框再請世界重來、比對後兩輪；`fw_sim_lockstep` 的讀值改為 `transient_local`；兩者都刻意晚訂閱，拿掉修正就每次失敗 |
| [2026-12-27-sim-world-getter-race](../issues/2026-12-27-sim-world-getter-race.md) | `SimWorld::world()` 不上鎖交出被 ROS 執行緒改寫的字串；`tsan.supp` 的 `execute_subscription` 規則遮住了 fw 自己 callback 內的競態 | 已修正（2026-12-27）：鎖下複製，新增 `world_json()`；抑制規則縮到 rclcpp 釋放訊息。測試 `audit_ros` 的 `sim_world_read_while_replaced`（TSan） |
| [2026-12-27-viewer-dead-pid-state](../issues/2026-12-27-viewer-dead-pid-state.md) | viewer 留著已結束框的狀態，重新連線時為死掉的 pid 要串流（重現） | 已修正（2026-12-27）：`box_down` 與重新連線時清掉。viewer 單元測試 |
| [2026-12-27-publish-clock-static-race](../issues/2026-12-27-publish-clock-static-race.md) | `BoxNode::publish_clock` 的函式內 `static` 在同一行程的兩個框間競爭（TSan 重現） | 已修正（2026-12-27）：改為 atomic。測試 `audit_ros` 的 `two_replaying_boxes_publish_clock`（TSan） |
| （長測發現，2026-12-06） | `lossless` 重播時 `PERIOD` 取樣的輸出兩次不同：`ekf_nav` 的 `nav_eval` 四次評估的 `ekf.pose` 逐筆皆不同（最後的統計相同）。driver 把時鐘推到下一筆的時間後立即送出該筆，計時器的 tick 與該筆誰先執行是競速 | 已修正（2026-12-06）：`lossless` 的 driver 在時鐘走到 t 後，先等計時器與 group 看過 t、到期的工作做完，才送出 t 的資料（與 lockstep 的 step 同一個判斷 `seen_time`）。測試 `ros_mcap` 的 `lossless_runs_what_is_due_before_the_data`（未修時失敗） |
