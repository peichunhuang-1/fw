[fw 教學](../README.md) › 概念

# 基本概念

## block、埠與圖

block 是 fw 的基本單位。一個 block 通常對應一個 C++ 函式或 class，具有若干具名、具型別的**輸入埠**與**輸出埠**。block 依來源分為三種：

- **algorithm**：被動執行。資料到達或計時器到期時，由框架呼叫它的處理函式。
- **driver**：主動執行。框架給它一條專屬的執行緒，由它自己的迴圈讀取感測器並送出資料。
- **ROS 邊界**：把圖內的埠接到圖外的 ROS topic、service 或 TF。

開發者不直接呼叫處理函式，只以註冊巨集把它登記給框架：

```cpp
void tf_maker(const ekf_nav::EkfState& s, geometry_msgs::msg::TransformStamped& tf) { /* ... */ }

FW_REGISTER_ALGORITHM(tf_maker,
    INPUTS(("state", ekf_nav::EkfState, trigger, QUEUE(2, drop_oldest))),
    OUTPUTS(("tf", geometry_msgs::msg::TransformStamped)));
```

程式碼只宣告 block「有哪些埠」，不決定埠「接到誰」。接線寫在圖檔裡：

```yaml
boxes:
  est:
    blocks:
      ekf: { algorithm: Ekf }
      tfm: { algorithm: tf_maker }
edges:
  - ekf.state -> tfm.state
```

`tfm` 是這個**實例**的名稱，`tf_maker` 是註冊時的**型別**名稱。同一個型別可以在圖上出現多次，各實例互相獨立；連線一律使用實例名稱，寫成 `實例.埠`。因為接線與程式分離，同一個 block 不需修改就能用在不同的圖上，例如現場執行的圖與離線重播的圖（[錄製、回放與重播](recording.md)）。

一個輸出埠可以接到多個輸入埠；反過來，**一個輸入埠只能有一條上游連線**。需要匯集多個來源時，為每個來源各開一個埠，或使用內建的 `fw/Merge`（[內建 block](builtin-blocks.md)）。

## 行程框

圖上的 block 分屬若干個**行程框**（box，以下簡稱框）。一個框對應一個作業系統行程，擁有自己的 worker 執行緒池。框內的連線由框架直接傳遞指標；跨框的連線則自動轉為 ROS 2 的 topic，資料在邊界序列化。

如何分框由圖檔決定，與程式碼無關。所有 block 位於同一個框時效能最佳；只有在需要崩潰隔離、不同的排程優先權，或需要分離對外通訊與核心運算時才分框。[行程框與 ROS 邊界](boxes-ros.md)說明分框的規則與代價。

## 資料的所有權與零複製

框架在框內以 `shared_ptr<const T>` 傳遞每一筆資料。處理函式如何取得資料，由參數的型別決定：

| 參數型別 | 行為 |
|---|---|
| `const T&` | 借用。不複製，函式返回後不得再使用 |
| `Msg<T>` | 持有。不複製，只增加參考計數，可存入成員供之後使用，並可讀取時間戳記 |
| `T` | 取得一份可修改的複本，由框架負責複製 |

經由埠流動的資料一律是唯讀的：同一筆資料可能同時被多個下游使用，型別系統因此禁止修改。因此，數百 MB 的影像或點雲在框內傳遞不會產生額外成本。需要多方修改的狀態不經由埠，而是宣告為共享資源（[共享資源](resources.md)）。

## 觸發

每個輸入埠都宣告一種觸發策略，決定資料到達時是否執行處理函式：

| 策略 | 資料到達時 |
|---|---|
| `trigger` | 排入佇列，執行處理函式 |
| `latest` | 不執行；只保留最新一筆，供處理函式執行時讀取 |
| `sync` | 與同一組的其他 `sync` 埠依時間戳記配對，湊齊一組才執行（block 沒有[分成幾組](algorithm-class.md#幾組-sync)時，所有 `sync` 埠是一組） |

除了資料之外，block 也可以由計時器觸發（`PERIOD`）。一個 block 可以有多個觸發來源，此時每個來源各有自己的處理函式（[Algorithm：class 形式](algorithm-class.md)）。

`latest` 埠在尚未收到任何資料時，用到它的處理函式不會執行，觸發它的資料會留在佇列中等待。這是處理函式「沒有執行」最常見的原因；[latest 埠](algorithm-function.md#latest-埠)說明兩種處理方式。

## 時間戳記

每一筆資料都帶有一個時間戳記（`fw::Time`，單位為奈秒），存放在資料的信封上，而不在資料內容裡。driver 送出資料時設定它，通常是感測器的取樣時間。處理函式的輸出預設繼承觸發它的那筆輸入的時間戳記，因此一筆感測器資料經過多個 block 之後，最終結果仍帶著原始的取樣時間。由計時器觸發的輸出則取當下的時鐘。

框架以信封上的時間戳記進行 `sync` 配對與延遲統計。ROS 訊息內的 `header.stamp` 屬於訊息內容，框架在圖內不會讀取或修改它；只有在 ROS 邊界上才依設定互相轉換（[ROS topic](boxes-ros.md#ros-topic)）。

時鐘一律使用 ROS 2 的時鐘。重播 mcap 檔時設定 `use_sim_time: true`，計時器與時間戳記即依錄製時的時間前進。在 fw editor 中，不選取任何東西時打開右上角的 **Details** 列，就是圖本身的設定，`use_sim_time` 在那裡勾選。

## 執行緒與重入

每個框有一組 worker 執行緒（數量由圖檔的 `workers` 設定，預設為 2），處理函式在其中執行。每個 driver 另有一條自己的執行緒，只負責讀取裝置與送出資料。

同一個 block 實例的所有處理函式與生命週期回呼彼此互斥，絕不會同時執行。class 的成員變數因此不需要加鎖。這項保證的代價是：某個處理函式執行很久時，同一個 block 其他埠的資料只能等待。框架會偵測這種情形並提出警告（[等待時間的偵測](algorithm-class.md#等待時間的偵測)）。

block 需要在內部平行運算時，以 `OPTIONS(THREADS(n))` 宣告所需的執行緒數，並使用 `fw::parallel_for`；不建議自行建立執行緒（[Context 與平行運算](algorithm-function.md#context-與平行運算)）。

## 錯誤處理

處理函式拋出的例外由框架捕捉。該次執行被略過，block 的健康狀態轉為 degraded，之後照常處理下一筆資料；行程不會因此結束。一個統計視窗內沒有再發生例外時，狀態自動恢復。

框架不會因為例外的次數多寡而判定 block 已經損壞，這個判斷屬於開發者：處理函式可以呼叫 `ctx.report(fw::Health::error, "原因")` 明確回報，也可以依 `ctx.exceptions()` 給的次數決定（[依例外的次數決定](health.md#依例外的次數決定)），圖檔再以 `on_error` 指定此時要回報、重啟該 block 還是停止整個框（[圖檔](../reference/graph-file.md)）。

健康狀態的各個來源、`input_timeout`、`/diagnostics` 與 `on_error` 的細節見[健康狀態與錯誤處置](health.md)。

段錯誤等崩潰無法在行程內處理，只能以分框隔離。框崩潰後是否重啟，由圖檔的 `on_crash` 設定（[優先權與崩潰處理](boxes-ros.md#優先權與崩潰處理)）。

## 生命週期

每個框依序經歷 configure、activate、deactivate、cleanup 四個階段，對應 ROS 2 的 Lifecycle Node。資料只在 activate 與 deactivate 之間流動。block 可以為各階段註冊回呼，用來載入模型、開啟裝置或釋放資源；另有 `ON_EOS`，在上游的資料全部結束之後呼叫，用於離線處理時輸出最終結果（[生命週期回呼與資料結束](algorithm-class.md#生命週期回呼與資料結束)）。停止的順序、`stop_timeout`，以及停止後再啟用時保留哪些狀態，見[停止](health.md#停止)。
