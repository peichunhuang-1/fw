[fw 教學](../README.md) › 概念

# Algorithm：函式形式

algorithm 是被資料或計時器觸發的 block。沒有內部狀態、且只有一個觸發來源的 algorithm 可以寫成一個函式。這是最簡單的形式，應優先採用。

## 註冊

```cpp
FW_REGISTER_ALGORITHM(function,
    INPUTS(("port", Type, trigger|latest|sync [, options...]), ...),
    RESOURCES(("port", Type, read|write [, NONBLOCKING]), ...),
    OUTPUTS(("port", Type [, STREAM(n)]), ...),
    PERIOD(duration [, catchup]),
    OPTIONS(...));
```

各子句都是選用的，但 block 至少要有一個觸發來源：一個 `trigger` 埠、一組 `sync` 埠，或 `PERIOD`。函式形式只能有**一個**觸發來源；有兩個以上時必須改用 class 形式（[Algorithm：class 形式](algorithm-class.md)），否則編譯時即報錯。

`ekf_nav` 中把光達點雲轉到地圖座標系的 block 是一個典型的例子：點雲到達時執行，並讀取當下最新的位姿。

**`algorithms/scan_deskew/scan_deskew.cpp`**（節錄）

```cpp
void scan_deskew(const sensor_msgs::msg::PointCloud2& c, const ekf_nav::EkfState& pose, ekf_nav::Scan& out) {
    out.at = pose;
    out.xy.reserve(c.width * 2);
    const double cs = std::cos(pose.yaw), sn = std::sin(pose.yaw);
    for (std::uint32_t i = 0; i < c.width; ++i) {
        float p[3];
        std::memcpy(p, &c.data[static_cast<std::size_t>(i) * c.point_step], 12);
        out.xy.push_back(static_cast<float>(pose.x + cs * p[0] - sn * p[1]));
        out.xy.push_back(static_cast<float>(pose.y + sn * p[0] + cs * p[1]));
    }
}

FW_REGISTER_ALGORITHM(scan_deskew,
    INPUTS(("cloud", sensor_msgs::msg::PointCloud2, trigger, QUEUE(4, drop_oldest)),
           ("pose", ekf_nav::EkfState, latest, INIT(ekf_nav::EkfState{}))),
    OUTPUTS(("scan", ekf_nav::Scan)));
```

## 參數的順序與形式

框架**依位置**把埠對應到函式的參數，與參數的名稱無關。順序固定為：

```text
[fw::Context&]  →  INPUTS 依宣告順序  →  RESOURCES 依宣告順序  →  OUTPUTS 依宣告順序
```

順序、個數或型別不符都在編譯時報錯。編譯器的訊息通常很長，實際原因位於以 `fw:` 開頭的那一行，例如：

```text
fw: this parameter is bound to an input port but is an output form (non-const reference); check the parameter order
fw: parameter type differs from the type of the input port it is bound to
fw: the handler's parameter count does not match its ports (the order is inputs, resources, outputs)
```

輸入參數可以寫成下列形式，埠的型別同樣是 `T`：

| 形式 | 用途 |
|---|---|
| `const T&` | 一般情況。借用資料，不複製 |
| `Msg<T>` | 需要讀取時間戳記（`x.stamp()`），或要把資料存入成員稍後使用。以 `*x`、`x->` 取值 |
| `T` | 需要修改收到的內容；框架先複製一份 |
| `fw::Optional<const T&>`、`fw::Optional<Msg<T>>` | 僅限 `latest` 埠：尚無資料時為空，由函式自行判斷 |

輸出參數的形式決定這次執行是否送出資料：

| 形式 | 行為 |
|---|---|
| `T& out` | 每次必定送出；函式返回時 `out` 的內容即輸出 |
| `fw::Optional<T>& out` | 可不送出。未賦值時不產生訊息，下游也不會被觸發 |
| `Msg<T>& out` | 自行決定時間戳記，或原樣轉送收到的訊息；未賦值時拋出例外 |
| `fw::Optional<Msg<T>>& out` | 同上，但可不送出 |

`scan_match` 在地圖仍為空時不送出修正量，即使用可選輸出：

```cpp
void scan_match(const ekf_nav::Scan& s, fw::Read<ekf_nav::Grid> grid, fw::Optional<ekf_nav::Correction>& corr) {
    if (grid->tiles.size() == 0) return;   // nothing is sent, nothing downstream runs
    ekf_nav::Correction c;
    // ...
    corr = c;
}
```

輸出在函式返回之後才送出，不會在呼叫的過程中遞迴觸發下游。輸出的時間戳記預設繼承觸發輸入；要自行指定時使用 `Msg<T>&` 搭配 `fw::make_msg(value, stamp)`，要原樣轉送一筆輸入（保留其時間戳記，不複製）時把收到的 `Msg<T>` 直接賦給輸出。

## latest 埠

`latest` 埠保留最新的一筆資料，每次執行都能讀到，但它本身不觸發執行。參數、地圖、回饋量通常以 `latest` 接收。

`latest` 埠尚未收到資料時，用到它的處理函式不會執行，觸發它的資料留在佇列中。有兩種方式可以避免等待：

- 以 `INIT(value)` 給埠一個初始值，如前述 `scan_deskew` 的 `pose` 埠。`INIT` 只能用於 `latest` 埠。
- 把參數宣告為 `fw::Optional<const T&>`，沒有值時照常執行，由函式自行處理。

來自 `config://` 的參數在啟動時必定先送達，因此參數埠不需要 `INIT`。

`latest` 上的值每次執行都會被讀到，不論它是否更新過。事件性質的回饋（例如一次重定位的結果）若只應處理一次，要以時間戳記分辨新舊：

```cpp
struct NewValueOnly {
    fw::Time seen{};
    void on_n(const int& n, fw::Optional<Msg<int>> fix) {
        if (fix && fix->stamp() != seen) {
            seen = fix->stamp();
            // a new value
        }
    }
};
```

## 佇列

一個 block 同一時間只執行一次。執行期間到達的資料在輸入埠的佇列中等待，佇列的深度與滿載時的策略以 `QUEUE` 宣告：

| 宣告 | 行為 |
|---|---|
| 未宣告 | 深度 1，只保留最新一筆（`sync` 埠預設為 10；上游宣告 `STREAM(n)` 時為 `n`） |
| `QUEUE(16, drop_oldest)` | 最多 16 筆，滿載時丟棄最舊的 |
| `QUEUE(16, drop_newest)` | 最多 16 筆，滿載時丟棄新到的 |

預設深度只有 1，表示處理不及時資料會被取代。這對感測器資料通常是合適的行為，但初次遇到時容易誤判為錯誤：一個瞬間送出五筆資料的 driver，接到預設佇列的 block 往往只處理到第一筆與最後一筆。

框架不提供「佇列滿時阻塞上游」的策略，因為它在有回饋的圖上會造成死結。不能遺失的資料以 `STREAM` 宣告（[每筆都不能遺失的資料](driver.md#每筆都不能遺失的資料)），或給予足夠的佇列深度。

佇列深度可以在圖上針對個別實例覆寫，不需修改程式：

```yaml
match: { algorithm: scan_match, queue: { scan: 8 } }
match: { algorithm: scan_match, queue: { scan: { depth: 8, policy: drop_newest } } }
```

在 fw editor 中選取這個 block，詳情面板的 **Inputs** 列出每個輸入埠的佇列與它從哪裡來：block 的 `QUEUE`、上游的 `STREAM(n)`，或 fw 的預設。修改深度或策略就寫入圖的 `queue:`，**Default** 則將它移除。

被丟棄的筆數計入該埠的統計，同樣在詳情面板查看。

## 定時執行

`PERIOD` 讓 block 依固定週期執行，不需要觸發輸入。`ekf_nav` 每兩秒把地圖輸出為 `OccupancyGrid`：

**`algorithms/map_export/map_export.cpp`**（節錄）

```cpp
void map_export(fw::Read<ekf_nav::Grid> grid, nav_msgs::msg::OccupancyGrid& out) { /* ... */ }

FW_REGISTER_ALGORITHM(map_export,
    RESOURCES(("grid", ekf_nav::Grid, read)),
    OUTPUTS(("map", nav_msgs::msg::OccupancyGrid)),
    PERIOD(2s));
```

週期依 ROS 時鐘計算，重播時跟隨模擬時間。來不及執行而錯過的週期會合併為一次；宣告 `PERIOD(2s, catchup)` 則逐一補上。時間的字面值（`2s`、`500ms`）可以直接寫在巨集內。定時 block 的輸入埠通常都是 `latest`。

## sync

`sync` 用於必須成對處理的資料，例如雙目相機的左右影像。宣告為 `sync` 的各埠依時間戳記配對，湊齊一組才執行：

```cpp
void pair_up(Msg<Reading> a, Msg<Reading> b, double& diff) { diff = a->celsius - b->celsius; }

FW_REGISTER_ALGORITHM(pair_up,
    INPUTS(("a", Reading, sync), ("b", Reading, sync)),
    OUTPUTS(("diff", double)),
    OPTIONS(SYNC_SLOP(50ms)));
```

配對方式以 `OPTIONS` 指定：

| 選項 | 行為 |
|---|---|
| 未指定 | 近似配對，取時間最接近的一組，沒有時間差的上限 |
| `SYNC_SLOP(t)` | 近似配對，時間差超過 `t` 的不配對 |
| `SYNC_EXACT` | 時間戳記完全相同才配對；與 `SYNC_SLOP` 互斥 |

輸出的時間戳記取第一個 `sync` 埠的時間。function 的 `sync` 埠都是同一組；一個 block 要有幾組各自配對的埠時，用 class 形式（[幾組 sync](algorithm-class.md#幾組-sync)）。

`sync` 的各埠缺一不可：任一路中斷，整個 block 即不再執行。缺少一路時仍須運作的融合不應使用 `sync`，而應改用 class 形式，以 `ON` 處理主要資料、以 `latest` 讀取其他資料。若缺一路時需要特別處理，使用 `SYNC_TIMEOUT`（[ON_SYNC 與 SYNC_TIMEOUT](algorithm-class.md#on_sync-與-sync_timeout)）。block 從未被呼叫、而紀錄中出現「尚未配對成功就丟棄資料」的警告時，應先檢查兩路資料的時間戳記是否出自同一個時鐘。

## Context 與平行運算

處理函式需要與框架互動時，在**第一個參數**加上 `fw::Context&`。它不對應任何埠：

| 成員 | 用途 |
|---|---|
| `ctx.report(fw::Health::ok / degraded / error, "訊息")` | 回報健康狀態，顯示於 `/diagnostics` 與編輯器 |
| `ctx.exceptions()` | 這個 block 拋出過幾次例外：`total` 與 `recent`（[依例外的次數決定](health.md#依例外的次數決定)） |
| `ctx.threads()` | 此 block 的執行緒預算 |
| `ctx.call("埠", 請求)` | 呼叫另一個 block（[呼叫連線](calls.md)） |

位姿圖的最佳化是 `ekf_nav` 中唯一的長時間運算，它宣告使用兩條執行緒，並以 `fw::parallel_for` 平行處理：

**`algorithms/optimize/optimize.cpp`**（節錄）

```cpp
void optimize(fw::Context& ctx, const ekf_nav::LoopProblem& lp, ekf_nav::LoopResult& out) {
    out.query = lp.query;
    out.poses = lp.poses;
    fw::parallel_for(ctx, 0, out.poses.size(), [&](std::size_t i) {
        // ... the work on pose i
    });
}

FW_REGISTER_ALGORITHM(optimize,
    INPUTS(("problem", ekf_nav::LoopProblem, trigger, QUEUE(1, drop_oldest))),
    OUTPUTS(("result", ekf_nav::LoopResult)),
    OPTIONS(THREADS(2)));
```

`THREADS(n)` 是 block 執行時可用的執行緒**總數**，包含執行它的那條 worker。`fw::parallel_for` 在這個預算內平行執行，呼叫端也參與運算；迴圈本體內不可使用 `ctx.report` 與 `ctx.call`。圖上可用 `threads:` 針對實例覆寫預算。

框架會把各框的 worker 數與所有 block 的額外執行緒加總，超過機器的核心數（圖檔的 `cores`，未設定時取本機）時於載入時警告；執行中也會監看行程實際的執行緒數，超出宣告時提出警告。因此建議一律使用 `fw::parallel_for`，而不自行建立執行緒或依賴 OpenMP：後者為每條呼叫它的執行緒各保留一組執行緒，數量無法由 block 控制。

## 其他選項

| `OPTIONS` 內的選項 | 意義 |
|---|---|
| `SYNC_EXACT`、`SYNC_SLOP(t)` | `sync` 的配對方式（[sync](#sync)）；有幾組時，是沒有自己寫的那幾組用的 |
| `MAX_WAIT(t)` | 等待時間的警告門檻（[等待時間的偵測](algorithm-class.md#等待時間的偵測)） |
| `THREADS(n)` | 執行緒預算（[Context 與平行運算](#context-與平行運算)） |
| `FW_REENTRANT` | 允許同一個 block 同時執行多次。只有確定函式可以並行時才使用，且只適用於單一處理函式的 block |
| `RESTART_PROCESS` | 宣告此 block 無法在行程內乾淨地重啟（例如使用了帶有全域狀態的第三方函式庫），需要重啟時應重啟整個行程 |
