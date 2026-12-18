# §6 里程碑：審視、後續工作與 TODO

> fw 框架計畫 · [目錄](README.md)

## 長測（2026-12-06）

範例改版（E0–E5）之後的全面測試，受測的是 68c7140 之後的程式（Linux 容器，8 核、14 GB）：

| 階段 | 內容 | 結果 |
|---|---|---|
| A | `docker/test_all.sh --e2e`：C++ 建置與全部 ctest、編輯器與 viewer 的型別檢查與單元測試、真的 VS Code 中的 e2e | ctest 192/192；單元測試全過；e2e 先是 9 個失敗，原因是 `fw-dev-editor` 映像沒有 doxygen，設定失敗後腳本沿用快取中舊的 `fw_container`（4dc9d4b 改為設定或建置失敗即停止）；重建映像後 e2e 全過 |
| B | 全部 ctest 各跑三次，`-j6` | 576/576 |
| C | `fw pack` 的 .deb 安裝後，`ekf_nav`（`tests/fixtures/ekf_nav`）8 輪：現場 3 分鐘並錄製、線上改參數與復原、熱重載 GPS 設定、呼叫 reset 服務、兩次 `lossless` 評估逐筆比對、一般重播、行為樹追蹤、SIGKILL 後 `fw rec recover`、注入崩潰（結束碼 5、自動重啟）；同時 1 小時的 `bench_memory_soak` | 154/154；每輪兩次評估的軌跡逐筆相同；框的 RSS 每輪約 227–230 MB，不隨輪數增加；記憶體長測 heap −0.1 MB/h、PSS +14 MB/h（R² 0.13），無洩漏 |
| D | `orb_slam3_fw` A5 三次、A6 一次（MH_01_easy、lossless）；`diffbot_fw` 與它一起建置後 `fw check --target sim` | ATE SE3 皆 0.2013 m；A5 每次 230 秒，加速修正後重跑三次每次 120 秒、ATE 不變；B6 ok（4 框、22 blocks） |

長測前與長測中修正的：lockstep 在 reset 後 `PERIOD` 晚一步、第一則跨框訊息在 DDS 配對前遺失、QoS 健康狀態的競速、U1–U3（68c7140）；長測發現 `lossless` 重播時 `PERIOD` 取樣的輸出兩次不同（`ekf_nav` 的 `ekf.pose`），改為時鐘到 t 時先執行到期的 tick 再送出 t 的資料（65a285a），隨後把逐筆 1 ms 的輪詢改為等待變更通知（一次評估由約 44 秒回到約 6 秒）。

## 審視與長測（2026-11-13 進行，已結案 2026-11-14）

M9 結案後對整個框架做了一次審視，並以 `ekf_nav`（4 框 19 block，現為 `fw/examples/ekf_nav/`）做長時間測試。原本分開的審視計畫與長測報告整理於此；由此產生的規則已寫入 §4.3、§4.7、§4.10、§4.11、§5，下面只記範圍、結果與量測數字。尚未處理的項目列在 §8「審視留下的小項」。

### 範圍

- 靜態閱讀：`container.cpp` 的排程、資源、EOS、tap、計時器；`agent.cpp`、`fw_agent.cpp`、`stream_queue.hpp`、`tap_recorder.cpp`、`fw.cpp`、`fw_container.cpp`、`file_watch.cpp`、`data_file.cpp`；viewer 的 `agent_stream.ts`、`live.ts`、`replay.ts`、`bt.ts`、`mcap.ts`
- 沒有深入看的：editor 的 webview（`main.tsx`、`tree.tsx`）；`validate.cpp`、`bt_exec.cpp`、`bt_xml.cpp`、`tf.cpp`、`rec.cpp` 的 prune 只看了相關片段
- 長測：4 小時 38 分，869 項檢查。受測的是修正前的程式，Linux 容器
  - 模擬使用者：`fw new`、建 block、六種故意的錯誤（打錯字、參數鍵錯、參數沒接、簽名錯、tap 型別錯、跨框接錯）、線上改參數、對 `fw launch` 送 SIGHUP 與 SIGKILL
  - 22 輪循環，每輪：重編、`nav_live` 執行 5 分鐘並錄製、線上改參數與復原、熱重載 GPS 設定、呼叫 reset 服務、正常停止、兩次 `lossless` 重播評估並比對、一般重播、匯出行為樹追蹤、執行 30 秒後整組 SIGKILL、`fw rec recover`、再啟動一次
  - 90 分鐘連續執行，每 15 分鐘讓 `mission` 框 abort 一次

### 修正的問題

| 編號 | 問題 | 處置 |
|---|---|---|
| B1 | `fw launch` 收到 SIGHUP 或被 SIGKILL 後，整張圖留在背景繼續執行 | SIGINT、SIGTERM、SIGHUP 一律轉成 SIGINT；Linux 上 `fw launch` 被 SIGKILL 時圖也會停（§5「`fw launch` 的停止」）。`fw_launch` 測試涵蓋三種訊號 |
| B2 | 行程異常結束時，低流量框的錄製檔最後一段全部遺失（mcap 的 chunk 未寫滿就不落盤） | chunk 寫滿 768 KB 或開啟超過 1 秒即收尾（§4.10）。SIGKILL 後救回的筆數：`est` 0 → 約 1445、`mission` 0 → 約 2895（30 秒的資料幾乎全部）；檔案大 1.5%–8% |
| B3 | `lossless` 重播的資料跨框時靜默遺失 | 定案為警告：`lossless` 的 driver 有輸出跨框時於執行期警告；接收框在跨框輸入結束時回報遺失筆數（§4.7）。跨框背壓不做，成本太高 |
| P7–P10 | 四個偶發的測試失敗 | P7、P8、P9 是測試的問題，P10 是 `fw_agent` 閒置離開時的競速，皆已修（§8「可能的 bug」） |
| E1–E6 | agent、viewer、tap 路徑上的效能：緩衝區的 O(k²) 處理、每塊資料重新串接、時間軸的線性搜尋與整個重建、每筆訊息多餘的複製與配置、逐 frame 的 `send()` | 完成，對外行為不變。E1：100 B 的 frame 由 207 MB/s 到 14 GB/s；E2：5 MB 的 frame 由 13 ms 到 0.35 ms；E6：16 MB 的視窗每次更新由約 137 ms 到約 1.7 ms |
| E9 | 任一來源結束後，每個處理函式完成都整框評估 EOS，吞吐量剩 28%–36% | 分兩步改為只評估可能受影響的 block（§4.3「已知成本」）。有來源結束後的吞吐量：串接鏈 98%–99%、融合 block 94%–98%、帶資源 97%–98%、會 call 服務 84%–90% |
| (a)–(e) | E9 過程中發現的五個既有 EOS bug：重啟後不再評估 EOS；資料還在等 latest 時處理函式被當成已完成；重啟失敗而無實例時不結束；受阻的 reply / request 沒有標成可執行；`claim_inner` 與重啟之間的 data race | 已修，規則見 §4.3 |
| (f)–(h) | 把行為樹、plugin、跨框加入隨機圖測試後發現的三個既有問題：worker 等資源時全框鎖死；每次都還有下一筆的 block 佔住 worker；框與框互相有資料往來時跨框 latest 互等 | 已修，各有固定的回歸測試（§4.3） |
| — | 只有 `PERIOD` 的 block 下游接不停也不等待的迴圈（`Repeat(-1)` 等）時互等 | 規則本身的組合，不修；載入時警示 `endless_loop`（§4.3） |

### 只量測、沒有修改的

| 編號 | 量測結果 | 結論 |
|---|---|---|
| E7 | 每次呼叫處理函式配置 6 次（寫入資源時 13 次），耗時 0.4–1.1 µs | 不做：1 kHz 的 block 每秒約 1 ms |
| E8 | 跨框送出時信封多一次複製：1 KB 0.1 µs、64 KB 1.6 µs、1 MB 24 µs、8 MB 398 µs | 有 MB 等級的跨框資料時再做 |
| E10 | 閒置的框每秒醒約 130 次（Linux），CPU 約 0.4% 核 | 不急；電池供電的機器上才需要處理 |

量測以 `bench_hot`（`allocs`、`eos`、`idle`）與 `bench_send` 在 Release 建置下進行。E8 不含 codec 序列化的時間。

### 長測結果

| 項目 | 次數 | 結果 |
|---|---|---|
| 位姿輸出頻率 `/nav/pose` | 83 | 全部約 50 Hz |
| SIGKILL 之後再啟動 | 22 | 全部正常，49.90–50.14 Hz |
| 地圖輸出頻率 | 22 | 全部 0.500 Hz |
| reset 服務、線上改參數與 discard、熱重載 GPS 頻率 | 各 22–23 | 全部成功 |
| 正常停止（結束碼 0、無殘留行程、log 無錯誤） | 22 | 全部通過 |
| `lossless` 重播評估 | 44 | 全部完成，無遺失；每輪的兩次結果完全相同（更新次數、GPS 次數、最後位置到小數第 9 位） |
| 錄製檔狀態、備份輪替、store 檔完整 | 各 22 | 全部通過 |
| 六種故意的錯誤 | 各 1 | 都被擋下並給出訊息 |
| `fw launch` 收到 SIGHUP、SIGKILL | 各 1 | 失敗（B1，修正前的程式） |
| SIGKILL 後 `fw rec recover` | 22 | 成功，但低流量的框救回 0 筆（B2，修正前的程式） |

- 90 分鐘連續執行：`mission` 框 abort 6 次，每次都在 2 秒後重啟並回到 active；結束時 `fw launch` 的結束碼為 5，符合預期
- 資源（90 分鐘，開始 → 結束）：

  | 框 | RSS | 斜率 | 執行緒 | fd |
  |---|---|---|---|---|
  | `est` | 34.8 → 38.1 MB | +0.5 MB/h | 29 → 30 | 36 → 36 |
  | `io` | 32.6 → 29.9 MB | +0.2 MB/h | 24 → 24 | 31 → 31 |
  | `mission` | 31.6 → 35.5 MB | +5.2 MB/h | 26 → 26 | 35 → 35 |
  | `sense` | 31.8 → 28.8 MB | +0.3 MB/h | 29 → 29 | 33 → 33 |

  沒有看到洩漏。`mission` 的斜率包含 6 次重啟後各自的暖機，要確認它本身沒有成長需要一次不注入崩潰的長跑（§8）。`fw_agent` 全程 4.3 MB、1 條執行緒
- 11:37–13:28（循環 6–17）測試主機另有約 6.5 核的負載，檢查仍全數通過，但這段時間的時序數字不能視為正常條件下的結果
- 原始資料存於當時的暫存目錄，未納入版本控制

### 修正後的驗證

| 套件 | 結果 |
|---|---|
| macOS 全套 ctest、TSan 全套 | 109/109、109/109 |
| Linux（fwdev）全套 ctest | 132/132 |
| viewer：型別檢查、單元測試、VS Code suite | 通過 |
| 隨機圖測試 `eos_fuzz`、`ros_eos_fuzz`，搭配 `FW_EOS_CHECK` | 通過（§4.3「驗證工具」） |

## 程式碼審視（2026-11-16）

對整個專案做了一次程式碼審視，順序為風格一致性、品質、潛在的 bug、可維護性、可擴充性、可讀性。前提是功能與架構不動，除非有嚴重問題；結果沒有任何規則或對外行為的改變，由此補上的規則在 §0.5（錯誤回報的慣例）、§4.8（inotify 加不進時改輪詢）、§4.11（frame 長度的檢查、連線執行緒接住例外）。

| 編號 | 內容 | 結果 |
|---|---|---|
| — | 框端 `AgentLink`：解析訊息的例外穿出連線執行緒，行程框因此結束；`propose()` 解鎖後以裸指標送出，與重連競速；解構時 `stop` 沒有在鎖內設定，關閉可能多等 1 秒 | 已修（§4.11） |
| — | editor 的 `AgentClient.close()` 沒有清掉等待中的請求，重開後回覆錯位一格，`subscribe` 等不到 | 已修：關閉時以錯誤結束 |
| — | `GraphSpec::tap` 的初始化在每個編譯單元觸發 `-Wmissing-field-initializers`；5 個檔缺 namespace 結尾的註解；幾個沒用到的變數與 `Channel::line` | 已修 |
| S1 | 沒有任何格式化工具的設定 | 新增 `fw/.editorconfig`（縮排、換行、檔尾）；不加 `.clang-format`：試過的設定都會改動 212 個檔中的 133 個 |
| S2 | `#include` 的順序 | 33 個檔改為「標準函式庫依字母 → `check.hpp` → `fw/...` → 同資料夾」 |
| S3 | CLI 錯誤訊息的前綴有好幾種 | 不改：是兩類刻意不同的寫法（`error:` / `warning:` / `note:` 是對使用者內容的診斷，`fw <子指令>:` 是指令本身失敗：用法、I/O） |
| S4 | editor 用 `private`、viewer 用 `#field` | 不改：viewer 的私有欄位與公開的存取函式同名，改了會衝突 |
| S5 | 5 處沒有 `class` 的 `enum` | 4 處改為 `enum class`（`SyncStep::Kind`、`Event::Kind`、`XmlParam::Kind`、`CallRecord::State`）；`sensor.hpp` 的那個是位元旗標，維持原狀 |
| S6 | `bt::Status` 的列舉值是大寫 | 不改：跟隨 BT.CPP |
| Q1 | 重複而且行為不同的輔助函式：`read_text` 4 份、原子寫檔 3 份、JSON 字串跳脫 2 份、`joined` 3 份等 | 文字類的移到 `fw/src/text.hpp`（共取代 13 處）；原子寫檔合併為 `data::atomic_write`（建立資料夾、寫 `<路徑>.partial`、fsync、改名、失敗時刪掉暫存檔、fsync 資料夾），`pending.cpp` 與 `ros/fs_writers.cpp` 的 `write_atomic` 只是呼叫它並把原因轉成例外 |
| Q2 | `files_dirty` 與 `AgentLink::files_changed()` 只寫不讀 | 移除 |
| Q3 | 錯誤回報的寫法有三種 | 定出 §0.5 的慣例；`abi_compatible(tag, &why)` 改為 `abi_mismatch(tag)`、`recording` 的 `session()` 改為回傳原因 |
| B1 | `fw params commit` 寫參數檔時不 fsync，斷電可能留下空檔 | 已修：改走 `data::atomic_write`（Q1） |
| B2 | inotify 加不進資料夾時，該檔案無聲地失去熱更新 | 已修（§4.8）。原先擔心的「不含資料夾的相對路徑」不會發生：呼叫端一律傳 `<專案根目錄>/...` |
| B3 | 沒有 `XDG_RUNTIME_DIR` 時用的 `/tmp/fw-<uid>` 不檢查擁有者 | 決定先不改（多人共用的機器才有風險） |
| B4 | 長度欄位不合理的 frame 會讓連線卡住，緩衝累積到 16 MiB 才斷線 | 已修（§4.11） |
| B5 | `std::sto*` 遇到過長的數字會丟例外（`fw rec` 的時間參數、備份檔名等 5 處） | 決定不改：要刻意的輸入才會發生 |
| B6 | `fw launch` 的子行程 pid 由訊號處理函式讀取，卻不是 atomic | 改為 `std::atomic<pid_t>`，與 `fw_container` 一致 |
| M1 | `container.cpp` 約 6400 行 | 不拆：拆成 `.inl` 會讓約 200 個成員函式離開 GitNexus 的索引（§0.6）。2026-11-30 改：refactor 計畫第 5 階段拆成 `container_core.hpp` 與 `container_*.cpp`，`.cpp` 在索引內 |
| M2 | `fw_agent` 的訊息欄位在 C++、editor、viewer 三處各寫一次，改一邊時另外兩邊不會報錯 | 不改原始碼的結構，改以測試檢查：`fw/tests/fixtures/agent_messages.json` 記下實際送出的欄位，C++ 的 `agent` 測試與 editor、viewer 的單元測試各自與它比對（§0.4）。`fw_agent` 的 `handle()` 另改為查表分派（19 個 op） |
| M3 | Python 測試腳本只有一支有 shebang；`docs/tours/` 有 4 支 `.sh` 沒有 `set -e` | 拿掉那一個 shebang（都以 `python3 <檔>` 執行）；4 支補上 `set -e` |

驗證：macOS 110/110、macOS TSan 110/110、Linux（fwdev）134/134；editor 單元 114/114、VS Code suite 80/80；viewer 單元 19/19、VS Code suite 8/8；Linux 端對端（`test_editor.sh --all`）通過。editor 的 VS Code suite 有一個案例在審視之前就會失敗（期待骨架裡的 `ctx.sleep_for`，而 `e7763bb` 之後骨架寫的是 `ctx.sleep_period`），一併改了測試的期望值。

同日的第二輪審視（只讀程式碼、之後才對照本文件，看哪些寫法沒有說明就看不懂）：資源在 claim 時取鎖、健康狀態的不可變快照、2 ms 的短逾時、增量的 EOS 評估、plugin 與資源都展開成 block、跨框信封、自己實作的行為樹執行器、每框兩個行程、常駐的 `fw_agent`、編輯器的輪詢與以檔案追讀輸出，在本文件都有理由而且成立。由此改了三處：替身執行緒不計入執行緒預算的檢查（§4.3）、由 `fw launch` 啟動的框只印自己的警示（§8 U1）、§4.13 補上不嵌入 BT.CPP 的理由。沒有逐行讀的：`validate.cpp`、`bt_exec.cpp`、`tree_check.cpp`、`bt_xml.cpp`、`rec.cpp` 與兩個 webview。另外看到而沒有處理的：driver 的執行緒結束後行程執行緒數少一，之後某個 block 多開一條未宣告的執行緒不會被執行期檢查發現。

留下沒有處理的：`-Wmissing-field-initializers` 的警告；框端 `agent.cpp` 的 `handle()` 仍是一串 `if`；範例專案中 `algorithms/Ekf/`、`algorithms/Chaos/` 在 git 索引裡原本是小寫（macOS 上察覺不到，Linux 上取出後與教學及 `fw/docs/tours/code.py` 的路徑不符），已於同日更正。

## 同機快速連線（2026-11-18 起，branch `perf/shm-link`）

設計見 §4.3「同機快速連線」。緣由：2026-11-17 與不用框架的對照實作比 CPU，fw 四框比四行程多約 24%，全部放進一個框（對照實作也改成 component 同一行程、開 intra-process）則 fw 少約 25%（Mac VM：fw 7.75%、對照 10.3%）。差在跨框訊息本身，一筆的成本是框內連線的上百倍；只把 sense 併進 est 就省 31%，但會失去框的隔離。兩行程的 microbenchmark（ring + futex 對 rclcpp / Fast DDS）證實同機 ring 一筆約為 DDS 的 1/4。

- S1（完成）：`src/ros/shm_ring.{hpp,cpp}`，Linux 限定。`tests/test_shm_ring.cpp`（`shm_ring`，13 個 case）：順序、寫滿留最新、latest 與 volatile 的起點、搬到較大格子（含連搬兩次而接收端落後）、兩個讀取端、拆離、陌生的讀取端、doorbell 不漏喚醒（2 萬筆）、讀到一半被覆寫、另一個行程寫、清理
- S2（完成）：BoxNode（flow 帶 ring、shm 收件執行緒、latest 與 job 的對應、profile 不一致的 health、`links_attached()`）；`link` 與 `--profile` 經圖、`fw launch`、launch 檔、`fw_container`、`fw check`；`fw_container` 外層清理；載入時檢查（框內 / 呼叫 / URI 上的 `link`，共用一個訂閱的連線 `link` 不同）
- S3（完成）：`docs/concepts/boxes-ros.md`「同機快速連線」，參考的圖描述檔、指令、錯誤、已知限制
- S4：測試完成。ctest 的 `ros_boxes_shm`、`ros_eos_fuzz_shm`、`fw_container_shm`、`fw_supervise_shm`、`fw_launch_shm`、`fw_job_shm` 以 `FW_TEST_PROFILE=prod` 跑同一套（測試自己的原始 DDS 送出端的兩個 case 固定 dev）；新增 `cross_box_link`（boxes）、`edge_link`（graph_file）、`prod_sends_over_the_ring_only` 與 `boxes_of_different_profiles_are_an_error`（ros_boxes）。Linux fwdev 141/141、macOS 110/110、TSan 110/110；`ros_eos_fuzz` 兩種 profile 各 400 張圖、`ros_boxes_shm` 重複 3 次皆過，`/dev/shm` 無殘留。`ekf_nav`（四框不變，Mac VM，兩輪交替，各 60 s，單核 %）：無 tap 的 dev 17.4 / 17.1、prod 11.1 / 11.4（−35%）；有 tap（`nav_live`）dev 19.1 / 18.6、prod 13.4 / 13.4（−29%）；對照實作（四行程）14.2 / 13.7。prod 的四框比不用框架的四行程少約 19%，dev 與改動前（17.6 / 17.2）相同。穩定性（2026-11-18）：Linux 全套連跑 3 輪；每個核心一條忙迴圈下，`*_shm`、`shm_ring`、`ros_boxes`、`ros_eos_fuzz` 連跑 5 輪、`shm_ring` 再 30 輪，皆過。滿載時抓到 `shm_ring` 的測試本身有缺陷（不是 ring）：`a_writer_in_another_process` 的 ring 深度 64、寫 1000 筆，讀取端被追過而照設計略過幾筆後，等不到的那幾筆讓它永遠睡著；`the_doorbell_wakes_a_sleeping_reader` 也一樣。兩者改為深度不小於筆數（只有真的漏喚醒才會卡），子行程結束時再敲一次 doorbell，等待上限放寬為 20 s
- 驗證後併回 `perf/ros-ingress-on-workers`

## 樹的 EOS 狀態機（2026-11-20，已結案，已在 `main`）

緣由：使用者回報（`docs/plans/issues/2026-11-20-tree-eos-reader-hang.md`）`mode: job` 下，行為樹以 `read` 使用資源 R、經 `trigger` 送資料給寫入 R 的 block 時，框永遠不結束，`fw check` 卻回報 ok。原因是執行期的樹要等它讀的 R 結束才結束輸出，而 R 等寫入者、寫入者等樹的輸出，形成循環；靜態的 R6 等待圖則讓輸出只等 tick handler，兩個模型不一致。

規則寫在 §4.13「實作規則」的 EOS 補定。步驟與測試在 `docs/plans/2026-11-20-gitnexus-plan-tree-eos-state-machine.md`：

- S1（`b6c2f78`）：`fw/src/tree_eos.hpp` 的 `tree_halt_outputs`，validate 與 container 共用
- S3（`fd2c230`）：container 的樹 EOS 狀態機；`test_behavior.cpp` 的 T1–T4（含報告中的三張圖）
- S2（`bc71590`）：R6 等待圖加入 `<block> (halts)` 節點
- S4（`3394c9a`）：`FW_EOS_CHECK` 下輸出結束後再送出即 abort
- S5（`09ed0c9`、`04512ad`）：`fw/docs/concepts/behavior-tree.md`「EOS 之後」、`recording.md` 的 job 模式

延後：非樹的 block 也改成同一種「狀態機加摘要」的介面。

## TODO：effector（致動器）
- [x] 2026-11-25 effector 與 group（[計畫](../2026-11-25-plan-effector-and-group.md)）；2026-11-26 由 device 與致動者取代（§4.7、[計畫](../2026-11-26-plan-device.md)）：device 讀回授、寫命令，致動者是有 `SAFE_STOP` 的 algorithm

## 待查：group 錯過週期，致動者的 watchdog 因此觸發（2026-11-26 觀察）

以 `s11b` 腳本重拍第 11 步截圖時，同一張圖（`nav.graph.yaml`，`drive_loop` 為 10ms，成員 `wheels`、`speed`、`motors`；`motors` 的 `WATCHDOG("cmd", 50ms)`）執行約 23 秒，三次的結果如下：

| 次 | 週期數 | 錯過的週期 | 起始延遲 p95 / max | 超過 `jitter_warn` | 執行時間 mean / max | `motors` 的 watchdog |
|---|---|---|---|---|---|---|
| 1 | 2294 | **6** | 1.7 ms / 28.6 ms | 289 | 114.7 µs / 3.7 ms | **觸發 1 次**（`safe stops: watchdog 1`） |
| 2 | 2299 | 0 | 2.4 ms / 9.3 ms | 783 | 116.2 µs / 3.2 ms | 0 |
| 3 | 2297 | 3 | 2.4 ms / 14.6 ms | 2024 | 132.1 µs / 5.7 ms | 0 |

- 環境：macOS 上的 Docker Desktop（arm64），dev container，`rt_priority` 為一般排程、`cpu` 不指定、`cores: 10`；同時執行 VS Code 與 Playwright。第 1 次在基底映像重建、容器剛建好之後，負載最高。
- 執行時間的最大值只有數毫秒，錯過週期應是執行緒被延遲喚醒，而不是成員執行太久。`group_loop` 不補做錯過的週期（`container.cpp` 的 `missed`），所以一次超過 50ms 的停頓會使 `cmd` 超過 50ms 沒有新值。watchdog 由 timer 執行緒依 ROS 時鐘檢查（`check_watchdogs`），因此觸發 `SAFE_STOP(watchdog)`；這是 watchdog 的設計用途，第 1 次的觸發與 6 個錯過的週期相符，第 3 次錯過 3 個週期（約 30ms）未觸發也相符。
- 起始延遲的最大值（28.6ms）小於錯過 6 個週期所需的停頓，推測跳過週期之後的那次延遲是相對於調整後的時點計算的，停頓本身沒有反映在 `late start` 裡。

待查：
- [x] 在 Linux 主機（非 Docker Desktop）以相同的圖長時間執行，確認錯過週期是否只出現在 VM 上；並試 `rt_priority` 與 `cpu`。
  - 2026-11-26 結果：Linux 主機（16 核）的 Docker，只跑 `drive` 框（`fw_container --box drive`），每次約 30 秒、3000 週期，`group_loop` 與 `check_watchdogs` 加上暫時的記錄（未提交）。不是 VM 才有，而是 CPU 滿載時一般排程才有；`rt_priority` 完全消除：

    | 負載（16 核） | 排程 | 錯過的週期 | 起始延遲 max | watchdog |
    |---|---|---|---|---|
    | 無 | 一般 | 0 | 1.1 ms | 0 |
    | 8 個忙迴圈 | 一般 | 0 | 0.07 ms | 0 |
    | 16 個忙迴圈 | 一般 | 0 | 8.6 ms | 0 |
    | 32 個忙迴圈 | 一般 | **6** | 43.6 ms | **觸發 1 次**（`cmd` 間隔 50.07 ms） |
    | 32 個忙迴圈 | `rt_priority: 80` | 0 | 0.015 ms | 0 |
    | 32 個忙迴圈 | `rt_priority: 80`、`cpu: 3` | 0 | 0.010 ms | 0 |

    32 個忙迴圈時的 watchdog：一次 43.6 ms 的晚喚醒，加上前一週期的 10 ms，`cmd` 間隔 50.07 ms，超過 50 ms；這次停頓有記在起始延遲裡。Docker Desktop 的 vCPU 被主機搶走時，VM 內的 `rt_priority` 幫不上忙，未在 Mac 上驗證。
- [x] 確認 `late start` 是否漏記造成跳過週期的那次停頓；若是，詳情面板應另外顯示最長的停頓，否則看不出錯過週期的原因。
  - 2026-11-26 結果：**有兩段會漏記**，滿載時實測各漏 5–6 ms：
    1. 讀時鐘（`now_ros`）之後、`t0` 之前（`lk.unlock()`）：停頓既不算起始延遲，也不算執行時間；`run_cycle` 拿到的 stamp 也是停頓前的時間。
    2. 算完執行時間（`took`）之後、讀 `after` 之前：停頓會使週期被跳過，但下一週期的延遲是相對於跳過後的 `next` 計算，所以看不到。
  - 一個「錯過的週期」計數是整次執行的累計，可能來自多次較短的停頓（例：三次 20–28 ms 各跳 2 個），所以「錯過 6 個但起始延遲 max 只有 28.6 ms」本身不矛盾；但 Mac 第 1 次 watchdog 觸發（`cmd` 間隔 > 50 ms，起始延遲 max 28.6 ms、執行時間 max 3.7 ms）至少有約 10 ms 落在上述兩段。
  - 已修正（2026-11-26）：起始延遲改在 unlock 之後讀時鐘（同時作為 `run_cycle` 的 stamp）；group 另記 `longest_gap`（兩次週期開始之間的最長間隔，ROS 時鐘），統計與詳情面板顯示它，與 watchdog 的時間直接可比。
- [x] 文件（`concepts/device.md` 的 watchdog、教學第 11 步）是否要建議 watchdog 至少為 group 週期的數倍，並說明在非即時環境中偶爾觸發屬預期行為。
  - 2026-11-26：`concepts/device.md` 的 Watchdog（至少 group 週期的 5 倍、比對最長間隔、偶爾觸發屬預期、`rt_priority`）、`concepts/control-loop.md` 的抖動與超時（四項量測、滿載實測、VM 的限制）、教學第 11 步，中英文皆改。

## TODO：在 Mac 上做（2026-11-26，`cdf6eca` 之後）
- [x] 重拍 `ui-run-group`（`fw/docs/tours` 的 `s11b`）：group 詳情面板多了一行 `longest gap between cycles`（`cdf6eca`），現在的截圖沒有它。`ui-wizard-watchdog`、`ui-run-estop` 不受影響，不必重拍。
  - 2026-11-26：已重拍（基底映像以 `cdf6eca` 重建、dev container 重建），截圖顯示 `longest gap between cycles: 29.0 ms`。
- [x] 在 Docker Desktop 上驗證 VM 的停頓：跑 s11b（或只跑 `drive` 框）數次，記下錯過的週期、起始延遲 max、`longest gap` 與 `motors` 的 watchdog 次數；watchdog 觸發時，`longest gap` 應超過 50ms（若沒有，表示還有漏記的停頓）。
- [x] 同上，給 `drive_loop` 加 `rt_priority: 80` 再跑（dev container 已有 `--cap-add=SYS_NICE`、`--ulimit=rtprio=99`），確認 VM 裡的 `rt_priority` 能否消除錯過的週期；結果補進 `concepts/control-loop.md` 的「抖動與超時」（目前寫「`rt_priority` 無法排除」vCPU 被主機暫停的停頓，是推論）。
  - 2026-11-26 結果：Mac（Docker Desktop，arm64，VM 8 vCPU，核心 `6.12.76-linuxkit`），整張 `nav.graph.yaml`（5 框）經編輯器 Run，同時執行 VS Code 與 Playwright；數字讀自詳情面板（暫時的 Playwright 腳本，未提交）。

    | 排程 | 時間 | 週期數 | 錯過的週期 | 起始延遲 max | 最長間隔 | `motors` 的 watchdog |
    |---|---|---|---|---|---|---|
    | 一般 | 60 s | 6499 | 1 | 17.3 ms | 26.7 ms | 0 |
    | 一般 | 60 s | 6499 | 3 | 15.9 ms | 25.3 ms | 0 |
    | 一般 | 60 s | 6493 | 6 | 19.4 ms | 28.3 ms | 0 |
    | 一般（`ui-run-group` 那次） | 23 s | 2295 | 4 | 10.9 ms | 29.0 ms | 0 |
    | `rt_priority: 80` | 60 s | 6494 | 6 | 23.0 ms | 32.6 ms | 0 |
    | `rt_priority: 80` | 60 s | 6497 | 3 | 18.4 ms | 26.6 ms | 0 |
    | `rt_priority: 80` | 60 s | 6484 | **17** | 72.8 ms | **82.6 ms** | **0** |
    | `rt_priority: 80` | 40 s | 4500 | 0 | 9.3 ms | 17.7 ms | 0 |

    - `rt_priority` 確實生效：執行中 `ps -eLo cls,rtprio` 顯示一條 `fw_container` 執行緒為 `FF 80`；容器內 `chrt -f 80` 也可用。但錯過的週期與最長間隔沒有改善（一般 1–6 個、25–29 ms；`rt_priority: 80` 0–17 個、18–83 ms）。與 Linux 主機上 `rt_priority` 完全消除不同，符合「主機暫停 vCPU，VM 內的優先權無效」；`control-loop.md` 已改為實測。
    - 最長間隔都至少約為起始延遲 max 加一個週期（例：17.3 → 26.7、72.8 → 82.6），沒有看到漏記的跡象。
- [x] **新的待查**：上表最後第二列，最長間隔 82.6 ms 超過 `motors` 的 watchdog（50 ms），watchdog 卻**沒有觸發**，與 `concepts/device.md`「最長間隔超過 watchdog 的時間，watchdog 就會觸發」不符。可能的原因（皆未驗證）：
  1. 這次停頓發生在第一筆 `cmd` 之前（watchdog 從第一筆命令起算），例如啟動時其他框 configure 的期間。
  2. 停頓是整個 VM 被暫停：timer 執行緒（`check_watchdogs`）也一起停住；恢復後 SCHED_FIFO 的 group 執行緒先執行並送出新的 `cmd`，timer 檢查時間隔已更新。
  - 查法：在 `group_loop` 記下最長間隔發生的時間，與第一筆 `cmd` 的時間比較；或在 Linux 上以 `SIGSTOP`／`SIGCONT` 暫停整個 `fw_container` 程序 100 ms，看 watchdog 是否觸發。若 2 成立，`device.md` 宜改為「可能觸發」，並說明整個程序（或 VM）被暫停時 watchdog 看不到停頓。
  - 2026-11-26 Linux 主機（16 核）的結果：只跑 `drive` 框，對執行 group 的子程序（`fw_container` 會 fork 一個受監督的子程序，訊號要送給它）`SIGSTOP` 100 ms、`SIGCONT`，間隔 1.2 s，共 10 次：

    | 排程 | watchdog 觸發 | 起始延遲警示 |
    |---|---|---|
    | 一般 | 10 / 10 | 10（97–99 ms） |
    | `rt_priority: 80` | **9 / 10** | 10（98–100 ms） |

    - 1 不太可能：`longest_gap` 從第二個週期才開始記，第一個週期就送出 `cmd`，watchdog 已經開始計時。
    - 2 的競爭確實存在：整個程序恢復時，timer 執行緒與 group 執行緒同時醒來；group 先送出新的 `cmd` 時，timer 看到的間隔已經更新，就不觸發。Linux 主機有多核，兩者多半平行執行，所以幾乎都觸發；VM 的 vCPU 少、SCHED_FIFO 的 group 先跑的機會較大，符合 Mac 上那次（`rt_priority: 80`，82.6 ms 沒有觸發）。
  - 已修正（2026-11-26）：這是 bug，觸發與否取決於兩條執行緒誰先執行。命令到達時（`deliver`）也檢查間隔：超過 watchdog 的時間、且 timer 還沒觸發時，在這裡觸發（計入 `watchdog_trips`、健康狀態 degraded），`SAFE_STOP(watchdog)` 先於這筆命令執行，與 timer 先觸發的結果相同。重做上面的暫停實驗：一般 10 / 10、`rt_priority: 80` **10 / 10**。測試：`test_device` 的 `a_command_after_a_gap_the_timer_missed_trips_the_watchdog_first`（ROS 時鐘跳 600 ms，timer 依實際時間還沒醒）。

## 已修正：行程執行緒數的檢查多算一條（2026-12-16、2026-12-18）
- 現象：`threads` 在 CI 的 2 核心 arm64 上偶發失敗，兩種：`a_stand_in_is_not_a_thread_over_the_budget` 誤報 `exceeds its thread budget: 1 thread(s) more …, 0 declared`（本機 `--cpus 1` 約每 100 次一次）；`process_check_catches_later_threads` 的基準多一條，之後 `current - baseline` 一直是 2 而不是 3。
- 原因有二，都是執行緒結束的那一刻計數與實際不一致：
  1. Linux 的 `/proc/self/status` `Threads:` 在 `join()` 回傳後還會短暫算進剛結束的執行緒（kernel 稍後才釋放）。實測：建一條空執行緒、`join` 後立刻讀，2 萬次中 907–1571 次多一條（`--cpus 1`、`--cpus 2`）。activate 後的基準落在這時就永遠多一條。
  2. 替身在結束前自己先減計數，檢查落在其中時多算一條（§4.3 2026-11-16 補定已記下這段空檔）。
- 修正：`internal::process_threads()` 在 Linux 逐一讀 `/proc/self/task/<tid>/stat`，略過 `PF_EXITING`（`do_exit` 一開始就設，早於 `join` 返回）或 Z/X 狀態的；同樣的實驗 0/20000。替身改為 join 之後才減計數（`WorkerPool::reap_stand_ins`，`stand_ins()` 先回收），`check_threads()` 先讀行程執行緒數、再讀替身數，期間的變化只會少算。暫時的「連續兩次檢查都超過才警示」（`a342c42`）已拿掉。
- 驗證：`threads` `--repeat until-fail:200` 在 `--cpus 1`、`--cpus 0.5` 都通過（修正前 `--cpus 0.5` 約 60 次一次失敗）；完整 193 項通過。
- **仍偶發（2026-12-17）**：之後 CI 上 `a_stand_in_is_not_a_thread_over_the_budget` 又失敗兩次（arm64 job 153397938239、amd64 job 154077796425；`logs.count("exceeds its thread budget") == 0` 不成立）。上面「期間的變化只會少算」不對：替身在兩次讀取之間結束時，先被算進行程執行緒數，讀替身數時又已被 `stand_ins()` 回收而不扣，多算一條；測試的兩個寫入者的替身幾乎同時結束，就多兩條，超過預算。
- 修正（2026-12-18）：`WorkerPool` 記替身的開始數與 join 數（`stand_ins_started_` 在替身的執行緒建立前就加、`stand_ins_joined_`）。`check_threads()` 改用 `WorkerPool::without_stand_ins(process_threads)`：讀之前回收並記下 join 數，讀之後取開始數，扣掉兩者之差，即讀取期間任一時刻活著的替身都不算；期間開始或結束的只會少算。`stand_ins()` 拿掉。
- 驗證：新測試 `a_stand_in_that_leaves_while_the_threads_are_read_is_left_out` 讓替身恰好在讀取期間結束，舊的順序失敗、新的通過；`--cpus 2` 單跑 `a_stand_in_is_not_a_thread_over_the_budget` 1000 次，舊 14 次失敗、新 0 次；完整 193 項通過。
- [ ] macOS：`task_threads` 是否也含正在結束的執行緒尚未查證（在 Mac 上做，見上方）。

## TODO：編輯器的參數修改表單
- [ ] 依 manifest 的 `FW_PARAMS` schema 在編輯器產生參數表單（§4.8）；M6 只有未儲存變更面板，改值用 `fw params set`

## TODO：GPU 資源預算
- [ ] 比照 `THREADS`，block 可宣告 GPU 使用（裝置、記憶體上限、stream 數）；行程框載入時檢查總量，超出時警示

## TODO：多機
- [ ] 行程框指定 `host:`，各機分別啟動所屬行程框（M6 起 agent 不開行程，啟動方式隨多機設計再定）

## TODO：批次處理（事後加入成本低，不影響既有 API）
- [ ] `fw::Stream<T>&` 輸出：一次呼叫輸出多筆，返回後依序送出，每筆繼承時間戳記
- [ ] 信封 `batch{id, index, count}`：由 `Stream` 產生，經一進一出的 block 自動繼承；跨框時由 fw 信封攜帶（`fw_msgs/msg/Envelope` 加欄位）
- [ ] 內建 `Collect` block：收齊同一 batch 的 count 筆後輸出；需有逾時或錯誤傳遞，避免資料遺失時永久等待
