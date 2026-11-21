# 4.4 共享狀態

> fw 框架計畫 · [目錄](README.md)

大型、需多方存取的狀態（如 RAM 中的地圖）提供兩種正式用法（快照與 `fw::Shared<T>`，共用同一套 copy-on-write 型別 `fw::TiledMap`）；另有由 filesystem 層提供的檔案資源 `fw::File`（見本節末）：

| | 快照（COW 型別經輸出埠流動） | `fw::Shared<T>` |
|---|---|---|
| 模型 | 不可變快照，切塊 copy-on-write | 可原地修改的共享資源，讀寫鎖 |
| 寫入者 | 單一 | 多個 |
| 傳遞 | 經一般輸出埠流動 | 宣告為資源埠，不流動 |
| 範圍 | 僅限同一行程框（行程內型別）；跨框需由 block 另行輸出可序列化版本（§4.5） | 僅限同一行程框 |
| 適用 | 讀多寫少、更新局部（建圖 → 定位／規劃） | 多寫入者、高頻原地更新（大型稠密 voxel 融合） |

## 快照：COW 型別經輸出埠流動

```
v1 ──► [tile0][tile1][tile2][tile3]     每個 tile = shared_ptr<const Tile>
v2 ──► [tile0][tile1'][tile2][tile3]    只複製被改的 tile，其餘共用
```

- **沒有獨立的 `Snapshot` 型別**（M4 S5 定案）：輸出埠本來就以指標傳 `Msg<const T>`，快照即「COW 型別的值從輸出埠送出、讀取端以 `latest` 取用」。同一個型別（如 `VoxelGrid`）可作為資源、block 輸出、地圖 plugin 輸出，型別 ID 一致，下游不需區分來源
- 寫入者（通常是 block 自己持有的成員）修改後以 `out = map_` 送出：複製只複製索引的根，tile 共用；之後再修改時才複製被改到的 tile
- 讀取者持有中的舊版本在放開前不會被釋放，無需鎖
- 單一寫入者由結構保證（一個輸出只屬於一個 block、fan-in 禁止），不另做檢查；下游收到後修改再送出是新的一條系譜
- 多個來源要更新同一份狀態時，建議模式為「各來源輸出編輯指令 → 單一 owner block 合併」；若無法如此拆分，改用 `fw::Shared<T>`（可搭配 `versioned`）

## `fw::TiledMap<Key, Tile, Hash>` 與 COW 型別（M4 S5 定案）

```cpp
fw::TiledMap<Key, Tile, Hash = std::hash<Key>>
const Tile* find(const Key&) const;     // 唯讀
fw::TileRef<Tile> edit(const Key&);    // 需要時先複製 tile；不存在時預設建構；以 ->、[]、set() 使用
bool erase(const Key&);
std::size_t size() const;
void for_each(fn(const Key&, const Tile&)) const;
void for_each_changed(const TiledMap& older, fn) const;   // 共用的子樹直接跳過，成本與差異成正比

struct VoxelGrid { double res; fw::TiledMap<Idx3, Block> tiles; };
FW_COW_TYPE(VoxelGrid, res, tiles);     // 列出全部成員，依宣告順序
```

- **稀疏的 key → tile**：tile 大小由使用者的 `Tile` 型別決定（如 `std::array<Voxel, 16*16*16>`），座標換算成 key 由使用者處理，框架不提供網格 helper
- **索引為持久化 hash trie（32 叉）**：複製整張 map 為 O(1)；寫入一個 tile 複製 O(log₃₂ n) 個索引節點加該 tile，成本與寫入範圍成正比、不隨地圖大小增加
- **複製時兩邊換新 token**：每個 TiledMap 帶擁有者 token，tile 與索引節點記錄建立它們的 token；`edit()` 遇到同 token 的直接原地改，否則先複製再蓋上自己的 token（同一次修改中同一 tile 只複製一次）。複製時副本與來源都換新 token（atomic），因此使用者結構的預設複製建構即正確，同一份處理函式在 `writer_pref`（原地）與 `versioned`（改副本）下都能用，`fw::Write<T>` 型別不變
- 文件說明：
  - 不小心的複製（傳值給 helper、`auto m = map_;`）會讓來源之後每個改到的 tile 多複製一次（每個 tile 一次，不累積）
- **`fw::TileRef<Tile>`**：`edit()` 不回傳 `Tile&`，回傳只有 `->`、`[]`、`set()` 的 TileRef（沒有 `*`，寫不出 `auto& t = *ref`）。每次使用都比對 map 的 epoch，失效後使用即拋例外（錯誤，於寫入前擋下，走處理函式的 `on_error`）。失效條件：map 被複製、指派、move、`erase`、銷毀；框架在資源寫入的處理函式返回時（`versioned` 發布前、`writer_pref` 放鎖時）使其失效，因此取自資源的 TileRef 只在該次呼叫內有效。`edit` 其他 key 不會使它失效（tile 各自配置，路徑複製只動索引節點）
- API 不提供 tile 的 `shared_ptr`：要留住舊 tile 唯一的方式是複製 map
- **`FW_COW_TYPE(T, 成員...)`**：宣告使用者結構為 COW 型別，須依宣告順序列出全部成員。編譯期檢查：每個成員只能是 `fw::TiledMap`、另一個 COW 型別或 trivially copyable 型別（純數值、`std::array` 等）；以成員位移與 `sizeof` 的排列比對漏列的成員。因此 `std::vector` 成員（每次寫入整份複製）、`vector<TiledMap>`（構造後才建立的 map）、自製的 `shared_ptr` 共用都在編譯期擋下。`fw::TiledMap` 本身即為 COW 型別
  - 檢查不到的：漏列的成員剛好落在對齊空隙且小於 8 位元組（只可能是純數值，不留住資料）
- registry 記錄型別是否為 COW 型別，manifest 的型別資訊一併列出
- `fw::TfBuffer` 已是不可變值，維持現有實作與 API

## `fw::Shared<T>`：多寫入者共享資源

```cpp
void fuse(const Cloud& c, fw::Write<VoxelGrid> map) { map->insert(c); }
void plan(const Pose& p, fw::Read<VoxelGrid> map, Path& out) { ... }

FW_REGISTER_ALGORITHM(fuse,
    INPUTS(("cloud", Cloud, trigger)),
    RESOURCES(("map", VoxelGrid, write)),
    OUTPUTS());
```

- 資源在圖上為獨立節點，由行程框持有，configure 時建立，可由 filesystem plugin 載入初始內容與持久化
- 存取模式在註冊時宣告（`read` / `write`）；**框架在呼叫處理函式前依宣告取鎖、返回後釋放**（只取該處理函式 `USES` 的資源），使用者不直接操作鎖（`fw::File` 不上鎖，見本節末）
- 同一 block 存取多個資源時，框架依全域固定順序取鎖，避免死結
- **取鎖由排程器在分派時進行**：排程器分派 block 前先嘗試取得其宣告的所有鎖，取不到就把該 block 延後（掛在資源的等待名單上），worker 轉去執行其他工作；資源釋放時再由排程器喚回等待者。等鎖的 block 不占用 worker 執行緒
  - `writer_pref` 的公平性由排程器維持：有寫入者在等待名單上時，新到的讀取者排在其後
- 鎖粒度預設為整個物件；型別可提供區域鎖介面（如依 tile 上鎖），框架據宣告的存取區域取鎖
- **鎖策略**（資源宣告時選擇）：

  | 策略 | 讀取端 | 寫入端 | 適用 |
  |---|---|---|---|
  | `writer_pref`（預設） | 最多等一次短的寫入 | 不會飢餓 | 寫入皆為短操作 |
  | `versioned` | 永不阻塞，取得最近一次發布的**完整版本**（可能稍舊） | 寫入者之間排隊；每次寫入複製被改的 tile 後發布新版本 | 讀取端重視即時、資料可切塊（voxel、格點地圖） |

  `versioned` 要求 COW 型別（`fw::TiledMap` 或 `FW_COW_TYPE`，不是則載入錯誤）；寫入者經 `fw::Write<T>` 取得的是最新版本的 COW 副本，而非原地修改
  - **複製成本**：只複製單次寫入改到的 tile，未改動的 tile 新舊版本共用，舊版本在最後一個讀取者釋放後以參考計數回收；成本與單次寫入範圍成正比，不隨地圖大小或執行時間累積。同一次函式呼叫內的多次修改合併為一個版本，同一 tile 只複製一次；tile 大小由 `Tile` 型別決定
  - 文件說明：會一次改寫大範圍的資源（如迴路閉合後整張地圖修正）改用 `writer_pref`，或在演算法設計上避免大範圍改寫（如以子圖位姿表達修正，tile 內容不動）；大範圍改寫很少發生時，也可以接受該次整份複製，換取讀取端永不等待（ORB-SLAM3 的評估見 `fw/docs/orbslam3_atlas_cow.md`）
  - 框架統計各資源被舊版本或副本留住的 tile 數，設了 `max_retained_tiles` 時超過即警示（見下方 S5 實作規則）

  另可於 block 註冊時宣告非阻塞讀取 `RESOURCES(("atlas", Atlas, read, NONBLOCKING))`：參數型別為 `fw::Optional<fw::Read<T>>`，寫入者持鎖時不等待、參數為空，由演算法自備替代方案。適用任何資料結構（如指標交錯的 Atlas），不需複製

  ```yaml
  resources:
    atlas: { type: Atlas, policy: writer_pref }
    grid:  { type: VoxelGrid, policy: versioned }
  ```
- 可選擇輸出「版本變更」事件埠，讓讀取者以 `trigger` 在資源更新後執行
- **`versioned` 實作規則**（M4 S5 定案）：
  - **讀取者**：永不等待、不進等待名單；處理函式開始時固定最新發布版本（`shared_ptr<const T>`），整次呼叫看到同一版，返回後放開；`fw::Read<T>` 型別不變。`NONBLOCKING` 讀取接到 `versioned` 資源允許、參數一定有值、不警示
  - **寫入者**：沿用 FIFO 等待名單，只與其他寫入者互斥；取得最新版本的 COW 副本，返回後發布（替換目前版本）再送出 `.version`。全取或不取時，`versioned` 的讀不占任何鎖，寫占寫入者位置；生命週期回呼、重啟、寫入者先於讀取者結束照 S4 規則
  - **例外**：`versioned` 不發布副本，整次寫入等於沒發生；`writer_pref` 會留下改了一半的內容（文件說明兩者差別）
  - **生命週期回呼**：與資料處理函式一樣經全取或不取取鎖（轉換期間沒有資料流動，鎖一定可取）；`versioned` 的寫入同樣在成功時發布，但不送版本事件（同 S4：生命週期的寫入不送 `.version`）
  - **留住的 tile 統計**（只用於統計與警示，不影響生命週期：tile 仍由參考計數回收）：每個 tile 建立時記到建立它的 map 的帳戶，只記一次；複製出的 map 拿新帳戶。框架依 `FW_COW_TYPE` 的成員清單，在構造資源後與每次發布前把資源的所有 map 綁到資源帳戶，發現某成員的 tile 屬外來帳戶（整張指派 / move / swap 進來）時整批改記到資源（O(n)）。歸屬跟著 map 走，與執行緒、範圍無關
    - `current` = 目前版本的 tile 數（各成員 `size()` 加總）；`retained` = 記在資源帳戶、但不在目前版本中的 tile（被舊版或副本留住），兩者皆精確
    - 位元組數 = tile 數 × `sizeof(Tile)`，標示為近似值（Tile 內部的 heap 不計）；索引節點不計
    - 另列全框的 TiledMap tile 總數（block 自己送出的快照不歸給資源，總數仍精確）
    - 警示：資源設了 `max_retained_tiles: N` 才發出，無預設值；只在剛超過時警示，回到門檻內後再超過才再警示
- **實作規則**（M4 S4 定案）：
  - **圖上的寫法**：資源宣告在行程框的 `resources:` 下（`atlas: { type: Atlas }`），以連線接到 block 的資源埠（`atlas -> tracking.atlas`）；讀或寫由 block 的 `RESOURCES` 決定。資源與 block 共用名稱空間。資源埠未接、型別不符、跨框、一個 block 的兩個資源埠接到同一資源為載入錯誤。S4 以 `T` 的預設建構產生初始內容；`store:` 見下方 `fw::File` 的實作規則（M4 S7）
  - **參數**：`read` 對應 `fw::Read<T>`、`write` 對應 `fw::Write<T>`（不符為編譯期錯誤）；單一處理函式的簡寫依 INPUTS、RESOURCES、OUTPUTS 的順序；`NONBLOCKING`（只限 read）為 `fw::Optional<fw::Read<T>>`
  - **取鎖**：處理函式執行前取得它 `USES` 的所有鎖，全部取得或一個都不拿（取到一半即放回），不會拿著部分鎖等其他鎖，因此不會死結；取不到時工作掛在該資源的等待名單上，worker 去做別的事，資源釋放時依名單順序重試。處理函式返回後先放鎖再送輸出。鎖為框架自己的計數器（需要試取與等待名單）
  - **公平性**：等待名單依到達順序（FIFO）。比等待中的寫入者先到的讀取者先執行，後到的排在寫入者後面；讀寫雙方都不會被餓死
  - **生命週期**：configure 時於所有 block 之前建立，cleanup 時於所有 block 之後銷毀；block 重啟時資源保留；生命週期回呼可 `USES` 資源並照樣取鎖
  - **與 EOS、排空的互動**：等鎖算未完成的工作（框不會因此被判定為靜止）。處理函式內沒有會等待的操作（`ctx.call()` 為非同步、`fw::parallel_for` 不取鎖），例外時照樣放鎖，因此鎖一定會被放開；唯一的例外是處理函式卡住不返回，與資源無關，屬 watchdog（§8），deactivate 受 `stop_timeout` 限制
  - **版本事件埠**：每個資源自帶輸出 `<資源>.version`（`fw::ResourceVersion`，遞增版本號），寫入的處理函式放鎖後送出，時間戳記沿用該次寫入的觸發時間戳記；可接到 trigger 埠。所有寫入者結束後才結束；寫入者 → 版本 → 寫入者算環上的邊
  - **寫入者先於讀取者結束**：加入 R6 等待圖（讀取者的結束等待所有寫入者的結束），因此互相讀寫成環（A 寫 R1 讀 R2、B 寫 R2 讀 R1）、寫入者被自己資源的版本埠觸發，都在載入時報錯；寫入者永不結束時，讀取者的 `ON_EOS` 永遠不會被呼叫的警示同樣適用。互相讀寫的環若之後證明需要，再考慮讓資源埠選擇不參與 EOS 排序
  - **統計**：每個資源的讀 / 寫取得次數、等鎖時間與持有時間（直方圖，含最大值）；不設持有太久的門檻（框架不猜），由編輯器顯示
  - manifest 列出 block 的 `RESOURCES`（名稱、型別、讀寫、`NONBLOCKING`）
  - 實作要點：同時鎖住涉及的所有資源的內部鎖（依位址固定順序）後一次決定「全取或排隊」，別人看不到短暫持有又放回的鎖，不會漏掉喚醒；喚醒在放開 block 鎖之後統一處理；排隊中的 block 若已不能執行（停止、重啟、資料被丟棄）即離開名單，不擋住後面的人；`ON_EOS` 與重啟時的生命週期回呼不經分派，於執行時依同一名單等待取鎖
- 跨行程框存取由編輯器擋下；需跨行程共享時，由某個 block 定期匯出可序列化版本
- 注意：鎖在整個函式呼叫期間持有；長時間持有會延後其他存取者，避免長時間持有資源是使用者的責任，框架不做阻擋，文件需說明

## `fw::File`：檔案資源（函式庫自行讀寫檔案時）

有些函式庫在運算中途同步讀寫自己的檔案（如 RTAB-Map 的 sqlite 資料庫：偵測到迴路時，在同一次 `process()` 內從資料庫讀回舊節點），無法改經寫入埠。此時由 filesystem plugin 提供檔案資源，演算法只拿來用：

```cpp
FW_REGISTER_ALGORITHM_CLASS(Rtabmap, ...,
    RESOURCES(("db", fw::File, read_write)),       // 只宣告需要一個可讀寫的檔案，不含 URI
    ON_CONFIGURE(&Rtabmap::on_configure, USES("params", "db")));

void Rtabmap::on_configure(const RtabParams& p, fw::File& db) { rtabmap_.init(p, db.path()); }
```
```yaml
resources:
  db: { plugin: "data://maps/site.db", create_if_missing: true, backup_on_open: true, keep: 5 }
  # 重播用的圖：db: { plugin: "data://maps/site.db", copy_on_open: true }   不會改到原檔
```

- **分工**：plugin 負責檔案管理（URI 轉路徑、建立資料夾、不存在時建立或報錯、開啟前備份、改用複本、收尾後封存與清理）；演算法只把路徑或 handle 交給函式庫，不含任何檔案管理邏輯
- **備份與還原**：
  - `backup_on_open` 保留最近 N 份（`keep: 5`），存於 plugin 管理的備份資料夾（`<檔案>.backups/`，不放 `.fw/`），檔名含時間戳記
  - 輪替時**永遠保留最新一份 clean 備份**，不計入 N：否則連續崩潰重啟 N 次後，備份會全是 after_crash，好的版本被輪替掉
  - plugin 在使用者全部正常收尾（cleanup / EOS 完成）後寫入「正常關閉」標記；每份備份因此標示為 **clean**（上次正常關閉）或 **after_crash**（上次未正常關閉，檔案可能寫到一半）
  - 開檔時發現上次未正常關閉：依 `after_crash` 設定處理，預設 `use_as_is`（照用並回報 degraded，框架不猜測）；設 `restore_last_clean` 則自動改用**最新一份 clean 備份**，並記錄被替換的檔案
  - plugin 型別可提供驗證函式（如 sqlite 的 `PRAGMA integrity_check`）；有驗證時，「最新一份 clean」改為「最新一份 clean 且驗證通過」；全部不通過則 configure 失敗並回報 error
  - 手動還原：`fw data backups <uri>` 列出各備份的時間與標示，`fw data restore <uri> --backup <n>` 還原；只能在使用該檔案的行程框都停止時執行，由 `fw_agent` 替換檔案（執行中檔案歸 plugin 所有，見 §4.8）
- 只接受路徑的函式庫用 `path()`；接受 handle 的可使用更具體的型別（如記憶體映射檔 `fw::Mmap<T>`）
- **獨占以靜態檢查保證，不在執行期上鎖**：函式庫會在任意時間、甚至自己的執行緒讀寫檔案，逐次呼叫上鎖沒有意義。同一 URI 在整張圖中只能有一個 `read_write` 使用者，可有多個 `read` 使用者；由編輯器與 `fw_container` 載入時檢查（與 §4.8「同一資料 URI 單一寫入者」為同一條規則）
- **生命週期**：資源在 configure 時先於使用它的 block 準備好，生命週期回呼以 `USES` 取得資源（如上例的 `ON_CONFIGURE`）；所有使用者 `ON_EOS` / cleanup 完成後，plugin 才封存與釋放
- 函式庫內部的 IO 是否阻塞，框架無法控制，由 block 自行負責；能用寫入埠的情況（只在結束時存檔）優先使用寫入埠
- 函式庫在檔案中另存參數時（如 RTAB-Map 可從資料庫載入上次的參數），block 包裝層必須關閉該行為，參數只來自 `config://`（見 §5 第三方函式庫整合原則）
- 跨行程框：各行程框以各自的資源節點綁定同一 URI，獨占規則跨框一併檢查
- **實作規則**（M4 S7 定案，F1–F13）：
  - **宣告**（F1）：`read` 對應 `const fw::File&`、`read_write` 對應 `fw::File&`；`fw::File` 用 `write` / `NONBLOCKING`、`fw::Shared` 用 `read_write` 為編譯期錯誤。不上鎖、不進等待名單、沒有 `.version` 埠、不加入「寫入者先於讀取者結束」；任何處理函式皆可 `USES`。介面只有 `path()`、`uri()`
  - **圖上寫法**（F2）：資源寫 `plugin:` 即為 `fw::File`，與 `type:` 同寫為錯誤；`plugin` 目前只接受 `data://`（自訂檔案 plugin 暫不提供）；`data://` 接到一般埠為錯誤
  - **資料夾**（F3）：URI 以 `/` 結尾為資料夾，備份與複本為整個資料夾的遞迴複製
  - **`fw::Mmap<T>`**（F4）：延後，有實際需求再做
  - **狀態標記**（F5）：`<檔案>.backups/state.json`（`state: open / clean`、`box`、`pid`、`since`），未開備份也建立；configure 時寫 `open`，所有使用者 cleanup 完成後寫 `clean`；block 重啟不改標記。實作時決定：沒有 `state.json`（第一次由 fw 管理）視為 clean；任一使用者 cleanup 拋出例外，或 configure 中途失敗，都不寫 clean（下次依 `after_crash` 處理）；只有 `read` 使用者時不寫標記
  - **開檔順序**（F6）：讀標記 → `backup_on_open` 時備份目前檔案（依標記標 clean / after_crash，崩潰時的檔案因此保留）→ after_crash 時依設定：`use_as_is` 照用並轉 degraded；`restore_last_clean` 改用最新一份 clean（且驗證通過）的備份，沒有可用備份則 configure 失敗並回報 error。備份檔名 `<YYYYmmdd-HHMMSS>-<clean|after_crash><副檔名>`，先寫 `.partial` 再改名
  - **選項組合**（F7，皆為載入錯誤）：`restore_last_clean` 需要 `backup_on_open`；`copy_on_open` 不可與 `backup_on_open`、`after_crash`、`create_if_missing` 同用；只有 `read` 使用者的資源不可寫 `backup_on_open`、`after_crash`、`create_if_missing`
  - **`keep`**（F8）：`backup_on_open` 時必填，框架不猜預設值
  - **`copy_on_open`**（F9）：複本在 `<檔案>.backups/copy-<box>-<start>`，cleanup 時刪除，崩潰留下的複本於下次開檔時刪除；使用者拿到複本，可為 `read_write`；複本不計入原檔的單一寫入者檢查（原檔只被讀）
  - **驗證函式**（F10）：`FW_REGISTER_FILE_VALIDATOR("sqlite", fn)`（`fn(path)` 回傳成功或錯誤字串）寫在 block 函式庫；圖上明寫 `validate: sqlite`，不依副檔名猜；名稱未註冊為載入錯誤；只用於挑選還原的備份；框架不內建 sqlite 驗證
  - **跨框**（F11）：選項只寫在 `read_write` 那一框的綁定，`read` 框只能寫 `plugin:`；`read` 框開檔時檔案不存在為 configure 錯誤。已知限制：跨框沒有啟動順序，寫入框建立或還原檔案時，另一框的讀取者可能看到舊檔或不存在，文件說明、框架不處理
  - **`fw data`**（F12）：`fw data backups <uri>`、`fw data restore <uri> --backup <n>` 經 `fw_agent` 執行，專案根同 `fw params`；每個容器連上時回報它持有的 `fw::File` 實際路徑，有連線中的容器持有即拒絕；還原前先把目前檔案備份一份（標示依 `state.json`）
  - **資源的 `store:`**（F13）：`atlas: { type: Atlas, store: "data://maps/atlas.bin", backup_on_open: true, keep: 3 }`。型別以 ADL 提供 `fw_save(const T&, const std::filesystem::path&)` / `fw_load(T&, const std::filesystem::path&)`，註冊資源埠時編譯期偵測（同 `cow_ops`），沒有卻寫 `store:` 為載入錯誤。configure 時載入（不存在時需 `create_if_missing` 才以預設建構，否則錯誤）；cleanup 時於所有使用者結束後儲存（`.partial` → fsync → 改名），`versioned` 存最後版本。整檔原子寫入，崩潰不會留下半寫的檔案，因此 `after_crash` 不適用（寫了為錯誤），`backup_on_open` / `keep` 照用。執行中定期或手動存檔暫不提供（需另設觸發埠）。實作時決定：configure 失敗或有使用者 cleanup 拋出例外時不儲存（警示），檔案維持上次的內容
