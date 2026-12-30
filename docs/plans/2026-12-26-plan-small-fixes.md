# 小修與文件整理計畫（手把之前）

> 狀態：2026-12-26 建立，**收集中（未開始實作）**。排在 [2026-12-20 中長期計畫](2026-12-20-plan-roadmap.md) 的第 2.5 組之後、第 3 組（手把與學習類 block）之前。
>
> 來源：使用者逐頁檢閱中文文件（`fw/docs/`）並全功能實測 `fw` 時記錄的缺口、易用性小修與文件重整項目。中文文件定案後，依規範逐頁同步英文版（`fw/docs/en/`）。

## 1. 框架與編輯器小修

| # | 來源頁 | 項目 | 說明 |
|---|---|---|---|
| S1 | `concepts/basics.md` | 單一 block 支援多組獨立 `sync`（多個 `ON_SYNC`） | 目前一個 block 至多只能有一組 `sync` 埠（函式與 class 形式皆然），無法在同一 block 內宣告兩組彼此獨立的配對（例如 `(a, b)` 與 `(c, d)`）。評估於 class 形式支援多組 `ON_SYNC`（及各自對應的 `SYNC_TIMEOUT` / `SYNC_SLOP`）。 |
| S2 | `concepts/basics.md` | `fw editor` UI 支援切換 `use_sim_time` | 目前 `fw editor` 僅在加入 mcap driver 時自動寫入 `use_sim_time: true`，畫布／圖層級細節面板沒有開關可手動切換 `use_sim_time`。在編輯器圖屬性面板補上切換開關。 |
| S3 | `concepts/basics.md` | `fw::Context` 查詢例外／錯誤次數 | 目前 `fw::Context` 僅有 `call`、`report`、`threads`，block 程式碼無法直接取得框架統計的例外次數（exception count），只能自行在 `try/catch` 內維護計數器。評估是否在 `fw::Context` 補提供例外次數（或統計視窗內次數）查詢 API。 |
| S4 | `concepts/algorithm-function.md` | `fw editor` 圖編輯器支援實例 `queue:` 覆寫 | 目前 **Block 編輯器（New Block / Spec Editor）** 與行為樹編輯器可在介面設定 `queue`（depth / policy），但**圖編輯器**的實例詳情面板無法覆寫個別實例的 `queue:`（只能手改 `.graph.yaml`）。在圖編輯器詳情面板補上實例 `queue` 覆寫介面。 |
| S5 | CI（#52、#53，2026-12-30） | ROS base image 映像到 ghcr.io | Dockerfile 一改，fw-dev image 的 hash 就變，推上 main 前每個 PR 的 C++ 與 .deb job 都要自己 build，build 前由 `fw/docker/ros_image.sh` 從 public.ecr.aws 匿名拉 `ros:humble-ros-base`。#52、#53 連續被拒（`toomanyrequests: Data limit exceeded`，不是以前的 `Rate exceeded`，疑為匿名流量配額；GitHub runner 共用 IP，重試幾分鐘多半無效）。做法：base image 映像一份到自己的 ghcr.io（CI 以 `GITHUB_TOKEN` 登入，push 到 main 時更新），`ros_image.sh` 先拉 ghcr、拉不到再退回 ECR，取回後 tag 成 `Dockerfile.base` 的 `FROM` 名稱。要一併確認 arm64 與 `build_base.sh`、`test_all.sh` 的用法。 |

### New Block 試用紀錄（2026-12-30，使用者從零試用 algorithm；教學草稿在 `~/Desktop/code/tutorial`）

> **每列修完時**：教學（`~/Desktop/code/tutorial`，使用者自己的 git）裡對應的提醒要一起刪掉或改寫，否則教學描述的是已經不存在的畫面；截圖若拍到被修掉的現象也要重拍。下表是目前的對應：
>
> | 列 | 教學位置 |
> |---|---|
> | S9 | 02 §1 ⚠️（reload／關分頁會丟） |
> | S11 | 02 §6 內文（sync_exact 時 slop 被忽略） |
> | S12 | 02 §8 內文（打 `fw/File` 再按 Use 'fw/File'） |
> | S13 | 02 §4 ⚠️（else 16 是錯的） |
> | S14 | 07 §7 📝（說明列了 trigger、sync） |
> | S15 | 07 §10 ⚠️（切 bt_condition 默默丟輸出） |
> | S16 | 07 §14 ⚠️ 與 💡（「renaming」訊息、改走 Data 視圖） |
> | S17 | 08 §9 📝（忽略 No handlers known） |
> | S18 | 08 §6 📝（選單沒有 fw::TransformStamped） |
> | S19 | 09 §8 ⚠️（兩個 false）、截圖 `service_bool_init.png` |
> | S20 | 09 §9 Persist 表格（default 與 ask 相同）、截圖 `params_persist_menu.png` |
> | S21 | 09 §2 ⚠️（切 kind 表單重來）、09 §10 ⚠️（desc 被帶過去） |
> | S22 | 09 §11 ⚠️（rundb_validator.cpp） |
> | S23 | 09 §4 ⚠️（no type is given）、截圖 `type_crosses_boxes.png` |
>
> S6、S7、S8、S10 教學沒有寫到，修完不必動教學。之後新增的列若教學也有對應提醒，加進此表。

| # | 項目 | 現象 | 查到的原因與方向 |
|---|---|---|---|
| S6 | Handlers 沒有列時整塊消失 | algorithm 切到 class、加上 period 會多一列 handler；把 period 的值刪掉後，Handlers 整個區塊直接不見，不是顯示 `Handlers (0)`。操作可以讓它回來，但會嚇到人 | `webview/spec_editor.tsx` 只在 `rows.length > 0` 時畫 `HandlersTable`（否則只在有 signatures 時畫「Its function」）。改成永遠顯示區塊，沒有列時寫 `Handlers (0)` 與「加一個 trigger 輸入、period，或從 + Handler 加」 |
| S7 | function 切到 class 時誤報 `Handlers (1)` | 空的 algorithm 從 function 切到 class，表上有一列 `period MyAlgorithm`，但 class 一開始沒有 `operator()`；Problems 有對應的警告 | function 時 fw 回的列是「沒有東西啟動它」的佔位（`period` 而且沒有 period 值，`shared/spec_handlers.ts` 的 `isBrought` 把它算成有）；切換後沿用。切 form 時要以 class 的答案重算，或這種佔位列在 class 不顯示 |
| S8 | 單一 trigger 的 handler 名稱回不去 `operator()` | 只有一個 trigger 時 handler 是 `operator()`、不能命名（對）。加第二個 trigger 後可以改原本那列的名稱；刪掉第二個 trigger 後，只剩一個 trigger，名稱卻還是改過的，清空名稱也回不去 `operator()`，只能切 function 再切回 class | 改名把 handler 寫進 spec 自己的 `handlers`（`handlerRows` 對 spec 自己的列一律 `single: false`），之後沒有規則把它還原。要在不覆蓋舊檔使用者命名的前提下修：只剩一個 trigger 且名稱被清空（或仍是 fw 給的預設 `on_<port>`）時，拿掉 spec 的那一列，回到 fw 的 `operator()`；開舊檔時不自動改。補 unit 與 e2e 測試 |
| S9 | New Block 在視窗 reload 後消失 | 做到一半去吃飯，回來 VS Code reload 了，New Block 整個不見 | 草稿只在 webview 的記憶體。方向：webview `setState` + `registerWebviewPanelSerializer`，reload 後還原分頁與內容；另在擴充功能的 `workspaceState`（或容器內暫存檔）存最後一份草稿，Create 之後刪掉。不寫進專案。另外（2026-12-30 實測）：關掉 New Block 分頁時也不問就丟掉，沒存的分頁關閉前要問（VS Code 的 dirty 狀態） |
| S10 | algorithm 的輸入看不出是 latest 還是參數 | driver 唯一的輸入就是參數，一看就知道；algorithm 的參數輸入與一般 latest 輸入在埠列表上長得一樣 | 埠列表與埠的面板：型別是參數（params）的 latest 輸入標成「params（config://）」，與一般 latest 分開顯示，說明它從參數檔來 |
| S11 | `sync_exact` 勾了以後 slop 仍可改 | 勾 exact 後 `SYNC_SLOP` 還能輸入 | 照 UI 原則「顯示不能改的」：exact 時 slop 變灰並寫原因（或隱藏）；載入時若兩者並存要報錯或警告 |
| S12 | Resource 的 access 只有 read、write | 右側面板標題寫 `read, write, read_write`，下拉卻只有兩個 | 不是遺漏：`read_write` 只給 `fw/File`（`tools/fw/scaffold_block.cpp`：「read_write is for fw::File; a shared resource is read or write」），共用資源只有讀或寫。介面要說清楚：標題只列這個型別可用的值，或把 `read_write` 列出但變灰並寫「只有 fw/File」。另外（2026-12-30 實測）：resource 的型別選單裡沒有 `fw/File`，要在搜尋框打 `fw/File` 再按「Use “fw/File”」才選得到；選了之後 access 才變成 read、read_write。`fw/File` 要列在選單裡（並說明它是給第三方函式庫自己讀寫的檔案） |
| S13 | trigger 輸入的 queue 勾選框寫錯預設值 | 未勾時標籤寫「its own size and policy (else 16, drop_oldest)」，但執行時未宣告 `QUEUE` 的埠是深度 1（sync 10、上游 `STREAM(n)` 時 n；`src/resolve.cpp`、`descriptor.hpp:132`、docs `algorithm-function.md#queues`）。16 只是勾下去時填入的初值（`editor/webview/spec_widgets.tsx:1124,1135`） | 標籤改寫實際預設（「else 1, the newest; sync 10; STREAM(n) upstream」或依埠角色顯示），並與 docs 用同一句；加單元測試鎖住文字與 resolve 的預設一致。2026-12-30 寫教學時發現 |
| S14 | BT leaf 輸入角色的說明寫錯 | bt_action 的輸入角色選單只有 latest、inout，說明文字卻寫「trigger, latest, sync, inout」 | 說明只列這個 kind 可用的角色（與選單同一個來源產生），加單元測試鎖住兩者一致。2026-12-30 寫教學時發現 |
| S15 | 切到 bt_condition 時默默丟掉輸出與 inout | bt_action 有輸出、有 inout 輸入，切成 bt_condition 後輸出消失、inout 變 latest，沒有任何提示 | condition 不能有輸出、只有 latest 輸入是對的，但要說出來：切換前或切換後提示「bt_condition 沒有輸出：已移除 X；inout 改成 latest」，或可還原（切回 action 時帶回） |
| S16 | 行為樹：leaf 的埠是自由文字、隱含 key 轉 tree input 很難 | (1) leaf Details 的埠是文字框，`{key}` 才是接 key，打錯就變常數；(2) 打 `{battery}` 生出隱含 key 後，「+ input battery」被拒，訊息是誤導的「there is a key 'battery' already: renaming to it would make the two one」；(3) 要從 Data 視圖把 key 的 role 改成 tree input，型別 quick pick 沒有預選（埠明明是 fw/float64）；(4) key 細節的 `type` 是自由文字框；(5) 錯誤消失後 tree 分頁仍顯示「!」 | (1) 埠欄位改成「key 選單 / 常數」兩種模式（選單列出現有 key 與「新 key…」）；(2) 已有同名隱含 key 時，「+ input」直接把它升格為 tree input（或訊息改成教使用者怎麼做）；(3) 型別預選埠的型別；(4) type 用型別選單；(5) 分頁標記跟著問題數更新。依 UI 原則：已知值用選單 |
| S17 | 邊界 block 的 Details 顯示「No handlers known: is it in the manifest?」 | 圖上 ros_input（imu_in_1）的 Details 出現這句，像是出錯 | ros_input / ros_output / tf_output / ros_service_* 本來就沒有 handler：這幾個 kind 不顯示這句（或改寫成「no code: a ROS boundary block」） |
| S18 | tf_output 型別選單沒有 `fw::TransformStamped` | 選單只有 `geometry_msgs/msg/TransformStamped`、`tf2_msgs/msg/TFMessage`，diffbot 範例卻用 `fw::TransformStamped` | 選單補上 `fw/TransformStamped`（確認 type ID）並加測試；或在 docs 說明兩者差別 |
| S19 | service 的 bool 欄位 Init 選單有兩個 `false` | New Type → service → Response 的 `ok: bool`，Init 選單列「false, true, false」 | 預設值被當成一個選項又加了一次；去重，並檢查 type / params 的 bool Init 是否同樣 |
| S20 | params 的 Persist 選單「— default —」與「ask」是同一件事 | 選 ask 後產生的程式碼不變（`scaffold_struct.cpp:650` 只寫 `PERSIST(never)`） | 只留 ask（標成預設）與 never 兩項，或「— default — (ask)」一項；照 UI 原則，同一件事只有一個地方 |
| S21 | 切換 kind 時欄位殘留 | params → hardware 時欄位的 desc（"proportional gain"）帶過去；enum → msg 時 values 全丟、改給預設欄位，沒提示 | 規則一致：能對應的欄位（name、type、desc）帶過去，不能帶的在 Problems 或提示中說明；加 e2e 測試 |
| S22 | file_validator 的檔名不照 snake case | Name `RunDb` → `types/rundb_validator.cpp`、函式 `rundb_ok`；其他 kind 都是 `run_db` | 與其他 kind 用同一個 snake case 函式；舊檔不改名 |
| S23 | type 選「Crosses boxes as a .msg」後的錯誤看不出要做什麼 | New Type → type → 選「Crosses boxes as a .msg, and is recorded as it」，還沒選 message 時 Problems 寫「no type is given: its ID is empty」，沒說是哪個欄位、要去哪裡選 | 訊息改成說明要做的事（例如「choose the message it crosses as」），Problems 的路徑指向單選鈕下方的 message 選單，點了能跳過去；該選單未選時直接標紅。教學 `09_new_types` §4 的 ⚠️ 屆時刪掉。2026-12-30 寫教學時發現 |

## 2. 文件重整與補強（依頁面記錄）

**共通原則（所有 `concepts/` 頁面比照辦理）**：
- **一步一步的介面教學（2026-12-30 使用者回饋：圖太少、不夠仔細，沒有全面想過使用者不懂什麼）**：以 `~/Desktop/code/tutorial` 的寫法為範本（每一步一張截圖，先講介面每一塊是做什麼的，再講概念），每一種 New Block 都要有一章，和 `concepts/` 的概念頁互相連結：概念頁講為什麼，教學講在介面的哪裡做。教學定稿後搬進 `fw/docs/`（中英兩份），截圖的產生方式要能重跑（ui-lab），介面改了能重拍。
- **去除 AI 味與高密度規則堆疊**：降低抽象密度，先講清楚用途與最小例子，再講規則，結構朝 ROS 2 Docs 靠攏。
- **概念篇不依賴過時範例專案（如 `ekf_nav`）**：`concepts/` 盡可能不引用外部範例專案的特定程式碼，需要示範時直接附一段自給自足的最小範例或 pseudo code。
- **盡可能附上介面截圖，順便反查 UI 缺口**：提到建立 block、設定埠／佇列／選項或操作圖檔時，盡量附上對應的 `fw editor` / Block 編輯器截圖，藉此強迫檢查是否仍有「只能改文字、無法用介面設定」的功能缺口，查到就補進上表小修計畫。

### `fw/docs/concepts/basics.md`

1. **接線圖**：在「程式碼只宣告埠、接線寫在圖檔裡」的 YAML 後補一張接線圖，讓讀者直接從圖理解實例、埠與邊。
2. **ROS 邊界 vs `tap` / 一般 publish**：補一段清楚對比：
   - **ROS 邊界**：圖對外的正式 ROS topic / service / TF 介面（與圖外 ROS 節點互動）。
   - **跨框自動轉 ROS topic**：框架內部通訊細節，使用者不直接操作。
   - **`tap`**：除錯、觀測與錄製用的旁聽通道，不改圖拓撲、也不應拿來當正式對外介面。
3. **行程框（box）示意圖**：在「行程框」段落補一張圖，畫出多框架構、框內零複製指標傳遞、跨框經 ROS 2 topic 序列化，以及各自獨立的 worker 執行緒池。
4. **`Msg<T>` 與 race condition 警告**：說明 `Msg<T>` 底層是 `shared_ptr<const T>`，對純值型別多執行緒同時讀取沒有 data race；但明確警告兩種踩雷情況：
   - `T` 內部含裸指標或 `shared_ptr<U>` 指向可變物件（shallow const）或 `mutable` 成員時，寫入會造成 data race。
   - 禁止對 `Msg<T>` 做 `const_cast` 修改內容。
   - （順帶提醒：長期持有 `Msg<T>` 會延後大型資料的記憶體釋放。）
5. **`fw::parallel_for` 加鎖規則與限制**：明確說明：
   - 各 iteration 若只讀唯讀輸入、各自寫入不重疊的索引（如預先 `resize` 好的 `out[i]`），**不需加鎖**。
   - 若多個 iteration 會同時寫入同一個共享變數或容器（如 `push_back`、累加器、class 成員），**必須自行加鎖**（或使用 `std::atomic` / thread-local 歸約）；框架的 block 互斥保護不包含 `parallel_for` 內部執行緒。
   - 警告：迴圈本體內不可呼叫 `ctx.report`、`ctx.call` 或 `reply`。
6. **錯誤處理程式範例**：補上兩種寫法的對照範例：
   - 直接 `throw` → 框架捕捉並轉 `degraded`，不中止行程。
   - 自行 `try { ... } catch (...) { ctx.report(fw::Health::error, "..."); }` → 明確回報 `error` 以觸發 `on_error` 處置。
   - （若 S3 實作，補上取得 exception count 的用法；否則註明可自行在 `try/catch` 維護計數。）
7. **生命週期圖解與差異說明**（同步檢視 `algorithm-class.md` 的生命週期表格）：補上 `Unconfigured ↔ Inactive ↔ Active` 狀態流轉，並直接對照兩種情境：
   - **一般單次執行**（實機啟動到 Ctrl-C、或跑一次 mcap job）：確實只是線性跑一次 `configure → activate → running → (eos) → deactivate → cleanup`。
   - **會反覆 `deactivate ↔ activate`（不重建實例、不重跑 `ON_CONFIGURE`）的三種情境**：
     1. 每個行程框本質上是 ROS 2 `LifecycleNode`，外部可直接用 `ros2 lifecycle set <node> deactivate` / `activate` 暫停與恢復；
     2. 模擬器（`fw_sim`）重置世界（reset）時，框走 `deactivate → 世界重置 → activate` 開始新 epoch；
     3. `on_error: stop_box` 讓框停在 `Inactive` 後，外部排除問題再重新 `activate`。
   - 因此才拆成兩對：`ON_CONFIGURE` / `ON_CLEANUP` 放「只做一次的重資源初始化與釋放」（載入模型、開檔、配記憶體），`ON_ACTIVATE` / `ON_DEACTIVATE` 放「每次開跑歸零、暫停時收住的動態狀態」（濾波器時間、PID 積分項、狀態機旗標、暫停裝置輸出）。

### `fw/docs/concepts/project.md`

1. **目錄樹格式統一與排版修正**：
   - `drivers/`、`algorithms/`、`devices/` 在 `fw_add_blocks()` 裡的掃描規則完全相同（皆遞迴收集 `.cpp`，子資料夾自由安排），移除 `drivers/<name>/` 不一致的寫法並補齊說明。
   - 避免把超長說明直接塞在目錄樹程式碼區塊右側造成換行破版；改成「乾淨的目錄樹 + 下方分表說明各資料夾用途」。
2. **補齊 VS Code 操作截圖**：在提到畫布工具列按鈕（**Build**、**Run · real**、**Stop**）、點選 block 查看詳情面板、滑鼠懸停連線顯示速率的地方補上截圖。
3. **釐清 `fw viewer` 與詳情面板敘述**：
   - 說明「為何 `int` 不會出現在 `fw viewer`」：`fw viewer`／`tap` 只支援有 `.msg` 定義或宣告 `VIEW` 的型別，基本型別（如 `int`）不能 tap，所以這裡看不到；且避免在還沒介紹 `tap`/`stream` 的地方用過度壓縮的句子帶過（或移至錄製／觀測段落再講）。
   - 改寫 `` `in n` `2.0 /s · 14` `` 這種沒上下文的縮寫，先說明輸入埠名稱（`n`）並搭配截圖解釋「方向＋埠名、每秒速率、累計筆數」。
4. **修正「這四個步驟」的指涉斷裂**：前面 bash 區塊與「開發即反覆進行這四個步驟」隔了三段無關內容，且 `source install/setup.bash` 不必每次重跑；改為明確列出日常開發循環的步驟，不要跨段用「這四個步驟」回指。
5. **重組章節結構（用小標題切開無關主題）**：目前 `## 建置與執行` 把太多無關項目混成一團，重整時拆分為清楚的小節（例如：目錄結構、`fw_add_blocks` 與 `libs/`、`graphs/` vs `systems/`、首次建置與執行、日常開發循環、圖檔檢查 `fw check`、框架升級與常見建置訊息）。

### `fw/docs/concepts/algorithm-function.md`

1. **補上 New Block / Block 編輯器介面截圖**：
   - 開頭「註冊」補上 `New Block → Algorithm → Function` 的介面截圖。
   - 後續各主要章節（`latest` 埠、佇列、`PERIOD`、`sync`、`OPTIONS` 等）也都補上對應的 Block 編輯器／圖編輯器設定截圖，讓讀者知道在介面的哪裡改（並順手盤點是否有介面改不到的選項）。
2. **重組「參數的順序與形式」**：目前內容太散、沒重點，拆成清楚的子節或條列（固定參數順序、編譯錯誤怎麼看、輸入形式、輸出形式、時間戳記與送出時機），不要混成一坨。
3. **移除所有 `ekf_nav` 舊範例，改為自給自足的最小範例 / pseudo code**：
   - 開頭的 `scan_deskew`
   - 參數章節的 `scan_match`（「在地圖仍為空時不送出修正量」及後續相關敘述）
   - 定時執行的 `map_export`
   - `sync` 的範例（同步檢查是否需簡化）
   - `Context 與平行運算` 的 `optimize`（位姿圖最佳化）
4. **佇列章節補上介面說明**：
   - 說明在 **Block 編輯器（New Block）** 裡可以直接於 UI 設定預設 `queue`（depth 與 `drop_oldest` / `drop_newest`）並附圖。
   - 圖上針對單一實例覆寫 `queue:` 目前僅能改 YAML，已列入小修計畫 `S4`（做完後同步補上圖編輯器截圖）。
5. **其他選項補上介面截圖**：標明 `SYNC_EXACT`、`SYNC_SLOP`、`MAX_WAIT`、`THREADS`、`FW_REENTRANT`、`RESTART_PROCESS` 各自在介面哪裡設定（實測若發現有無法在介面改的選項，補列入小修計畫）。

### `fw/docs/concepts/algorithm-class.md`

1. **移除所有 `ekf_nav` 舊範例**：包括「多個處理函式」的 `Ekf`、「單一處理函式」的 `Keyframer`、「ON_PERIOD」與「生命週期回呼」中引用 `Ekf` / `ekf_nav` 的段落，全部改為自給自足的最小範例或 pseudo code。
2. **「處理函式的參數順序」補上介面截圖**：放上 Block 編輯器裡各種 handler（`ON`、`ON_SYNC`、`ON_PERIOD`、`ON_CONFIGURE` 等）的建立與修改截圖，展示介面實際生成的函式簽名長什麼樣子、要怎麼改。
3. **調整章節順序**：目前「多個處理函式」與「ON_PERIOD」、「ON_SYNC 與 SYNC_TIMEOUT」之間夾了「處理函式的參數順序」等小節，結構斷裂；把各類處理函式（`ON`、`ON_PERIOD`、`ON_SYNC`）集中說明，參數順序與進階偵測放到相鄰且連貫的位置。
4. **「等待時間的偵測（`MAX_WAIT`）」補清楚說明與介面邊界**：
   - Block 編輯器（Spec Editor）可設定 `MAX_WAIT`（含 `fw::unbounded`）；
   - 圖檔上的單一實例覆寫（`max_wait: { port: 50ms }`）目前僅支援手改 `.graph.yaml`（不列入 UI 小修），在文件中註明並把觸發門檻、診斷解讀與設定方式說明仔細。
5. **「生命週期回呼與資料結束」補上 `activate` / `deactivate` 觸發機制**：不預設讀者熟悉 ROS 2 Lifecycle Node，明講一般單次執行與會反覆 `deactivate ↔ activate` 的三種情境（`ros2 lifecycle set`、`fw_sim` reset、`on_error: stop_box`），與 `basics.md` 互相呼應。
