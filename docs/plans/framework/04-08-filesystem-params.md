# 4.8 filesystem 與參數系統

> fw 框架計畫 · [目錄](README.md)

- **定址**：統一 URI，例如 `config://sensors/lidar.yaml#/extrinsic/rotation`；前綴決定由哪個 plugin 處理
- **plugin 機制**（M4 定案，不用 pluginlib）：以註冊巨集宣告（與 block 同一套），放在 `filesystem/plugins/`，由 `fw_add_blocks()` 收集進 package 的 `.so`，寫進 manifest，經 ament index 發現、依 manifest 只載入用到的 `.so`、做同一套載入時檢查與 ABI 版本檢查。理由：pluginlib 不知道埠型別，仍須另做型別註冊（資訊重複兩處），且需另寫 XML、錯誤要到執行期才發現；代價是 `ros2 plugin list` 看不到，現成的 pluginlib plugin 須包一層（filesystem plugin 是框架專屬介面，不會有現成 plugin 符合）。plugin 內部實作自由，但對外能力必須註冊為具型別的埠，框架依宣告得知各埠角色，不猜測：`OUTPUTS` 為資料來源、`INPUTS` 為寫入埠（trigger 輸入，plugin 因此是 EOS 的下游；`ON_EOS` 等背景寫入完成才返回，即「寫完才結束」）、`SERVES` 為寫入確認：
  - **資料來源型**（參數、標定、地圖）：圖上為輸出埠，演算法當一般輸入使用
  - **輸入驅動型**（如依 pose 提供周邊地圖）：有輸入埠的資料來源，見下方 disk–RAM 共構
- **請求 / 回應**：使用呼叫連線（§4.3）。定期執行、只需讀最新結果的請求者，也可用一般連線表達，其中一條須為 `latest`（否則違反 R1）
- **執行期形式**：每個 (URI, 行程框) 一個框內節點，統計與健康狀態照一般 block 處理，名稱為 URI（同一 URI 用在多個框時為 `URI@框名`；子圖裡的 URI 見下一點）；輸出不計資料年齡（參數與檔案不是感測資料）。plugin 在所有 block configure 之前 configure、activate 之前 activate，deactivate / cleanup 在 block 之後。只接 latest 埠的來源不是觸發源頭，不影響框的結束（§4.3）
- **子圖裡的 URI**（[子圖後續計畫](../2026-12-07-plan-subgraph-followup.md) §1.3 A、B，§6.1）：
  - `out://`、`state://`、`data://` 是實例自己的：寫到 `<前綴>/<實例>/…`；讀取的 `data://` 先找實例的檔案，再找共用的檔案；私有資源的 `data://` 第一次使用時由共用的檔案複製到實例的路徑。節點名稱 `<實例>:<URI>`。
  - 已安裝的子圖（`pkg://P/…`，P 不是放置它的專案）：`config://` 只讀 `share/P/config/`；其他前綴先找放置它的圖的執行期資料夾，再找 `share/P/`；寫入在執行期資料夾。不屬於實例的檔案的節點名稱為 `P:<URI>`，同一個套件的實例共用。
  - 套件自有、plugin 要讀的檔案由專案以 `install()` 安裝到 `share/<套件>/<前綴>/`，fw 不另設機制。
  - 實例的 `config` 接腳（只限最外層的實例）接一個覆寫檔 `config://<檔>[#/<片段>]`：最上層的鍵是子圖讀的 config 檔（巢狀為 `<實例>/<檔>`），map 深合併、清單與純量取代；讀取順序為預設檔 → 覆寫檔 → 未提交的變更，錯誤指出覆寫檔的行號。接了覆寫的實例，其 `config://` 是實例自己的節點 `<實例>:config://<檔>`，熱更新也看覆寫檔。`fw params set <實例>:'config://<檔>#/<鍵>'` 與提案都寫進覆寫檔（鍵為 `<片段>/<檔>/<鍵>`）；沒接覆寫時已安裝子圖的 config 唯讀，有提案時 `fw check` 警告。
- **plugin 的寫法**（M4 定案）：比照 algorithm 的 class 形式，生命週期回呼相同；`config://` 為框架內建

  ```cpp
  struct VocabPlugin {
      void on_configure(fw::PluginContext& ctx) { ctx.emit("vocab", load_orb_vocabulary(ctx.path())); }  // path()：解析後的實際路徑
  };
  FW_REGISTER_FS_PLUGIN(VocabPlugin, PREFIX("vocab"),
      OUTPUTS(("vocab", ORBVocabulary, GUARANTEED)),     // GUARANTEED：configure 完成時必定有值（保證初值）
      ON_CONFIGURE(&VocabPlugin::on_configure));
  ```
- **`config://` 的輸出型別由連線決定**：輸出埠為泛型，型別取自接到的參數埠的 `FW_PARAMS` 結構；同一 URI（含片段）接到不同結構的埠為載入錯誤（改用不同片段）
- **前綴即資料夾名稱**（M4 定案）：`<prefix>://x` 一律對應 `<專案根目錄>/<prefix>/x`（`config://` → `config/`、`bags://` → `bags/`、`vocab://` → `vocab/`），plugin 只宣告前綴，不能另指資料夾；看到 URI 就知道檔案在哪。兩個 plugin 宣告同一前綴為載入錯誤；所有訊息附上解析後的實際路徑
- **URI 片段**：`#/a/b` 為 JSON Pointer，指到 YAML 內的子樹，型別驗證針對片段進行
- **多輸出的 plugin**：只有一個輸出時連線直接寫 URI；有多個時寫 `map://site.pbstream:snapshot -> loc.map`（`:` 後為埠名稱），沒寫埠名或埠名不存在為載入錯誤並列出可用的埠。URI 的路徑不可含 `:`
- **plugin 的參數埠**（M4 S9，G9）：plugin 也可宣告 `PARAMS(T)`（latest 埠 `params`），以 `ctx.params<T>()` 取值，與 driver 相同；圖上為 URI 接 URI：`config://ws.yaml -> maps://site/:params`（終點不寫埠名時即 `params`）。終點 URI 在多個行程框各有實例時，每個實例各接一份（參數來源每框一份）。其他 URI 接 URI 的連線仍為錯誤
- **背景執行緒送出**：回呼拿到的 `PluginContext&` 只在該次回呼內有效；plugin 自己的執行緒以 `ctx.keep()` 取得可跨執行緒使用的 `std::shared_ptr<PluginContext>`，有效到該 plugin 的 `ON_CLEANUP` 返回為止（plugin 須在此之前停止自己的執行緒）
- **參數埠沒接連線**：`FW_PARAMS` 的每個欄位都有 `DEFAULT` 時取預設值（值完全來自程式碼明寫的 `DEFAULT`）；有欄位沒有 `DEFAULT` 時為載入錯誤，列出缺少的欄位
- **參數的連線**：algorithm 與 driver 一律以連線接到參數埠（`config://orb.yaml -> orb_l.params`），圖上只有一種寫法。algorithm 的參數埠是 latest 輸入；driver 以 `PARAMS(T)` 宣告參數埠，程式以 `ctx.params<T>()` 取最新值（回傳 `Msg<T>` 快照（唯讀），持有期間不變，要新值再呼叫一次，不會在一次迴圈中途看到半套參數）。兩者都隨熱更新換新值。自動更新的 member 綁定暫不提供：會繞過 `USES`，且對 driver 與 `FW_REENTRANT` 不安全；需要時再加，不影響既有 APIblock 實例沒有 `params` 鍵（寫了即為未知鍵錯誤）
- **參數來源每框一份**：參數類來源（`config://`、`calib://` 等）在每個用到它的行程框中各建一份實例，參數連線永遠在框內（`FW_PARAMS` 結構不是 `.msg`，無法跨框）；調參時由 `fw_agent` 送往所有持有該 URI 的行程框
- **生命週期回呼的 latest 埠**：`ON_CONFIGURE` / `ON_ACTIVATE` 執行時資料還沒開始流動，`ON_DEACTIVATE` / `ON_CLEANUP` 時也不保證每個埠都收到過值。因此生命週期回呼 `USES` 的 latest 埠若不是接保證初值的來源，必須宣告為 `fw::Optional`（沒有值時為空），否則為載入錯誤並說明原因
- **保證初值**：資料來源型 plugin 的型別宣告 configure 完成時是否必定有值（參數來源、`calib://`、`map://`、`vocab://` 等是；`state://` 與輸入驅動型不是）。接到這類來源的 latest 埠：R2 豁免（§4.3）、activate 時先於 driver 送出（§5）、可被 `ON_CONFIGURE` / `ON_ACTIVATE` 等生命週期回呼 `USES`（§4.1）。filesystem 資料來源先於 block configure
- **大型資料 plugin 全系統一份**：地圖工作集、詞袋等大型資料 plugin 只能有一個實例，避免記憶體與 IO 加倍；plugin 以 `ONE_INSTANCE` 宣告，同一實際路徑（解開 symlink）在整張圖（所有行程框、所有 URI 寫法）只能有一個實例，由編輯器與 `fw_container` 載入時檢查（M4 S9，G8）；其輸出為行程內型別，用到它的 block 必須與它同框（跨框的行程內型別規則已擋下）
- **參數即資料**：參數不使用 ROS 參數機制。`config://` 節點讀取使用者格式的 YAML，以輸出埠送出，演算法以 `latest` 輸入接收，型別由 `FW_PARAMS` 宣告；使用者不需撰寫 `ros__parameters` 格式
- **唯一真值**：參數值只來自 YAML 檔（與執行中的暫存層），圖描述檔與 launch 只綁定 URI，不能覆寫參數值
- **「接到哪裡」在圖、「怎麼運作」在參數**：資料 URI、外部 topic 與 service 名稱描述 block 接到哪裡，屬於圖描述檔（與 `expose` 同類）；裝置設定、播放速率等行為才是參數。外部名稱改變等於改接線，需重啟行程框，不適用參數的熱更新與暫存層
- **執行中熱更新**：plugin 監看檔案變更 → 送出新值 → 下游以 `latest` 取得
- **熱更新的實作**（M4 S2 定案）：
  - 每個行程框一條監看執行緒（一般排程，不影響即時性），從 configure 到 cleanup 都監看；inactive 時照常更新 latest 值（不觸發處理），activate 後 block 即拿到最新值
  - **以「寫入已完成」的事件判斷，不靠等待時間**：Linux 監看檔案所在的資料夾（編輯器「寫暫存檔再改名」後原檔已不存在），只在 `IN_CLOSE_WRITE`（寫入者關檔）與 `IN_MOVED_TO`（改名完成）時讀檔，寫多久都不影響；檔案經 symlink 放在其他磁碟時，連結與實際檔案的資料夾都監看。讀檔前後各取一次大小與修改時間，不同即表示讀的期間被改了而重讀（相同不代表沒改）。**不以大小、修改時間、inode 判斷內容是否改變**：Linux 的檔案時間粗粒度，同一個 tick 內寫入相同大小的新內容，三者全都不變（M4 S5 發現並修正）。監看在 plugin 讀檔**之前**就開始，configure 結束前收到的事件先記下，configure 完成後補送，因此讀檔之後的變更不會漏掉。macOS（只用於開發）沒有關檔事件，輪詢 500 ms，連續兩次大小與修改時間不變才讀
    - 2026-11-16 補定（程式碼審視 B2）：資料夾加不進 inotify 時（資料夾還不存在，或使用者的 watch 用完，後者 `errno` 為 `ENOSPC`），不再無聲地失去熱更新：stderr 印出 `fw: <路徑> is checked for changes every 500 ms instead of being watched: <原因>`（`ENOSPC` 時附上調高 `fs.inotify.max_user_watches` 的提示），該路徑改為每 500 ms 輪詢，大小與修改時間連續兩次相同才視為寫完（與 macOS 的做法相同）。其餘路徑照常走 inotify。測試：`reload` 的 `a_file_whose_folder_cannot_be_watched_is_polled`
  - 剩下框架擋不住的情況（文件說明）：寫入工具分多次「開檔、寫、關檔」才寫完，而中間某次關檔時內容恰為合法但不完整的 YAML，中間值可能被套用；建議原子存檔，`fw params set` / commit 由 `fw_agent` 寫檔，一律原子寫入
  - 同一檔案只解析一次（以檔案內容為快取鍵），各片段共用；每個 plugin 實例只比對自己的片段（標準文字比對，只改註解或排版不重送），有變才送
  - 失敗（使用者直接改檔）：YAML 語法錯或驗證不過時保留舊值、該實例轉 degraded 並附所有錯誤（含行列號）；檔案被刪除時保留舊值、轉 degraded；改好或重新出現後恢復並送出新值。同一組錯誤只記一次日誌
  - 新值以 latest 送出（時間戳記為當下 ROS 時鐘），處理函式下次被呼叫時才拿到，不會在執行中途改變；driver 下次呼叫 `ctx.params<T>()`。`ON_CONFIGURE` 不重跑：只在 configure 用到的參數（如模型路徑）熱更新不生效，需重新 configure（文件說明，框架無法得知哪些欄位只在 configure 用到）
  - 使用者 plugin 以選用的 `ON_FILE_CHANGED(&Cls::fn)` 接收變更：有宣告的才監看其 `ctx.path()`，變更時呼叫（與該 plugin 的生命週期回呼互斥），plugin 自行重讀並 `ctx.emit`；沒宣告的（如只載入一次的詞袋）不監看
  - 重算生效值集中在一處：S2 只有 YAML 的值，S3 再疊上暫存層，監看流程不變
- **檔案與記憶體的同步**：生效值 = YAML 值疊上暫存層（暫存層優先）。任何變更（檔案被修改、線上修改進暫存層、commit、discard）都只做同一件事：重算生效值，與上次送出的比較，有變才送出。commit 寫回 YAML 後重算的值與記憶體相同，不重送；discard 後回到 YAML 的值並送出；重新啟動只讀 YAML
- **線上修改只經官方 API**：編輯器與 CLI 不直接寫 YAML，而是送「URI#/路徑 = 值」給 `fw_agent`（`fw params set config://cam.yaml#/fx 612.5`；M6 的 VS Code extension 經 unix socket 用同一 API）。`fw_agent` 依 manifest 中的 `FW_PARAMS` schema 檢查型別、`RANGE`、群組，不合法當場拒絕並附原因，合法才進暫存層並熱更新；寫檔只發生在 commit，只替換該 key 的文字
- **型別驗證**：演算法註冊時宣告參數結構，啟動時自動驗證 YAML，編輯器據此產生參數表單。configure 時驗證失敗為載入錯誤（列出檔名、行列號、欄位、期望與實際值）；熱更新時（使用者直接改檔）失敗則保留舊值、該來源轉 degraded 並附訊息，檔案改對後恢復，不送出半套參數
- **大型資源**：plugin 統一作為「快照提供者」，輸出 COW 型別（如含 `fw::TiledMap` 的地圖型別），與建圖演算法輸出相同型別，下游不需區分來源

## disk–RAM 共構（資料大於 RAM）

採**推送式工作集**，演算法不自行從 disk 拉取：

```
pose ──► [Map plugin] ──► 快照（只含已載入 RAM 的 tiles）──► 定位／規劃
            │  依 pose 預載周邊 tiles、LRU 淘汰
            ▼
          disk（tile 檔）
```

- plugin 在背景執行緒做 IO 與預載，輸出的快照只含已在記憶體中的 tile；演算法不會因 disk IO 阻塞
- 缺少的 tile 明確標示為「不在工作集」，由演算法決定處理方式
- 淘汰：從工作集移除；仍被舊快照持有的 tile 由參考計數留住，放開後才釋放（API 不提供 tile 的 `shared_ptr`，§4.4）
- 寫回：tile 不可變，變更過的 tile 於背景寫回 disk（write-behind），存檔不需暫停系統
- **實作規則**（M4 S9 定案，G1–G9）：
  - **形式**（G1）：框架不內建工作集 plugin，而是提供函式庫 helper `fw::WorkingSetLoader<Key, Tile, Hash>`，放在使用者 plugin 類別中當成員；helper 負責背景 IO 執行緒、預載、預算、淘汰、髒 tile 寫回、送出快照。tile 檔格式與「周邊」的定義由使用者提供（框架不猜）：
    ```cpp
    using MapWS = fw::WorkingSet<Idx2, Tile>;
    FW_REGISTER_TYPE(MapWS, "app/MapWS");
    struct WsParams { std::size_t max_tiles; };   // FW_PARAMS，max_tiles 無 DEFAULT
    struct MapPlugin {
        fw::WorkingSetLoader<Idx2, Tile> ws;
        void on_configure(fw::PluginContext& ctx) {
            fw::WorkingSetLoader<Idx2, Tile>::Options o;
            o.max_tiles = ctx.params<WsParams>()->max_tiles;
            o.file = [](const Idx2& k) { return std::to_string(k.x) + "_" + std::to_string(k.y) + ".tile"; };
            o.read = &read_tile;     // Tile read_tile(std::istream&)
            o.write = &write_tile;   // void write_tile(const Tile&, std::ostream&)
            ws.start(ctx, "map", std::move(o));
        }
        void on_focus(fw::PluginContext&, const Pose& p) { ws.want(keys_around(p)); }   // 依優先順序排好的 key
        void on_edits(fw::PluginContext&, const TileEdits& e) { for (auto& [k, t] : e.tiles) ws.apply(k, t); }
        void on_eos(fw::PluginContext&) { ws.flush(); }
        void on_cleanup(fw::PluginContext&) { ws.stop(); }
    };
    FW_REGISTER_FS_PLUGIN(MapPlugin, PREFIX("maps"), ONE_INSTANCE, PARAMS(WsParams),
        ON(("focus", Pose, trigger, QUEUE(1, drop_oldest), COALESCE), &MapPlugin::on_focus),
        ON(("edits", TileEdits, trigger, QUEUE(64, drop_newest)), &MapPlugin::on_edits),
        ON_EOS(&MapPlugin::on_eos), OUTPUTS(("map", MapWS)),
        ON_CONFIGURE(&MapPlugin::on_configure), ON_CLEANUP(&MapPlugin::on_cleanup));
    ```
  - **圖上的寫法**（G2）：`pose -> maps://site/:focus`、`maps://site/:map -> loc.map`（latest）、`config://ws.yaml -> maps://site/:params`。URI 以 `/` 結尾為資料夾，tile 檔在其中（`file(key)` 回傳相對路徑）。輸出不是 `GUARANTEED`
  - **輸出型別**（G3）：`fw::WorkingSet<Key, Tile, Hash>` 本身即 COW 值（內含兩張 `fw::TiledMap`：tile 與狀態），沒有另外的快照型別。`find(key)` → `const Tile*`；`state(key)` → `loaded`（在 RAM）/ `loading`（要求了、還在讀）/ `absent`（disk 上沒有）/ `failed`（讀取失敗）/ `outside`（不在要求範圍）；`size()`、`for_each`、`for_each_changed`。使用者以 `FW_REGISTER_TYPE` 給它型別名稱（行程內型別，可宣告 `VIEW`）
  - **送出時機**（G4）：一批載入（或套用的編輯、淘汰）完成後送出一次，同一批合併為一個版本；一批 = 載入佇列清空，或已累積 `batch` 個 tile（選項，預設 16）。時間戳記為當下 ROS 時鐘，不計資料年齡
  - **預算**（G5）：`max_tiles` 必填（建議來自參數埠），框架不設預設值。超過時從不在目前要求範圍內的 tile 依 LRU 淘汰；要求範圍本身超過預算時只載入優先順序在前的 `max_tiles` 個，轉 degraded 並警示一次，回到預算內後恢復。讀取者持有的舊快照照樣留住 tile
  - **寫回**（G6）：採「編輯指令 → 單一 owner」模式（§4.4）：建圖演算法輸出 tile 的變更，接到 plugin 的寫入埠，handler 以 `ws.apply(key, tile)` / `ws.erase(key)` 套用，語意為整個 tile 取代；被套用的 tile 標為髒，背景寫回。髒 tile 寫完才能淘汰；寫入失敗時轉 degraded、保留為髒，1 秒後重試，其他髒 tile 照常寫回（失敗的 tile 無法淘汰，期間可能超過 `max_tiles`，統計標示）。`flush()`（`ON_EOS`）與 `stop()`（cleanup）寫完所有髒 tile 並 fsync 後才返回，因此「寫完才結束」沿用 §4.8 的寫入埠
  - **tile 檔的崩潰安全**（G7）：tile 檔由 helper 讀寫（使用者的 `read(std::istream&)` / `write(const Tile&, std::ostream&)` 只處理內容），每個 tile 先寫 `.partial`、fsync 再改名，單一 tile 不會寫到一半；`erase` 刪除該檔。文件說明：崩潰時 disk 上可能新舊 tile 並存（不做 journal）
  - **全系統一份**（G8）：plugin 宣告 `ONE_INSTANCE`（見上方「大型資料 plugin 全系統一份」）
  - **參數**（G9）：plugin 的 `PARAMS(T)` 與 `ctx.params<T>()`（見上方「plugin 的參數埠」）
  - **執行緒**：每個 helper 一條 IO 執行緒，依序處理：擋住淘汰的髒 tile → 依優先順序載入 → 其餘髒 tile；`want()` 與 `apply()` 只登記並喚醒它，不做 IO，因此 plugin 的寫入執行緒不會被 disk 擋住。淘汰順序為一條串列（不在要求範圍內、在記憶體中的 tile，最久沒被要求或修改的在前），取淘汰對象、移動、移除皆為 O(1)；髒 tile 另存集合，載入以游標前進，`want()` 的成本只與新舊要求範圍的大小成正比，與工作集大小無關。讀取失敗轉 degraded，該 key 標為 `failed`，下次 `want()` 不再包含它之後重新要求才重試
  - **統計**：`ws.stats()`（`loaded`、`loading`、`dirty`、`loads`、`writes`、`evictions`、`failures`、`over_budget`）；健康狀態經 `ctx.report`
  - **決定於使用者之外**（實作時決定，見回報）：helper 與值型別分開命名（`WorkingSetLoader` / `WorkingSet`）；`failed` 狀態；`batch` 預設 16

## 參數結構

參數結構於註冊時宣告，用於 YAML 驗證、編輯器表單與存檔規則。**群組**同時是 UI 分組與存檔的最小單位：

```cpp
FW_PARAMS(CameraParams,
    GROUP("intrinsic", PERSIST(ask),
          FIELD(fx, RANGE(0, 5000)), FIELD(fy, RANGE(0, 5000)),
          FIELD(cx), FIELD(cy)),
    GROUP("extrinsic", PERSIST(ask),
          FIELD(rotation), FIELD(translation)),
    GROUP("debug", PERSIST(never),
          FIELD(draw_features, DEFAULT(false), DESC("在影像上畫出特徵點"))));
```

- `FIELD`：成員名稱即 YAML key（可另指定），選填 `DEFAULT`、`RANGE`、`DESC`。型別限數值、bool、string、固定長度陣列、`std::vector` 與巢狀 `FW_PARAMS`，其他型別為編譯期錯誤（寫回 YAML 時才能表達）。YAML 中有結構沒有的 key 為錯誤（附 did you mean）；缺少沒有 `DEFAULT` 的欄位為錯誤
- 不寫 `GROUP` 的欄位歸入預設群組（`PERSIST(ask)`）
- `PERSIST(ask)`：預設，執行中的變更需經使用者確認才寫檔
- `PERSIST(never)`：只在執行期有效（除錯開關等）；此類群組沒有 commit，演算法提案一律立即生效
- `APPLY(immediate)`：演算法提出的值不等 commit 即生效（預設為 commit 後生效，見下方）
- 參數不提供自動寫檔（狀態類資料見 §4.8 `state://`）

## 執行中變更與存檔

**YAML 檔為真值，執行中的變更先進暫存層（pending）**：

```
YAML 檔（真值）──載入──► 生效中的參數 ◄── 暫存層 ◄── 編輯器即時調參
                                           ◄── 演算法提出的值（標定結果等）
                              │
                   使用者檢視差異、勾選群組
                              ▼
                      批次寫回 YAML（commit）
```

- 編輯器與 CLI 的變更立即生效（熱更新），但不寫檔
- **演算法提出的值預設 commit 後才生效**（例如線上標定的外參，未經審核不套用）；群組可宣告 `APPLY(immediate)` 讓提案立即生效，用於演算法自行調整、可隨時捨棄的參數
- 暫存層對同一 key 只保留最新值（每幀提案的演算法不會堆積大量紀錄），差異畫面顯示「YAML 值 → 最新暫存值」
- 同一群組必須一起存或一起捨棄（例如外參旋轉與平移）
- 批次確認：編輯器「未儲存的參數變更」面板依群組列出 `檔案 / key / 舊值 → 新值`，勾選後一次寫回；CLI 對應 `fw params diff`、`fw params commit --group <name>`、`fw params discard`
- 暫存層落地於 `.fw/pending/`：機器人關機時無人可確認，下次開編輯器或 CLI 時再審，不在關機時要求互動
- **重新啟動不套用暫存變更**：YAML 永遠是真值；啟動時若有未審的暫存變更，於編輯器與 CLI 提示
- **檔案擁有者**：`fw_agent` 是參數 YAML、`.fw/pending/`、`.fw/history/` 的唯一寫入者（圖描述檔與版面檔由 VS Code 或使用者手動編輯，§4.9）；容器內的參數提案經 unix socket 交給 `fw_agent`，`fw params` CLI 亦經由 `fw_agent`
- 衝突：暫存期間檔案被外部修改時，差異畫面標示衝突，不直接覆蓋
- 寫檔前備份舊版本至 `.fw/history/`，可退回
- 演算法提出的值：filesystem plugin 可有「參數提案」輸入埠，提案同樣進入暫存層等待確認，生效時機見上方
  - 參數提案埠同樣是 EOS 的下游：收到 EOS 後，plugin 等 `fw_agent` 回報已寫入 `.fw/pending/` 才算收尾，`mode: job` 不會在提案送達前退出；連不上 `fw_agent` 時逾時，提案內容完整記入行程框日誌以免遺失
- 寫回時只修改對應 key 的文字，保留使用者的註解與格式（M4 S3 定案）：純量（任何引號風格）與單行 flow 清單原地替換；跨行的 block 清單改寫成單行 flow 清單（清單內的註解消失，commit 時明確告知）；YAML 中沒有的 key（原本用 `DEFAULT`）在所屬 map 最後加一行，縮排對齊同層。寫入前重新解析確認結果正好是預期的值，不符即放棄、檔案不動；原子寫入（暫存檔加改名），舊檔備份到 `.fw/history/`
- **暫存層的存放與驗證**（M4 S3 定案）：存在 `<專案>/.fw/pending/<config 下的相對路徑>.yaml`，每筆為檔案層級的 key 路徑（如 `/left/kp`）、新值、建立暫存時 YAML 的原值。commit 時 YAML 的值已不等於原值（有人直接改了檔案）即為衝突：該群組拒絕 commit，`diff` 標示，須先 discard 或重新 set。`fw params set` 時 agent 把套用後的片段送給持有該 URI 的容器，以 block 自己的 `FW_PARAMS` 解碼器試解，全部接受才進暫存層並熱更新，否則回傳錯誤；因此 `set` 只能改執行中的框正在使用的 URI（沒有框在用時提示直接編輯檔案），`diff` / `commit` / `discard` 不需要容器。CLI：`fw params set <uri>#/路徑 <YAML 值>`、`diff`、`commit [--group g] [<uri>]`、`discard [--group g] [<uri>]`；`PERSIST(never)` 的群組只生效，`diff` 標示「不存檔」，`commit` 跳過。容器 configure 時，它讀的檔案有未審的暫存變更即提示
- 演算法的參數提案埠是 plugin 的輸入埠，與 S6 的寫入埠同一套機制，隨 S6 實作
- **參數提案埠的實作**（M4 S6）：同一 URI 有讀取端也有提案時為同一個實例（`config:<型別>+propose`，讀取端改用它）。框內以 `FW_PARAMS` 的 schema 把提案轉成各欄位的 YAML 值，與生效值比對，只把不同的 key 連同群組、persist、是否立即生效交給 `fw_agent`；agent 寫入 `.fw/pending/`（暫存項目多一個 `applied` 旗標：`false` 為等待 commit 的提案），立即生效的推給所有讀該檔的框，其餘 commit 寫回 YAML 後經熱更新生效；`fw params diff` 標示「proposed by an algorithm: takes effect when committed」。框內等 agent 回報最多 5 秒（框架內部的逾時，非使用者設定）
- **參數提案埠的實作規則**（M4 S6 定案）：提案埠是 `config://` 自己的寫入埠：`calib.extrinsics -> config://cam.yaml#/extr`（進入 URI 的連線即接到提案埠，不影響「只有一個輸出時直接寫 URI」）。型別為送出端的 `FW_PARAMS` 結構，須與同一 URI 讀取端的結構相同（否則載入錯誤）。提案送出整個片段的值，`fw_agent` 與生效值比對，只把有變的 key 放進暫存層（同群組一起處理），生效時機依上方規則。EOS 時等 `fw_agent` 回報已寫入 `.fw/pending/` 才結束；連不上時逾時並把提案完整記入日誌。沒有 `fw_agent` 的 `Container`（測試）提案埠轉 degraded（「沒有 fw_agent」），不靜默丟棄。放在 `config://` 本身而非另開前綴：同一檔案只有一個入口，看到 URI 就知道提案落在哪裡

## 資料檔輸出（地圖、軌跡、狀態）

參數以外的檔案（存檔的地圖、位姿圖、軌跡、評估結果、上次位姿等）**經 filesystem plugin 的寫入埠**輸出，block 不自行決定路徑、不直接開檔；函式庫必須在運算中自行讀寫檔案時，改用 `fw::File` 資源（§4.4）：

```
pose_graph ──ON_EOS 輸出 PoseGraphFile──► [out://maps/site/] ──► disk
amcl ──每 2 s 輸出 Pose──► [state://amcl_last_pose] ──► disk ──latest──► amcl（下次啟動）
```

- 路徑由 URI 決定，圖描述檔綁定，與參數同樣可在編輯器中看見與更換；寫入格式由 plugin 決定（框架提供通用的 `out://`：`.msg` 型別序列化為 mcap / YAML，其他型別由使用者以 plugin 擴充）
- 寫入在 plugin 的背景執行緒進行，block 不因 IO 阻塞；EOS 時 plugin 寫完才結束（plugin 也是 EOS 的下游）
- **需要寫入確認時**：寫入埠是送出即不管，block 不知道何時真正寫好。寫入 plugin 另提供 `SERVES`，block 以呼叫連線寫入，plugin 寫入並 fsync 後才回應（失敗時以 `res.fail()` 回 `failed`）；例如「存檔」service 據此在檔案確實寫好後才回覆呼叫者：

  ```cpp
  CALLS(("save", fw::WriteFile<TsdfMap>, TIMEOUT(30s)), &MapSaver::on_saved)
  ```
- **狀態不是參數**：`state://` 寫入即生效、不經暫存層、不需確認，下次啟動直接讀取；參數則維持暫存層與 commit 流程
  - 第一次執行時檔案不存在、沒有值，讀取端應宣告 `fw::Optional`（`state://` 不是「保證初值」來源，不適用 R2 豁免）
- 同一資料檔只能有一個寫入者（寫入埠或 `read_write` 的 `fw::File`），由編輯器與 `fw_container` 載入時檢查；以**解析後的實際路徑**（解開 symlink）比對，不是 URI 字串：前綴即資料夾名稱，不同前綴只有經 symlink 才會指到同一個檔案（如把大型資料放到其他磁碟時），但仍須擋下
- **寫入 plugin 的實作規則**（M4 S6 定案）：
  - **寫法**：寫入埠以 `ON(("pose", Pose, trigger, QUEUE(256, drop_newest)), &Cls::on_pose)` 宣告，處理函式為 `void fn(fw::PluginContext&, const T&)` 或 `(fw::PluginContext&, fw::Msg<T>)`，沒有 `USES` / `EMITS`；可有 `ON_EOS(&Cls::fn)`（`void fn(fw::PluginContext&)`：flush、fsync、關檔）；寫入確認為 `SERVES(("save", fw::WriteFile<T>), &Cls::on_save)`（`void fn(fw::PluginContext&, const fw::WriteFile<T>::Request&, fw::Responder<fw::WriteFile<T>>)`）
  - **執行**：每個有寫入埠或 `SERVES` 的 plugin 實例由框架配一條**寫入執行緒**執行這些處理函式（不占 worker），plugin 在其中同步寫檔；寫入埠的資料與 `SERVES` 的請求依到達順序處理，因此存檔請求反映它之前送出的所有資料。與該 plugin 的生命週期回呼、`ON_FILE_CHANGED` 互斥。佇列中未寫的資料算框內未完成的工作：deactivate 的排空等它們寫完（受 `stop_timeout` 限制）
  - **佇列**：plugin 的寫入埠必須明寫 `QUEUE`（否則編譯期錯誤），框架不猜預設值；任何丟棄都使該 plugin 轉 degraded（附丟棄次數）；宣告 `COALESCE` 的埠（只關心最新值，配 `QUEUE(n, drop_oldest)`）被新值取代的資料計為「合併」（`coalesced`），不算丟棄、不轉 degraded（M4 S6 補充，避免與 `state://` 的合併語意矛盾；框架不猜，由宣告說明）。圖上可在進入 URI 的連線覆寫：`- { from: slam.traj, to: "out://traj.mcap", queue: 4096 }` 或 `queue: { depth, policy }`（同 block 的 `queue:`）；連線終點是 block 時寫 `queue` 為錯誤，改用該 block 的 `queue:`（每個埠只有一種設定方式）。fan-in 禁止，每個寫入埠只有一條連線，不會有歧義
  - **連線**：進入 URI 的連線接到其寫入埠；寫入埠多於一個時以 `uri:port` 指定（同 S1 的 R1）。呼叫連線 `saver.save -> out://maps/site.yaml:save`
  - **EOS**：寫入埠是 trigger 輸入，plugin 節點是 EOS 的下游（加入 R6 等待圖）；所有上游結束且佇列寫完後，於寫入執行緒呼叫 `ON_EOS`，返回後 plugin 才結束，job 模式等它
  - **寫入失敗**（磁碟滿、權限）：plugin 以 `ctx.report` 轉 degraded / error；內建 plugin 轉 degraded 附 errno 訊息，該筆丟棄並計數，後續照寫
  - **統計**：寫入筆數、位元組、丟棄筆數、佇列深度最大值、每筆寫入耗時（直方圖）、最後一次錯誤
  - **單一寫入者**：寫入埠、`SERVES` 寫入（S7 起含 `read_write` 的 `fw::File`）依解開 symlink 後的實際路徑比對；同一寫入 URI 在兩個框各有實例亦為錯誤（建議從同一框寫入）；`state://` 的讀與寫是同一個實例，不算兩個寫入者
- **`out://`**（M4 S6 定案）：格式由副檔名決定，只接 `.msg` 型別（其他格式或行程內型別為載入錯誤，提示自寫 plugin）
  - `.mcap`：每筆附加，zstd 壓縮，channel 以來源埠命名（`slam.traj`），schema 同 tap 錄製；`ON_EOS` 或 cleanup 時寫入索引並關檔
  - `.yaml`：每筆以原子寫入把整個檔案換成最新值（評估結果、最後一次輸出）
  - 寫到 `<檔名>.partial`，關檔時改名（崩潰時留下 `.partial`）；同名舊檔被取代。URI 可用 `{start}`（configure 時的系統時間 `YYYYmmdd-HHMMSS`）與 `{box}`：`out://runs/traj-{start}.mcap`
  - 預設佇列 `QUEUE(1024, drop_newest)`（保留連續的開頭），可於連線覆寫
  - 寫入確認：`.yaml` 寫入並 fsync 後回應；`.mcap` 附加該筆並把 chunk flush 到磁碟後回應
- **`state://`**（M4 S6 定案）：同一 URI 有寫入埠與輸出（`amcl.pose -> state://amcl_last_pose`、`state://amcl_last_pose -> amcl.init`）
  - 輸出只送 configure 時讀到的值（上一次執行留下的），執行中的寫入不從輸出送出，語意單純、不會自己餵自己
  - 只接 `.msg` 型別；檔案為 ROS 序列化（CDR）加記錄型別名稱的檔頭，每次寫入原子寫入並 fsync；檔案不存在時沒有值（讀取端用 `fw::Optional`），型別不符或損壞時轉 degraded 並附原因、不送值
  - 預設佇列 `QUEUE(1, drop_oldest)` 加 `COALESCE`（寫得慢時合併為最新狀態，不轉 degraded），可於連線覆寫；提案埠同樣是 `COALESCE`
- **`fw::WriteFile<T>`**：服務型別，回應 `{ std::string path }`（實際寫入的路徑）；plugin 寫入並 fsync 後 `reply()`，失敗 `fail()`。請求以 `fw::WriteFile<T>::Request{value}` 建立，寫入端以 `req.value()` 取得 `const T&`（M4 S6 實作時決定：請求內部存值的共享指標與其序列化方式，依型別在載入時建立的內建 writer 不知道 `T` 也能寫入）
- **內建 writer 的實作**（M4 S6）：`out://`、`state://` 需要 rmw 序列化、mcap 與 `.msg` 定義，放在 ROS 函式庫（fw_ros），以 writer factory 依寫入的型別建立（每型別一份；`state://` 的來源 factory 與 writer factory 產生同一份）；純核心建置（macOS 開發）沒有這兩個前綴。`fw` CLI 在 ROS 建置中連結它們，`fw check` 看得到。寫入埠的序列化方式在執行時取自來源輸出（每個寫入埠只有一條連線）；`.yaml` 用 ROS 為訊息產生的 `to_yaml`
- **`PluginContext` 的寫入用介面**（M4 S6）：`source(port)`（來源 `block.port` 與其輸出描述）、`now()`（框的 ROS 時鐘）、`wrote(bytes)`（統計）；`path()` 已代入 `{box}` / `{start}`。plugin 的寫入埠沒接連線不警示（內建 writer 同時有 `in` 與 `save`，只用其一是常態）
- **寫入檔案不留半個檔案**：`PluginContext` 的 `output()` 是 plugin 的檔案的 `std::ostream`，寫到 `<檔名>.partial`，完整後才改名；`write_file(content)` 一次換掉整個檔案。兩者都先 fsync 再改名，也都計入 `wrote()`
  - 「完整」的時候：`ON_EOS` 返回後（沒有 `ON_EOS` 的，在資料結束時由寫入執行緒收尾）、`ON_CLEANUP` 返回後。之後的 `output()` 丟 `std::logic_error`；再次 activate 是一個新的檔案
  - 寫入失敗、或 `ON_EOS` / `ON_CLEANUP` 丟出例外：health error，原來的檔案不動，`.partial` 留著給人看。configure 失敗（沒有開始過）的 `.partial` 刪掉
  - `keep()` 取得的 context 不提供這兩個：那些執行緒與寫入執行緒之間沒有順序
- **資源的 `store:`**：M4 S7 與 `data://` 一起定案，見 §4.4 `fw::File` 的實作規則（F13）
- `fw_agent` 只擁有參數檔與 `.fw/`，資料檔由容器內的 plugin 寫入，兩者的檔案範圍不重疊；唯一例外是行程框停止時的手動還原（`fw data restore`），此時沒有 plugin 持有該檔案
