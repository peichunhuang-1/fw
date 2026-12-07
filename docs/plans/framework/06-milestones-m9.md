# M9：行為樹的回放與 tap 內容的檢視（已結案 2026-11-12）

> fw 框架計畫 · [目錄](README.md)

設計定案 2026-11-11；S0–S4 完成於同日，S5、S6 完成於 2026-11-12。

原為 TODO「行為樹的回放與整體可視化」，並承接 §8「編輯器內的資料可視化」中 tap 檢視的部分。

## 評估（2026-11-11）

- 已有：`BtTrace`（每 tick 一筆，只記狀態有變的節點）、`BtTreeInfo`（每次 activate 一筆：索引 → 實例路徑、種類、parent、樹檔 sha256），與 key tap 一同錄進 mcap（`ros2msg` + `cdr`，zstd）
- 缺口：
  1. 只記變化：任意時刻的狀態要從最近的 `BtTreeInfo`（全 IDLE）一路套上來；執行中才打開 trace tap、或 tap 佇列丟過資料時，變化鏈接不上
  2. G3「本輪有被 tick」重現不了：被 tick 後仍回 RUNNING 的節點不在 trace 裡
  3. trace 沒有即時通道：tap 只到 ROS topic 與 mcap，extension host（Node）收不到 topic，只連得到 agent
  4. 鍵的值不在 trace 裡，只能從 key tap 的 channel 取
  5. 大圖統計（`BoxStats`）沒有錄進 mcap，大圖無法回放
- 外部工具：Foxglove 新版官方 binary 含閉源功能；開源的 v1 由 Lichtblick（MPL-2.0）延續。兩者都能直接開我們的 mcap、經使用者自行執行的 foxglove_bridge 看即時 topic（框架仍不開網路埠），但都沒有行為樹面板。TS 端讀 mcap 的 `@mcap/core`、`@mcap/browser`（MIT）、`@mcap/support`（壓縮）可用（S0-2 改為不依賴 `@mcap/support`，見 V3）；rosmsg 解碼套件 `@foxglove/rosmsg`、`@foxglove/rosmsg2-serialization`、`@foxglove/cdr` 亦為 MIT（S0 確認）

## 定案（2026-11-11）

1. **範圍**：只做行為樹回放與 tap 內容的檢視；gRPC / WebSocket adapter 與自訂 IDL 留在 §8
2. **行為樹回放放在我們自己的 viewer**（不做 Foxglove 面板，之後需要再另做成 Foxglove extension）。另立開發標準「**錄製檔自足**」：只拿 mcap，不靠專案、不靠 extension 也能完整解讀（要記錄哪些內容見下方待決 D）
3. **tap 檢視 = V1 + V2**：V1 文件說明用 Foxglove / Lichtblick 開 mcap、接 foxglove_bridge；V2 在 VS Code 內做少量面板：數值欄位曲線、訊息樹、影像，3D 只做基礎點雲。這部分盡量與既有專案隔離，自成獨立的一包（形式見待決 V）
4. **資料來源**：先做錄下的 mcap（離線）；即時歷史經 agent 傳到編輯器（tap 的新目的地，見待決 L），同樣要有定期快照
5. **跳轉靠記錄端的 checkpoint**（不在 viewer 端自己算關鍵幀）；設計見待決 C
6. **`BtTrace` 新增 `uint32[] ticked`**（本 tick 被 tick 的節點），回放的實色與即時顯示（G3）同義。只新增欄位、不改既有欄位的意義；注意訊息型別的 hash 會變（新舊版本的 ROS 訂閱者不相容），舊 mcap 帶著自己的 schema，viewer 讀不到 `ticked` 時改以「本輪有變化」顯示並註明
7. **樹檔對不上**：sha256 相同時在原本的樹分頁以唯讀的回放模式顯示（SubTree 照 G2 可開啟 `nav/approach`）；若待決 D1（樹檔存成 mcap attachment）定案，回放一律用錄製檔內的樹檔，不再有對不上的情況；不依名稱硬對
8. **時間軸**：橫軸為 `BtTrace.stamp`（tick 的 ROS 時鐘，重播時即模擬時間）；逐 tick 前後步進、跳到選取節點的下一次變化、跳到下一次 root 完成（需錄了 `status` 輸出的 tap，否則該按鈕停用）、播放 / 暫停 / 速度；每次 activate 為一段，段落間標出斷點
9. **多個 block、多個檔案**：一次回放可開多個 mcap（同 §4.7 `file: [a, b]`）；每個 behavior block 一條時間軸，所有回放面板共用一個時間游標（由 viewer 持有）
10. **資料視圖的鍵**：有錄 key tap 就顯示當時的值，沒有則顯示「未錄製」；大圖統計不回放（限制，見待決 D5）
11. **CLI**：`fw bt trace <mcap> [--block <名稱>] [--at <時間>]` 以文字輸出某時刻的狀態，供沒有編輯器時使用，並作為 TS 重建結果的對照
12. **步驟**（待決項定案後再細分）：
   - [x] S0 授權確認；在 Node 讀我們錄的 mcap（zstd、cdr 解碼）；量一小時 trace 的檔案大小與索引時間
   - [x] S1 記錄端：checkpoint、`ticked`、key tap 補送、attachment / `fw_run` metadata、session 與固定錄製路徑（R1、R2、R4）
   - [x] S1b `fw bt trace`、`fw rec list|show|recover|rm|prune|note`（R5–R7、R9）
   - [x] S2 viewer：讀檔與時間軸
   - [x] S3 樹分頁的回放模式
   - [x] S4 曲線、訊息樹、影像、點雲面板
   - [x] S5 即時 stream
   - [x] S6 文件；測試（Linux e2e 產生 fixture mcap、TS 單元測試、VS Code suite）

## 定案（第二批，2026-11-11）

- **C：checkpoint**
  - C1 新訊息 `fw_msgs/msg/BtCheckpoint`，獨立 channel `/fw/tap/<box>/<block>/_checkpoint`（與既有的 `_trace` 同樣以底線開頭，不與使用者的埠名相撞，S0-4；不在 `BtTrace` 加旗標）：跳轉時對該 channel 的訊息索引二分搜尋，再從該時間讀 trace，套用 `tick_seq` 較大的變化
  - C2 內容：每個節點的目前狀態、最後結果、最後被 tick 的序號（同 `BoxStats::trees`），與 root 自哪個 tick 起 RUNNING；不含鍵的值（見 D3）
  - C3 checkpoint 是 trace tap 的一部分，只在該 trace tap 開著（record / publish / stream 任一）時送：activate、每個週期、tap / stream 剛打開、剛丟過資料後的下一個 tick。沒開 tap 時什麼都不送、不錄；tap 剛打開時的 checkpoint 取自執行中本來就維護的節點狀態（G1 / G3 的同一份資料）
  - C4 週期寫在 trace tap 上：`taps: [{ trace: nav, record: true, checkpoint: 1s }]`，依 ROS 時鐘（同資源 tap 的 `period`）；不寫時預設 3s
  - C5 `tick_seq` 不連續即斷鏈，viewer 標示缺資料並等下一個 checkpoint
- **D：記錄內容（錄製檔自足）**
  - D1 樹檔原文（含所有 SubTree 檔）存成 mcap attachment，以 sha256 去重：每個錄製檔各自帶當次執行的樹檔（執行中不能改圖，一個檔只有一版），不另存跨檔的版本歷史；`BtTreeInfo` 保留並寫明索引順序
  - D2 圖用到的 block 的 manifest 片段存成 attachment（埠型別、`bt_kind`），範圍同 D1
  - D3 鍵的值：viewer 取該 key tap channel 在該時刻之前的最後一筆（開檔時掃描全檔，建每個 channel 的（時間, 位置）索引，大檔顯示進度；錄製端保留 mcap 的 message index，S0-3）；key tap 補送目前值：tap 剛打開時、activate 套用初值後各一次（初值寫入不經過 `key_written`，處理見 S1-7）
  - D4 圖檔存成 attachment，加 metadata `fw_run`（run id、fw 版本、ABI、box、是否 sim time）
  - D5 `BoxStats` 錄成 `/fw/stats/<box>`（mcap `json` 編碼），行程框設定 `stats_record: <週期>`，不寫不錄
  - D6 生命週期事件 `/fw/events/<box>`（json）：configure、activate、崩潰重啟、參數 commit / 熱重載，作為時間軸的分段與標記
  - D7 M9 做 D1–D4；D5、D6 寫進「錄製檔自足」標準，放 §8
- **V：獨立的一包**
  - V1 `fw/viewer/`：獨立 npm 套件與 VS Code extension，以唯讀 custom editor 開 `.mcap`，提供時間軸與曲線 / 訊息樹 / 影像 / 點雲（`PointCloud2` 的 xyz 與單一欄位著色）面板，不 import editor 的程式碼
  - V2 viewer 以 extension API 匯出時間游標與 channel 讀取，fw editor 樹分頁的回放模式呼叫它；沒裝 viewer 就沒有回放，其他不受影響
  - V3 rosmsg 解碼套件不是 MIT 系就自己寫 cdr 解碼（schema 都是 `ros2msg`，範圍有限）。S0 結果：都是 MIT，直接用 `@foxglove/rosmsg` + `@foxglove/rosmsg2-serialization`，不自己寫（S0-1）；mcap 用 `@mcap/core`（+ Node 端 `@mcap/nodejs`），chunk 解壓直接用 `@foxglove/wasm-zstd` 與 `@foxglove/wasm-lz4`（皆 MIT），不依賴 `@mcap/support`（它帶進 protobufjs、long，S0-2）；mcap 常見的 chunk 壓縮只有無壓縮、`lz4`、`zstd`，三者都支援（fw 的錄製都是 zstd，lz4 給外部工具錄的檔），其他壓縮名稱給明確錯誤
- **L：即時 stream**
  - L1 tap 新增第三個目的地 `stream`，經 agent 到編輯器，適用所有 tap
  - L2 agent 的 socket 加二進位 frame：內容為 CDR 原樣（與錄製同一份序列化結果，不另外序列化），schema 每個 channel 只送一次；JSON 行維持給控制與統計
  - L3 一般 tap 照 agent 的略過規則丟；trace 依 C5 偵測斷鏈後經 agent 請求補 checkpoint，容器下一個 tick 送出

- **R：錄製檔的管理**（2026-11-11 定案）
  - R1 **session**：一次 launch 一個。session id 由產生出的 launch 檔在啟動時算一次，以環境變數傳給所有容器（直接 `ros2 launch` 也有）；外層重啟內層時 session 不變、run id 照舊換；單獨跑 `fw_container`（沒有該環境變數）時容器自己產生。格式 `YYYYmmdd-HHMMSS_<圖名>`，同一秒撞名加 `-2`（以原子的 mkdir 保證不撞名，S1-10）
  - R2 **固定路徑**：tap 錄製一律寫到 `out://runs/<session>/<box>-<run>.mcap`，`tap_record` 改為 `true` / `false`（取代 §4.10 M4 S6 的 URI 寫法，舊寫法為載入錯誤）；`<run>` 讓同一 session 內重啟的檔案不互相取代；放其他磁碟照舊以 symlink（`out/` 或 `out/runs/`）。其他 `out://` 寫入者可用 `{session}` 放進同一資料夾
  - R3 **不另外維護索引檔**：清單讀每個 mcap 尾端的 summary（metadata 與 attachment 有索引）；`.partial` 沒有 summary，只讀檔頭與 metadata
  - R4 `fw_run` 另加：專案的 git commit 與是否有未提交改動（不是 git repo 則留空）、session id；圖、樹檔、manifest 片段的 sha256；清單比對專案目前的檔案，標示「錄製後已改過」
  - R5 CLI：`fw rec list [--graph <圖>] [--since <時間>] [--json]`（每個 session 的時間、圖、各框、長度、大小、git、狀態）、`fw rec show <session>`（檔案、各框的 run、樹的版本與和目前檔案的差異）
  - R6 狀態：完成；錄製中（`.partial` 且寫入的行程還活著）；中斷（`.partial` 但行程不在，提示 `fw rec recover <session>`）。判定與 recover 的做法見 S1b-5、S1b-6（取代原本的「經 agent 確認」與「呼叫 `mcap recover`」）
  - R7 清理：不自動刪除；`fw rec rm <session>`、`fw rec prune --older-than <時間> | --keep <N>`，拒絕錄製中的 session，先列出檔案與總大小，`--yes` 才執行
  - R8 viewer 側邊欄列出 sessions，點選即開啟該 session 的所有檔案（第 9 項）；viewer 自己讀 mcap summary、不呼叫 `fw`（錄製檔自足：複製到沒裝 fw 的機器也能用）；刪除與 recover 只在 CLI
  - 舊的錄製檔（沒有 `fw_run` 或不在 `runs/` 下）列為「無 session」，只顯示檔案時間

- **L4：stream 積壓**（2026-11-11 定案）：每個 channel 依位元組預算，超過時丟該 channel 最舊的，丟棄數顯示在 viewer；trace 不丟（斷鏈由 C5 / L3 處理）；容器 → agent、agent → 編輯器兩段同一規則
- **R9**（2026-11-11 定案）：`fw rec note <session> "<文字>"` 在 session 資料夾寫 `notes.md`，記下這次執行的目的（併入 S1b）
- **R10**（[子圖後續計畫](../2026-12-07-plan-subgraph-followup.md) §4 定案）：錄製在執行期資料夾的 `out/runs/`（專案、`FW_RUNTIME_DIR` 或 `~/.local/share/fw/<套件>`）；`fw rec` 依序找專案、`FW_RUNTIME_DIR`、`~/.local/share/fw/<專案的套件名稱>`，`--all` 列出所有套件的，`--runtime-dir` 只看一個；`list --json` 每個 session 帶 `location`、`location_kind`。`fw rec mv <session> <新名稱>` 在同一個位置改名，改名前把原名稱表示的圖與開始時間寫進 `session.yaml`（`graph:`、`start:` 為 epoch 秒），讀 session 時先讀它。錄製中（`.partial` 被鎖住）的 session 拒絕 `mv` 與 `rm`。box 的 hello 帶 `session`（FW_SESSION 的資料夾），agent 在 `box_up` 與 subscribe 回覆轉出；box 以執行期資料夾找 session 資料夾，與錄製檔相同。viewer 找得到 fw 時以 `fw rec` 列出與整理（依位置分組，Rename／Add Note／Recover／Delete），找不到時只讀工作區的 `out/`。

設計討論結束（2026-11-11）。

## S0 量測結果（2026-11-11）

- **授權**：`@mcap/core` 2.4.0、`@mcap/nodejs`、`@foxglove/rosmsg` 5.0.5、`@foxglove/rosmsg2-serialization` 3.1.2、`@foxglove/cdr` 3.5.1、`@foxglove/wasm-zstd`、`@foxglove/wasm-lz4` 皆 MIT；間接依賴為 MIT、ISC（md5-typescript）、BSD-3（heap-js）、0BSD（tslib）。`@mcap/support` 另帶 protobufjs（BSD-3）、long（Apache-2.0），不使用（S0-2）
- **方法**：產生器以 fw 的 `TapRecorder` 寫檔（與 box 相同：zstd、`ros2msg`、`cdr`），`BtTrace` 的 CDR 與 `bt_trace_codec` 逐位元組相同；`BtTreeInfo` 走 fw 的 codec；`ticked` 與 checkpoint 以手寫 CDR 模擬。合成負載：每 tick 10% 機率改變 2–8 個節點，checkpoint 每 3 s。Node 端只用檔內的 schema 原文即可解出 `BtTrace` / `BtTreeInfo`；checkpoint 跳轉後重播的狀態與從頭重播相同
- **一小時的結果**（macOS、Node 23）：

  | 情境 | 檔案 | 開檔（summary） | 全檔解碼＋建索引 | 跳轉 | 單步 |
  |---|---|---|---|---|---|
  | 10 Hz、60 節點、有 ticked | 1.2 MB | 1.6 ms | 62 ms | 2.7 ms | 1.4 ms |
  | 100 Hz、60 節點、有 ticked | 11.1 MB | 2.7 ms | 411 ms | 3.0 ms | 1.5 ms |
  | 100 Hz、60 節點、無 ticked | 11.0 MB | 2.3 ms | 390 ms | 3.9 ms | 2.0 ms |
  | 100 Hz、200 節點、每 tick 都改變、ticked 30 個 | 16.9 MB | 2.6 ms | 506 ms | 2.7 ms | 1.3 ms |

- **觀察**：約一半的檔案是 mcap 未壓縮的 message index（每則 16 bytes，100 Hz 一小時 5.5 MB）；trace 內容壓縮後 5.6 MB，`ticked` 幾乎不增加大小（合成資料的 `ticked` 每 tick 相同，實際壓縮率會差一些）。建索引的 heap 最多約 34 MB（不含 key tap channel）。單步的成本主要是每次重新解壓整個 chunk：viewer 快取目前所在的 chunk
- **S0-5**：S0 暫用的 checkpoint 欄位為 `tick_seq, stamp, status[], result[], last_tick[], root_since`（依 C2），正式定義於 S1；200 節點每筆約 2 KB

## S1 實作時補定（2026-11-11）

- S1-1 `ticked`：本 tick 內執行過 `exec(n)` 的節點（即 `last_tick == tick_seq`，含回 SKIPPED 者，同 G3 / `BoxStats`）；同一 tick 被 tick 多次只記一次，依首次被 tick 的順序；halt 不算
- S1-2 `fw_msgs/msg/BtCheckpoint`：`uint64 tick_seq, int64 stamp, uint8 reason（ACTIVATE=0, PERIOD=1, TAP_ON=2, RESYNC=3）, uint8[] status, uint8[] result, uint64[] last_tick, uint64 root_since`；表示第 `tick_seq` 個 tick 結束後的狀態，`stamp` 為該 tick 的 stamp；`root_since` 為 root 開始 RUNNING 的 tick 序號（0：不在 RUNNING）；activate 時送 `tick_seq = 0`、全 IDLE
- S1-3 tap 剛打開：不在 agent 執行緒讀執行器，比照 T2 snapshot：樹正在跑則於該 tick 結束時送，閒置則派工作項目在樹的執行緒上送；順序 `BtTreeInfo` → checkpoint（`BtTreeInfo` 的送出一併移到這裡）
- S1-4 丟資料：`_trace`、`_tree_info`、`_checkpoint` 任一因佇列滿被丟即設 resync，下一個 tick 結束時補 checkpoint（RESYNC）；丟的是 `_tree_info` 時一併重送；補送的也被丟則旗標保留
- S1-5 `checkpoint:` 只能寫在 trace tap、須大於 0（否則載入錯誤，附錄 C）；依 tick 的 stamp 計時，時鐘倒退重新起算；經 agent 打開的 trace tap 用圖檔該 tap 的週期，沒有則 3s
- S1-6 `_checkpoint` 的 publish QoS 同 `_tree_info`（transient_local、depth 1）
- S1-7 activate 的初值寫入不經過 `key_written`（套用已到達的輸入則會）：activate 期間暫停 `key_written`，結束後每個有值的 key tap 送一次；tap 剛打開的補送同 S1-3
- S1-8 behavior block 的 key tap：mcap publishTime 為寫入該值的 tick 的 stamp（activate 時為當時時間），viewer 以 publishTime 對齊 `BtTrace.stamp`；值本身的時間若重要，應為訊息自己的欄位（如 `header.stamp`），框架不另存
- S1-9 錄製檔名 `<box>-<run id 前 8 個 hex>.mcap`，同一行程第二次起的 configure 加 `-2`、`-3`；完整 run id 在 `fw_run`
- S1-10 session：環境變數 `FW_SESSION`；產生的 launch 檔啟動時以 `os.mkdir`（原子，已存在即失敗）建立 `out/runs/<session>`，撞名依序試 `-2`、`-3`，因此不會撞名；`out/runs` 以相對 launch 檔的路徑寫入（同 `GRAPH`）；launch 結束時 `os.rmdir`（只刪得掉空資料夾）；`fw rec list` 不列空資料夾。容器拿到 `FW_SESSION` 但資料夾不存在為錯誤：不錄製、報 error，publish 照常。單獨跑 `fw_container` 時自己以同樣的 mkdir 規則建立
- S1-11 configure 時讀入、固定，建檔時寫入：attachment `graph/<圖檔名>`（圖檔原文）、`trees/<相對 `graphs/` 的路徑>`（本框 behavior block 用到的樹檔含 SubTree，sha256 去重；2026-11-14 更正，原寫「專案內相對路徑」，與實作及 S3 的紀錄不符）、`manifest/<box>.yaml`（本框 block 與樹葉節點的型別：埠名、埠型別、`bt_kind`）；metadata `fw_run`：`run_id, session, box, fw_version, abi（如 9/arm64）, sim_time, git_commit, git_dirty, graph_sha256, tree_sha256（逗號分隔）, manifest_sha256`；git 資訊以 `git -C <root> rev-parse HEAD` 與 `git status --porcelain` 取得，非 git repo 或沒有 git 時留空、不報錯
- S1-12 `fw::BtTrace` 加欄位改變 layout：`FW_ABI_VERSION` 8 → 9
- 實作時另定（2026-11-11，待使用者確認）：
  - activate 時一併歸零每個節點的 `last_tick` 與 `last_result`：`tick_seq` 從 1 重新起算，舊值會讓 G3 在重新 activate 後誤標「本輪有被 tick」，也讓 checkpoint 的內容與 `tick_seq` 對不上
  - 樹檔 attachment 名稱為 `trees/<相對 graphs/ 的路徑>`，內容相同（sha256）只存第一個；`TreeSpec`、`GraphSpec` 保留讀到的原文，attachment 與解析時是同一份
  - manifest 片段格式：`box`、`blocks`（每個 block 的 `name`、`type`、`inputs`、`outputs`，埠為 `{name, type}`）、`leaves`（葉節點型別的 `type`、`bt_kind`、`inputs`、`outputs`）
  - session 只在需要時保留：框有 `tap_record: true`，或 plugin 路徑用了 `{session}`；單獨跑的容器結束時刪除自己保留的空資料夾
  - session 不可用時只報一次 error；之後要求錄製的 tap 仍照常 publish，不算失敗
  - 錄製檔不再做單一寫入者檢查（檔名依框、行程、configure 次數，不會重複）
  - `fw::process_run_id()`、`TapRecording`、`Container::tap_recording()` 移到 core（ROS 端沿用同一個 run id）；sha256 移入 `fw_core`
  - 非資料觸發的 checkpoint（activate、tap 剛打開且樹閒置）以系統時鐘的當下時間為 stamp；之後若資料 tick 的 stamp 比它早，視同時鐘倒退，週期重新起算

## S1b 定案（2026-11-11）

- S1b-1 mcap 函式庫：`fw/third_party/mcap/` 放上游 mcap C++ 0.8.0（MIT，與 Humble 的 `mcap_vendor` 相同版本、header 逐字相同，含實作的 `.inl`）；有 ROS 時用 `mcap_vendor::mcap`，沒有時編入這份並連系統的 zstd / lz4（brew / apt）。`fw rec`、`fw bt trace` 在 macOS 也能用；解碼用 core 的 `bt_trace_codec` 等，不需要 ROS
- S1b-2 `fw bt trace` 的重建：取 `--at` 之前最後一個 checkpoint，依序套用 `tick_seq` 比它大且 stamp 不晚於 `--at` 的 trace：有變化的節點更新狀態；`ticked` 的節點 `last_tick` 設為該 `tick_seq`，最後結果依執行器的規則推得（見下方實作時另定）；root 由非 RUNNING 變 RUNNING 時記 `root_since`。`tick_seq` 不連續（C5）時標示缺資料，從下一個 checkpoint 接續。節點名稱與父子關係取自 `_tree_info`
- S1b-3 `fw bt trace <mcap> [--block <名稱>] [--at <秒>] [--json]`：`--at` 為自該 block 第一筆 trace 起算的秒數，不寫時取檔尾；不寫 `--block` 時列出所有 block。文字輸出首行為框 / block、`tick_seq`、stamp、第幾段 activate、root 自哪個 tick 起 RUNNING，接著依樹的縮排每個節點一行（狀態、最後結果、`last_tick`，本 tick 有被 tick 的加 `*`）。不顯示鍵的值（任意型別需要 schema 解碼，留給 viewer）。`--json` 作為 TS 重建結果的對照
- S1b-4 `fw rec list [--root <專案>] [--graph <圖名>] [--since <時間>] [--json]`：專案根目錄同其他指令（往上找 `package.xml`），掃描 `out/runs/*/`；每個 session 一行：session、開始時間、圖名、各框（如 `front×2`）、長度（summary 的訊息起訖）、大小、git（短 commit，未提交改動加 `*`）、狀態、「已改」（圖檔或樹檔的 sha256 與目前檔案不同）、notes 第一行。`--since` 接受 `2026-11-10`、`2026-11-10T08:00`、`2h`、`3d`。`out/` 其他地方的 mcap 與 `runs/` 下沒有 `fw_run` 的檔，列在最後的「無 session」，只顯示檔案時間
- S1b-5 錄製中的判定：錄製端寫檔期間對 `.partial` 持有 `flock`（獨佔）；`fw rec` 以非阻塞的共享鎖試取，拿不到為錄製中、拿得到為中斷。不經 agent：行程結束時作業系統自動放鎖，與 agent 是否在、`XDG_RUNTIME_DIR` 是否相同無關，也不改協定。NFS、macOS Docker Desktop 的掛載上 flock 不可靠（這兩種情況 agent 的 socket 也連不到）
- S1b-6 `fw rec recover <session>`：自己實作，不依賴 Go 的 `mcap` CLI：以 mcap 函式庫逐筆讀 `.partial`（chunk 自動解壓），schema、channel、message、metadata、attachment 依序重寫成有 summary 的 `<名>.mcap`，讀到壞掉的尾巴即停；成功才刪 `.partial`，印出救回的訊息數與丟棄的位元組數。錄製中的檔拒絕
- S1b-7 `fw rec show <session> [--json]`：各框各 run 的檔名、run id、大小、長度、狀態、各 channel 訊息數；fw 版本、ABI、git；圖檔與每個樹檔標「相同 / 已改 / 已不存在」（sha256 對照專案目前的檔案）；notes 全文
- S1b-8 session 參數：完整名稱或唯一前綴；前綴符合多個時錯誤並列出候選
- S1b-9 `fw rec rm <session> [--yes]` 刪除整個 session 資料夾（含 `notes.md` 與寫到 `{session}` 的 plugin 輸出）；`fw rec prune --older-than <時間> | --keep <N> [--graph <圖名>] [--yes]`：`--older-than` 依 session 名稱中的時間（解析不了用資料夾 mtime），`--keep` 保留最新 N 個；錄製中的 session 一律跳過並說明；沒加 `--yes` 只列出檔案與總大小並提示，結束碼 0
- S1b-10 `fw rec note <session> "<文字>"`：附加到 `notes.md`，格式 `- 2026-11-11 14:03 <文字>`，不覆蓋；session 資料夾不存在為錯誤
- S1b-11 測試：macOS / TSan 以 fixture writer 測重建（checkpoint 接續、斷鏈、多段 activate）、list / show / rm / prune / note / recover（截斷的 `.partial`）與鎖；Linux 在 `check_fw_launch` 加 `tap_record: true` 的 behavior block，launch 結束後實際跑 `fw rec list`、`fw rec show`、`fw bt trace`
- 實作時另定（2026-11-11，待使用者確認）：
  - 最後結果的推得：被 tick 的節點，取該 tick 內它最後一次被設成的非 IDLE 狀態；沒有變化時取 tick 前的狀態（例如再回 RUNNING），tick 前是 IDLE 則為 SKIPPED（執行器回 SKIPPED 時不改狀態）。**補（E4 驗證時發現）**：decorator 在 tick 子節點前先把自己設成 RUNNING，子節點回 SKIPPED 時它也回 SKIPPED，狀態卻留在 RUNNING，上述規則會把結果推成 RUNNING（ORB-SLAM3 的 local_mapping 中 `ForceSuccess` 包 `SkipUnlessUpdated`，每個 checkpoint 都與重建不符）。因此節點回 SKIPPED 時，執行器在 trace 的變化清單加一筆 `(node, SKIPPED)`：它代表「回了 SKIPPED」，不改狀態；重建時與其他非 IDLE 狀態一樣參與「最後一次」的判斷。舊檔沒有這種項目，照原規則halt 的 trace 與前一個 tick 同 `tick_seq`，不算斷鏈
  - 自我檢查：重建途中遇到 checkpoint（activate 以外、狀態已知、`tick_seq` 相同）就比對，`--json` 輸出 `checked` / `mismatched`，文字輸出在不符時警示；之後以 checkpoint 為準
  - `--at` 選段：取第一筆 trace 不晚於該時刻的最後一段；checkpoint 不以 stamp 篩選（非資料觸發的 checkpoint 用系統時鐘，S1 實作時另定），依檔內順序套用到停下的那筆 trace 為止；同一 tick 的 checkpoint 保留該 tick 的 `ticked`
  - 第一個 checkpoint 之前的 trace（tap 執行中才打開）狀態未知，不視為斷鏈
  - 指定 session 與 `fw rec list` 一樣略過空資料夾；「已改」也包含專案裡已不存在的圖檔或樹檔
  - recover 先寫 `<名>.mcap.recovering` 再改名，失敗時不留半個檔；recover 期間對 `.partial` 持獨佔鎖，同時跑兩個 recover 不會互相覆蓋
  - 錄製端在 mcap writer 開檔之前先建立並鎖住 `.partial`，改名之後才放鎖，任何時刻都不會看到活著的寫入者留下沒上鎖的 `.partial`
  - Linux 端的 e2e 放在 `check_fw_job`（job 會自己結束，錄製檔正常收尾），不放 `check_fw_launch`（它的「空 session 會被刪除」檢查保留）
  - 觀察：框架 tick（例如 `Repeat` 要求的）的 stamp 是系統時鐘，資料 stamp 不是系統時間時（測試、重播舊資料）兩者混在同一條時間軸上；這是 M8 原有行為，S2 viewer 的時間軸要注意

## S2 定案（2026-11-11）

- 修正 S1b 的觀察：ROS 框裡框架 tick 用框的 ROS 時鐘（sim time 時即模擬時間），只有資料 stamp 不是框的時鐘時（重播舊資料而沒開 sim time、測試手寫 stamp）才會混用兩種時間
- S2-1 `fw/viewer/`：獨立 npm 套件與 VS Code extension（`fw-viewer`），工具鏈同 editor（esbuild、tsc、`node --test`、`@vscode/test-electron`、React 19），版本固定，不 import editor；依賴照 S0：`@mcap/core`、`@foxglove/rosmsg`、`@foxglove/rosmsg2-serialization`、`@foxglove/wasm-zstd`、`@foxglove/wasm-lz4`
- S2-2 讀檔、建索引、解碼在 extension host（Node，隨機存取），webview 只收要顯示的已解碼資料；讀檔、索引、解碼、BT 重建放 `src/core/`，不 import `vscode`，可直接單元測試
- S2-3 開檔：先讀 summary（channel、統計、`fw_run`、attachment 清單），再讀每個 chunk 的 message index 建每個 channel 的（logTime, chunk, offset）陣列，不解壓；沒有 summary / message index 的檔（`.partial`、外部工具錄的）逐筆掃全檔，讀到壞尾巴即停；超過 300 ms 顯示進度；解壓過的 chunk 以 LRU 快取（暫定 64 MB）
- S2-4 開啟方式：(a) 唯讀 custom editor `fw.mcap`（`*.mcap`、`*.mcap.partial`）；(b) 側邊欄「fw recordings」列出 workspace `out/runs/*` 的 session 與「無 session」的檔，只讀 summary、不呼叫 `fw`，點 session 即在同一回放面板開啟其所有檔（第 9 項）。`.partial` 標「未完成」並提示以 `fw rec show` 確認是否錄製中（Node 沒有 flock，不以 mtime 猜）
- S2-5 一個回放面板 = 一組檔案 + 一個時間游標（絕對時間 ns）；每個 behavior block 一條時間軸；一般 tap channel 也列出，S2 只顯示訊息密度（內容面板 S4）
- S2-6 時間：BT lane 用 `BtTrace.stamp`（第 8 項），一般 channel 用 mcap logTime；步進一律依檔內 `tick_seq` 順序，不依 stamp 排序；同一段內 stamp 倒退時在 lane 標「時鐘不一致」，不修正
- S2-7 時間軸：activate 分段與斷點、C5 缺資料區；前後一個 tick、播放 / 暫停、速度 0.25×–8×（依 stamp 實時）、跳到下一次 root 完成。**改第 8 項**：root 完成從 trace 推得（`ticked` 加最後結果的規則），不需要 `status` tap；只有沒有 `ticked` 的舊檔改用 `status` channel，兩者都沒有則停用。「跳到選取節點的下一次變化」S2 只提供 API，按鈕在 S3
- S2-8 TS 重建逐條移植 `rec.cpp` 的 replay 規則（最後結果、自我檢查、分段），與 `fw bt trace --json` 完全相同（第 11 項的對照）
- S2-9 匯出 API（V2，S3 使用）：`openReplay(files)`、游標 `cursor` / `setCursor` / `onCursor`、`blocks()`、`treeState(block, t)`、`nextChange(block, node, t)`、`readChannel(topic, t)`（該時刻之前最後一筆，D3）、`attachments()`，附 `apiVersion`，editor 見不相容版本即停用回放
- S2-10 S2 的 webview：時間軸，加上檔案與 `fw_run`、channel 清單（topic、型別、則數、起訖）、游標時刻各 block 的狀態（與 `fw bt trace` 相同的縮排文字樹，S3 前暫代並作為 S2 的驗證）
- S2-11 測試：C++ 小產生器寫 fixture mcap 與對應的 `fw bt trace --json` 預期結果到 `fw/viewer/test/fixtures/`（多段 activate、斷鏈、tap 執行中才打開、`ticked`），fixture 提交進 repo（< 100 KB；改 codec 時要重新產生）；TS 單元測試（索引、`.partial` 掃描、重建與預期 JSON 相同、chunk 快取）；VS Code suite 以 custom editor 開 fixture、開側邊欄 session；Linux e2e 產生 fixture 屬 S6

- 實作時另定（2026-11-11，待使用者確認）：
  - 一個 block 的 `_trace`、`_checkpoint`、`_tree_info` 依檔內位置（chunk 在檔內的位置、訊息在 chunk 內的位置）合併成同一條事件序列，與 `fw bt trace` 讀檔的順序相同
  - 跳轉：重建時保留每個 checkpoint 之後的狀態，任一時刻從它之前最後一個 checkpoint 接著套 trace，結果（含 checked / mismatched）與從段落開頭走起相同（以 `expected.json` 驗證）
  - 步進：從游標所顯示的 tick 起，取檔內順序的下一筆 stamp 晚於游標的 trace（上一步反之）；stamp 倒退時，倒退的那個 tick 會與前一個 tick 一起顯示（fixture 的 nav 第 2 段 tick 2、3）
  - 同一個 block 出現在多個檔（session 內重啟）時各自一條 lane，名稱加 `#2`、`#3`
  - 時間軸範圍取所有 channel 的 logTime 與 BT stamp 的聯集
  - 從 trace 推 root 完成：只計狀態已知的 tick（缺資料區內的不算）
  - 錄製檔的 schema 沒有原文時（錄製端找不到 .msg），fw 自己的 4 個 BT 型別用 viewer 內建的定義（由 `fw_msgs/msg` 複製）
  - API：`openReplay` 回傳 `ReplayHandle`（`cursor`、`setCursor`、`onCursor`、`blocks`、`treeState`、`nextChange`、`readChannel`、`attachments`），另有 `replays()`、`onDidChangeReplays` 讓 S3 找到已開啟的回放；時間一律為絕對 ns（bigint）
  - 播放由 extension host 以 25 Hz 推進游標；鍵盤 ← / → 步進、空白鍵播放 / 暫停
  - 側邊欄「fw recordings」放在檔案總管內，不另開 activity bar 圖示；`out/` 下的 mcap 變動時自動重新整理
  - fixture 的一致性另設 ctest `viewer_fixture`：以當下的 `fw bt trace` 讀已提交的 fixture，結果須與已提交的 `expected.json` 相同（C++ 端改了規則或 codec 會在這裡失敗）；重新產生：`build/gen_viewer_fixture fw_msgs/msg viewer/test/fixtures`
  - 沿用 C++ 的行為：樹的資訊取「停下位置之前最後一筆 `_tree_info`」，第 1 段走到底時會取到第 2 段開頭的那筆；同一個檔只有一版樹（D1），不影響結果
  - 驗證頁面：以 headless Chrome 截圖檢查過一次（不列入自動測試）

## S3 定案（2026-11-11）

- S3-1 進入回放：樹分頁既有的實例下拉選單另列 viewer 中已開啟、含用到此樹檔之 block 的回放（「回放：<session> · front/nav」）；viewer 面板每條 block lane 有「開啟樹」，以指令 `fw.tree.openReplay` 開該樹檔的分頁並綁定（只靠指令 id，不 import editor；沒裝 editor 不顯示）
- S3-2 沒裝 viewer 或 `apiVersion` 不符：選單不列回放，其他照舊（V2）；版本不符在 Output 留一行
- S3-3 樹檔一律用錄製檔內的版本：專案檔的 sha256 與錄製檔相同時在原分頁顯示；不同或不存在時分頁顯示橫幅「錄製時的樹檔與目前的不同」與按鈕「開啟錄製時的版本」（**按按鈕才開**，不自動開），開成唯讀虛擬文件 `fw-replay:`（內容取自 attachment，同一個樹編輯器，標題標「(錄製檔)」）；SubTree 檔以各自 attachment 的 sha256 比對；舊檔沒有 attachment 且對不上時該選項停用並說明，不依名稱硬對
- S3-4 回放中唯讀：不顯示 block 面板，不能拖拉、拉線、改屬性；文字改了同一檔使 sha 不同時關掉回放顯示、改顯示 S3-3 的橫幅，改回即恢復
- S3-5 節點對應：`BtTreeInfo.path`（實例路徑）對 `fw check` 的節點名稱，同執行中的 `treeLive` 規則；虛擬文件以 `--stdin-files` 把錄製檔的樹檔放在其專案路徑上檢查（需要專案）
- S3-6 顯示沿用執行中的樣式：狀態著色、本 tick 沒被 tick 的淡色（`ticked`；舊檔沒有時改「本 tick 有變化」並註明）、上次結果圓點；`known=false` 整棵樹灰、橫幅「tick N 之後缺資料，等下一個 checkpoint」；節點詳情只有狀態、上次結果、最後被 tick 的序號（次數與耗時沒錄，顯示「—」）；root 顯示「RUNNING，自 tick N 起」
- S3-7 鍵的值：資料分頁的鍵取 `/fw/tap/<box>/<block>/_key/<slot>` 在游標時刻之前的最後一筆（值與 stamp），沒錄顯示「未錄製」；回放中沒有 tap 開關
- S3-8 樹分頁的時間列（**放在分頁**）：游標時刻、tick 序號、第幾段；前 / 後一個 tick、上 / 下一次 root 完成、選取節點的上 / 下一次變化、播放 / 暫停、速度；共用 viewer 的那一個游標（定案 9）
- S3-9 API 增補（v1 未發佈，`apiVersion` 維持 1）：`nextChange` 加 `dir`；`step(block, dir)`、`nextCompletion(block, dir)`；`play(speed)`、`pause()`、`playing()`；`onDidClose`
- S3-10 SubTree（G2）：回放中雙擊 SubTree 開它的分頁並綁到同一個回放的 `nav/approach`，樹檔依 S3-3
- S3-11 測試：editor 單元測試（狀態 → 樹分頁的顯示：配對、缺資料、沒有 `ticked`、sha 不符）；editor VS Code suite 同時載入 viewer 開 fixture（選單出現回放、步進後節點顏色、鍵的值、SubTree 綁定、sha 不符的橫幅與虛擬文件）；viewer suite 補新 API
- 實作時另定（2026-11-11，待使用者確認）：
  - 介面文字照 editor 其他部分用英文：標題標「(recorded)」、按鈕「Open the recorded version」、時間列的 `⇤ root` / `◀ change` / `◀ tick` 等；上方的中文是意思
  - 專案裡沒有該樹檔時（viewer 的「開啟樹」或雙擊 SubTree），直接開錄製檔內的唯讀版本：沒有可以混淆的對象，不另顯示按鈕
  - viewer 的「Open tree」放在面板裡每個 block 狀態表的標題列（不放在時間軸 SVG 的 lane 標籤上）；裝了 fw editor（`fw.fw-graph-editor`）就顯示
  - 下拉選單只列 block 的樹檔等於此檔的回放（根樹）；SubTree 的實例只從父樹雙擊開，因為實例與檔案的對應要看父樹
  - SubTree 介面鍵對到父樹的哪個鍵，取父樹檔案裡該 SubTree 寫的 `x: "{goal}"`（不等 `fw check` 的埠清單）
  - 沒有 `ticked` 的舊檔：viewer 的 `TreeState` 加 `changed`（最後一個 tick 設了狀態的節點），以它顯示實色
  - API 另加 `id`、`onPlaying`、`topics()`，`blocks()` 多 `hasTicked`、`completions`（`apiVersion` 仍為 1）
  - editor 啟動時就啟用 viewer（取得回放清單與其變動）；viewer 不在或版本不符只在 fw 的 Output 留一行
  - 唯讀以「拖曳門檻無限大」實作：`nodesDraggable={false}` 會讓 React Flow 收不到雙擊（SubTree 打不開）
  - 鍵值的時間顯示錄製時的 logTime（box 的時鐘）
  - fixture：新增 `replay.mcap`（真實樹檔 + SubTree + key tap + 斷鏈）與它的兩個樹檔，`replay.mcap` 也列入 `expected.json` 與 TS 重建比對；並更正 attachment 名稱為 `trees/` + 相對 `graphs/` 的路徑（`trees/trees/x.tree.yaml`，同 `container.cpp`），S2 的 fixture 原本少了一層
  - editor 的 VS Code 測試在 `viewer/node_modules` 存在時先 build viewer 並一起載入；不存在則跳過回放的測試

## S4 定案（2026-11-11）

- S4-1 面板放在回放面板內、時間軸下方的面板區：可新增、關閉、拖曳排序、調整高度，窄時一欄、寬時兩欄；全部跟著 viewer 的同一個游標（定案 9）
- S4-2 新增面板：channel 清單每列有「訊息」，schema 為 `sensor_msgs/msg/Image`、`CompressedImage` 另有「影像」，`PointCloud2` 另有「3D」；曲線從訊息樹的數值欄位「畫曲線」（新圖或加到已開的圖）
- S4-3 訊息樹：該 topic 在游標時刻之前的最後一筆（D3），標 logTime 與距游標多久；逐層展開，陣列只列前 50 個（「還有 N 個」），位元組陣列只顯示長度；多檔同 topic 依時間合併
- S4-4 曲線：欄位路徑如 `pose.position.x`、`covariance[0]`（整數、浮點、bool），一張圖多條線；host 解碼整個 channel（大檔顯示進度），超過約 20 萬點才以 min/max 分桶抽樣；橫軸為錄製時間（同時間軸），有游標線，點圖跳到該時刻；**用 uPlot**（1.6.32，MIT，約 50 KB、無依賴，為大量時間序列設計）的框選放大、雙擊恢復，所有曲線圖共用橫軸範圍
- S4-5 影像：`sensor_msgs/Image` 的 `rgb8`、`bgr8`、`rgba8`、`bgra8`、`mono8`、`mono16`、`16UC1`、`32FC1`（16 位元與浮點依該張 min/max 縮放成灰階並標範圍），其他編碼寫明名稱；`CompressedImage`（jpeg、png）由瀏覽器解碼；標尺寸、編碼、`frame_id`、stamp
- S4-6 點雲：**用 three.js**（0.186.1，MIT；0.187.0 未滿兩週）。`PointCloud2` 的 x / y / z（FLOAT32 / FLOAT64），選一個欄位以 turbo 色表著色（min/max 自動或手動）；旋轉、平移、縮放、回到俯視、點大小、格線與座標軸；不做 TF，只顯示 `frame_id`；big-endian 或不支援的欄位型別寫明原因；每面板最多 200 萬點，超過均勻抽樣並註明
- S4-7 傳輸：影像與點雲在 host 整理成 typed array（點雲為 xyz `Float32Array` + 著色欄位）再送；頁面畫完才回覆，host 只送最新的一張（新的蓋過舊的），播放時資料太大就跳格
- S4-8 編碼：ros2msg + cdr 之外也支援 mcap 的 `json`（D5 之後的 `/fw/stats`）；schema 沒附定義時寫「錄製檔沒有這個型別的定義」
- S4-9 API：`ReplayHandle.openPanel(kind, topic, field?)`（之後 editor 樹分頁的鍵可一鍵畫曲線），新增不改版號（`apiVersion` 1）
- S4-10 版面：**平常的調整記在這台電腦**（`workspaceState`）；按「儲存版面」才寫入專案檔 `graphs/<圖檔名>.viewer.json`（與圖檔、`.graph.layout.json` 同處，可進版控；`.fw/` 被 `fw new` 的 `.gitignore` 忽略，所以不放那裡），以錄製檔 `fw_run` / attachment 的圖檔名找到它。開啟時有個人版面用個人版面，否則用專案檔；提供「還原專案版面」；沒有專案（直接開別處的 mcap）時只有個人版面。面板以 topic 名稱記錄，該回放沒有的 topic 略過
  - 寫進專案檔的缺點（2026-11-11 討論）：個人偏好互相覆蓋、調整就產生 diff、沒有專案時無處可存；因此只在明確「儲存版面」時寫檔
- S4-11 fixture：產生器另寫 `sensors.mcap`：小張 `rgb8`、`mono16` Image、png 的 `CompressedImage`、帶 `intensity` 的 `PointCloud2`（float32 與 float64 各一）、巢狀含陣列的訊息、一個 json channel，schema 文字都在檔內
- S4-12 測試：單元測試（欄位路徑、曲線抽樣保留 min/max、每種影像編碼轉 RGBA、點雲欄位擷取與抽樣、json 解碼）；VS Code suite（開各種面板，檢查畫出的點數、像素尺寸、點雲點數；游標移動更新；版面還原；`openPanel`）；headless Chrome 截圖檢查一次

S4 實作時另定（2026-11-11，待確認）：
- **新增面板的位置**：channel 清單（檔案表）每列有按鈕；因檔案表平常收合，面板區上方另有「Panels」列（選 topic + 按鈕）。兩欄的門檻為頁面寬 1100 px
- **曲線**：
  - 整個 channel 只抽樣一次（每桶保留第一、最小、最大、最後一點，最多 20 萬點）；放大後不重新抽樣
  - 橫軸預設為整段回放（與時間軸對齊），雙擊回到整段，而不是資料範圍；移動不到 3 px 的點擊才算跳到該時刻（拖曳是框選）
  - 不同 topic 的線以 `uPlot.join` 對齊，缺值處連線
  - 解碼結果依 topic + 欄位快取，直到關閉回放；同一 topic 的多個欄位只解碼一次
- **訊息樹**：預設展開兩層；數值、bool、整數（含 64 位元）葉節點有「plot」，已有曲線圖時出現「new plot / into …」選單
- **影像**：
  - 另接受 `8UC1`（同 `mono8`）
  - `32FC1` 的 NaN 顯示為黑色，min/max 只看有限值；以像素放大（pixelated）縮放到面板大小
  - `CompressedImage` 依 `format` 字串含 png 或 jpeg / jpg 判斷
- **點雲**：
  - 預設著色欄位為 intensity，沒有時取第一個非 x/y/z 的欄位，再沒有則用 z；可選任一數值欄位或不著色（灰色）
  - 點大小以螢幕像素計（1–10，預設 3）
  - z 朝上：格線在 x-y 平面，20 m、每格 1 m，座標軸 1 m
  - 第一張時相機對準點雲的外接球；min/max 留空為自動；抽樣取等間隔的索引
- **傳輸**：
  - 頁面 3 秒內沒回覆畫完時，host 照樣送下一張
  - 同一筆訊息（同一位置）不重送
  - 曲線不受「畫完才送」限制，只在讀取時每 200 ms 送一次進度
- **版面**：
  - 個人版面以圖檔名為鍵，同一張圖的所有錄製檔共用；沒有圖檔 attachment 時以檔案路徑為鍵
  - 專案檔以 `**/graphs/**/<圖檔名>` 在工作區找到的第一個為準（略過 node_modules、.git、out、install、build），檔名 `<圖名>.viewer.json`，內容 `{version: 1, panels: [{kind, topic, series?, height, options?}]}`
  - 「儲存版面」與「還原專案版面」都會清掉個人版面，之後這台電腦跟隨專案檔
  - 本次回放沒有的 topic 的面板不顯示，但保留在儲存的版面裡；面板高度限 120–2000 px
- **API**：`openPanel` 會把該回放面板帶到前面（不搶焦點）；也接受 ROS 1 寫法的型別名稱（`sensor_msgs/Image`）
- **json**：不看 schema，以 `JSON.parse` 解碼
- **fixture**：
  - `sensors.mcap` 附 `graph/sensors.graph.yaml`，用來測專案版面檔
  - `/odd` channel 沒有定義，用來測錯誤訊息
  - `--check` 只比對 expected.json，不檢查 `sensors.mcap`
  - VS Code 測試的工作區把它放在 `data/`（不在 out/ 底下），既有的錄製檔清單測試因此不受影響
- **其他**：
  - `webview.js` 因 three.js 增為約 0.86 MB
  - `npm audit` 的 4 個 moderate 都在開發工具（glob、minimatch，經由 mocha、vsce），不打包進擴充套件，未處理

## S5 定案（2026-11-12）

- S5-1 **viewer 自己連 agent**：只收資料的小客戶端（socket 路徑規則同 editor 的 `agent_client.ts`），不 import editor（V1）；agent 不在時不啟動它，只顯示「沒有執行中的圖」
- S5-2 **開啟**：側邊欄「fw recordings」上方另有「Live」區，依 agent 的 `box_up` / `box_down` 列出執行中的圖與框；點一張圖開一個即時面板，含該圖所有框。即時面板就是 S2–S4 的回放面板（時間軸、BT lane、四種面板），資料來源換成記憶體中的滑動視窗；游標預設跟著「現在」，拖到過去即停止跟隨，出現「回到即時」
- S5-3 **依需要開 stream**：面板開了某 topic（或樹分頁綁了某 block）才向 agent 要它的 stream，沒有人看時 agent 叫框關掉（同 `stats_on` / `stats_off`）；任何可 tap 的輸出、trace、key 都能 stream，不必先寫在 `taps:`；圖檔不能寫 `stream:`
- S5-4 **channel 清單**：即時面板列出框的所有可 tap 項目（輸出、trace、key、資源），來源為框在 `hello` 時送出的可 tap 清單（新增）加上統計中的 tap
- S5-5 **滑動視窗**：放在 extension host 記憶體，每個 channel 一份位元組預算（L4），超過丟最舊；預設每 channel 16 MB、合計 256 MB，VS Code 設定可改。BT 重建需要 checkpoint：丟到某 checkpoint 之前時，視窗起點移到下一個 checkpoint
- S5-6 **trace 的「不丟」**（L3 / L4 的解讀）：一般 channel 丟最舊；trace 不走「丟最舊」，超過預算時丟掉該 block 尚未送出的 trace 並請框補 RESYNC checkpoint（S1-4），viewer 依 C5 標示缺資料；容器 → agent、agent → viewer 兩段同一規則
- S5-7 **二進位 frame**：以首 byte 區分，JSON 行以 `{` 開頭，二進位 frame 為 `0x00` + `u32 長度` + `u32 channel id` + `i64 logTime` + CDR payload（little-endian）；某 channel 第一次送出前先送一行 `{op:"channel", id, box, pid, topic, type, schema, encoding}`，schema 每條連線每 channel 只送一次（L2）；channel id 由 agent 依每個客戶端重新編號
- S5-8 **框這一端**：tap thread 序列化之後，除了原本的 `tap_sink`（record / publish），另交給 AgentLink 的 stream 佇列（同樣依 channel 預算），由 AgentLink 的執行緒寫 socket，tap thread 不被擋；純核心建置（macOS）可 stream BT 型別（測試用），其他型別的 schema 原文靠 ROS 端找 `.msg`，在 Linux 驗證
- S5-9 **editor 樹分頁**：即時面板也出現在 viewer 的 `replays()`（標 live）；樹分頁的下拉選單另列「即時歷史：<圖> · front/nav」，沿用 S3 的回放綁定（時間列可往回拖）；原本以統計顯示的即時狀態不變、兩者並存；`apiVersion` 維持 1（v1 未發佈）
- S5-10 不提供把視窗存成 mcap，要留存用 `tap_record`
- S5-11 測試：C++ 容器 → agent → 測試客戶端（依需要開關、預算丟最舊、trace 超過補 checkpoint、多客戶端各自的預算），macOS / TSan；viewer 單元測試（frame 解析、滑動視窗）、VS Code suite 以假 agent（Node socket server 送 fixture 的 CDR）測即時面板、跟隨 / 停止跟隨、樹分頁綁定；Linux 實際 launch 一張圖，以 viewer 的客戶端收到 trace 與一般型別的 tap

S5 實作時另定（2026-11-12，待確認）：
- **連線時機**：viewer 只在側邊欄「Live」節點展開時、或有即時面板開著時連 agent（Live 預設收合）；一直連著會讓 agent 永遠不會閒置結束（§4.11 的 60 秒規則；editor 的 VS Code 測試因此發現）。連著時會 subscribe，所以各框照 §4.11 每秒送統計
- **預設 stream**：即時面板開啟時，自動 stream 該圖所有 behavior block 的 trace（時間軸的 lane 就是即時面板的主體）；手動取消後不再自動開。其他項目在面板的「N of M streamed」清單勾選，或開面板時自動開
- **資源**：stream 需要已有週期的資源 tap（圖檔 `taps:` 或 editor 開過），沒有時拒絕並說明，清單裡的勾選框停用；框架不猜週期
- **可 tap 清單**：框在 configure 之後才知道，因此不只放在 `hello`，變更時送 `tappable {items}`（agent 推給訂閱者，也放進 `box_json`）
- **開頭**：框裡某項 stream 剛打開時送 tree info + TAP_ON checkpoint（若同時在錄製，錄製檔裡也會多這一筆）；已經在 stream 的項目有新的觀看者、或 trace 在某一段丟了資料，agent 送 `resend {kind, name}`：trace 送 tree info + RESYNC checkpoint，key 送目前值，資源下一次取樣即使沒變也送
- **協定細節**：agent → 框 `stream {id, kind, name, on}`，回覆沿用 `tapped {id, error}`；框 → agent 的 `channel` 多帶 `tap`（框內編號）、`kind`、`name`、`trace`、`block`、`port`；frame 的 logTime 為框的時鐘在 tap 執行緒寫出時（同錄製檔的 log time），即時視窗裡 publishTime 等於 logTime（frame 不帶 envelope stamp）
- **框端預算**：每 channel 16 MB 固定（不開放設定）；VS Code 設定只管 viewer 視窗（`fw.viewer.live.channelBudgetMB` 16、`fw.viewer.live.totalBudgetMB` 256）。agent 讀 socket 的緩衝改為 64 KB；收到一半的 frame 時，box 連線的緩衝上限放寬到 16 MB + 一個 frame
- **視窗**：
  - 每 500 ms 有新資料才重建一次（BT 重建走過整個視窗；trace 解碼一次就留著），重送頁面的 init，曲線重算
    - 2026-11-13 補定（review E6）：BT 的時間軸改為跟著視窗更新，不再每次走過整個視窗。`LiveFile` 為每個行為 block 保留一份依到達順序排列的事件（`btEvents`），`BtBlock.sync` 只處理新到的事件與從前端丟掉的事件；丟掉前段後，留下的那一段從它的第一個 checkpoint 接續，結果與整個重建相同（單元測試以隨機事件與 fixture 逐項比對）。無法接續時（剩下的部分從 trace 開始、有訊息解不開）整個重建。實測 16 MB 的視窗（約 18 萬筆事件）每次更新由約 137 ms 降到約 2 ms。重送頁面的 init 與曲線重算不變
  - 一張圖一個即時面板；同一個 topic 在重連或框重啟後接在原本的 channel 後面
  - trace 修剪時保留最新的 tree info，丟到下一個 checkpoint 為止
- **跟隨**：seek、步進、跳 root、播放都會停止跟隨；「back to live」回到最新
- **editor**：下拉選單寫「live history <圖檔名> · front/nav」；即時面板沒有 attachment，樹檔 sha 不同時照 S3-3「舊檔沒有 attachment」的規則停用
- **測試**：
  - Linux e2e 用 Python 寫的客戶端（fwdev 沒有 Node），不是 viewer 的 TS 客戶端；TS 的 frame 解析由單元測試涵蓋。為此新增 sample driver `pose_drip`（每 50 ms 一筆，共 80 筆）
  - 樹分頁綁定以 viewer 的 API 驗證（viewer suite），editor 的 VS Code suite 沒有加測試
- **觀察**：只連 agent、不連 ROS，所以即時面板看得到所有可 tap 的東西，不必先寫在 `taps:`

## S6 定案（2026-11-12）

S2–S5 已各自帶了 fixture、TS 單元測試與 VS Code suite；S6 補文件、viewer 的交付與真實環境的端對端測試
- S6-1 **使用手冊**：`usage.md` 第 9 章之後新增「回放與即時檢視」：開 `.mcap`、側邊欄的錄製清單、時間軸操作、四種面板與專案版面、Live 與即時面板（跟隨、back to live、勾選 stream、預算設定）、editor 樹分頁的回放下拉選單
- S6-2 **API 指南**：§11.7 tap 表加 `checkpoint`（trace tap，預設 3s）、`stream` 目的地（由 viewer 開關、不寫進圖檔）、key tap 補送；§13.7 加用 viewer 看 trace 與回放
- S6-3 **Foxglove / Lichtblick**（定案 3 的 V1）：放在 S6-1 那章的一節：直接開 mcap、使用者自行執行 foxglove_bridge 看 `/fw/tap/...`（框架不開網路埠）
- S6-4 **已知限制**：大圖統計不回放（D5、D6 在 §8）、舊 mcap 沒有 `ticked`、框端每 channel 16 MB 固定預算；未實測清單加 Dev Container 內實際操作 viewer
- S6-5 **viewer 的交付**：viewer 加 `.vscodeignore`（只帶 dist 與 wasm）與「dist 的每個 bundle 都在 .vsix 內」的檢查；`build_base.sh` 產出 `fw-viewer.vsix`，`Dockerfile.base` 放進 `/usr/local/share/fw/`，`fw new` 的 `devcontainer.json` 一併安裝，`accept_base.sh` 檢查它在 devcontainer 指定的位置
- S6-6 **版本**：viewer 的版本須與 fw、editor 相同，`build_base.sh` 不同就停止
- S6-7 **Linux 端對端**：`test_editor.sh` 另跑 viewer 的 e2e suite（真的 `fw launch`、`fw_container`、`fw_agent`）：Live 列出圖 → 即時面板的 trace lane → 錄製檔出現在 session 清單 → 開檔回放；viewer 的 TS 客戶端因此在真的 agent 上驗證
- S6-8 **fixture 過時檢查**：`viewer_fixture` 測試除了 `expected.json`，mcap 本身與 generator 的輸出不同也失敗（改了訊息定義忘了重產時抓到）
- S6-9 **全套驗證**：macOS、TSan、Linux 全套、viewer 與 editor 的所有 suite；結果記在此處，並更新 P7 的觀察

S6 實作時另定（2026-11-12，待確認）：
- **fixture 的比對**：`viewer_fixture` 在暫存資料夾重新產生全部 7 個檔，與已提交的比對，列出不同的檔名。mcap 比對解壓後的內容（依檔內順序的 header、schema、channel、每則訊息、attachment、metadata、statistics；不含索引的位移），不比對位元組：Linux 與 macOS 的 zstd 版本不同，同樣的內容壓出不同的位元組（Linux 上逐 byte 比對因此失敗）；`.partial` 檢查它是已提交 `front.mcap` 的前 55 %；樹檔與 `expected.json` 逐字比對。為此修正產生器：mcap 的 attachment 沒設 `logTime` / `createTime`（未初始化的值，`replay.mcap`、`sensors.mcap` 每次產生都不同），改為 0；fixture 已重新產生（只有這兩個欄位不同）
- **viewer 的 .vsix**：只帶 `dist/extension.js`、`webview.js`、`webview.css`、兩個 wasm 與 `package.json`（8 個檔、約 430 KB；不帶 source map）；`build_base.sh` 的檢查對兩個擴充功能都看 dist 的 `*.js`、`*.css`、`*.wasm`
- **.deb**：`package.sh` 的原始碼複本也排除 `viewer/`（與 `editor/` 相同，不帶 node_modules）
- **e2e 的形式**：viewer 自己的 `test/e2e`（`run.ts --e2e`），不放在 editor 的 e2e 裡；以 `--vsix` 解開打包好的 `.vsix` 載入，驗證的是交付的那一份。`test_editor.sh` 在 editor 的 e2e 之後跑它；`--all` 另跑兩者的替身 suite
  - 測試圖不是 job（`pose_drip` 80 筆之後框仍在），以 SIGINT 結束 `fw launch`；斷言錄到的最後一筆 pose 能解碼，不要求 80 筆都到（停止時才送到第 50 筆左右）
  - 容器的 Node 22.11 下 vsce 4.1.0 載入 ES module 失敗，`test_editor.sh` 打包時加 `NODE_OPTIONS=--experimental-require-module`（22.12 起不需要）；`build_base.sh` 在主機打包，不受影響
- **S6-9 發現並修正**：viewer 的「Save layout」以 `fs.writeFile` 直接寫 `graphs/<圖>.viewer.json`，檔案先被建立、內容後到，同時讀它的人（另一個視窗、git、測試）可能讀到空檔；VS Code suite 的版面測試 4 輪失敗 1 次（`Unexpected end of JSON input`）。改為寫暫存檔再 rename，修正後連跑 5 輪皆過
- **S6-9 另發現並修正**：viewer 的 VS Code 測試在 Linux 上 VS Code 一啟動就停住（沒有視窗、沒有 extension host，CPU 0，兩次皆同），原因是 `run.ts` 給的 `XDG_RUNTIME_DIR`（假 agent 用的資料夾）不存在，VS Code 本身也拿到它；改為先建立。macOS 不受影響，所以 S5 沒發現
- **驗證**（2026-11-12）：macOS `ctest` 109/109（第一輪 `period` 失敗一次，見 P8）；TSan `agent`、`behavior` 通過、沒有 race 警告；Linux fwdev 132/132；viewer 單元 14、VS Code 8（macOS 另以 .vsix 跑一次；版面修正後連 5 輪）；editor 單元 103、VS Code 73；Linux 容器：editor e2e 7、viewer e2e 1（3 輪）、viewer 替身 8、editor 替身 69（沒有 viewer 的 node_modules，跳過回放的 4 個）。`test_editor.sh --all` 沒有整支重跑一次，修正後是分段跑的
- **P7**：這輪 Linux 全套與 TSan 都沒有出現
- **macOS 也以 .vsix 跑過一次** viewer 的替身 suite（`run.js --vsix dist/fw-viewer.vsix`，8 passing），不列入 `npm test`
- **文件**：
  - usage.md 新章為第 10 章，原第 10–13 章順延為 11–14；api_guide 指向「除錯」的兩個連結原本就差一章（寫第 9 節），一併改為第 11 節
  - Foxglove / Lichtblick 一節的 foxglove_bridge 指令沒有在 fw 容器內實跑，標「未實測」
  - 介面上的字照實際的英文按鈕寫（`Save layout`、`back to live`、`Open tree`、`◀ tick`）
