[fw 教學](../README.md) › 概念

# 檔案與 URI

圖上的檔案一律以 URI 表示。URI 的前綴就是專案內的資料夾名稱，同時決定由哪個 plugin 處理：

```text
config://sensors/lidar.yaml#/extrinsic
  │        │                   └─ 片段：YAML 內的路徑
  │        └─ 檔案：<專案>/config/sensors/lidar.yaml
  └─ 前綴：資料夾，也是處理它的 plugin
```

路徑不可以 `/` 開頭，也不可包含 `..` 或 `:`。寫在連線中的 URI 不要加引號。

## 內建的前綴

| 前綴 | 方向 | 用途 |
|---|---|---|
| `config://` | 讀取；寫入為提案 | 參數（[參數](params.md)） |
| `data://` | 供資源使用 | `store:` 與 `fw::File`（[共享資源](resources.md)） |
| `bags://` | 供 mcap driver 的 `file:` 使用 | 重播用的錄製檔（[重播](recording.md#重播)） |
| `out://` | 寫入 | 輸出結果 |
| `state://` | 讀取與寫入 | 下次啟動時要接續的狀態 |

## out://

將輸出接到 `out://` 的 URI，資料即寫入檔案，block 本身不需要開啟檔案。`ekf_nav` 把位姿錄成軌跡檔：

```yaml
edges:
  - ekf.pose -> [ros.pose, mission.pose, state://last_pose, out://traj/live-{start}.mcap]
```

行為依副檔名而定：`.yaml` 每筆都以最新的值取代整個檔案；`.mcap` 逐筆附加，之後可以重播。路徑中可以使用 `{start}`（啟動時間，格式 `YYYYmmdd-HHMMSS`）與 `{box}`。寫入的型別必須有 `.msg` 形式。檔案先以 `.partial` 為名寫入，正常結束時才改名；行程崩潰時留下的是 `.partial` 檔。

寫入在專屬的執行緒上進行，不占用 worker。預設的佇列為 1024 筆、滿載時丟棄新到的，可以在連線上調整：`{ from: ekf.pose, to: out://traj/x.mcap, queue: 4096 }`。

## state://

`state://` 的 URI 既可寫入也可讀取。讀到的是**上一次執行**留下的值；本次執行中寫入的值不會從讀取端送出，因此不會形成自我回授。

EKF 以它在重新啟動後從上次的位置繼續：

```yaml
edges:
  - state://last_pose -> ekf.last
  - ekf.pose -> [..., state://last_pose]
```

第一次執行時沒有狀態檔，`ekf.last` 沒有值，所以 EKF 以 `fw::Optional` 接收它（[生命週期回呼與資料結束](algorithm-class.md#生命週期回呼與資料結束)）。狀態檔存於專案的 `state/` 資料夾。

狀態與參數的差別在於：`state://` 的寫入直接生效，不需確認；寫入 `config://` 則是需要審核的提案（[由演算法提出參數](params.md#由演算法提出參數)）。

## 讀取檔案的 plugin

格式自訂、由多個 block 共用的唯讀檔案（詞袋、標定檔、離線地圖）適合寫成 filesystem plugin。plugin 定義一個新的 URI 前綴，在圖上表現為一個資料來源：

**`filesystem/plugins/words.cpp`**

```cpp
using WordList = std::vector<std::string>;
FW_REGISTER_TYPE(WordList, "learn/WordList")

namespace {
struct WordsPlugin {
    void on_configure(fw::PluginContext& ctx) { load(ctx); }
    void on_changed(fw::PluginContext& ctx) { load(ctx); }
    void load(fw::PluginContext& ctx) {
        std::ifstream f(ctx.path());
        if (!f) throw std::runtime_error("cannot read " + ctx.path());
        WordList words;
        for (std::string w; f >> w;) words.push_back(w);
        ctx.emit("words", std::move(words));
    }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(WordsPlugin, PREFIX("vocab"),
    OUTPUTS(("words", WordList, GUARANTEED)),
    ON_CONFIGURE(&WordsPlugin::on_configure),
    ON_FILE_CHANGED(&WordsPlugin::on_changed));
```

```yaml
edges:
  - vocab://words.txt -> cnt.words      # <專案>/vocab/words.txt
```

| 子句 | 意義 |
|---|---|
| `PREFIX("x")` | URI 的前綴，也是資料夾名稱；限小寫字母、數字與底線 |
| `OUTPUTS((埠, T, GUARANTEED))` | `GUARANTEED` 表示 `ON_CONFIGURE` 之後必定有值。接到它的 `latest` 埠不需要 `INIT`，也可以用於生命週期回呼 |
| `ON_FILE_CHANGED(&C::fn)` | 檔案變動時呼叫；未宣告時不監看檔案 |
| `PARAMS(T)` | plugin 自己的參數；圖上寫作 `config://ws.yaml -> maps://site/:params` |
| `ONE_INSTANCE` | 同一個檔案在整張圖上只載入一份 |

plugin 的回呼都以 `fw::PluginContext&` 為參數，它提供 `path()`（實際的檔案路徑）、`uri()`、`fragment()`、`root()`、`emit()`、`report()`、`exceptions()`、`warn()` 與 `params<T>()`。plugin 有多個輸出時，連線要指明埠：`map://site.bin:snapshot -> loc.map`。

plugin 讀的檔案若屬於套件本身（例如 `orb_slam3_fw` 的詞彙檔 `orb_vocabulary://ORBvoc.bin`），由專案自己在 `CMakeLists.txt` 以一般的 `install()` 安裝到 `share/<套件>/<前綴>/`：

```cmake
install(FILES orb_vocabulary/ORBvoc.bin DESTINATION share/${PROJECT_NAME}/orb_vocabulary)
```

`fw pack` 打包的是安裝的內容，所以這些檔案也會進 `.deb`。別的專案放置這個套件的子圖時，子圖讀的就是這份（[圖檔：子圖裡的 URI](../reference/graph-file.md)）；其中 `config/` 的值由放置它的專案以實例的 `config` 接腳接上覆寫檔來改。`fw` 會自動安裝的只有 `config/`、子圖、行為樹與根圖。

資料量大於記憶體、需要依位置載入局部的情況，框架另有 `fw::WorkingSet`，用法見[大於記憶體：fw::WorkingSet](tiled-map.md#大於記憶體fwworkingset)。

## 寫入檔案的 plugin

要把行程內型別存成自訂的格式時，為 plugin 宣告寫入埠，寫到 `ctx.output()`，它是一般的 `std::ostream`。寫入的處理函式在 plugin 專屬的執行緒上執行：

```cpp
struct TrajWriter {
    void on_n(fw::PluginContext& ctx, const int& n) { ctx.output() << n << "\n"; }
};

FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_n));
```

```yaml
edges:
  - src.n -> traj://run.txt
```

寫入埠必須宣告 `QUEUE`，因為丟棄資料意味著檔案內容不完整；有任何資料被丟棄時 plugin 轉為 degraded。

### 寫入時不弄壞檔案

寫到 `ctx.output()` 的內容先進 `<檔案>.partial`，完整之後 fw 才把它改成真正的檔名。在那之前，不論是誰來讀、或是當掉之後，看到的都是上一次執行的檔案：

| 何時 | 發生什麼 |
|---|---|
| 第一次呼叫 `ctx.output()` | 建立資料夾與 `.partial`。整次執行沒有寫入時，舊檔案不動 |
| 資料結束 | `ON_EOS` 返回之後（沒有宣告則立即），`.partial` 確實寫入磁碟（`fsync`），再一步取代檔案 |
| 在那之前圖就被停止 | 同上，在 `ON_CLEANUP` 返回之後：檔案裡是到那時為止的內容 |
| 寫入失敗（磁碟滿了），或 `ON_EOS`、`ON_CLEANUP` 拋出例外 | plugin 轉為 error 並說明原因。舊檔案還在，`.partial` 也留著供檢視 |
| 行程當掉，或斷電 | 舊檔案還在；下一次執行直接覆寫留下的 `.partial` |

格式本身有結尾（例如右括號）時，兩個回呼都要寫它：`ON_EOS` 只在資料結束時執行，`ON_CLEANUP` 則一定會執行。資料結束之後檔案已經完整，再呼叫 `ctx.output()` 會拋出例外：

```cpp
struct JsonWriter {
    bool open = false;
    void on_n(fw::PluginContext& ctx, const int& n) {
        ctx.output() << (std::exchange(open, true) ? "," : "[") << n;
    }
    void end(fw::PluginContext& ctx) {  // ON_EOS(&JsonWriter::end), ON_CLEANUP(&JsonWriter::end)
        if (std::exchange(open, false)) ctx.output() << "]";
    }
};
```

整份取代的檔案，例如最新的地圖，或回應一次「存檔」的請求，用 `ctx.write_file(bytes)` 一次做完上述的事：它返回時，新檔案已經在磁碟上。做不到時拋出例外，舊檔案還在。

```cpp
void on_map(fw::PluginContext& ctx, const Map& map) { ctx.write_file(to_bytes(map)); }
```

兩者都會把位元組數計入統計，也都只能在 plugin 的回呼裡使用，不能在 plugin 自己的執行緒使用。

其他寫檔案的方式，以及 fw 為它做了什麼：

| 誰在寫 | fw 做了什麼 |
|---|---|
| `out://`、`state://`、資源的 `store:` | 與上述相同 |
| `fw::File`（`data://`） | 當掉留下的檔案先備份才開檔；設了 `backup_on_open` 則每次啟動都備份（[資源](resources.md)） |
| 自行開啟 `ctx.path()` 的函式庫 | 沒有：它寫的就是真正的檔案。請給它 `ctx.path() + ".partial"`，檢查它的錯誤並 `report`，在 `ON_CLEANUP` 改名；以 `ctx.wrote(bytes)` 計入它寫的量 |

呼叫者需要確認資料已經寫入磁碟時，以呼叫連線搭配 `fw::WriteFile<T>` 取代單純的輸出，用法見 `fw/include/fw/write_file.hpp`。
