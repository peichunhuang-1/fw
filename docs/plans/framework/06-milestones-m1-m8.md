# §6 里程碑：M1–M8 與介面改進批次

> fw 框架計畫 · [目錄](README.md)

## M1：描述子與執行期融合容器（已結案 2026-11-02）

含審查後的修正：阻塞偵測記憶體固定、`push` 與生命週期同步、延遲統計。

- [x] `FW_REGISTER_ALGORITHM` 巨集，從函式簽名推導埠型別，產生描述子並寫入 registry
- [x] `fw_container`：依子圖描述串接 block，框架排程器實作 `trigger` / `latest` / `PERIOD`
- [x] 輸入埠佇列策略、`STREAM(n)` 輸出埠與自動深度、跨埠到達順序 FIFO、預設不重入（範圍為所有處理函式，`FW_REENTRANT` 例外）、`fw::Optional<T>` 輸出
- [x] 多個資料處理函式的 `ON` 分派與 `USES` / `EMITS`（逐處理函式的 latest 無值判定、取鎖範圍）、`ON_PERIOD`、`ON_EOS` 與生命週期回呼宣告、`Msg<T>` 轉送輸出與 `stamp()`、`latest` 埠的 `fw::Optional<Msg<T>>`
- [x] `Msg<T>` 信封時間戳記與自動繼承；信封結構保留擴充空間（供日後 batch 等資訊使用，不破壞 ABI）
- [x] 輸出於返回後送出、`latest` 無值規則（`INIT`、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`）
- [x] 環的靜態檢查 R1、R2（錯誤）與 R5（警示）於 `fw_container` 載入時執行，以處理函式為單位；R4 為執行期行為（輸出於返回後送出）。R3 隨 sync 於 M5，R6 隨 EOS 於 M3（M1 以拒絕 sync 埠的方式暫時排除 R3）
- [x] 排程器單一呼叫點、例外捕捉
- [x] 主動式 driver 介面（`DriverContext`、`emit`）
- [x] 描述子 ABI 版本檢查
- [x] 型別 ID 與 `FW_REGISTER_TYPE`
- [x] 執行統計計數器（丟棄次數、執行時間、延遲）與跨處理函式阻塞偵測（`MAX_WAIT`）
- [x] 驗證三種簽名（`const T&` / `Msg<T>` / `T`）的所有權與零複製語意
- [x] 行程框 LifecycleNode 與 block 生命週期回呼；deactivate 排空、cleanup 與乾淨重啟（含 `stop_timeout` 逾時處理）
- [x] 範例：假 driver → 兩個 algorithm，於單一容器內執行

## M2：型別與 ROS 2 邊界（已結案）
- [x] `.msg` 作為 IDL（型別 ID 自動取得）；`fw::Image` 的 TypeAdapter（`cv_bridge`）；點雲以 `sensor_msgs/PointCloud2` 為主要型別，不需轉接
- [x] 跨行程框連線轉為 ROS 2 pub/sub，兩個 `fw_container` 互通；QoS 由連線宣告推導
- [x] `Container::push` 改回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端依原因計入統計（`not_active` 即「deactivate 期間拒收」）
- [x] 輸出埠的 tap 與 mcap 錄製（`publish_time` 存信封時間戳記、tap 佇列計入閒置、`set_tap`）；行程內型別的 `VIEW` 檢視與不可 tap 時的原因說明
- [x] block 內部執行緒：`THREADS` 宣告與圖上覆寫、`ctx.threads()`、`fw::parallel_for`、預算檢查、configure 時偵測與執行中的整體檢查
- [x] 行程內型別判定（無 `.msg` 形式即行程內型別）
- [x] 跨框信封 `fw_msgs/msg/Envelope`（信封時間戳記、序號與傳輸遺失統計、內容型別、CDR 內容）；行程內型別不可跨框的載入檢查
- [x] 呼叫連線（`CALLS` / `SERVES`、`fw::Reply`、`fw::Responder`、逾時與 `MAX_INFLIGHT`、排空時的處理）與處理函式的 `fw::Context&`（`call` / `report` / `threads`）；EOS 規則隨 M3
- [x] ROS 邊界 block：`FW_REGISTER_ROS_INPUT` / `FW_REGISTER_ROS_OUTPUT`（`stamp` 設定、QoS 與不相容警示）、`tf_in` / `tf_buffer` / `tf_out`、`ros_service_in` / `ros_service_out`

## M3：manifest、圖描述檔與 launch（已結案）

實作順序：S1 manifest → S2 圖描述檔解析與 `fw_container` 主程式 → S3 launch 產生器 → S4 健康狀態與 `on_error` → S5 EOS 與 job 模式 → S6 模擬時間的 `PERIOD` → S7 mcap driver → S8 打包與 `fw new`

- [x] registry → `fw manifest` 輸出 JSON；建置時自動輸出（`fw_add_blocks()`，描述子帶原始碼位置，ABI 4）
- [x] 圖描述檔格式定案與解析（附錄 B）、`fw check`、合併的 `fw manifest`、`fw_container` 主程式（依 manifest 載入、callback group、`--autostart`）、行程框 `priority`、tap 佇列無鎖化、閒置計數與健康狀態讀取不取鎖
- [x] 圖描述檔 → ROS 2 launch 檔產生器（`fw launch`：每框一個 `fw_container`、依 `stop_timeout` 的停止等待、圖的 SHA-256 比對）
- [x] `FW_REGISTER_MCAP_DRIVER` 固定埠模板（mcap 函式庫）、即時 / `lossless` 播放模式（強制模擬時間）、依 bag 記錄時間合併送出、發布 `/clock`；fw tap channel 以 `publish_time` 為信封時間戳記、自動解開 fw 信封 channel；M4 前的播放參數讀取器；`lossless` 不計資料年齡
- [x] `PERIOD` 依 ROS 時鐘排程（`/clock` 喚醒）、模擬時間跳躍時的跳過 / `catchup`（排定時間為時間戳記）、向後跳躍重新起算、收不到 `/clock` 的警示
- [x] `ctx.eos()`、EOS 傳遞（以輸出埠為單位）、`ON_EOS`、`mode: job / service`（結束碼、launch）、`eos_timeout`、R6 等待圖檢查；跨框 EOS 控制 topic；R6（EOS 判定只看 trigger / sync 連線）；呼叫連線的 EOS 規則（呼叫者等自己的呼叫都收到回應才 `ON_EOS`，提供者等所有呼叫者 EOS 且 `Responder` 都已回應）
- [x] block 健康狀態（依來源記錄、例外、driver 結束、生命週期例外、`input_timeout`、`/diagnostics`）與 `on_error: report / restart / stop_box`（driver 與 algorithm 的重啟）
- [x] installed package 打包（`.deb`，arm64 / amd64，`docker/package.sh`）與 `fw new` 專案骨架；乾淨環境驗收（`docker/accept.sh`，兩種架構皆通過）

## M4：filesystem 與共享狀態（已結案）

實作順序：S1 URI、plugin 介面、`config://` 參數來源、`FW_PARAMS` 與 schema 驗證、保證初值 → S2 熱更新 → S3 `fw_agent` 核心、暫存層、YAML 寫回、`fw params` → S4 `fw::Shared<T>` 與排程器取鎖 → S5 `versioned` / `fw::TiledMap` / COW 型別（快照） → S6 寫入埠（`out://`、`state://`、`fw::WriteFile<T>`）→ S7 `fw::File` 與 `data://`、`fw data` → S8 `fw_agent` 重啟行程、run id → S9 disk–RAM 工作集（G1–G9）、資源 tap（T1–T8）

- [x] URI 定址與 plugin 介面（註冊巨集 + manifest，不用 pluginlib）：`FW_REGISTER_FS_PLUGIN`、`PluginContext`、URI 連線展開為框內節點、`uri:port`、前綴即資料夾、manifest 與套件索引的前綴對應（S1）
- [x] 內建 YAML 參數 plugin `config://`（以輸出埠送出參數，每個行程框各一份實例；片段、載入時解碼並列出所有錯誤）、driver 的 `PARAMS(T)` / `ctx.params<T>()`、參數埠未接時的 `DEFAULT`、生命週期回呼的保證初值檢查；mcap 播放參數改走參數埠（S1）
- [x] `fw_agent` 核心：unix socket、專案檔案唯一寫入者；由需要它的程式確保在跑（容器、`fw params`），不放進 launch 檔；閒置結束、崩潰（未道別即斷線）記錄（S3）
- [x] 行程重啟（`RESTART_PROCESS`、driver 執行緒無法收回時）由 `fw_container` 外層執行；行程框崩潰監看與 `on_crash: report / restart`（退避、上限、結束碼 5、回到崩潰前狀態）；agent 記錄崩潰（S8，X1–X6）
- [x] 信封與 Flow 加上行程的 run id（跨框 EOS 以 (run id, 序號) 比對，補上送出端重啟後「新一輪結束序號剛好等於舊的已見序號」的缺口，§4.3）；mcap 中舊格式信封 channel 的相容讀取（S8，X7–X8）
- [x] ROS 層 `fw_container` + `fw params` 端到端測試（S8，X9；`tests/check_fw_supervise.py`）
- [x] 熱更新與參數 schema 驗證：每框一條監看執行緒（Linux inotify 監看資料夾、`IN_CLOSE_WRITE` / `IN_MOVED_TO`；macOS 輪詢），同檔案解析一次、只送自己片段的變更，失敗保留舊值並轉 degraded，使用者 plugin 的 `ON_FILE_CHANGED`（S2）
- [x] `FW_PARAMS`：欄位、群組、`PERSIST` 宣告與 schema（manifest 的 `params`）；`PERSIST` 的存檔行為隨 S3 的暫存層（S1）
- [x] 參數暫存層、`.fw/pending/` 落地、批次 commit、衝突偵測、`.fw/history/` 備份（S3；演算法提案埠隨 S6）
- [x] `fw params set / diff / commit / discard`（S3）
- [x] 保留註解與格式的 YAML 寫回（寫後重新解析比對，不符即不寫）（S3）
- [x] 快照：`fw::TiledMap<Key, Tile, Hash>`（持久化 hash trie、token copy-on-write、`for_each_changed`）、`FW_COW_TYPE` 與成員編譯期檢查、registry / manifest 的 COW 標示（S5）
- [x] `fw::Shared<T>`：資源埠、排程器分派時取鎖（取不到即延後、不占 worker）、全取或不取、FIFO 等待名單、版本事件埠、寫入者先於讀取者結束、統計（S4；`versioned` 隨 S5，`store:` 隨 S7）
- [x] 鎖策略 `versioned`（讀取者固定版本不等待、寫入者 COW 副本與發布、例外不發布）、留住的 tile 統計與 `max_retained_tiles` 警示（S5）
- [x] `writer_pref`、非阻塞讀取（S4）
- [x] 資源 tap：`taps` 的 `resource` / `period`、tap 執行緒取樣（`versioned` 固定版本、`writer_pref` 經 FIFO 取讀鎖，COW 型別鎖內複製）、沒變不取樣、結束時補取、`set_resource_tap`（S9，T1–T8）
- [x] disk–RAM 工作集：`fw::WorkingSet` / `fw::WorkingSetLoader`、plugin 的 `PARAMS(T)` 與 URI 接 URI 的參數連線、`ctx.keep()`、`ONE_INSTANCE`（S9，G1–G9）
- [x] 資料檔寫入埠：plugin 寫入埠與寫入執行緒、連線上的 `queue` 覆寫、通用 `out://`（`.mcap` / `.yaml`、`.partial`、`{start}` / `{box}`）、`state://`（CDR）、EOS 時寫完才結束、單一寫入者（實際路徑）、統計、`tap_record` 取代 `tap_dir`、演算法參數提案埠（S6）
- [x] `fw::File` 檔案資源與 `data://` plugin（`create_if_missing`、`backup_on_open` 保留 N 份與 clean / after_crash 標示、`after_crash`、驗證函式、`copy_on_open`、資料夾）、靜態獨占檢查、生命週期回呼的資源參數；`fw data backups / restore`；資源 `store:`（S7，F1–F13 定案；`fw::Mmap<T>` 延後）
- [x] 寫入 plugin 的 `SERVES` 寫入確認（`fw::WriteFile<T>`）（S6）

## M5：內建演算法與同步（已結案）
設計於 2026-11-05 定案（Y1–Y9、Z1–Z7），步驟：S1 配對與 `ON_SYNC`、R3 → S2 `SYNC_TIMEOUT` 與排空 / EOS → S3 泛型埠與路由 block → S4 基本運算、`fw/Compare`。
- [x] S1：`sync` 觸發策略、配對器（Approximate、Exact、`SYNC_SLOP`）、`ON_SYNC`（含 `MAX_WAIT`）、就緒組佇列、統計；R3（sync 埠不可在環上，含 latest 連線與呼叫連線，`SYNC_TIMEOUT` 的 `EMITS` 也算邊）的載入檢查
- [x] S2：`SYNC_TIMEOUT` 逾時處理函式；排空第 2 步 a（交給 `SYNC_TIMEOUT`）；EOS 收尾
- [x] S3：`fw/Gate`、`Switch`、`Select`、`Merge`（泛型埠、型別擦除、`init:`）
- [x] S4：基本運算、`fw/Compare`（`op:`）

## M6：圖形編輯器與 fw_agent（已結案 2026-11-06）

自動測試碰不到的項目在試用中確認，清單見 `fw/editor/test/manual/README.md`。

實作順序：S1 agent 不阻塞輸出、結構化診斷、`fw check --json` → S2 容器控制通道 → S3 extension 骨架（先驗證 webview 內的 React Flow，再做 `CustomTextEditor`、Problems 面板）→ S4 block 面板、拖拉、拉線、版面 → S5 行程框與規則標示 → S6（S6a agent 連線與啟停 → S6b 即時統計與 tap → S6c 崩潰紀錄 → S6d 參數面板 → S6e 替換、匯出、骨架）→ S7 基底映像、`.devcontainer`、`.vsix`、驗收。

- [x] `fw_agent` 不阻塞輸出（每客戶端發送緩衝、`checked` 非同步；S1）
- [x] 結構化診斷（`Diagnostic`）、`fw check --json`（S1）
- [x] job 的跨框起跑與結束時確認（`connect_timeout`，修正 `fw_job` 偶發卡住，§4.3）
- [x] 容器控制通道：統計訂閱與推送、tap 開關、健康狀態、圖描述檔 hash、`FW_LAUNCH_PID`（S2）
- [x] VS Code extension 骨架：React Flow 在 webview CSP 下可用（不需 `unsafe-inline`）、`CustomTextEditor`、Problems 面板（S3）
- [x] 讀 manifest、面板、拖拉 block、拉線、型別比對、刪除與改名、資源與 URI、版面檔（S4）
- [x] VS Code extension：整張圖啟停（S6a）
- [x] 行程框、跨框成本標示、共享資源與行程內型別規則檢查（S5）
- [x] 環的規則檢查與標示、環上可能丟資料的連線警示、`STREAM` 輸出接到深度 1 的警示、呼叫連線規則與逾時鏈、資料檔單一寫入者、CPU 預算顯示（S5）
- [x] 匯出圖描述檔與 launch 檔、產生 block 骨架（S6e）
- [x] 替換 block（埠相容檢查）（S6e）
- [x] 未儲存的參數變更面板（依群組勾選、批次寫回）（S6d）
- [x] 崩潰紀錄查詢（S6c）：agent 保留有上限的最近崩潰紀錄，訂閱回覆附上，視窗重載後仍查得到（目前只有即時的 `box_down`）
- [x] 即時統計與 tap 開關（S6b）
- [x] 真實端對端測試：Linux 映像內的 VS Code，真的 `fw launch`、統計、tap、崩潰、停止
- [x] `.devcontainer` 範本與基底映像（`fw new`）、`.vsix` 打包與驗收（S7）

## M7：transport 與編譯期融合（已結案 2026-11-11，只做量測）
- 範圍（2026-11-11 定案）：ROS 2 對外送出已在 M2 完成（`ros` 種類的 `FW_REGISTER_ROS_OUTPUT` / `tf_out`）。gRPC、WebSocket adapter 與自訂 IDL 產生器不在 M7 做，等有具體的使用者，併入 §8「編輯器內的資料可視化」一起討論（外部網頁 / 工具可先經 rosbridge、foxglove_bridge 接 ROS 2 輸出，框架不開網路埠）。圖檔的 `transport` 種類與 `expose` 鍵保留（之後做 adapter 時要用），寫了仍為載入錯誤，訊息改為 `transport blocks (gRPC / WebSocket) are not implemented yet`
- [x] S0 量測執行期融合的成本，決定 `fw freeze` 是否值得做（`bench/bench_fusion.cpp`，Release，不是 ctest）
- [ ] ~~`fw freeze` 編譯期融合~~：依 S0 結果不做（2026-11-11），移至 §8，目標板實測後再評估
- [ ] ~~內部型別 IDL 與程式碼產生~~、~~gRPC、WebSocket adapter~~：移至 §8（見上）

### S0 量測結果（2026-11-11）
同一個 Container、無 ROS；`push` → N 個轉送 block → sink，一次一筆，取中位數對 N 做線性擬合（斜率 = 每條框內邊，截距 = `push` 交給 worker）。數字為 ns，p50 / p99。

| 項目 | macOS（M 系列，8 核） | Linux（Docker Desktop VM，8 核） |
|---|---|---|
| 每條框內邊（同執行緒接續） | 323 | 754 |
| `push` → 第一個 worker（喚醒） | 2 839 | 11 847 |
| chain/32 端對端 | 13 250 / 26 458 | 35 875 / 47 417 |
| fan-out 第二個下游（分派到 worker） | 4 000 / 14 500 | 29 542 / 52 041 |
| 純 C++：函式指標 + 每跳一個 `shared_ptr`，32 跳 | 583 / 833 | 458 / 666 |
| 純 C++：inline，32 跳 | ≤ 42（時鐘解析度） | ≤ 42 |
| `PERIOD(1ms)` 抖動（\|相鄰間隔 − 1 ms\|） | 15 000 / 260 000–390 000 | 50 000 / 460 000–780 000 |
| 同一抖動，裸 OS 迴圈（`condition_variable::wait_until`） | 8 000 / 250 000–360 000 | 30 000 / 290 000–490 000 |
| 裸 OS 迴圈的晚到（實際喚醒 − 目標時間） | 210 000 / 320 000–400 000 | 610 000 / 860 000–930 000 |
| `PERIOD(1ms)` → 4 個 block → sink | 9 500–11 300 / 27 000–31 000 | 10 700–11 200 / 27 000–30 000 |

- 每條邊約 0.3–0.75 µs，是「函式指標 + 配置」的 20–40 倍；1 kHz 迴圈串 20 個 block 約 6–15 µs，占週期 0.6–1.5 %
- 主要成本不在邊：執行緒交接 3–12 µs（閒置時核心降頻，`PERIOD` 鏈約 10 µs）。編譯期融合只能省掉邊的成本
- **`PERIOD` 的抖動來自平台，不是框架**：裸 OS 迴圈用同一個等待原語，抖動與 `PERIOD` 相同量級；macOS 對一般執行緒的計時器有約 0.2 ms 的延後（timer coalescing），Docker Desktop VM 約 0.6 ms，且在 VM 內 `chrt -f 50`（SCHED_FIFO）也沒有改善（vCPU 由 hypervisor 排程）。框架另外多了約 20 µs 的中位數抖動（Linux VM；計時器執行緒 → worker 的第二次喚醒）。最初一版以「上一次 + 1 ms」算晚到、且 main 執行緒空轉，數字不正確，已改為量間隔
- 限制：Linux 數字來自 Docker Desktop VM，不代表 arm64 目標板；目標板上的量測併入 §8 硬即時的壓力測試
- 決定（2026-11-11）：不做 `fw freeze`（B1），移至 §8

## M8：behavior block（已結案 2026-11-11）

規則見 §4.13；設計與實作規則皆於 2026-11-10 定案。自動測試碰不到的項目見 `fw/editor/test/manual/README.md`。

- [x] S0 對照 BehaviorTree.CPP v4 原始碼確認 §4.13 引用的節點語意（halt 的順序、`Switch` / `SkipUnlessUpdated` / `WaitValueUpdate` / `Parallel` 門檻、`Repeat` / `Retry` 遇 RUNNING），有出入即修 §4.13
- [x] S1 註冊巨集（`FW_REGISTER_BT_*`、`ON_TICK` / `ON_START` / `ON_RUNNING` / `ON_HALTED`）、`fw::bt::Status`、`fw::InOut<T>`、`FW_ENUM`、manifest `bt_kind`、ABI（2026-11-10：`fw/bt.hpp`、`fw/enum.hpp`、`fw/literal.hpp` + `src/literal.cpp`；`tests/test_bt_register.cpp`、compile_fail 24 例；BT algorithm 放在大圖已是載入錯誤）
- [x] S2 樹檔解析與載入時檢查（附錄 C）、大圖的 `tree:` block、SubTree 別名與循環、`fw check --json` 位置（2026-11-10：`fw/tree_file.hpp` + `src/tree_file.cpp`（解析，fw_graph）、`src/tree_check.cpp`（`expand_trees`、合成描述子，fw_core）、`src/yaml_reader.hpp`（圖檔與樹檔共用）；`tests/test_bt_tree.cpp`、`check_fw_check_json.py` 加樹檔案例）
- [x] S3 樹的執行器（不接 container）：內建節點、blackboard、halt、`InOut` 複製條件、計時器介面、框架 tick 合併（2026-11-10：`src/bt_plan.hpp`（`TreePlan`，由 `tree_check.cpp` 產生，掛在 `GraphSpec::Block::plan`）、`src/bt_exec.{hpp,cpp}`（`TreeExec`、`TreeHost`、`TickQueue`）；`tests/test_bt_exec.cpp` 19 例）
- [x] S4 接入 container：對外埠（latest / trigger / sync / wake）、`queue` 必填、輸出、時間戳記、`status`、資源的每 tick 版本固定與取鎖、EOS / R1 / R6、lifecycle、`on_error`、統計與 tap、執行中的顯示資料（G1、G3）、`BtTrace` / `BtTreeInfo` 與 `taps: trace`（G4）（`src/container.cpp` 的 `BehaviorRt`、`src/bt_msgs.cpp`、`fw/bt_msgs.hpp`、`tests/test_behavior.cpp` 15 例，Linux 另有 rclcpp CDR 比對與 `fw launch` 的 job 端到端）
- [x] S5 `fw bt import` / `fw bt export`（BT.CPP XML）、`fw scaffold` 的 BT leaf（2026-11-10：`src/bt_xml.{hpp,cpp}`（`fw_bt_xml`，tinyxml2）、`tools/fw.cpp` 的 `bt` 與 `bt_scaffold_text`；`tests/test_bt_xml.cpp` 9 例、`tests/check_fw_bt.py`）
- [x] S6 編輯器（規則見 §4.13「編輯器（M8 S6 定案）」K1–K14，S6a–S6e）：控制 / 資料兩個視圖、palette、同步選取與 undo、節點狀態顯示（G1–G3：同一份快照、分頁綁定實例、最後結果與 tick 序號）（2026-11-11：`editor/src/tree_*.ts`（`tree_model`、`tree_files`、`tree_edits`、`tree_layout`、`tree_data`、`tree_live`、`tree_editor`、`tree_protocol`）、`editor/webview/tree.tsx` + `tree.css`、`editor/src/bt_xml.ts` + `bt_report.ts`，大圖的 `graph_model.ts`（tree block 的埠）、palette 與 Replace；C++ 端 `fw check --stdin-files` / `--tree` 與 `trees` JSON、`fw bt import --json` 的 `exist`、統計的 `aliases` / `files`、T2 閒置快照；`test/unit_tree.ts` + `test/unit.ts` 共 100 例、`test/suite/tree.test.ts` 16 例、`test_editor.sh` 的 e2e 7 例（含真的 `fw launch` 的 tree block）、`tests/test_behavior.cpp` 17 例；手動檢查清單在 `test/manual/README.md`）
- ORB-SLAM3 的 Tracking 改寫不在 M8：使用者在另一個專案重構 ORB-SLAM3，發現問題再回來修正本框架

### M6 / M8 補充：介面先在圖上定（已結案 2026-11-13）

2026-11-12 提出並定案。

原則：**圖定框架，code 定細節**。block 的輸入輸出、樹的資料流與介面，都能只用編輯器的 UI 產生，不必打開文字模式，也不必靠 LLM 產生程式碼；block 內部怎麼實作才到程式碼編輯器去寫。產生的方式是確定性的：同樣的回答，得到同樣的檔案。

現況（2026-11-12 查證）：
- 大圖的 `+ New block`（`graph_editor.ts` `newBlock`）：algorithm / driver 只問名字，固定寫 `--input in --output out`；tree 寫出只有 `version: 1` 的空檔
- 樹編輯器的 New block：沒有埠的 BT leaf
- `fw scaffold` 已有 `--input/--output/--inout/--resource <port>=<type>`，但只認得 fw 原生型別、fw messages 表與 `pkg/msg/Name` 的 C++ 寫法；兩個以上輸入的角色、resource 讀寫、沒有輸入時的 `PERIOD`、不認得的型別都寫成 `TODO_`，產生的檔案一定編不過，所以進不了 palette（palette 只來自建置後的 manifest）
- 編輯器的 `manifest.ts` 不讀 manifest 的 `types`，UI 沒有型別來源
- 樹的資料視圖：`inputs` / `outputs` 只能看（「changed in the text」），只有 blackboard 的 `type` / `init` 能改，implicit 鍵只能宣告到 blackboard，不能新增樹的輸入輸出，沒有 `tick` / `sync` 的設定

**A. 型別清單（B、C 共用）**
- A1 `fw types --json` 是型別的唯一來源，編輯器不自己拼：fw 原生型別（`fw/bool` 等，標「不能跨框」）、fw messages 表、已建置 package 的 manifest `types`（含專案自訂的 `FW_REGISTER_TYPE`、`FW_ENUM`）、ROS 環境內的 `.msg`（掃 `AMENT_PREFIX_PATH` 下 `share/<pkg>/msg/*.msg`）。每項：型別 ID、來源分組、能否跨框、知道時附 C++ 寫法與 header
- A2 `FW_REGISTER_TYPE` 另記 `#T`（C++ 寫法）與註冊所在檔（`__FILE__`），manifest 輸出這兩項，scaffold 據以寫 include；註冊在 `.cpp` 時沒有可 include 的 header，仍寫 `TODO_`（框架不猜）。ABI 升版（2026-11-12 使用者同意）。實作時查證：registry 是否只收被 block 用到的型別（若是，尚未被任何 block 用到的自訂型別不在清單內，寫進文件）
- A3 型別選擇器：QuickPick，依 A1 的來源分組、可搜尋；最後一項「Other…」手打，由 `fw check` 驗證

**B. New block 的問答**
- B1 流程：kind → 名字 → 重複「加輸入 / 加輸出 / 加 resource / 完成」→ 埠名 → 型別（A3）→ 有兩個以上輸入時逐一選 trigger / latest / sync → resource 選讀或寫 → driver 或沒有輸入的 algorithm 填 period → algorithm 選函式或 class → `fw scaffold`。目標：問答消掉所有 `TODO_` 名字，**產生的檔案能直接編譯**，只留 `// TODO:` 註解（實作細節）。`fw scaffold` 為此加參數（如 `--input pose=T:latest`、`--resource map=T:read`、`--period 100ms`，確切寫法實作時定）
- B2 scaffold 完詢問「現在建置？」→ `colcon build --packages-select <package>` → 重新整理 manifest → 進 palette（2026-11-12 使用者選 a；不做未建置的暫存 palette 項目，palette 只有一個真相來源：建置後的 manifest）
- B3 建置完成後把新 block 放在按 New block 時的畫布位置（方便用，非必要）
- B4 樹編輯器的 New block（BT leaf）同一套問答：input / output / inout 與型別；condition 不提供 output（scaffold 既有的規則）
- B5 已存在的 block 不提供 UI 加埠：改埠宣告就是改 C++ 原始碼，屬於 code 的事（2026-11-12 使用者同意；列於 §8）

**C. 樹的資料視圖**
- C1 工具列與 Keys 表加「+ input」「+ output」：名字 → 型別（A3）→ input 選 `mode`（trigger / latest / sync / wake）→ trigger / wake 必填 `queue`（depth、policy）、選填 `init` → 寫入樹檔 header，畫布上出現 ▶ / ◀ 鍵卡片可直接拉線
- C2 鍵的細節面板可編輯 inputs / outputs 的 `type`、`mode`、`queue`、`init`，拿掉「changed in the text」
- C3 角色轉換：implicit / blackboard ↔ input / output；改到樹介面的操作沿用改名時的確認對話框（上層的樹與圖不跟著改，由 `fw check` 標出不合之處）
- C4 刪除 input / output 同樣要確認；實作時查證 `removeKey` 已處理這兩個 section
- C5 沒有選取時，細節面板顯示樹層級的 `tick.period` 與 `sync`（有 sync 埠時必填，對應的 `fw check` 錯誤可點過去）
- C6 從 leaf 的埠拉到空白處時，先選鍵的種類：區域鍵（implicit）/ blackboard / 樹輸入 / 樹輸出（目前一律 implicit）
- C7 樹檔 header 改變後，開著的大圖上該 tree block 的埠跟著更新（查證既有機制，補測試）

步驟：
- [x] S0 A1、A2：`fw types --json`、manifest 型別的 C++ 寫法與 header、ABI 升版（2026-11-12：`fw/type_id.hpp`、`fw/params.hpp`、`fw/descriptor.hpp`、`fw/register.hpp`、`src/manifest.cpp`、`tools/fw.cpp`；測試 `check_manifest.py`、`check_manifest_ros.py`、`test_bt_register`）
  - 查證結果：registry 沒有獨立的型別表，manifest `types` 只收已建置 block 的埠與 resource 用到的型別；尚未被任何 block 用到的自訂型別不在 `fw types` 清單內（S4 寫進文件；要用時先在選擇器選「Other…」手打）
  - 實作時補定：
    1. `FW_REGISTER_TYPE`、`FW_PARAMS` 的 `TypeName` 多 `cpp()`（`#T`）與 `file()`（`__FILE__`）；`TypeInfo` 與 input / output / resource 的描述子多 `type_cpp`、`type_file`；ABI 10。`.msg` 型別兩者皆空（C++ 名稱與 header 由 ID 推得）
    2. manifest `types` 每項多 `cpp`、`file`；`file` 在 package 內時為相對 package 根目錄的路徑（同 block 的 `source`），在外（如 fw 自己的標頭）照編譯時的路徑；`types` 另收 resource 埠的型別（原本只收 input / output）；manifest 格式版本仍為 1（只新增欄位）
    3. `fw types [--json] [--root <project>]`：`{"fw_types": 1, "types": [{id, source, group, wire, cpp, header, enum}], "errors": [...]}`。`source` 為 `fw`（原生數值型別）/ `fw_messages`（`fw/ros/msgs`）/ `package`（已建置 package，`group` 為 package 名稱）/ `ros`（`AMENT_PREFIX_PATH` 下 `share/<pkg>/msg/*.msg`，前面的 prefix 優先，只掃 `.msg`）；`wire` 為 null 即不能跨框。同一 ID 只出現一次，依上列順序先到者為準。package 的 manifest 讀不到時列進 `errors`，其餘照常輸出（exit 0）
    4. header 只在確定時給（框架不猜）：本專案 package（`--root` 的 `package.xml`）的型別、`file` 為相對路徑且是標頭檔（`.h` / `.hh` / `.hpp` / `.hxx`）時，`header` = `file`（`fw_add_blocks` 把 package 根目錄放進 include path）；註冊在 `.cpp`、或屬於其他 package（不知其 include path）時為 null，S1 的 scaffold 對這種型別照樣寫 `TODO_`
- [x] S1 `fw scaffold` 新參數；大圖的問答與建置（B1–B3）（2026-11-12：`tools/fw.cpp`；editor `src/new_block.ts`、`graph_editor.ts`、`protocol.ts`、`webview/main.tsx`；測試 `check_fw_scaffold.py`、`test/unit.ts`、`test/suite/editor.test.ts`）
  - 實作時補定：
    1. 寫法：`--input <埠>[=<型別>][:trigger|latest|sync]`、`--resource <埠>[=<型別>][:read|write]`、`--period <整數>ns|us|ms|s`（寫成 `std::chrono::milliseconds(100)` 等）；型別裡的 `::`（C++ 名稱）不算角色。`read_write` 不提供（只有 `fw::File` 用）。BT leaf 的 `--input` 只接受 `:latest`，不接受 `--period`，condition 不接受 `:write` 的 resource
    2. 沒寫角色時照舊：唯一的輸入、或 `--class` 的輸入是 trigger；函式形式有多個未寫角色的輸入仍寫 `TODO_trigger_or_latest`；resource 沒寫仍是 `TODO_read_or_write`
    3. 寫檔前依註冊規則（§4.1）擋下：函式形式恰好一個觸發來源（一個 trigger、一組 sync、或 `--period`），否則提示用 `--class`；sync 至少兩個；函式形式的 `--period` 只在所有輸入都是 latest（或沒有輸入）時；`--class` 至少要有一個來源
    4. `--class`：每個 trigger 輸入一個 `on_<埠>`、sync 一組 `on_synced`（`ON_SYNC`）、`--period` 一個 `on_period`（`ON_PERIOD`）；每個處理函式都 `USES` 所有 latest 輸入與 resource、`EMITS` 所有輸出（`fw::Optional`）。觸發輸入名為 `period` / `synced` 而與之撞名時為錯誤
    5. 本專案自訂型別：scaffold 取 `fw types` 中本 package 有 header 的型別，寫 `#include "<header>"` 與其 C++ 名稱（該 package 須已建置過一次）；註冊在 `.cpp` 的照樣 `TODO_`
    6. 檔頭「Each TODO_ name stops the build」只在檔內還有 `TODO_` 時寫
    7. 問答（B1）：唯一的輸入不問角色（trigger）；兩個以上逐一問，只選了一個 sync 時重問；resource 的讀寫在加埠結束後問；driver 的加埠選單為「Add parameters」（`params`，一次）與「Add an output」，period 可空（空：100ms）；algorithm 只有一個來源時才問函式或 class，多個時直接用 class。名稱與埠名在輸入框即驗證（C++ 名稱、不重複）
    8. 型別選擇器（A3）：依 `group` 分隔、可用 C++ 名稱搜尋、「in this box only」標不能跨框；「Other…」手打型別 ID（不可有空白與 `:`）
    9. 建置（B2）：檔內沒有 `TODO_` 才問「Build now」；需要 ROS 相依時訊息列出 `CMakeLists.txt` 該補的那行並多一個「Open CMakeLists.txt」（不自動改 `CMakeLists.txt` / `package.xml`）。`colcon build --packages-select <package.xml 的名稱>`，工作目錄為 setup script 所在資料夾的上一層，環境為 source 過 setup script 的；可取消、上限 30 分鐘，輸出到 Output「fw build」，失敗時顯示在 edit error
    10. 放置（B3）：按下 New block 時畫布可見範圍的中心（及該處的框）；建置後等 manifest 出現該 block（最多 20 秒）再照 palette 拖放的規則加入（名稱依 `freshName`，如 `my_filter_1`；中心不在任何框內時同拖放一樣問框名）
- [x] S2 BT leaf 的問答（B4）（2026-11-12：editor `src/new_block.ts`（BT leaf 的 kind）、新檔 `src/block_ui.ts`（型別選擇器與建置，自 `graph_editor.ts` 移出、兩個編輯器共用）、`tree_editor.ts`；測試 `test/unit.ts`、`test/suite/tree.test.ts`、`check_fw_scaffold.py` 加問答產生的三種參數組合）
  - 實作時補定：
    1. 加埠選單：action / stateful 為 input / output / inout / resource，condition 只有 input / resource（不寫入）；input 一律 `:latest`，不問角色、不問 period
    2. resource：action / stateful 問讀或寫，condition 一律 `:read` 不問
    3. 形式：action、condition 問函式或 class；stateful 本來就是 class（start / running / halted），不問
    4. 埠名另擋樹檔保留字 `name` / `child` / `children`（同 scaffold 的檢查），在輸入框即提示
    5. 建置同大圖（B2，同一段程式碼）；建好後**不放進樹**：樹的節點要有父節點，放哪裡由 palette 拖放決定，只提示「drag it from the palette into the tree」
- [x] S3 樹 header 的編輯（C1–C7）（2026-11-12：editor 新檔 `src/tree_header.ts`（問答，不依賴 vscode）；`tree_edits.ts` 加 `setEntryText`、`moveEntry`、`setTreeSetting`、`dropStaleSync`、`chain`；`tree_data.ts` 的 header 多讀 mode / queue / tick / sync（`TreeView.settings`）；`tree_editor.ts`、`tree_protocol.ts`、`webview/tree.tsx`；測試 `test/unit.ts`、`test/unit_tree.ts`、`test/suite/tree.test.ts`）
  - 實作時補定：
    1. C1 按鈕在工具列（兩個視圖都有）與 Keys 表（綁定執行中時才顯示）；回放唯讀時不顯示。問答：名字（輸入框即驗證：鍵名規則、不與既有鍵同名、不是 `status`）→ 型別（A3）→ input 的 mode → trigger / wake 問 queue 的 depth 與 policy（兩者都寫出）→ latest 問 init（可空）；sync 不問 queue / init。mode 一律寫出（含 latest）
    2. 第一個 sync 輸入出現而檔內還沒有 `sync:` 時，接著問 slop 或 exact 並一起寫入；最後一個 sync 輸入沒了（改 mode、改角色、刪除）時 `sync:` 一併拿掉（否則 fw check 報「sync applies to a tree with sync inputs」）
    3. C2：改 type 先確認（改到介面，同改名）；mode / queue / init 不確認（只影響樹內，上層接線不變）。mode 改成 trigger / wake 且原本沒有 queue 時問 queue；改成 latest / sync 時拿掉 queue；改成非 latest 時拿掉 init
    4. C3 角色選單：implicit / blackboard / tree input / tree output；轉入或轉出 input / output 先確認。變成 input 時問 mode 等（型別沿用；原有 init 且選 latest 時沿用）；變成 blackboard 時沿用型別與 init；變成 implicit 只拿掉宣告，沒有任何連線的鍵不能變 implicit（會消失，提示用 Delete）。原本的「Declare in blackboard」按鈕由角色選單取代
    5. C4 查證：`removeKey` 已涵蓋 inputs / outputs / blackboard 三段。刪 input / output 加確認，多選刪除時每個介面鍵各問一次
    6. C5：沒有選取時細節面板（兩個視圖）顯示 tick period（選填）；sync 區只在有 sync 輸入或檔內已有 `sync:` 時顯示，slop 與 exact 互斥（設一個即拿掉另一個）；duration 送出時驗證（同 fw：ns / us / ms / s / m / h，大於 0）。Problems 中 fw check 沒指名節點或鍵、訊息關於 sync / tick 的錯誤，點了清掉選取並標亮、聚焦對應欄位（以訊息文字判斷）
    7. C6：只在要建立新鍵時問（同名且型別相符的既有鍵照舊直接接上）；選項依埠方向：input 埠不列樹輸出、output 埠不列樹輸入、inout 四種都列；型別取埠的，不知道時以 A3 選；blackboard 不問 init（面板可填）
    8. C7 查證：既有機制已滿足（K4：大圖的 check 讀開著的樹檔未存檔文字，`outcome.trees` 變了即 reparse），未改碼，補 VS Code 測試
- [x] S4 `fw/docs/usage.md`、`fw/editor/test/manual/README.md`（2026-11-13：usage 第 5 節 scaffold 的角色 / `--period` / `fw types` 與「未被 block 用到的自訂型別不在清單」、第 9 節新增「只用 UI 定介面」、第 14 節速查；manual README 新增「M6 / M8 補充」14 項、S6c 第 3 項改用角色選單；另順手更新 `api_guide.md` 第 16 節的 scaffold 指令與說明）
- 測試：editor unit / VS Code、macOS build/ + build-tsan/、fwdev；`check_fw_scaffold.py` 在 fwdev 把問答的每種組合都實際編譯（保證「產生出來就能建置」）

### 介面改進第一批（2026-11-14 定案並實作）

來源與逐項的現象見附錄 F（[appendix-f-ui-improvement.md](appendix-f-ui-improvement.md)，括號內是該附錄的編號）。只改既有流程中會擋路的地方，不加新的畫面或狀態。

- 規則（取代上面「實作時補定」中相衝突的條目）：
  1. **建置檔的同步（D6，取代 S1 第 9 條的「不自動改」）**：`fw scaffold` 寫完原始檔後，把它用到的 ROS 套件補進 `CMakeLists.txt`（`find_package(<pkg> REQUIRED)` 加在 `fw_add_blocks()` 之前最後一個 `find_package` 之後；`fw_add_blocks` 的 `LIBRARIES` 補 `fw::ros`、`fw::image`、`${<pkg>_TARGETS}`，沒有 `LIBRARIES` 時加上，原本分行寫的維持分行）與 `package.xml`（`<depend>`，加在最後一個相依之後；任何一種 `*depend` 已有該套件就不加）。只加缺的，重跑不變；每加一項印一行 `fw scaffold: <檔>: added ...`。**不猜**：`CMakeLists.txt` 沒有恰好一個未註解的 `fw_add_blocks(...)`、或它之前沒有 `find_package` 時整個檔不動；專案自己的 `.msg` 型別不加任何東西（沒有 `rosidl_generate_interfaces` 時說明）。有任何一項沒做到，原始檔開頭照舊留下 `// CMakeLists.txt needs ...` 的註解，編輯器的通知也照舊多一個「Open CMakeLists.txt」；全部做到則沒有註解，通知改為列出加了什麼
  2. **放在框外（B16，取代 S1 第 10 條的「同拖放一樣問框名」與 §4.9 的拖放規則）**：圖上已有框時列出它們與「New box…」，選既有的框就放進去，選「New box…」才問名稱；圖上沒有框時仍是 `main`
  3. **Connect a URI（B8）**：圖上已有同方向的 URI（接輸入埠時列有連出的，接輸出埠時列有連入的）時先列出它們與「New URI…」；沒有時直接問。URI 節點的端點仍不可拉線
  4. **新節點的名稱（B7）**：從面板放下的 block 或資源，名稱直接進入編輯狀態（Enter / Esc 保留 `freshName` 給的名稱）。框的名稱不適用
  5. **型別選擇器（B1，補 S1 第 8 條）**：「Other…」永遠顯示（不受過濾影響），已輸入的過濾文字帶進型別 ID 的輸入框
  6. **New empty graph（B3）**：只問名稱（字母、數字、`_`、`-`；已存在則拒絕），檔案固定為 `<專案>/graphs/<名稱>.graph.yaml`；專案取自目前編輯中的檔案所在的 package，否則是工作區資料夾
  7. **旁邊的群組（B5）**：從畫布或樹分頁開啟的檔案放進已經存在的另一個編輯群組，沒有時才開新的
  8. **工具列與詳情（B11、D1）**：兩者在畫布右上同一欄由上往下排，詳情不會蓋住工具列；問題、崩潰、參數清單從工具列的下緣展開
  9. **algorithm 的參數（B4，補 S1 第 7 條）**：algorithm 的加埠選單也有「Add parameters」（一次），寫成名為 `params` 的 `latest` 輸入，不問角色
  10. **Build（A3）**：工具列的 Build 建置這個專案的 package，與 Build now 同一段程式（同樣的工作目錄、環境、輸出與上限），一次一個。它需要 source 得到的 setup script，所以**還沒建置過的新專案仍要先在終端機建置一次**（用哪個環境建第一次尚未定）
  11. **參數檔樣板（D2）**：雙擊 `config://` 的 URI 節點而檔案不存在時，若接它的埠有參數結構（manifest 的 `params`），詢問後以結構寫出檔案：每個欄位一行 `key: <DEFAULT>  # 型別, 範圍: 說明`，沒有 DEFAULT 的欄位不給值並標 `required`；巢狀結構縮排展開；URI 的 scope（`#/a/b`）成為上層的鍵；同一 scope 有多個結構時鍵取聯集、先出現的為準。檔案已存在時不覆寫
  12. **Live（B15 的一部分）**：執行中工具列多一個 Live，以這張圖呼叫 viewer 的 `fw.viewer.openLive`；viewer 沒有安裝時顯示在 edit error
  13. **viewer**：訊息、影像、3D 面板在游標之前沒有資料而該 topic 之後有資料時，提供「go to its first message」（B19）；時間軸上 channel 軌道的名稱可點，開啟該型別的第一種面板，名稱欄內的點擊不再移動游標（D4）；沒有面板時顯示一行提示；名稱超出欄寬時截斷（C1）；兩個以上「讀到被截斷處」的檔案合併成一行並列出檔名（C2，不稱為「錄製中」：只有 `fw rec show` 分得出來）；樹狀態列的時間帶正負號（C3）
  14. 其他：參數面板的 Commit / Discard 停用時 tooltip 說明要先勾選（B17′）；樹分頁綁定到執行中的實例時再 Fit 一次（B12）
- 程式：`tools/fw.cpp`（`add_build_needs`、`cmake_with`、`package_xml_with`）；editor `src/graph_editor.ts`、`block_ui.ts`、`new_block.ts`、`manifest.ts`、`protocol.ts`、`tree_editor.ts`、新檔 `src/params_template.ts`、`webview/main.tsx`、`style.css`、`tree.tsx`；viewer `webview/main.tsx`、`panels.tsx`、`style.css`
- 測試：`check_fw_scaffold.py`（新專案的樣子、重跑不變、分行的 LIBRARIES、認不得的 CMake、自己的訊息）；editor `test/unit.ts`（參數檔樣板、Add parameters、`scaffoldAdded`）、`test/suite/editor.test.ts`（框的選單、URI 的選單、放下即改名、工具列 Build）
- 未做（原因見附錄 F 的第 7 節）：A4、A5（`fw scaffold --kind params / type` 的命令形式未定）、B2、D3、D5、C5、B10、B13，以及待確認的 B9、B20、C6

### 介面改進第二批（2026-11-15 定案並實作）

承第一批的未定項。編號同附錄 F。

- 規則：
  1. **結構的樣板（A4、A5）**：`fw scaffold <Name> --kind params|type [--field <name>:bool|int|double|string[=<default>]]...`。`params` 寫 `params/<snake>.hpp`（struct 與 `FW_PARAMS`；有預設值的欄位寫 `DEFAULT`，沒有的欄位在設定檔必填），`type` 寫 `types/<snake>.hpp`（struct 與 `FW_REGISTER_TYPE(<pkg>::<Name>, "<pkg>/<Name>")`）。命名空間是 package 名（不是合法的 C++ 名稱時拒絕）；檔名的轉換同 rosidl（`EkfParams` → `ekf_params`）。產生的檔案沒有 `TODO_`，直接可編譯。不產生的東西：`RANGE`、`DESC`、`GROUP`、四種以外的欄位型別、`FW_COW_TYPE`、`fw_save` / `fw_load`。預設值的格式在寫檔前檢查（`int` 至多 9 位數；`double` 只收十進位小數，不收指數；`string` 不含控制字元），double 一律寫成帶小數點的字面值。同名的檔案或已有同 ID / 同 C++ 名稱的型別時拒絕，不寫任何東西。標頭檔不需要 CMake 或 package.xml 的變更
  2. **不問「是否作為資源」（A5，與原提案不同）**：已註冊的型別本身就能當資源，沒有另外的宣告
  3. **編輯器（A4、A5）**：`New block…` 的種類加 `parameters` 與 `type`；問名稱後反覆「Add a field」（名稱、型別、預設值）直到 Done；寫完開啟檔案並以通知說明它的型別 ID，不提供 Build now（沒有東西要建置）。樹編輯器的 `New block…` 不變
  4. **型別清單（B2）**：`fw types` 在已建置的 package 之後、ROS 訊息之前，加列專案 `params/`、`types/` 下標頭檔宣告的型別，group 為 `<package> (not built)`，`source` 仍是 `package`（因此 `fw scaffold` 會引入它的標頭檔）。判定方式是文字：一行以 `FW_PARAMS(` 或 `FW_REGISTER_TYPE(` 開頭（2026-11-29 起也包括機器人硬體參數的 `FW_HARDWARE(`，ID 同 `FW_PARAMS` 是 C++ 名稱，isaac-sim 計畫 D10）（前面沒有空白），取第一個引數為 C++ 名稱；`FW_PARAMS` 的 ID 即 C++ 名稱，`FW_REGISTER_TYPE` 的 ID 取其後第一個字串。manifest 已有的 ID 以 manifest 為準。寫在別處、縮排、或包在其他巨集裡的宣告不會被列出，仍走「Other…」
  5. **ROS 邊界的必填項（D3）**：從面板放下 `ros:` block 時先問再寫：`ros_input` / `ros_output` 逐埠問 topic，輸入框預填 `/<埠名>`；manifest 的 `ros.defaults` 已給 topic 的埠與 `tf_output` 的型別不問。`ros_service_in` / `ros_service_out` 問 service 名稱（預填 `/<block 名>`），`ros_service_in` 另問 `timeout`（必填、無預填：框架不替外部 client 選，§4.7）。答案寫在同一行（`topics: { ... }`、`service: { name, timeout }`）。任何一題取消就不加入。名稱只檢查非空且不含空白。之後要改這些名稱仍在文字模式
  6. **launch 檔的位置（C5）**：`fw launch <graph>` 執行時，未給 `-o` 的 launch 檔寫到 `<專案>/.fw/launch/<name>.launch.py`（資料夾沒有 `.gitignore` 時寫入 `*`），`ros2 launch` 的 `__pycache__` 也因此不在 `graphs/`。`--no-run`（含編輯器的 Export the launch file）與不在專案內的圖，仍寫在圖旁。不同子資料夾中同名的圖共用同一個檔名（執行時每次重寫，不影響已啟動的 launch）
  7. **第一次建置（A3 的另一半，取代第一批第 10 條的粗體字）**：setup script 不存在時，Build 與 Build now 改以 `/opt/ros/$ROS_DISTRO/setup.bash` 的環境建置（`ROS_DISTRO` 取自 VS Code 視窗的環境）；沒有 `ROS_DISTRO` 或該檔不存在時顯示原因，不另外尋找。樹編輯器的 Build now 不變
- 決定先不做：D5（無行為樹的步進）、U2（停止後連到 session）
- 程式：`tools/fw.cpp`（`scaffold_struct`、`field_literal`、`declared_types`、`launch`）；editor `src/new_block.ts`（`askNewStruct`、`fieldDefaultProblem`）、`graph_editor.ts`（`newStruct`、`askRosBinding`、`firstBuildEnv`）、`manifest.ts`（`rosNeeds`）、`graph_edits.ts`（`addBlock` 的 `bind`）、`block_ui.ts`（`firstEnv`）
- 測試：`check_fw_scaffold.py`（兩種樣板的內容與可編譯、拒絕的情況、`fw types` 的列出、用到新結構的 block 可編譯）、`check_fw_launch.py`（執行時的 launch 檔位置）；editor `test/unit.ts`（欄位問答、`rosNeeds`、`addBlock` 的綁定）、`test/suite/editor.test.ts`（兩種新種類、放下 ROS 邊界、第一次建置）
- 2026-11-15 補修（commit 之後，實作時記下的三點）：
  1. **launch 檔的位置（改上面第 6 條）**：執行時的 launch 檔改寫到 `<專案>/.fw/launch/<圖在專案內的資料夾>/<name>.launch.py`（例如 `.fw/launch/graphs/nav_live.launch.py`），不同子資料夾中同名的圖不再共用檔名；`.gitignore` 仍在 `.fw/launch/`
  2. **「Other…」的型別 ID**：原本不接受 `:`，因此打不了參數結構的 ID（即 C++ 名稱，如 `nav::SimParams`）。改為 `:` 只能成對出現（`::`）；單獨的 `:` 仍擋下，因為 `fw scaffold` 把 `<埠>=<型別>:<角色>` 的最後一個單獨的 `:` 讀成角色（`new_block.ts` 的 `typeIdProblem`）
  3. **`(not built)` 型別的 wire**：`fw types` 讀 `FW_REGISTER_TYPE` 的第三個引數（可以折到下一行）：寫成 `<pkg>::msg::<Name>` 時 wire 為 `<pkg>/msg/<Name>`；`VIEW(...)` 或沒有第三個引數時為空（VIEW 只供 tap，本來就不能跨框，建置後 manifest 也是如此）；其他寫法（別名）照原文給出，不解析
- 2026-11-15 教學改為依序的範例教學（從空資料夾以 `fw-humble:0.1.0` 實際做一遍 `ekf_nav`，每一步建置、檢查、執行）時找到並修正的兩點：
- 2026-11-15（續）範例教學第 2–10 步在 VS Code 裡實際操作一遍（`fw/docs/tours/` 的 `s02a`–`s10a`，手寫的部分由 `code.py` 從教學的文字取出），截圖全部重拍，兩張動畫改為靜態圖。途中找到並修正：
  - `fw launch`：在終端機按 Ctrl-C 要等滿 `stop_timeout` 才被 SIGTERM 結束。`ros2 launch` 在終端機下把 Ctrl-C 視為已由終端機送給子行程而不再轉送，但它們在它自己的行程群組裡；改以 `--noninteractive` 啟動（`tools/fw.cpp`，`check_fw_launch.py` 加上經 pty 的情況）。
  - 範例的四個模擬 driver 每輪 `sleep_for(period)`，頻率低於設定值（Docker Desktop 上 200 Hz 只有約 150 Hz）；原因是每輪睡一個完整週期，工作時間與晚醒都加在週期上。`DriverContext` 加上 `sleep_period(period)`（語意同 `rclcpp::Rate`：等到上一次應醒的時刻加一個週期；落後超過一個週期就從現在重新起算，不補送），骨架、範例與文件改用它；`sleep_for` 語意不變。實測 200 Hz 得 199–202 /s、1000 Hz 得約 980–1000 /s。
  - Docker Desktop 的核心（linuxkit）沒有 `CONFIG_HIGH_RES_TIMERS`：每次睡眠晚醒 0.5–2 ms，期限已過的 `condition_variable::wait_until` 仍要等 1 ms。前者只有忙等能消除（1000 Hz 佔滿一顆核心），決定不做；同一個容器裡 ROS 2 的 `create_wall_timer` 與 `WallRate` 量到相同的頻率與間隔分佈（200 Hz：p1 3.4 ms、p99 7.1–7.4 ms；1000 Hz：p1 0.8 ms、p99 1.1–1.3 ms）；後者在 `sleep_period` 與框的計時器迴圈裡改為期限已過就不等。`PERIOD` 原本就以絕對時刻排程，頻率正確（1000 Hz 得約 970–994 /s，晚一整個週期的 tick 依設計略過）。
  - 編輯器：拖入 block 後名稱欄位沒有取得焦點（節點量測前是隱藏的，`autoFocus` 無效）；點擊的容許位移 3 px → 8 px（超過即成為拖動，不選取，詳情不出現）；改名的雙擊不再讓詳情一直關著；樹分頁開啟的檔案改開在分頁自己旁邊（原本以作用中的群組為準，第二個檔案會蓋住樹分頁）；空的樹拖入的第一個節點放在任何位置都成為根（原本只有畫布原點附近有效）；資料視圖的鍵限制寬度（長型別名稱會蓋到卡片）；Control 視圖綁定執行中的實例時不顯示 tick/sync 設定面板（連同 Keys 表會把畫布擠成一條）。
  - 教學：專案自己的 `.msg` 建置後就在型別清單裡，不必用 Other…；圖上已有 URI 時 **Connect a URI...** 先列出它們與「New URI…」；`record` 開關在框沒有 `tap_record` 時的訊息；第 7、8 步會先看到的 warning；第 10 步的片段縮排；重播與評估的圖改成教學五點修改的結果（範例專案同步）。
  - 未解決：資料視圖在一棵從空白畫起的樹上，節點全部排在同一欄，連線後不會重排；此時從輸出埠拉到輸出鍵，操作腳本沒有拉成（輸入方向可以）。雙擊開啟原始碼後回到圖上，詳情要再點一次才出現（「雙擊不開詳情」是原設計，見 §8 P1）。
  1. **已建置的參數型別沒有標頭**：`FW_PARAMS` 的型別被已建置的 block 使用後，manifest 的那一列沒有 `cpp` 與 `file`，而且蓋過了從 `params/` 標頭讀到的宣告；專案建置過之後再以同一個參數結構建立 block，骨架就得到 `TODO_<名稱>`。`collect_types` 改為：本專案已建置而沒有標頭的型別，取用宣告所在的標頭與 C++ 名稱（`check_fw_scaffold.py` 有對應的檢查）。
  2. **加入第二個自訂 `.msg` 後建置失敗**：`fw_add_blocks` 的 manifest 步驟載入剛建好的函式庫時，`LD_LIBRARY_PATH`（已 source 的 `install/`）先於函式庫的 RUNPATH，載到舊的 typesupport 函式庫而缺符號，建置失敗後 `install/` 又無法更新。`FwBlocks.cmake` 的這一步改為把本次建置的資料夾放在 `LD_LIBRARY_PATH` 最前面。
  3. **範例專案改成工具實際產生的形式**：命名空間與型別 ID 由 `nav` 改為 package 名 `ekf_nav`（`ekf_nav::SimParams`、`ekf_nav/Grid`）；每個參數結構、每個 block 各一個檔案（`params/sim_params.hpp`、`algorithms/Ekf/Ekf.cpp`）；型別拆成 `types/ekf_state.hpp`、`correction.hpp`、`goal.hpp`（可由介面產生）與手寫的 `scan.hpp`、`grid.hpp/.cpp`、`pose_graph.hpp/.cpp`。行為不變。
  - 尚未做：範例教學的截圖與 `fw/docs/tours/` 的腳本仍是舊專案的名稱（`nav::`）；畫布上的滑鼠操作這一輪沒有重新逐步操作。
- 順帶修正（樹編輯器，`webview/tree.tsx` 的 `TreeSettingsPanel`）：設定面板的焦點原本在 `exact` 改變時也會重新移動，此時 slop 欄位還顯示舊文字，失焦把舊值送回而蓋掉剛寫的 `exact: true`；改為只在點選問題時移動焦點。既有測試「with nothing selected the panel shows the tree's tick and sync」在本機因此必定失敗，修正後通過
