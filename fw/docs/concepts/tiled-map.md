[fw 教學](../README.md) › 概念

# 分塊地圖：fw::TiledMap

地圖、體素、代價場等資料具有兩項特點：資料量大，但每次更新只涉及一小部分。`fw::TiledMap<Key, Tile>` 為這種資料而設計。它將資料切分為多個 **tile**，以鍵索引；複製整張地圖只需 $O(1)$，複製後未修改的 tile 由兩份共用，修改時只複製被改到的 tile。

此性質使同一份地圖能以三種方式在 block 之間共享，且皆不需複製整張地圖：

| 用法 | 寫入者 | 讀取者 | 見 |
|---|---|---|---|
| 快照 | 只有一個 block，地圖是它的成員 | 從輸出埠收到一個不會再變的版本 | [以快照送出](#以快照送出) |
| `versioned` 資源 | 多個 block，輪流獨占 | 從不等待，拿到最近一個完整的版本 | [作為 versioned 資源](#作為-versioned-資源) |
| 工作集 `fw::WorkingSet` | 檔案 plugin，資料放在磁碟上 | 收到目前在記憶體中的 tile | [大於記憶體：fw::WorkingSet](#大於記憶體fwworkingset) |

本篇以 `ekf_nav` 的佔據地圖為例，依序說明如何設計 tile 與鍵、基本操作、COW 型別的宣告，以及上面三種用法。設計理由與成本分析見[設計與數學](../example/00-math-and-architecture.md#持久化的-hash-triefwtiledmap)。

## 設計 tile 與鍵

使用 `TiledMap` 之前須先決定兩件事：一個 tile 容納多少資料，以及如何從座標算出鍵。

**Tile** 是可預設建構、可複製，而且具有**值語意**的型別：複製一份之後改副本，原本的不受影響。最簡單的是固定大小的 `std::array`；含有指標的 tile 要遵守[tile 裡的指標](#tile-裡的指標)的規則。一次寫入至少複製一整個 tile，因此 tile 過大會複製許多未修改的格子；過小則索引的負擔加重（每個 tile 至少需要一個指標）。經驗上以每個 tile 數十到數百位元組為宜，讓一次更新裡相鄰的資料大多落在同一個 tile。`ekf_nav` 採用 8×8 格、每格 `uint16_t`，共 128 位元組：

```cpp
namespace ekf_nav {
using Tile = std::array<std::uint16_t, 64>;  // 8x8 cells of hit counts
}
```

**鍵** 要能以 `==` 比較並有 hash（預設用 `std::hash<Key>`）。二維格點最簡單的做法是將兩個 32 位元座標合成一個 `int64_t`：

```cpp
inline std::int64_t tile_key(std::int32_t tx, std::int32_t ty) {
    return (static_cast<std::int64_t>(tx) << 32) ^ static_cast<std::uint32_t>(ty);
}
```

**座標換算** 應置於一個輔助函式中，由寫入者與讀取者共用，以免兩者算出不同的格子：

```cpp
// The tile of a point and the cell's index in it
inline void cell_of(const Grid& g, float x, float y, std::int32_t& tx, std::int32_t& ty, int& idx) {
    const auto cx = static_cast<std::int32_t>(std::floor(x / g.resolution));
    const auto cy = static_cast<std::int32_t>(std::floor(y / g.resolution));
    tx = cx >> 3;                    // floor(cx / 8), also for negative cx
    ty = cy >> 3;
    idx = (cx & 7) * 8 + (cy & 7);   // the cell inside the 8x8 tile
}
```

應先以 `std::floor` 取整再轉為整數，而非直接轉型：直接轉型會向零取整，使原點兩側的格子大小不一。`>> 3` 與 `& 7` 對負數恰為向下取整與非負餘數，因此 tile 的邊界跨越原點時仍然均勻。

### tile 裡的指標

`edit` 以 tile 的複製建構函式複製 tile。`std::vector`、`std::map` 等成員會整份複製，不構成問題；**指標只複製指標本身**，新舊版本指向同一個物件。透過此指標原地修改等同於同時修改所有版本，快照與 `versioned` 資源的保證因而失效，且執行時不會產生任何錯誤或例外。因此框架在編譯時檢查 tile 型別：`fw::TiledMap<Key, Tile>` 實例化時，`Tile` 必須是 tile 型別，否則編譯失敗。

例如關鍵影格的 tile 帶有 IMU 預積分，更新 bias 時須重新計算。下列寫法無法通過編譯：

```cpp
namespace slam {
struct KeyFrameTile {
    ImuBias bias;
    std::shared_ptr<Preintegrated> preint;   // every version would share one Preintegrated
};
FW_TILE_TYPE(KeyFrameTile, bias, preint);
// error: fw: FW_TILE_TYPE: member `preint` is not a tile type (§4.4): ...
}  // namespace slam
```

若採用此寫法，`atlas.keyframes.edit(id)` 複製 tile 時，副本的 `preint` 仍指向同一個物件，`kf->preint->set_new_bias(b)` 會讓舊版本也看到新的 bias。正確的做法是將指標宣告為指向 `const`，需要修改時以新的物件取代：

```cpp
namespace slam {
struct KeyFrameTile {
    ImuBias bias;
    std::shared_ptr<const Preintegrated> preint;   // immutable once shared
};
FW_TILE_TYPE(KeyFrameTile, bias, preint);
}  // namespace slam

auto kf = atlas.keyframes.edit(id);
auto p = std::make_shared<Preintegrated>(*kf->preint);   // a copy of its own
p->set_new_bias(b);
kf->bias = b;
kf->preint = std::move(p);   // older versions keep the old Preintegrated
```

`shared_ptr<const T>` 使錯誤的寫法無法通過編譯：`kf->preint->set_new_bias(b)` 在 `const` 物件上呼叫非 `const` 成員函式。以新物件取代的成本是複製一次被指向的物件。上例中只有更新 bias 時才需要複製，次數不多。若被指向的物件很大，且經常只修改其中一小部分，應將其拆分為另一個 `TiledMap`，而非置於指標之後。

### tile 型別

下列型別為 tile 型別，可作為 tile，也可作為 tile 的成員：

| 型別 | 說明 |
|---|---|
| 數值、enum、`fw::Time`、`std::chrono` 的時間長度與時間點、`std::bitset`、`std::complex` | 值 |
| `std::array`、C 陣列、`std::vector`、`deque`、`list`、`basic_string`、`set`、`map`（含 `multi`、`unordered`）、`pair`、`tuple`、`optional`、`variant` | 元素也必須是 tile 型別。複製 tile 時整份複製，因此 tile 的大小應有上限 |
| `std::shared_ptr<const T>`、`std::weak_ptr<const T>`、`fw::Msg<T>` | 指向不可變的資料：只能整個換掉，不能改內容 |
| `fw::TiledMap`、COW 型別 | |
| 以 `FW_TILE_TYPE` 宣告的 struct | 見下方 |
| 以 `FW_TILE_UNCHECKED` 宣告的型別 | 由撰寫者擔保，框架不檢查 |

其餘的一律拒絕：指向資料的裸指標、參考、指向非 `const` 的 `shared_ptr` 與 `weak_ptr`、`std::unique_ptr`、`std::function`（可能捕捉指標），以及沒有宣告的 class。可以在程式中以 `fw::is_tile_v<T>` 檢查。

**自訂的 struct** 以 `FW_TILE_TYPE(T, 成員...)` 宣告，寫在 **T 所在的 namespace** 內，緊接於 struct 之後、首次作為 tile 使用之前。規則與 `FW_COW_TYPE` 相同：依宣告順序列出**全部**成員，每個成員都必須是 tile 型別。錯誤訊息會指出不符合規定的成員：

```cpp
namespace ekf_nav {
struct Cell {
    float occupancy;
    std::uint16_t hits;
};
FW_TILE_TYPE(Cell, occupancy, hits);

using CellTile = std::array<Cell, 64>;   // a tile type: an array of a declared struct
}  // namespace ekf_nav
```

| 錯誤訊息 | 原因 |
|---|---|
| `a tile must have value semantics` | `TiledMap` 的 `Tile` 不是 tile 型別：通常是 struct 沒有以 `FW_TILE_TYPE` 宣告，或 `Tile` 本身是指標 |
| ``FW_TILE_TYPE: member `x` is not a tile type`` | 成員 `x` 不符合規定：改為 `shared_ptr<const T>`，或為其型別補上 `FW_TILE_TYPE` |
| `FW_TILE_TYPE must list every member of the type, in declaration order` | 漏列成員，或順序與宣告不同 |

**無法檢查的型別** 以 `FW_TILE_UNCHECKED(T)` 豁免，同樣寫在 T 的 namespace 內。用於成員是 private 的 class，以及淺拷貝的第三方型別，例如 `cv::Mat`。豁免之後，由撰寫者自行保證不會原地修改共用的內容。以 `cv::Mat` 為例，只能整個替換（`desc = other.clone()`），不能修改其像素；此做法容易出錯，能改用 `std::array` 或 `std::vector` 時應避免使用。

```cpp
namespace cv {
FW_TILE_UNCHECKED(Mat);   // only ever replaced whole: desc = other.clone()
}
```

檢查只在編譯時進行，沒有執行成本。它無法阻止刻意繞過的寫法：`mutable` 成員、`const_cast`，以及以 `FW_TILE_UNCHECKED` 豁免後仍原地修改。`shared_ptr<const T>` 也只保證一層：`T` 本身若含有指向可變資料的指標，框架無法察覺。

### Hash

`TiledMap` 直接以 hash 的位元決定樹的形狀，不再另行混合。整數的 `std::hash` 是恆等函式，對上述 `tile_key` 而言，樹會比必要的略深，但成本仍是常數，與地圖大小無關。需要較淺的樹時，以第三個模板參數提供一個充分混合位元的 hash：

```cpp
struct MixHash {
    std::size_t operator()(std::int64_t k) const {
        std::uint64_t x = static_cast<std::uint64_t>(k);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
        return static_cast<std::size_t>(x);
    }
};
fw::TiledMap<std::int64_t, Tile, MixHash> tiles;
```

## 基本操作

```cpp
fw::TiledMap<std::int64_t, Tile> m;

m.edit(tile_key(0, 0))[3] = 7;              // creates the tile (all zeros), then sets cell 3
if (const Tile* t = m.find(tile_key(0, 0)))  // read only: nullptr when there is no such tile
    use((*t)[3]);
m.erase(tile_key(0, 0));                     // true when it was there

m.for_each([](std::int64_t key, const Tile& t) { /* every tile */ });
```

| 成員 | 用途 |
|---|---|
| `const Tile* find(key) const` | 唯讀查詢；不存在時為 `nullptr` |
| `fw::TileRef<Tile> edit(key)` | 取得要修改的 tile。不存在時以預設值建立；與其他版本共用時先複製 |
| `bool erase(key)` | 刪除；回傳原本是否存在 |
| `size()`、`empty()` | tile 數 |
| `for_each(fn(key, const Tile&))` | 走訪所有 tile，順序不固定 |
| `for_each_changed(older, fn(key, const Tile* now))` | 只走訪與 `older` 不同的 tile；被刪除的 tile 的 `now` 為 `nullptr`（[只處理變動的部分](#只處理變動的部分)） |

兩個常見的錯誤：

- **讀取時使用 `edit`。** `edit` 會建立不存在的 tile，也會複製共用的 tile。唯讀時一律使用 `find`；經由 `fw::Read<T>` 取得的地圖是 `const`，本就只能呼叫 `find`。
- **逐格呼叫 `edit`。** 每次 `edit` 都會查詢一次索引。同一個 tile 需修改多格時，應取得一次 `TileRef` 後再修改：

```cpp
auto t = m.edit(key);          // one lookup, one copy at most
for (int i = 0; i < 64; ++i) t[i] = 0;
t.set(Tile{});                 // or replace the whole tile
t->fill(1);                    // -> reaches the Tile itself
```

### TileRef 的有效期間

`fw::TileRef` 指向 map 內部的 tile。下列情況之後它失效，再使用會拋出例外，而不會無聲地修改其他版本：

- map 被複製、賦值、移動或解構之後；
- 對 map 呼叫 `erase` 之後；
- 從資源取得的 map，在處理函式返回之後。

對**另一個**鍵呼叫 `edit` 不會使它失效。原則是：`TileRef` 取得後立即使用，不存入成員，也不跨越複製：

```cpp
auto t = m.edit(k);
GridMap snap = m;   // a copy: t would now write into what snap shares
t[0] = 1;           // throws
```

## 複製與共用

複製 `TiledMap` 只複製根指標，因此成本極低。複製之後兩份各自修改，互不影響：

```cpp
fw::TiledMap<int, Tile> a;
a.edit(1)[0] = 1;
const auto b = a;      // O(1): b shares tile 1 with a
a.edit(1)[0] = 2;      // a copies tile 1 first; b still sees 1
```

這是快照與 `versioned` 資源的基礎：讀取者手上的版本不會因寫入者的修改而改變。代價是記憶體：舊版本仍被持有時，它用到的 tile 不會被回收（[記憶體](#記憶體)）。

## COW 型別

地圖通常還帶有解析度、原點、版本號等欄位。將它們與 `TiledMap` 置於同一個 struct，並以 `FW_COW_TYPE` 宣告為 copy-on-write（COW）型別，該 struct 即可用於快照與 `versioned` 資源：

```cpp
namespace ekf_nav {
struct Grid {
    double resolution = 0.2;
    std::uint64_t version = 0;
    fw::TiledMap<std::int64_t, Tile> tiles;
};
}  // namespace ekf_nav

FW_COW_TYPE(ekf_nav::Grid, resolution, version, tiles);   // every member, in declaration order
FW_REGISTER_TYPE(ekf_nav::Grid, "ekf_nav/Grid")
```

`FW_COW_TYPE` 寫在全域範圍，規則在編譯時檢查：

| 規則 | 違反時 |
|---|---|
| 列出**全部**成員，依宣告的順序 | `FW_COW_TYPE must list every member of the type, in declaration order` |
| 成員只能是 `fw::TiledMap`、另一個 COW 型別，或可以逐位元複製、不含指標的型別（數值、`std::array`，或以 `FW_TILE_TYPE` 宣告、只含這些的 struct） | `FW_COW_TYPE members may only be fw::TiledMap, COW types or trivially copyable types without pointers` |

`std::vector`、`std::string`、`std::map` 等成員會被拒絕，因為每次 `versioned` 寫入都必須整份複製它們。可變長度的資料應改置於另一個 `TiledMap`，以索引為鍵。COW 型別可以巢狀：

```cpp
struct Layers {
    ekf_nav::Grid occupancy;                        // a COW type
    fw::TiledMap<std::int64_t, std::array<float, 64>> cost;
};
FW_COW_TYPE(Layers, occupancy, cost);
```

COW 型別無法直接序列化，不能錄製，也不能跨框傳送。需要在錄製檔中保留其摘要時，以 `VIEW` 指定一個訊息與轉換函式（[VIEW](types.md#view)）；其他框需要地圖時，由一個 block 將需要的部分轉為一般訊息送出（如 `ekf_nav` 的 `map_export`）。

## 以快照送出

只有一個 block 修改地圖時，不需要資源。地圖作為該 block 的成員，每次修改後以輸出埠送出；送出只是一次 $O(1)$ 的複製，讀取者取得的版本不會再改變：

```cpp
class Mapper {
public:
    void operator()(const ekf_nav::Scan& s, ekf_nav::Grid& out) {
        for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
            std::int32_t tx, ty;
            int idx;
            ekf_nav::cell_of(map_, s.xy[i], s.xy[i + 1], tx, ty, idx);
            auto t = map_.tiles.edit(ekf_nav::tile_key(tx, ty));
            if (t[idx] < 65535) ++t[idx];
        }
        ++map_.version;
        out = map_;   // shares every tile that did not change
    }
private:
    ekf_nav::Grid map_;   // this block's own: no resource, no lock
};

FW_REGISTER_ALGORITHM_CLASS(Mapper,
    INPUTS(("scan", ekf_nav::Scan, trigger, QUEUE(4, drop_oldest))),
    OUTPUTS(("map", ekf_nav::Grid)));
```

讀取者通常以 `latest` 埠接收，只關心最新的地圖：

```cpp
FW_REGISTER_ALGORITHM(planner,
    INPUTS(("goal", Goal, trigger), ("map", ekf_nav::Grid, latest)),
    OUTPUTS(("path", Path)));
```

`out = map_` 之後，`map_` 下次被 `edit` 的 tile 會先複製，因此 block 可以繼續修改自己的地圖，已送出的版本不受影響。能使用快照時應優先使用：版本由誰產生、何時發布都很明確。

## 作為 versioned 資源

多個 block 都需要修改地圖時，將其宣告為框內的共享資源，並設定 `policy: versioned`：

```yaml
boxes:
  est:
    resources:
      grid: { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
    blocks:
      paint:  { algorithm: grid_update }   # write
      match:  { algorithm: scan_match }    # read, 10 Hz, must not wait
      export: { algorithm: map_export }    # read, every 2 s
edges:
  - grid -> [match.grid, paint.grid, export.grid]
```

處理函式以 `fw::Write<ekf_nav::Grid>` 或 `fw::Read<ekf_nav::Grid>` 取得地圖，寫法與一般資源相同：

```cpp
void scan_match(const ekf_nav::Scan& s, fw::Read<ekf_nav::Grid> grid, fw::Optional<ekf_nav::Correction>& corr) {
    for (std::size_t i = 0; i + 1 < s.xy.size(); i += 2) {
        std::int32_t tx, ty;
        int idx;
        ekf_nav::cell_of(*grid, s.xy[i], s.xy[i + 1], tx, ty, idx);
        if (const ekf_nav::Tile* t = grid->tiles.find(ekf_nav::tile_key(tx, ty)); t && (*t)[idx] > 2) ++hits;
    }
    // ...
}
```

`versioned` 之下，寫入者修改的是副本，處理函式正常返回時才發布為新版本；拋出例外時整次寫入作廢，讀取者不會看到修改到一半的地圖。讀取者取得發布當時的完整版本，不等待寫入者。鎖、版本事件與其他策略的比較見[共享資源](resources.md#versioned-與-copy-on-write-型別)。

`versioned` 適合每次只改一小部分的情況。每次都改寫整張地圖時（例如重新計算整張代價場），每次寫入都須複製全部的 tile，改用預設的 `writer_pref` 較為合適；處理函式的寫法不需修改。

## 只處理變動的部分

`for_each_changed(older, fn)` 比較兩個版本，只走訪不同的 tile。共用的子樹直接跳過，成本與差異的大小成正比，與地圖大小無關。適用於轉送地圖變化這類工作：保留上一次處理過的版本，下次只處理差異。

```cpp
class MapDelta {
public:
    void operator()(const ekf_nav::Grid& now, TileUpdates& out) {
        now.tiles.for_each_changed(last_.tiles, [&](std::int64_t key, const ekf_nav::Tile* t) {
            if (t) out.changed.push_back({key, *t});
            else out.removed.push_back(key);       // erased since last_
        });
        last_ = now;   // O(1); keeps that version's tiles alive until the next call
    }
private:
    ekf_nav::Grid last_;
};

FW_REGISTER_ALGORITHM_CLASS(MapDelta,
    INPUTS(("map", ekf_nav::Grid, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("delta", TileUpdates)));
```

`last_` 初始為空，第一次呼叫會走訪所有 tile，等同於送出一份完整的地圖。佇列深度為 1 並丟棄舊資料，因為差異是相對於 `last_` 計算的，中間略過的版本不會造成任何變化遺漏。

## 記憶體

一份地圖佔用的記憶體是「目前的 tile」加上「仍被舊版本留住的 tile」。舊版本在最後一個持有者釋放時回收：快照的讀取者換到新版本、`fw::Read` 的處理函式返回、上例的 `last_` 被覆蓋。若某個讀取者保留舊版本過久，被留住的 tile 將持續累積。

`versioned` 資源可設定 `max_retained_tiles: N`：被舊版本留住的 tile 超過 `N` 時提出警告。它沒有預設值，不設定就不檢查。資源的執行統計中也有 `tiles`、`bytes`、`retained_tiles` 與 `retained_bytes`，`bytes` 以每個 tile `sizeof(Tile)` 估算。

## 大於記憶體：fw::WorkingSet

整張地圖無法放入記憶體時，只載入機器人附近的部分。本節的程式碼與 `fw/tests/test_working_set.cpp` 的用法一致，但範例教學未實際執行（[已知限制](../reference/limits.md)）。

`fw::WorkingSet<Key, Tile>` 是一個 COW 值，內含目前在記憶體中的 tile；它由一個檔案 plugin 中的 `fw::WorkingSetLoader` 產生。loader 在背景執行緒上依需求讀取 tile 檔、淘汰不再需要的 tile、把修改過的 tile 寫回磁碟，每當有變化即送出一份新的 `WorkingSet` 快照。

```text
pose ──► maps://site/:focus ┐                              ┌──► planner.map
                            ├─ MapPlugin (WorkingSetLoader) ┤
edits ─► maps://site/:edits ┘   <project>/maps/site/*.tile  └──  (snapshots)
```

### 寫 plugin

```cpp
struct Idx2 {
    std::int32_t x = 0, y = 0;
    bool operator==(const Idx2& o) const { return x == o.x && y == o.y; }
};
struct Idx2Hash {
    std::size_t operator()(const Idx2& k) const {
        return std::hash<std::int64_t>{}((static_cast<std::int64_t>(k.x) << 32) ^ static_cast<std::uint32_t>(k.y));
    }
};
using Tile = std::array<std::uint16_t, 64>;
using MapWS = fw::WorkingSet<Idx2, Tile, Idx2Hash>;
FW_REGISTER_TYPE(MapWS, "app/MapWS");

struct WsParams {
    int max_tiles = 0;
};
FW_PARAMS(WsParams, FIELD(max_tiles))

namespace {
Tile read_tile(std::istream& is) {
    Tile t{};
    if (!is.read(reinterpret_cast<char*>(t.data()), sizeof(t))) throw std::runtime_error("short tile file");
    return t;
}
void write_tile(const Tile& t, std::ostream& os) { os.write(reinterpret_cast<const char*>(t.data()), sizeof(t)); }

struct MapPlugin {
    fw::WorkingSetLoader<Idx2, Tile, Idx2Hash> ws;

    void on_configure(fw::PluginContext& ctx) {
        fw::WorkingSetLoader<Idx2, Tile, Idx2Hash>::Options o;
        o.max_tiles = static_cast<std::size_t>(ctx.params<WsParams>()->max_tiles);
        o.file = [](const Idx2& k) { return std::to_string(k.x) + "_" + std::to_string(k.y) + ".tile"; };
        o.read = &read_tile;
        o.write = &write_tile;
        ws.start(ctx, "map", std::move(o));          // snapshots go out on the output "map"
    }
    void on_focus(fw::PluginContext&, const Pose& p) { ws.want(keys_around(p)); }   // nearest first
    void on_edits(fw::PluginContext&, const TileEdits& e) {
        for (const auto& [k, t] : e.tiles) ws.apply(k, t);
    }
    void on_eos(fw::PluginContext&) { ws.flush(); }
    void on_cleanup(fw::PluginContext&) { ws.stop(); }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(MapPlugin, PREFIX("maps"), ONE_INSTANCE, PARAMS(WsParams),
    ON(("focus", Pose, trigger, QUEUE(1, drop_oldest), COALESCE), &MapPlugin::on_focus),
    ON(("edits", TileEdits, trigger, QUEUE(64, drop_newest)), &MapPlugin::on_edits),
    ON_EOS(&MapPlugin::on_eos),
    OUTPUTS(("map", MapWS)),
    ON_CONFIGURE(&MapPlugin::on_configure), ON_CLEANUP(&MapPlugin::on_cleanup));
```

`keys_around(p)` 由應用程式自行實作：依重要性排列的鍵，通常是由近到遠。`ONE_INSTANCE` 讓同一個資料夾在整張圖上只有一個 loader，避免兩個 loader 寫同一批檔案。檔案 plugin 的其他子句見[讀取檔案的 plugin](files.md#讀取檔案的-plugin)。

### 接上圖

```yaml
edges:
  - config://ws.yaml   -> maps://site/:params    # max_tiles: 4096
  - ekf.state          -> maps://site/:focus
  - mapper.edits       -> maps://site/:edits
  - maps://site/:map   -> planner.map
```

`maps://site/` 對應專案的 `maps/site/` 資料夾（`ctx.path()`），tile 檔即存放於此，檔名由 `Options::file` 決定，可以含子資料夾。

### WorkingSetLoader

| 成員 | 用途 |
|---|---|
| `start(ctx, port, options)` | 啟動背景執行緒；快照從輸出埠 `port` 送出。只能呼叫一次 |
| `want(keys)` | 目前需要的鍵，最重要的在前。超過 `max_tiles` 的部分被捨棄，plugin 回報 degraded |
| `apply(key, tile)` | 以新的 tile 整個取代該鍵的 tile，稍後在背景寫回 |
| `erase(key)` | 從記憶體與磁碟刪除該鍵的 tile |
| `flush()` | 等待所有修改過的 tile 寫入磁碟並同步資料夾；有寫入失敗時回傳 `false` |
| `stop()` | `flush()` 之後結束背景執行緒；之後不再送出快照 |
| `stats()` | `loaded`、`loading`、`dirty`、`loads`、`writes`、`evictions`、`failures`、`over_budget` |

| `Options` | 意義 |
|---|---|
| `max_tiles` | 必填，記憶體中最多保留的 tile 數；沒有預設值 |
| `file` | 必填，鍵對應的檔名，相對於 plugin 的資料夾 |
| `read`、`write` | 必填，tile 與檔案內容的轉換 |
| `batch` | 還有 tile 在載入時，每載入幾個就先送出一次快照；預設 16 |

運作的規則：

- `want` 與 `apply` 只記下要求並喚醒背景執行緒，**從不等待磁碟**，可以在處理函式中直接呼叫。
- 不再需要的 tile 不會立即捨棄，而是依「最久未被需要」的順序排隊，記憶體已滿時才淘汰；修改過的 tile 先寫回才淘汰。
- 寫入先寫到 `<檔案>.partial`、fsync 後再改名，因此單一 tile 檔不會只寫入一半。崩潰後磁碟上可能同時有不同時刻的 tile。
- 寫入失敗的 tile 保留在記憶體中，一秒後重試，不會阻擋其他 tile 的寫入。
- 快照會留住它持有的 tile：淘汰只代表 loader 不再持有，讀取者持有的快照仍然完整。

### 讀取工作集

`WorkingSet` 只有讀取的介面。除了 `find`，還能用 `state(key)` 分辨「沒有這個 tile」的各種原因：

```cpp
void planner(const Goal& g, const MapWS& map, Path& out) {
    for (const Idx2& k : keys_on_the_way(g)) {
        switch (map.state(k)) {
            case fw::TileState::loaded:  use(*map.find(k)); break;
            case fw::TileState::absent:  /* no file: unexplored */ break;
            case fw::TileState::loading: /* not here yet: plan around, or wait for the next snapshot */ break;
            case fw::TileState::failed:  /* its file could not be read */ break;
            case fw::TileState::outside: /* not asked for by the focus */ break;
        }
    }
}
```

| `TileState` | 意義 |
|---|---|
| `loaded` | 在記憶體中，`find` 回傳它 |
| `loading` | 已要求，正在讀取 |
| `absent` | 已要求，但磁碟上沒有檔案 |
| `failed` | 已要求，檔案讀取失敗（plugin 回報原因） |
| `outside` | 沒有被要求，也不在記憶體中 |

`WorkingSet` 也有 `size()`、`for_each` 與 `for_each_changed`；後者把被淘汰的 tile 以 `nullptr` 回報，適合維護一份只涵蓋附近區域的衍生資料。

修改地圖的 block 不直接修改 `WorkingSet`，而是將修改後的 tile 送至 plugin 的 `edits` 埠，由 `apply` 寫入。若這條連線與 `map` 的連線構成環，環要符合[環與回饋](feedback.md)的規則，例如以 `latest` 埠接收 `map`。

## 選擇

| 情況 | 做法 |
|---|---|
| 一個 block 維護地圖，其他 block 讀取 | 地圖放在 block 的成員中，以快照送出 |
| 多個 block 都要修改，每次只動一小部分 | `versioned` 資源 |
| 每次都改寫大部分的地圖 | `writer_pref` 資源（預設），或不使用 `TiledMap` |
| 下游只需要變化的部分 | 以 `for_each_changed` 比對上一個版本 |
| 地圖大於記憶體，或要跨執行保存且只用到局部 | `fw::WorkingSet` |
| 地圖要整份存檔、啟動時載入 | 資源的 `store:`（[存檔與載入](resources.md#存檔與載入)） |
