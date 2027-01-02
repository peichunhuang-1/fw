# §4.1–§4.2 algorithms 與所有權

> fw 框架計畫 · [目錄](README.md)

## 4.1 algorithms：描述子與執行後端

使用者寫法：

```cpp
void detect(const Image& img, const DetectorParams& p, Boxes& out) { ... }

FW_REGISTER_ALGORITHM(detect,
    INPUTS(("image",  Image,          trigger),
           ("params", DetectorParams, latest)),
    OUTPUTS(("boxes", Boxes)));
```

註冊巨集**只產生純描述子**，不直接產生 ROS Node：

- 從函式簽名以模板推導埠型別，巨集只補埠名稱與觸發策略
- 描述子內容：埠、型別、觸發策略、參數 schema、共享資源存取宣告、型別擦除後的呼叫轉接
- 寫入全域 registry，供 manifest 輸出與各執行後端使用

同一份描述子可由不同後端執行：

| 後端 | 用途 |
|---|---|
| **執行期融合**（預設） | `fw_container` 依圖檔把行程框內的 block 直接串接（§4.10 A） |
| **編譯期融合**（選用；未實作，§8） | 產生器把行程框子圖產生為單一 `.cc`，供編譯器 inline（§4.10 B） |

不提供單一 block 的 ROS component 後端：要單獨執行某個 block 時，放進只有它的行程框，所有埠接到 ROS 邊界即可。

有狀態演算法允許以 class 形式註冊（`FW_REGISTER_ALGORITHM_CLASS`），框架呼叫其 `operator()`（只有一個資料處理函式時）或註冊時宣告的成員函式（見下方「處理函式的宣告」）。class 成員為該 block 私有，不對其他 block 開放；需共享的狀態一律經輸出埠或共享資源（§4.4）。

- **可選輸出**：輸出參數宣告為 `fw::Optional<T>&` 時，未設值即不產生訊息（下游不觸發），語意同 Gate
- **轉送輸入**：輸出參數可宣告為 `Msg<T>&` 或 `fw::Optional<Msg<T>>&`，把收到的 `Msg<T>` 原樣轉給下游（零複製，參考計數 +1）
- **處理函式的宣告**（`USES` / `EMITS`）：
  - **資料處理函式**：`ON`（單一 trigger 埠）、`ON_SYNC`（一組 sync 埠）、`ON_PERIOD`、`SYNC_TIMEOUT`、`CALLS` 的回應處理函式、`SERVES`
  - **只有一個資料處理函式**時，可沿用一般函式或 class `operator()` 的寫法：觸發來源寫在 `INPUTS`（單一 trigger 埠或一組 sync 埠）或 `PERIOD`。這只是**簡寫**，等同一個 `USES` 全部 latest 埠與資源、`EMITS` 全部輸出的處理函式；本文件其餘規則一律以處理函式為單位敘述，對簡寫同樣適用
  - **兩個以上資料處理函式**時，每個處理函式都必須明確宣告：`USES(...)` 列出它讀取的 latest 埠、存取的資源、可呼叫的呼叫埠；`EMITS(...)` 列出它可能送出的輸出。沒有列出的一律不可使用（最小權限）。此時 `INPUTS` 只能放 latest 埠，寫 trigger / sync 埠即編譯期報錯並提示改用 `ON` / `ON_SYNC`
  - 多個獨立 trigger 埠，或 trigger 埠、sync 組、`PERIOD` 兩者以上並存時，即屬「兩個以上資料處理函式」，未改用上述宣告時編譯期以 `static_assert` 報錯
  - 一個 block 至多一組 sync 埠（`ON_SYNC` 或單一處理函式寫法的 sync `INPUTS`）；`SYNC_TIMEOUT` 只能搭配這組 sync 埠
  - 未觸發的埠不會被當成 latest 重送：`USES` 只能引用 latest 埠、資源、呼叫埠，不能引用其他處理函式的觸發埠
  - 同一 latest 埠可被多個處理函式 `USES`；同一輸出可被多個處理函式 `EMITS`
  - `EMITS` 的輸出參數宣告為 `T&` 表示每次必定送出，`fw::Optional<T>&` 表示可不送出
  - 宣告了卻沒有任何處理函式 `USES` 的 latest 埠、沒有任何處理函式 `EMITS` 的輸出，編譯期報錯
  - 只有在 `USES` 列出該呼叫埠的處理函式中可以 `ctx.call()`；其他處理函式呼叫時視為執行期錯誤，依一般 block 例外處理（呼叫埠名稱為字串，無法於編譯期檢查）

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(AtlasApply,
      ON(("ba",   BaResult,   trigger), &AtlasApply::on_local_ba, USES("atlas"), EMITS("version")),
      ON(("corr", Correction, trigger), &AtlasApply::on_loop,     USES("atlas"), EMITS("version")),
      RESOURCES(("atlas", Atlas, write)),
      OUTPUTS(("version", MapVersion)));

  FW_REGISTER_ALGORITHM_CLASS(Rtabmap,
      INPUTS(("params", RtabParams, latest)),
      RESOURCES(("db", fw::File, read_write)),
      OUTPUTS(("map_data", MapData), ("map_to_odom", TransformStamped)),
      ON_SYNC((("rgb", Image), ("depth", Image), ("odom", Odometry)), &Rtabmap::on_frame,
              USES("params", "db"), EMITS("map_data", "map_to_odom")),
      SERVES(("reset", Reset), &Rtabmap::on_reset, USES("db")),
      ON_CONFIGURE(&Rtabmap::on_configure, USES("params", "db")),
      OPTIONS(SYNC_EXACT));
  ```

  - **執行期介面 `fw::Context&`**：任何處理函式（含一般函式形式與生命週期回呼）可在**第一個參數**宣告 `fw::Context& ctx`，依型別辨識、不對應任何埠，提供 `ctx.call()`、`ctx.report()`、`ctx.exceptions()`（框的處理函式丟出的例外：`total` 是這個實例建立以來的，`recent` 是目前與前一個統計窗格的；行為樹是整棵樹的）、`ctx.threads()`；不需要時不宣告。下表的參數順序接在它之後
  - **參數順序**（依位置對應，型別於編譯期檢查；`USES` 中的呼叫埠只授權、不產生參數）：

    | 處理函式 | 參數 |
    |---|---|
    | `ON` | 觸發輸入 → `USES` 依序 → `EMITS` 依序 |
    | `ON_SYNC` | 各 sync 輸入依序 → `USES` → `EMITS` |
    | `SYNC_TIMEOUT` | 各 sync 埠的 `fw::Optional<const T&>` → `USES` → `EMITS` |
    | `ON_PERIOD`、`ON_EOS` | `USES` → `EMITS` |
    | `CALLS` 回應處理函式 | `const fw::Reply<Srv>&` → `USES` → `EMITS` |
    | `SERVES` | `const Srv::Request&` → `fw::Responder<Srv>` → `USES` → `EMITS` |
    | `ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP` | `USES`（資源，及接到「保證初值」來源的 latest 埠，§4.8） |

  - **生命週期回呼**：`ON_CONFIGURE`、`ON_ACTIVATE`、`ON_DEACTIVATE`、`ON_CLEANUP` 有宣告才呼叫，不依成員名稱偵測；`USES` 只能是資源，以及接到「保證初值」資料來源（§4.8）的 latest 埠（取得的是初值），沒有 `EMITS`。`ON_EOS` 可 `USES` latest 埠與資源（不含呼叫埠）並 `EMITS` 輸出。生命週期回呼不算資料處理函式，可與單一處理函式的寫法並用
- **定時處理函式**：`ON_PERIOD(33ms, &Ekf::on_timer, USES(...), EMITS(...))` 可與 `ON` 並用，例如量測進來只排進內部佇列、計時器觸發時再依時間處理並輸出（robot_localization 的寫法）；只有定時觸發的 block 仍可直接宣告 `PERIOD`。`ON_PERIOD` 的時鐘、模擬時間跳躍與 `catchup` 語意同 `PERIOD`
- **重入**：同一 block 預設同一時間只執行一個實例，排程器以旗標控制；執行中再被觸發的資料依輸入埠佇列策略等待（§4.3）。確定可並行的函式於註冊時加上 `OPTIONS(FW_REENTRANT)`，編譯期即標記於描述子，排程器不檢查該旗標。只允許用於**單一資料處理函式**的 block（一般函式或 class 皆可；class 的成員在並行呼叫間共用，執行緒安全由使用者負責，例如 configure 後唯讀的模型）；多個資料處理函式時編譯期報錯——需要「查詢與更新並行」時，把共享狀態做成 `fw::Shared` 資源並拆成多個 block
  - 不重入的範圍是**整個 block 實例**：同一 block 的所有處理函式（`ON`、`ON_SYNC`、`ON_PERIOD`、`SYNC_TIMEOUT`、呼叫的回應處理、`SERVES`、`ON_EOS`）與生命週期回呼彼此互斥，不會同時執行，成員變數不需自行上鎖
  - 代價：某個處理函式執行很久時，其他埠的資料只能等待。框架偵測這種**跨處理函式阻塞**，見 §4.3

## 4.2 所有權與零複製：由簽名決定

行程框內由框架直接傳遞 `shared_ptr`，所有權規則由簽名決定：

| 使用者簽名 | 框架傳遞方式 | 行為 |
|---|---|---|
| `const T&`（借用） | `shared_ptr<const T>` | 零複製，多下游共享 |
| `Msg<T>`（持有，可存入成員） | `shared_ptr<const T>` | 零複製，參考計數 +1 |
| `T`（取值，可修改） | 複製一份 | 框架負責複製；若為唯一下游可改為移交所有權 |

- 經埠流動的資料一律為 `const`，型別系統防止共享修改造成的資料競爭
- 可修改的共享狀態只能透過正式的共享資源 API（§4.4），不經由埠
- 跨行程框時序列化，見 §4.5
