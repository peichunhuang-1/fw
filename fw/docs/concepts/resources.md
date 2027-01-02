[fw 教學](../README.md) › 概念

# 共享資源

經由埠流動的資料是唯讀的。需要由多個 block 修改的大型狀態，例如記憶體中的地圖，則宣告為**共享資源**。在決定使用資源之前，應先確認較簡單的做法是否足夠：

| 情況 | 做法 |
|---|---|
| 一個 block 產生，其他 block 讀取 | 一般的輸出埠；資料不可變，多個下游共用同一個指標 |
| 只有一個 block 修改，資料大且每次只更新局部 | 快照：以輸出埠送出 copy-on-write 型別（[快照](#快照)） |
| 多個 block 都要修改同一份資料 | 共享資源 |
| 讀取者不能等待，且資料可以分塊 | 共享資源，並設定 `policy: versioned` |
| 第三方函式庫要自行讀寫一個檔案 | `fw::File`（[fw::File](#fwfile)） |

資源只能在它所屬的框內使用。其他框需要其中的資料時，由框內的一個 block 讀取資源並輸出訊息，`ekf_nav` 的 `map_export` 即扮演這個角色。

## 宣告與使用

資源的型別是一般的 struct：不需要繼承任何類別，裡面也不應放置 mutex。它必須可以預設建構，因為資源由框架建立。

block 在 `RESOURCES` 子句中宣告它要存取的資源與存取方式，處理函式以 `fw::Read<T>` 或 `fw::Write<T>` 取得，用法如同指標：

```cpp
void grid_update(const ekf_nav::Scan& s, fw::Write<ekf_nav::Grid> grid) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        auto t = grid->tiles.edit(ekf_nav::tile_key(tx, ty));
        if (t[idx] < 65535) ++t[idx];
    }
    ++grid->version;
}

FW_REGISTER_ALGORITHM(grid_update,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(4, drop_oldest))),
    RESOURCES(("grid", ekf_nav::Grid, write)));
```

| `RESOURCES` 的宣告 | 函式參數 | 行為 |
|---|---|---|
| `("m", T, write)` | `fw::Write<T> m` | 獨占，可讀可寫 |
| `("m", T, read)` | `fw::Read<T> m` | 與其他讀取者共用，唯讀 |
| `("m", T, read, NONBLOCKING)` | `fw::Optional<fw::Read<T>> m` | 不等待；資源正被寫入時為空 |

資源參數以傳值的方式宣告，位置在輸入之後、輸出之前。`"grid"` 是這個 block 的資源埠名稱，與圖上資源的名稱無關。class 形式有多個處理函式時，用到資源的處理函式要在 `USES` 中列出它。

資源本身在圖上的框內建立，再以連線接到各 block 的資源埠：

```yaml
boxes:
  est:
    resources:
      grid:  { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
    blocks:
      match:  { algorithm: scan_match }
      paint:  { algorithm: grid_update }
      export: { algorithm: map_export }
      pg:     { algorithm: PoseGraphBlock }
edges:
  - grid  -> [match.grid, paint.grid, export.grid]
  - graph -> pg.graph
```

`resources:` 位於框之下，與 `blocks:` 同層；`type:` 填型別 ID，不是 C++ 的名稱。讀或寫不寫在圖上，由 block 的宣告決定。一個 block 對同一個資源只能有一個埠；既要讀又要寫時宣告為 `write` 即可。

## 鎖

鎖完全由框架管理，處理函式中不會出現任何加鎖的程式碼：

- 處理函式執行前取得它宣告的所有資源，返回後釋放。拋出例外時同樣釋放。
- `write` 為獨占，`read` 可以多個同時進行。
- 一個處理函式使用多個資源時，一次全部取得，否則一個也不取。因此不會發生死結，也不需要考慮取鎖的順序。
- 等待資源的 block 不占用 worker；worker 會轉去執行其他工作。
- 依到達順序排隊：後到的讀取者不會插到等待中的寫入者之前，雙方都不會餓死。
- 輸出在釋放資源之後才送出，下游被觸發時資源已經可用。

開發者只需負責兩項。第一，持有資源的處理函式應盡量簡短，因為鎖在整次呼叫期間都被持有。第二，不可把資源內部的指標或參考保留到處理函式返回之後，也不可把 `fw::Read` / `fw::Write` 交給另一條執行緒；需要的資料應在處理函式內複製出來。

## 長時間運算：鎖外計算

第一項責任衍生出一種重要的寫法。位姿圖的最佳化需要讀取整張圖、計算數十毫秒以上、再把結果寫回；若在持有資源的處理函式內完成，計算期間其他使用者全部被阻擋。正確的做法是拆成三段：

1. 短暫持有資源，把問題所需的資料**複製**出來，以輸出埠送出。
2. 由另一個不接觸資源的 block 進行計算。
3. 短暫持有資源，把結果**寫回**。

`ekf_nav` 的 `PoseGraphBlock` 負責第一段與第三段，`optimize` 負責第二段：

```cpp
class PoseGraphBlock {
public:
    void on_kf(const ekf_nav::KeyPose& kf, const ekf_nav::KeyframeParams& p, fw::Write<ekf_nav::PoseGraph> g,
               fw::Optional<ekf_nav::LoopProblem>& problem) {
        g->poses.push_back(kf);
        if (g->poses.size() % static_cast<std::size_t>(p.loop_every) != 0) return;
        ekf_nav::LoopProblem lp;
        lp.query = kf.id;
        const std::size_t from = g->poses.size() > 400 ? g->poses.size() - 400 : 0;
        lp.poses.assign(g->poses.begin() + static_cast<std::ptrdiff_t>(from), g->poses.end());
        problem = std::move(lp);     // a copy of the data, taken under the lock
    }
    void on_result(const ekf_nav::LoopResult& r, fw::Write<ekf_nav::PoseGraph> g) {
        // The graph grew meanwhile: match by id, skip what is gone
        std::size_t j = 0;
        for (auto& p : g->poses) {
            while (j < r.poses.size() && r.poses[j].id < p.id) ++j;
            if (j < r.poses.size() && r.poses[j].id == p.id) p = r.poses[j];
        }
        ++g->optimizations;
    }
};

FW_REGISTER_ALGORITHM_CLASS(PoseGraphBlock,
    INPUTS(("params", ekf_nav::KeyframeParams, latest)),
    RESOURCES(("graph", ekf_nav::PoseGraph, write)),
    OUTPUTS(("problem", ekf_nav::LoopProblem)),
    ON(("kf", ekf_nav::KeyPose, trigger), &PoseGraphBlock::on_kf, USES("params", "graph"), EMITS("problem")),
    ON(("result", ekf_nav::LoopResult, trigger, QUEUE(4, drop_oldest)), &PoseGraphBlock::on_result, USES("graph")));
```

```yaml
edges:
  - kfr.kf     -> pg.kf
  - pg.problem -> opt.problem
  - opt.result -> pg.result
```

計算期間資源沒有被持有，所以寫回時狀態可能已經改變。寫回的處理函式必須考慮這一點：上例以 id 對應，圖中新增的位姿保持不動，已不存在的略過。`optimize` 的輸入佇列深度為 1，計算期間到達的新問題只保留最後一個，不會堆積。

## 版本事件

每個資源自動帶有一個輸出埠 `<資源名>.version`，型別為 `fw::ResourceVersion`，每次寫入後送出遞增的版本號。把它接到 `trigger` 埠，就能在資源更新時執行某個 block：

```yaml
edges:
  - temps.version -> report.v
```

版本事件只表示「有更新」。處理函式讀到的永遠是資源當下的內容，未必是該版本的內容；需要每個版本完整內容的場合應使用快照。寫入者不可被自己寫入的資源的版本事件觸發，那會形成環，載入時報錯。

## versioned 與 copy-on-write 型別

預設的鎖策略稱為 `writer_pref`：寫入期間讀取者等待。若讀取者不能等待（例如控制迴圈要查詢地圖），而資料可以切分成塊，則改用 `versioned`：

| | `writer_pref`（預設） | `versioned` |
|---|---|---|
| 讀取者 | 可能要等待寫入者 | 從不等待，取得最近一個完整的版本 |
| 寫入者 | 就地修改 | 修改副本，只複製被改到的區塊，完成後才發布 |
| 寫入途中拋出例外 | 已修改的部分保留 | 整次寫入作廢 |
| 型別的要求 | 任意 | 必須是 copy-on-write（COW）型別 |
| 適用 | 寫入很短，或每次修改的範圍很大 | 每次只修改一小部分 |

「完成」指一次處理函式的呼叫結束。behavior block 則以葉節點為單位：每個寫入的葉節點返回時各發布一個版本，見[行為樹](behavior-tree.md)。

COW 型別以 `fw::TiledMap` 存放資料，並用 `FW_COW_TYPE` 依宣告順序列出**全部**成員。tile 與鍵的設計、`TileRef` 的有效期間、`for_each_changed` 的用法與大於記憶體的地圖，見[分塊地圖：fw::TiledMap](tiled-map.md)。

```cpp
namespace ekf_nav {
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
}  // namespace ekf_nav

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);
```

COW 型別的成員只能是 `fw::TiledMap`、另一個 COW 型別，或可以逐位元複製的型別（數值、`std::array`）。`std::vector` 等成員每次寫入都必須整份複製，因此編譯時即被拒絕。

`fw::TiledMap<Key, Tile>` 的介面如下：

| 成員 | 用途 |
|---|---|
| `find(key)` | 唯讀；回傳 `const Tile*`，不存在時為 `nullptr` |
| `edit(key)` | 寫入用；回傳 `fw::TileRef<Tile>`，可用 `->`、`[]`、`.set(value)`，不存在時建立。必要時先複製該區塊 |
| `erase(key)` | 刪除，回傳 `bool` |
| `size()`、`empty()` | 區塊數 |
| `for_each(fn(key, const Tile&))` | 走訪所有區塊 |
| `for_each_changed(old, fn(key, const Tile* now))` | 只走訪與舊版本不同的區塊 |

處理函式的寫法在兩種策略下完全相同，差別只在圖上的 `policy:`。`fw::TileRef` 只在該次呼叫內有效，不可保留。一次修改整張地圖時 `versioned` 沒有效益，應使用 `writer_pref`。

`max_retained_tiles: N` 用於監控：被舊版本留住的區塊數超過 `N` 時提出警告，通常表示有讀取者把舊版本保留得太久。它沒有預設值，不設定就不檢查。

在 `ekf_nav` 中，`paint` 每次掃描只改動地圖的少數區塊，`match` 以 10 Hz 讀取地圖且不應被寫入擋住，`export` 則每兩秒讀取一大片。這正是 `versioned` 適用的情形。

## 存檔與載入

資源設定 `store:` 之後，啟動時從檔案載入、正常結束時存回檔案。型別要在自己的 namespace 內提供兩個函式，框架以 ADL 尋找它們：

```cpp
namespace ekf_nav {
void fw_save(const PoseGraph& g, const std::filesystem::path& file);
void fw_load(PoseGraph& g, const std::filesystem::path& file);
}
```

```yaml
graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
```

| 鍵 | 意義 |
|---|---|
| `store: "data://x"` | 存檔的位置，對應專案的 `data/x` |
| `create_if_missing: true` | 檔案不存在時以預設建構的值開始。未設定而檔案不存在時啟動失敗 |
| `backup_on_open: true` | 啟動時先備份既有的檔案，備份存於 `<檔案>.backups/` |
| `keep: N` | 保留的備份份數。設定 `backup_on_open` 時必填 |

存檔只在正常結束（cleanup）時進行，執行中不會自動存檔。寫入是原子的；行程崩潰時保留的是上一次存下的檔案。備份可以用 `fw data backups data://graph/graph.txt` 列出，並在框停止後以 `fw data restore data://graph/graph.txt --backup 0` 還原。在 fw editor 中，資源詳情面板的 **Restore…** 列出這些備份，選一個放回去。

## 快照

只有一個 block 修改資料時不需要資源。該 block 把 COW 型別放在自己的成員中，每次修改後以輸出埠送出；讀取者以 `latest` 埠接收。送出時只複製索引，未改動的區塊由各版本共用，讀取者取得的則是一個不會再變的版本：

```cpp
struct Mapper {
    GridMap map;  // this block's own: no resource, no lock
    void operator()(const Reading& in, GridMap& out) {
        map.tiles.edit(static_cast<int>(in.celsius))[0] = in.celsius;
        out = map;  // cheap: shares every tile that did not change
    }
};
FW_REGISTER_ALGORITHM_CLASS(Mapper, INPUTS(("in", Reading, trigger, QUEUE(32, drop_oldest))), OUTPUTS(("map", GridMap)));
```

快照的版本由誰產生、何時發布都很明確。能用快照解決時，不必使用資源。

## fw::File

有些函式庫（例如使用 sqlite 資料庫的 RTAB-Map）在運算中自行開啟並讀寫檔案，資料無法經由埠寫出。此時由框架管理這個檔案的位置、備份與崩潰後的處置，block 只取得路徑：

```cpp
struct FileUser {
    void on_configure(fw::File& db) { /* hand db.path() to the library */ }
    void on_x(const Reading& in);
};

FW_REGISTER_ALGORITHM_CLASS(FileUser,
    RESOURCES(("db", fw::File, read_write)),
    ON(("x", Reading, trigger, QUEUE(32, drop_oldest)), &FileUser::on_x),
    ON_CONFIGURE(&FileUser::on_configure, USES("db")));
```

```yaml
resources:
  db: { plugin: "data://db/run.txt", create_if_missing: true, backup_on_open: true, keep: 2 }
```

`fw::File` 在圖上以 `plugin:` 而非 `type:` 宣告，存取方式為 `read` 或 `read_write`，參數為 `const fw::File&` 或 `fw::File&`，提供 `path()` 與 `uri()`。框架不為它加鎖，而是在載入時確保一個檔案只有一個 `read_write` 的使用者。除了與 `store:` 相同的 `create_if_missing`、`backup_on_open`、`keep` 之外，另有下列選項：

| 鍵 | 意義 |
|---|---|
| `after_crash: use_as_is` | 預設。上次未正常關閉時照常使用該檔案，並回報 degraded |
| `after_crash: restore_last_clean` | 上次未正常關閉時，改用最近一份正常關閉時的備份 |
| `validate: 名稱` | 挑選備份時以此函式檢查內容，不合格的略過；函式為 `std::string fn(const std::filesystem::path& file)`，檔案正確時回傳空字串，否則回傳原因，以 `FW_REGISTER_FILE_VALIDATOR("名稱", &fn)` 註冊（編輯器中 `New block…` 的種類 `file_validator` 寫出它的空殼） |
| `copy_on_open: true` | 交給 block 一份複本，結束時刪除，原檔不變。適合重播；不可與寫入相關的選項並用 |

崩潰後留下的檔案一律先備份，不會被直接覆蓋。能以埠解決的需求不應使用 `fw::File`：只是要在結束時存檔，`store:` 或 `out://`（[out://](files.md#out)）更為簡單。
