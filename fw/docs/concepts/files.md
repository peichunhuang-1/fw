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

plugin 的回呼都以 `fw::PluginContext&` 為參數，它提供 `path()`（實際的檔案路徑）、`uri()`、`fragment()`、`root()`、`emit()`、`report()`、`warn()` 與 `params<T>()`。plugin 有多個輸出時，連線要指明埠：`map://site.bin:snapshot -> loc.map`。

plugin 讀的檔案若屬於套件本身（例如 `orb_slam3_fw` 的詞彙檔 `orb_vocabulary://ORBvoc.bin`），由專案自己在 `CMakeLists.txt` 以一般的 `install()` 安裝到 `share/<套件>/<前綴>/`：

```cmake
install(FILES orb_vocabulary/ORBvoc.bin DESTINATION share/${PROJECT_NAME}/orb_vocabulary)
```

`fw pack` 打包的是安裝的內容，所以這些檔案也會進 `.deb`。別的專案放置這個套件的子圖時，子圖讀的就是這份（[圖檔：子圖裡的 URI](../reference/graph-file.md)）；其中 `config/` 的值由放置它的專案以實例的 `config` 接腳接上覆寫檔來改。`fw` 會自動安裝的只有 `config/`、子圖、行為樹與根圖。

資料量大於記憶體、需要依位置載入局部的情況，框架另有 `fw::WorkingSet`，用法見[大於記憶體：fw::WorkingSet](tiled-map.md#大於記憶體fwworkingset)。

## 寫入檔案的 plugin

要把行程內型別存成自訂的格式時，為 plugin 宣告寫入埠。寫入的處理函式在 plugin 專屬的執行緒上執行：

```cpp
struct TrajWriter {
    std::ofstream f;
    void on_configure(fw::PluginContext& ctx) { f.open(ctx.path()); }
    void on_n(fw::PluginContext& ctx, const int& n) {
        f << n << "\n";
        ctx.wrote(sizeof(n));  // write statistics
    }
    void on_eos(fw::PluginContext&) { f.close(); }
};

FW_REGISTER_FS_PLUGIN(TrajWriter, PREFIX("traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &TrajWriter::on_n),
    ON_CONFIGURE(&TrajWriter::on_configure),
    ON_EOS(&TrajWriter::on_eos));
```

```yaml
edges:
  - src.n -> traj://run.txt
```

寫入埠必須宣告 `QUEUE`，因為丟棄資料意味著檔案內容不完整；有任何資料被丟棄時 plugin 轉為 degraded。目標資料夾（此例為 `traj/`）要事先建立。

### 寫入時不弄壞檔案

`ctx.path()` 就是真正的檔案，fw 不會擋在中間：plugin 對它做了什麼就是什麼。上面的 `TrajWriter` 一開檔就清空上一次執行留下的檔案，寫到一半當掉則留下不完整的檔案。有 fw 保護的只有這些寫入：

| 誰在寫 | fw 做了什麼 |
|---|---|
| `out://`、`state://` | 先寫 `<檔案>.partial`，完整後才改名 |
| 資源的 `store:` | 同上：當掉後，上一次存好的檔案還在 |
| `fw::File`（`data://`） | 當掉留下的檔案先備份才開檔；設了 `backup_on_open` 則每次啟動都備份（[資源](resources.md)） |
| 自己寫的 plugin | 沒有：要由 plugin 自己做 |

在 plugin 裡照 fw 的做法：先寫到另一個檔案，完整後才改成真正的名稱。新檔案完成之前，舊檔案一直都在：

```cpp
struct SafeTrajWriter {
    std::ofstream f;
    std::string partial;
    void on_n(fw::PluginContext& ctx, const int& n) {
        if (!f.is_open()) {  // at the first value: a run that writes nothing leaves the old file
            partial = ctx.path() + ".partial";
            std::filesystem::create_directories(std::filesystem::path(partial).parent_path());
            f.open(partial);
        }
        f << n << "\n";
        if (!f) return ctx.report(fw::Health::error, "cannot write " + partial);  // a full disk, for example
        ctx.wrote(sizeof(n));
    }
    void on_cleanup(fw::PluginContext& ctx) {
        if (!f.is_open()) return;
        f.close();
        if (!f) return ctx.report(fw::Health::error, partial + " is incomplete");  // the old file stays
        std::filesystem::rename(partial, ctx.path());
    }
};

FW_REGISTER_FS_PLUGIN(SafeTrajWriter, PREFIX("safe_traj"),
    ON(("n", int, trigger, QUEUE(256, drop_newest)), &SafeTrajWriter::on_n),
    ON_CLEANUP(&SafeTrajWriter::on_cleanup));
```

- 在 `ON_CLEANUP` 改名，圖被停止時它也會執行；`ON_EOS` 只在資料結束時執行。
- 寫入後與關檔後都檢查 stream，失敗就 `report`：stream 失敗時不會自己出聲，執行看起來會一切正常。
- `.partial` 要與檔案放在同一個資料夾：同一個檔案系統裡的改名會一步取代舊檔。
- 這足以應付程式當掉。要連斷電也安全，改名前先對 `.partial` 做 `fsync`。

呼叫者需要確認資料已經寫入磁碟時，以呼叫連線搭配 `fw::WriteFile<T>` 取代單純的輸出，用法見 `fw/include/fw/write_file.hpp`。
