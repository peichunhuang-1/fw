# 機器人開發框架計畫（以 ROS 2 為底層）

> 狀態：M1–M6 已實作，試用中（2026-11-06）；下一個里程碑 M7
> 底層：ROS 2 Humble（Ubuntu 22.04，arm64 / amd64；之後可遷移至 Jazzy）
> 主要語言：C++17（GCC 11）
>
> 相關文件：
> - ORB-SLAM3 使用範本（資料夾結構、編輯器畫面、程式碼）：https://claude.ai/artifact/H5V3WaZkXoe23SvzBsxyfX
> - 感測融合走查（16 個常見演算法對照本計畫的規則，58 項定案的來由）：https://claude.ai/artifact/MeXzHQHAUVKNZ2gke6Ku7j
>
> - 使用手冊（建專案、寫 block、除錯）：`fw/docs/usage.md`
> - 流程：把 ORB-SLAM3 的 Atlas 改成 COW 型別（§4.13 範例的前提）：`fw/docs/orbslam3_atlas_cow.md`
>
> 規則以本文件為準；附錄 A–C 為實作時的速查表（API、圖描述檔的鍵、載入時檢查），附錄 D 為實作約定。

---

## 1. 目標

建立一套以「資料流」為核心的機器人開發框架，讓開發者：

1. 只需寫**純函式形式的演算法**與**驅動程式**，不需接觸 ROS 2 API（編譯仍需 ROS 2 環境與固定工具鏈）
2. 透過**圖形化 block 編輯器**串接 drivers、algorithms、filesystem，完全不寫程式
3. 以 **installed package**（header + 函式庫，§5 發布形式）取得框架，不需閱讀框架原始碼
4. 在同行程內預設**零複製**，並由開發者自行決定是否複製
5. 對外通訊（ROS 2、Web、gRPC 等）集中在 **transport 層**翻譯，內部保持抽象

**非目標**：確定性執行與逐訊息一致的重播。實際運行本身即非確定性，重播用於重現輸入資料。

---

## 2. 架構分層

| 層 | 職責 | 使用者是否撰寫 |
|---|---|---|
| **filesystem** | 以 root 資料夾為基準管理 config、map 等檔案；參數以「檔案路徑 + YAML key」定址；可擴充 plugin | 框架提供 YAML 參數 plugin，使用者可自寫 plugin |
| **drivers** | 讀取感測器、mcap 檔或既有 ROS topic，以輸出埠送給演算法；只有輸出埠 | 是（放在 `$project_root/drivers/`） |
| **algorithms** | 純函式 in/out，可在 class 內暫存狀態；輸入來源為 driver、filesystem、其他 algorithm 的輸出，或共享資源（§4.4） | 是；框架內建 if/gate、基本運算等 |
| **components** | 決定 block 間連線、行程配置（行程框）與對外暴露內容 | 否，以圖形編輯器完成 |
| **transport** | 將內部型別翻譯為外部訊息（預設提供 ROS 2，另有 protobuf、JSON 等） | 視需求撰寫轉換規則 |

**ROS 2 的角色**：行程框**內部**由框架自行排程與傳遞資料（§4.3、§4.10）；ROS 2 負責行程框**之間**的通訊、driver 生態、生命週期、時鐘、rosbag2/mcap 與工具鏈。

---

## 3. 底層選型紀錄

| 候選 | 結論 | 主要理由 |
|---|---|---|
| **ROS 2** | ✅ 採用 | ARM 平台成熟、驅動生態完整、rosbag2 支援 mcap（Humble 需 `rosbag2_storage_mcap` 並指定 storage，Jazzy 起為預設）、支援 Type Adaptation、Lifecycle Node、工具鏈完整 |
| Apollo Cyber RT（minhanghuang/CyberRT CMake 版） | ❌ | 社群維護者單人；ARM 平台（Jetson、RK3588）有崩潰與節點被丟棄問題；跨機器 RTPS 收不到資料；退出時 segfault；訊息綁 protobuf |
| dora-rs | ❌ | C++ 為 Tier 2 支援，整合需 Rust 工具鏈 |
| NVIDIA Holoscan | ❌ | 偏 NVIDIA 平台，圖以程式碼組成，改圖需重編譯 |
| copper-rs | ❌ | 僅支援 Rust，圖為編譯期靜態 |

---

## 4. 各層設計

### 4.1 algorithms：描述子與執行後端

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
| **編譯期融合**（選用） | 產生器把行程框子圖產生為單一 `.cc`，供編譯器 inline（§4.10 B） |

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

  - **執行期介面 `fw::Context&`**：任何處理函式（含一般函式形式與生命週期回呼）可在**第一個參數**宣告 `fw::Context& ctx`，依型別辨識、不對應任何埠，提供 `ctx.call()`、`ctx.report()`、`ctx.threads()`；不需要時不宣告。下表的參數順序接在它之後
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

### 4.2 所有權與零複製：由簽名決定

行程框內由框架直接傳遞 `shared_ptr`，所有權規則由簽名決定：

| 使用者簽名 | 框架傳遞方式 | 行為 |
|---|---|---|
| `const T&`（借用） | `shared_ptr<const T>` | 零複製，多下游共享 |
| `Msg<T>`（持有，可存入成員） | `shared_ptr<const T>` | 零複製，參考計數 +1 |
| `T`（取值，可修改） | 複製一份 | 框架負責複製；若為唯一下游可改為移交所有權 |

- 經埠流動的資料一律為 `const`，型別系統防止共享修改造成的資料競爭
- 可修改的共享狀態只能透過正式的共享資源 API（§4.4），不經由埠
- 跨行程框時序列化，見 §4.5

### 4.3 執行與觸發模型

每個輸入埠宣告觸發策略：

| 策略 | 行為 |
|---|---|
| `trigger` | 有新資料即執行演算法 |
| `latest` | 不觸發，執行時取最新值 |
| `sync` | 多埠依時間戳對齊後觸發；預設 Approximate（規則見下方「`sync` 的配對規則」），`OPTIONS(SYNC_EXACT)` 改為 Exact |

- 單一 `trigger` 埠（或一組 `sync` 埠）有資料即執行，該處理函式 `USES` 的 latest 埠取最新值；多個資料處理函式時依宣告分派（§4.1）
- **定時觸發**：block 可宣告 `PERIOD(10ms)`，依 ROS 2 時鐘週期執行（支援模擬時間），此時輸入埠通常皆為 `latest`；模擬時間跳躍（如快速重播）時預設只觸發一次並跳過錯過的週期，宣告 `PERIOD(1s, catchup)` 則逐一補發
- **一個輸入埠只接一條上游連線**（不支援 fan-in）；多個上游時開多個輸入埠，或以內建 `Merge` 合併（§4.6）。M3 後再次確認維持此定案：同源的多個輸入也各開一個埠；每個輸入埠的 EOS 即其唯一上游的結束（§4.3），埠的佇列、統計與 `input_timeout` 也都以單一來源為前提
- **佇列策略**：每個輸入埠可宣告佇列深度與滿時策略，如 `("window", LocalBaProblem, trigger, QUEUE(1, drop_oldest))`（`drop_oldest` / `drop_newest`）；預設深度 1、保留最新；`sync` 埠需暫存多筆才能配對，預設深度 10；圖描述檔可針對實例覆寫
  - **逐筆資料流**：每筆都不能丟的輸出（IMU、輪速計等積分型資料）於輸出埠宣告 `STREAM(n)`，例如 `OUTPUTS(("imu", ImuSample, STREAM(100)))`，`n` 為建議佇列深度：
    - 連到未指定深度的輸入埠時，該輸入自動採用深度 `n`
    - 輸入埠明確指定的深度小於 `n` 時（如 1），編輯器與 `fw_container` 載入時皆警示（圖描述檔可能是手寫的）
- **資料的狀態**：佇列中的每筆資料（觸發輸入、sync 組、呼叫的回應、`SERVES` 的請求）處於以下狀態之一；處理順序、阻塞偵測、`lossless` 與 EOS 都依此判斷，不另立規則：

  | 狀態 | 條件 |
  |---|---|
  | 可執行 | 所屬處理函式的條件都已滿足，只等排程 |
  | 受阻 | 等待外部條件：sync 組尚未配對，或所屬處理函式用到的 `latest` 埠沒有值 |
  | 執行中 | 處理函式正在執行 |

  - **處理順序**：同一 block 的可執行資料依**到達順序**跨所有埠先進先出處理，不依埠的宣告順序；受阻的資料不阻擋其他資料，留在自己的佇列依佇列策略處理，條件滿足後轉為可執行
  - **阻塞偵測**只計可執行狀態下的等待（見下）
  - **閒置**：靜止，且 tap 佇列已清空（§4.10）。`lossless` driver 與 job 模式的結束判定看閒置；排空只看靜止，tap 佇列另外處理（見第 2 步之後）
  - **靜止**：整個行程框沒有可執行或執行中的資料，且沒有進行中的呼叫（瞬間狀態，由排程器判定）。**進行中的呼叫**指提供者已取走請求、尚未回應的呼叫（含存起 `Responder` 稍後回應）；請求仍在提供者佇列中受阻時屬於受阻資料，不算進行中，排空時依下方第 2 步回 `abandoned`
  - **排空（drain）**：源頭不再送入新資料後，把框內資料處理完。EOS 與 deactivate 共用同一程序：
    1. 可執行的資料照常處理，產生的新資料在框內繼續處理；進行中的呼叫等到回應或逾時
    2. 框內**靜止**後，剩下的受阻資料才確定不會再轉為可執行（latest 可能由框內其他 block 產生，靜止前不能判定）。**先做還會產生資料的收尾，每做一項就回到第 1 步**，全都做不了時才丟棄：
       - a. 未配對的 sync 組若宣告了 `SYNC_TIMEOUT` 且它可執行，逐組交給它
       - b. 受阻的 `SERVES` 請求回 `abandoned`（呼叫者的回應處理函式可能送出其他受阻資料等待的 latest）
       - c. 其餘受阻資料丟棄並記錄警示；丟棄不產生資料，排空到此結束
       - 必定結束：a 不會循環，因為 sync 埠不在環上（R3，呼叫連線也算邊），排空時源頭與 `PERIOD` 已停；b 只在回應處理函式收到 `abandoned` 仍重試時重複，這與正常運作時的無限重試相同，由 `stop_timeout` 結束，錯誤訊息指出一再重新呼叫的 `CALLS` 埠
    3. 之後依情況呼叫 `ON_EOS` 或 `ON_DEACTIVATE`
  - 框架只保證到達順序。需要依**時間戳記**排序的融合（延遲量測、多感測器 collator）由演算法自行緩衝排序，文件提供範例
- **跨處理函式阻塞偵測**：排程器記錄每筆資料的入列時間、開始執行時間，以及等待期間占用 block 的是哪個處理函式。每個統計視窗（`stats_window`，預設 1 s）結束時評估一次：若某個 `trigger` 埠的等待時間 p95 超過該埠的**容許等待時間**，且主要是被**同一 block 的其他處理函式**占用，即發出警示，例如：

  ```
  [warn] estimator: on_imu(imu) allowed wait 5.0 ms, p95 wait 38.0 ms over 200 samples / 1.0 s, occupied by on_features (mean 40.0 ms); consider splitting the high-rate work into its own block (§5)
  ```

  `allowed wait` 為預設容許等待時間（平均到達間隔）；埠宣告了 `MAX_WAIT(t)` 時改標 `MAX_WAIT`，表示門檻由使用者給定

  - **容許等待時間由使用者決定**，框架只提供預設值：未宣告時取該埠的平均到達間隔（假設資料應在下一筆到達前處理完）
  - **樣本數**：使用預設容許等待時間的埠，要累積到 `detection_min_samples` 筆（預設 20，p95 能排除單一極端值的最少筆數）才判定；不足時延到後續視窗繼續累積，平均到達間隔以同一段時間計算。明確宣告 `MAX_WAIT(t)` 的埠由使用者給定門檻，有樣本即判定。低頻或事件型的埠（如迴路閉合、`/initialpose`）未宣告 `MAX_WAIT` 時通常累積不到門檻，不會以不規則的到達間隔誤判；要監看時宣告 `MAX_WAIT`。不設啟動寬限期：啟動時真實的排隊照實回報
  - 警示註明判定所用的樣本數與時間跨度
  - 可逐埠宣告 `ON(("imu", ImuSample, trigger), &F::on_imu, MAX_WAIT(20ms))`；只緩衝、不在意延遲的埠宣告 `MAX_WAIT(fw::unbounded)` 永不警示
  - 整個 block 不需要此偵測時，於註冊宣告 `OPTIONS(MAX_WAIT(fw::unbounded))`；逐埠宣告優先於 block 宣告；圖描述檔可針對實例覆寫

  只計可執行狀態下的等待（受阻期間沒有其他處理函式占用）。警示記錄於日誌、計入執行統計並由編輯器標示於該 block；不改變健康狀態（是否視為錯誤由使用者以 `ctx.report` 決定）。單一處理函式本身太慢造成的排隊與丟棄，由一般的丟棄次數與延遲統計呈現。等待時間與到達間隔皆以實際時間計算；`lossless` 重播時到達間隔由 driver 控制、不反映現場，不做此偵測
- **`sync` 的適用範圍與逾時**：`sync` 要等所有埠都對齊才觸發，少一路時整個 block 停止執行。只用於嚴格成對、缺一半就沒有意義的資料（如雙目左右影像）；少一路仍可運作的融合改用 `ON` 搭配 `latest` / `fw::Optional`，由演算法自行判斷資料新舊
  - 可宣告逾時處理函式：某埠已有資料、超過時限仍等不到可配對的資料時呼叫，參數為各 `sync` 埠的 `fw::Optional<const T&>`（已到的有值、未到的為空），呼叫後這組不完整的資料移出佇列：

    ```cpp
    FW_REGISTER_ALGORITHM_CLASS(Fusion,
        OUTPUTS(("dets", Detections)),
        ON_SYNC((("img", Image), ("cloud", PointCloud)), &Fusion::on_pair, EMITS("dets")),
        SYNC_TIMEOUT(200ms, &Fusion::on_sync_timeout, EMITS("dets")));

    void Fusion::on_sync_timeout(fw::Optional<const Image&> img,
                                 fw::Optional<const PointCloud&> cloud,
                                 fw::Optional<Detections>& dets);   // 可回報健康狀態、記錄，或自行降級輸出
    ```

    逾時以 ROS 時鐘計算（支援模擬時間）。未宣告 `SYNC_TIMEOUT` 時沒有逾時，未配對的資料依佇列策略淘汰並計入統計
- **`sync` 的配對規則**（M5 定案）：
  - **Approximate**（Y1）：任一埠每進一筆就重算，看各埠佇列頭組成的候選組，其時間差為最大與最小時間戳記之差。只有時間戳記最舊的那一埠往前才可能變近，因此比較它的下一筆：往前後時間差變小，跳過最舊的一筆（計入未配對）並繼續；變大（「時間變遠」），目前這組就是最好的，送出。時間差為 0 時立即送出；最舊那一埠還沒有下一筆時等待。每筆資料最多用一次，每筆到達的攤銷成本為 O(埠數)。兩埠時為全域最佳；三埠以上時間差不一定單峰，可能停在局部最小
  - **Exact**：所有埠都有同一時間戳記時立即送出；有完整組送出時，比它舊的資料計入未配對
  - **`SYNC_SLOP(t)`**（Y2，選用，無預設值，只用於 Approximate）：候選組時間差超過 t 時，最舊的一筆不可能再配對（其他埠之後的資料只會更晚），立即計入未配對。未宣告時沒有上限；組內時間差一律計入統計 `sync_span`
  - **時間戳記不遞增**（Y4）：同一埠不大於前一筆的資料丟棄，計入 `sync_out_of_order` 並警示一次，不自動排序。activate 與 ROS 時鐘倒退時重設配對狀態，殘留資料計入未配對
  - **還沒配成過就丟資料**（2026-11-06 定案）：activate 後尚未形成任何一組，就有資料被丟棄（未配對或佇列溢出）時，警示一次，提示檢查各埠的時間戳記。配對不起來的 block 只是不被呼叫，沒有這條警示就完全看不出來。組形成之後的跳過是常態（Y7），不警示；中途才斷掉由 `input_timeout` 抓；宣告 `SYNC_TIMEOUT` 的 block 自行處理未配對的資料，不警示
  - **配對成功但 latest 沒有值**（Y5）：這組移入 block 的就緒組佇列，狀態為受阻，到達順序以配對完成的時間為準；深度為各 sync 埠深度的最小值，滿時丟最舊的並計數
  - **逾時的計時與組成**（Y6）：每筆以到達時的 ROS 時鐘起算；最早到達的資料為錨點，到時後組成一組：Exact 只取與錨點同時間戳記的資料；Approximate 取各埠的佇列頭，有 `SYNC_SLOP` 時超出範圍的留在佇列。每次逾時交出一組，其餘資料各自計時。組成的一組各埠都有值時（只差確認用的下一筆）交給 `ON_SYNC`，不算逾時
  - **被跳過的資料不交給 `SYNC_TIMEOUT`**（Y7）：只計入未配對。速率不同時跳過是常態；`SYNC_TIMEOUT` 只由逾時與排空觸發
  - **排空與 EOS**（Y8）：不會再有新資料時，配對器先把等待確認的完整組交給 `ON_SYNC`，其餘依逾時的組法逐組交給 `SYNC_TIMEOUT`，沒有宣告或不可執行時走排空第 c 步。某一埠已 EOS 即視為該埠沒有下一筆，可提前確定配對；block 結束仍要所有 sync 埠都 EOS
  - **阻塞偵測**（Y9）：`ON_SYNC` 可宣告 `MAX_WAIT(t)`，以組為單位偵測
  - **統計**：`PortStats` 的 `sync_unmatched`、`sync_out_of_order`；`BoxStats::syncs` 的組數、逾時次數、`ready_dropped`、`span`。組的等待時間記在第一個 sync 埠。佇列溢出沿用 `dropped`
  - **實作**：配對規則為純函式（`src/sync_match.hpp`），sync 埠的資料本身不可執行，只有組才進排程；`SYNC_TIMEOUT` 在描述子中是 `kind == data`、與 `ON_SYNC` 同一組觸發埠，R1 / R6 與 EOS 判定因此不需另外處理
- **呼叫連線（call）**：需要「發出請求、等回應再繼續」時使用，圖內 block 之間與外部 ROS service（§4.7）共用同一套 API：

  ```cpp
  FW_REGISTER_ALGORITHM_CLASS(PoseInit,
      ON(("gnss", NavSatFix, trigger), &PoseInit::on_gnss, USES("align")),   // 內部 ctx.call("align", req)，不阻塞
      CALLS(("align", NdtAlign, MAX_INFLIGHT(1), TIMEOUT(2s)), &PoseInit::on_align));

  FW_REGISTER_ALGORITHM_CLASS(NdtMatcher,
      SERVES(("align", NdtAlign), &NdtMatcher::serve), ...);

  void PoseInit::on_align(const fw::Reply<NdtAlign>& r);   // r.request()、r.ok()、r.response() / r.error()
  void NdtMatcher::serve(const NdtAlign::Request& req, fw::Responder<NdtAlign> res);  // 可當場 res.reply()，或存起來稍後回應
  ```

  - **每次呼叫恰好一個回應**：成功，或 `failed`（提供者以 `res.fail(message)` 回報失敗，如 §4.8 寫入失敗）/ `timeout` / `unavailable` / `busy` / `abandoned` 其中之一，由框架保證，呼叫者不會無限等待。deactivate 時進行中的呼叫隨排空完成（§5）；唯一例外是排空超過 `stop_timeout` 而重啟整個行程，此時行程內的一切隨之消失
    - 提供者回應太晚：呼叫者已收到 `timeout`，遲到的回應丟棄並計入統計
    - 請求還在提供者佇列中就逾時：移出佇列、提供者不會收到（不做白工，也不會在呼叫者以為失敗後才產生副作用），計入統計；它也不再佔用佇列空間，有效的請求不會被擠掉
    - 提供者沒回應就丟掉 `Responder`（或 block 被銷毀）：框架自動回 `abandoned`
    - `abandoned` 表示提供者已放棄這個請求，不應重試；`timeout` / `busy` 才適合重試，且應有次數上限（文件說明）
    - 請求在排空時仍受阻而被丟棄（見「資料的狀態」）：同樣回 `abandoned`
  - **逾時以實際時間計算**（時鐘原則，見下方「時鐘」）。預設 1 s，可宣告 `TIMEOUT(...)`
  - **同時進行的呼叫數**：`MAX_INFLIGHT(n)`（預設 1），超過時立即回 `busy`。提供者的請求佇列長度因此有上限（各呼叫者 `MAX_INFLIGHT` 之和），請求不會因佇列滿而被丟棄（在佇列中就逾時的請求會移出，見上方）
  - **圖上是一條「呼叫者 → 提供者」的連線**，回應不另成一條：R1 / R6 將它視為該方向的 trigger 連線。因此呼叫連線構成的環（A 呼叫 B、B 又呼叫 A）在載入時即被 R1 擋下，不會出現互等到逾時的情況
  - 一個 `CALLS` 埠只能接一個提供者（同「輸入埠只接一條上游」，§4.3）；一個提供者可服務多個呼叫者；block 不可呼叫自己；呼叫連線限同一行程框（跨框改用 `ros_service_in` / `out`）
  - `ctx.call()` 與 `res.reply()` 比照輸出，於函式返回後才送出（R4）；在處理函式以外（如使用者自己的執行緒）呼叫 `res.reply()` 時立即送出，此時沒有處理函式在執行、也不持鎖，R4 要防止的重入與持鎖觸發不會發生；`on_align`、`serve` 都是處理函式，適用不重入、到達順序、`MAX_WAIT`、`USES` / `EMITS`；`ctx.call()` 只能在 `USES` 該呼叫埠的處理函式中使用（§4.1）
  - 不提供同步呼叫（呼叫中等待回應會占住 worker，互相呼叫時死結）
  - `fw::Reply` 附帶原請求，呼叫者據此對應狀態；時間戳記見「時間戳記」
  - 呼叫者在等待期間照常處理其他輸入；它重複「收到回應就再呼叫」時，速率受 `MAX_INFLIGHT` 與對方處理速度限制，文件提醒
  - **巢狀呼叫的逾時**：提供者自己也呼叫別人時（A → B → C），若 A→B 的 `TIMEOUT` 不大於 B→C 的 `TIMEOUT`，A 會先逾時、B 的結果白算；編輯器與 `fw_container` 載入時沿呼叫鏈檢查並警示（`ros_service_in` 也是呼叫者）
  - **適用範圍**（文件說明）：呼叫連線用於粗粒度請求（對齊、存檔、重定位，每秒數次以內）；每次運算要做上千次的細粒度查詢（碰撞檢查、距離查詢）每次都經排程器往返，應改以資源讀取（`fw::Shared` read / `NONBLOCKING`）
- **行程框內**：由框架自有排程器實作上述語意，不經過 rclcpp；執行緒模型為**混合式，以分派為主**：
  - 每個行程框有一組 worker pool（數量可於圖描述檔設定）；每個 driver 有獨立執行緒
  - driver 的 `emit` 與 `PERIOD` / `ON_PERIOD` 觸發**一律分派**至 worker pool，driver 執行緒只負責 IO
  - block 執行完畢後，**第一個可執行的下游直接在同一執行緒接續執行**，其餘下游分派至 worker pool；串成直線的鏈享有 inline 低延遲，分叉處並行
  - 若該下游為不重入且正在執行中，則不接續，資料依其輸入埠佇列策略等待
  - 若該下游已有更早到達的可執行資料（處理順序規則），或取不到其宣告的資源鎖（§4.4），同樣不接續，改為排入佇列
- **跨行程框**：邊界轉為 ROS 2 pub/sub，接收端再進入框架排程器
  - topic 名稱 `/fw/<來源框>/<block>/<port>`，每個輸出埠一個 topic；同一輸出接到多個框時共用該 topic，各接收框各自訂閱（依用途最多兩個，見 QoS）
  - **跨框 topic 的型別為 fw 信封 `fw_msgs/msg/Envelope`**：信封時間戳記、序號、內容型別名稱、內容（原型別 `.msg` 形式的 CDR 序列化）。信封與內容各自完整保留，`header` 原樣傳遞，任何具 `.msg` 形式的型別都能跨框（不要求含 Header）。接收端核對內容型別名稱，不符（兩框的 block 版本不一致）時依 `type_mismatch` 計入統計並記錄
  - **序號**：每個 publisher 從 1 起遞增；接收端看到缺口即計入「傳輸遺失」（best_effort 連線丟了多少筆因此可見）；每筆信封另帶送出端行程的 **run id**（M4 S8），run id 改變表示送出端行程重啟，接收端重新起算，不計遺失；送往 latest 埠的 subscription 不計缺口（latest 只取最新一筆，略過的不算遺失，不論 QoS）
  - `/fw/<box>/...` 跨框 topic 屬框架內部，外部 ROS 工具看到的是信封型別；要以原型別觀察或錄製內部資料用 tap，其 topic 為 `/fw/tap/<box>/<block>/<port>`，原型別（§4.10）。`tap` 因此不可作為行程框名稱。與外部節點互通的 topic（ROS 輸入、transport 對外）一律為原型別
  - 序列化在執行完處理函式的 worker 上進行（與框內送出同一時機，R4），每個跨框輸出的序列化時間計入統計；之後如有需要再改為每框一條送出執行緒
  - 圖描述整張圖（所有行程框），每個 `fw_container` 讀同一份圖、只執行自己的行程框
  - **QoS 由連線宣告推導**：接到 **latest 埠**（不論上游是否宣告 `STREAM`，latest 優先）→ reliable、transient_local、depth 1（保留最後一筆，比照 `/tf_static`：接收框比上游晚啟動或重啟時，仍能拿到最後一筆，不會因上游很少送而永遠沒有值）；上游輸出宣告 `STREAM(n)` → reliable、depth n；其餘 → best_effort、depth 與接收端佇列深度相同；`mode: job` 一律 reliable（見 EOS）；圖描述檔可逐連線覆寫。DDS 層與接收端佇列的深度一致，`STREAM` 的「每筆都要」不會在進入框架前失效
    - 同一輸出接到多個框時共用一個 publisher：任一連線需要 reliable 即用 reliable（reliable 的 publisher 也與 best_effort 的 subscriber 相容），depth 取各連線最大值，任一連線接 latest 埠即用 transient_local（volatile 的 subscriber 與之相容，只是不收歷史）；每條連線的 subscription 各自依規則推導。一律 keep_last
    - 接收端依用途最多兩個 subscription：送往 latest 埠的用 transient_local，只送進 latest 埠，於 activate 時建立、deactivate 時釋放（每次啟用都重新取得上游最後一筆，停用期間被拒收的更新因此不會遺失）；送往 trigger / sync 埠的用 volatile，configure 時建立。同一輸出在同一接收框同時接了兩種埠時才會有兩個，避免重啟後過期的那一筆觸發處理函式；兩者各自追蹤序號，新建立時重新起算，不計遺失
    - 圖上把接 latest 埠的連線覆寫為 best_effort 時警示：DDS 不保證 best_effort 能把歷史送給後加入的訂閱者，後啟動的框可能拿不到值
    - 送出端每個輸出的 DDS writer 保留最近 depth 筆序列化內容（只接 latest 埠時為 1 筆），不隨接收框數增加；同一輸出也接了 `STREAM(n)` 或較深的佇列時，後啟動的 latest 訂閱者會一次收到這些歷史，latest 埠只留最後一筆，結果仍正確；兩框都重啟時，上游重新送出前下游仍沒有值
    - 文件說明：大型狀態（地圖等）優先同框以快照 / `fw::Shared` 零複製存取；需要跨框時送局部、降解析度的版本或變更事件，代價主要在每次的序列化與傳輸。跨框輸出統計每筆序列化大小（總量、最大值），可據此找出過大的輸出。activate 後上游的最後一筆要等 DDS 配對完成才會到達，第一次啟動時用到該 latest 埠的處理函式會受阻一小段時間，屬預期行為（受阻時間計入統計）
    - 覆寫只存在於圖（程式碼宣告預設、圖覆寫，同佇列與 `MAX_WAIT` 的「圖 > 埠 > block」），不回寫程式碼，編輯器顯示實際生效的 QoS 與其來源。加強（best_effort → reliable、加大 depth）允許；削弱 `STREAM(n)` 的保證（改為 best_effort 或 depth 小於 n）為載入錯誤，要削弱須改程式碼（接 latest 埠的連線除外：latest 本來就只取最新一筆，見附錄 C）
- 時鐘：統一走 ROS 2 時鐘（支援 `use_sim_time`），重播 mcap 時使用模擬時間。**原則**：與資料語意有關的時間（時間戳記、`PERIOD` / `ON_PERIOD`、`SYNC_TIMEOUT`、`input_timeout`）用 ROS 時鐘；防止卡死的逾時與效能量測（呼叫 `TIMEOUT`、`stop_timeout`、跨框 EOS 逾時 `eos_timeout`、阻塞偵測）用實際時間，因為模擬時間在 `lossless` 下會凍結

#### 時間戳記

**唯一依據為 `Msg<T>` 信封上的時間戳記**。型別內的 `header` 是**訊息內容**，框架在框內與跨框都不修改它；兩者可以刻意不同（如 `header.stamp = 0` 表示查最新 TF、`header` 存感測器硬體時鐘），只有在與外部 ROS 節點的邊界依明確設定互相轉換：

- driver 於 `emit` 時設定（感測器取樣時間）
- 處理函式的輸出預設繼承**觸發它的那筆資料**的時間戳記；沒有觸發資料的取當下 ROS 時鐘時間。使用者可明確覆寫（`Msg<T>&` 輸出搭配 `fw::make_msg`）：

  | 觸發來源 | 輸出的時間戳記 |
  |---|---|
  | trigger 埠 | 該筆輸入 |
  | sync 組 | 第一個宣告的 sync 埠的時間戳記（Y3）；各埠自己的時間戳記以 `Msg<T>::stamp()` 讀取 |
  | `SYNC_TIMEOUT` | 已到資料中最早者 |
  | `CALLS` 回應 | 回應的時間戳記（即原請求的） |
  | `SERVES` 請求 | 請求的時間戳記 |
  | `PERIOD` / `ON_PERIOD`、`ON_EOS` | 當下的 ROS 時鐘時間（`lossless` 重播的 `ON_EOS` 即最後一筆資料的時間）；`catchup` 補發的觸發為各自原本排定的時間 |

- 呼叫連線：請求繼承呼叫當下觸發輸入的時間戳記，回應繼承請求的時間戳記
- 以 `Msg<T>` 轉送的訊息保留原本的信封（含時間戳記），不繼承觸發輸入的時間戳記
- **讀取輸入的時間戳記**：輸入參數宣告為 `Msg<T>`（或 `const Msg<T>&`）時可呼叫 `stamp()`；`latest` 埠可宣告為 `fw::Optional<Msg<T>>`（無值時為空）。`const T&` 仍為最簡寫法，不需要時間戳記時使用
- `latest` 上的事件型回饋（如重定位結果）每次執行都會讀到同一筆，演算法以時間戳記判斷是否為新值；文件提供範例
- ROS 邊界（外部節點）進入：ROS 輸入埠逐埠設定 `stamp`
  - `header`（含 header 的型別預設）：取 `header.stamp`；為 0 時**丟棄**，計入 `zero_stamp`、警示一次並回報 degraded（訊息提示改用 `header_or_receive`）。不自動改用接收時間：那是替使用者猜，且會悄悄混用兩種時鐘
  - `header_or_receive`：取 `header.stamp`，為 0 時改用接收當下的 ROS 時鐘（明確接受混用）
  - `receive`：接收當下的 ROS 時鐘；不含 header 的型別只能用它（因此是其預設，不需設定），含 header 的型別也可選用。不採用 DDS 的 source timestamp（發送端系統時間，`use_sim_time` 下錯誤）
  - 不含 header 的型別設定 `header` / `header_or_receive` 為載入錯誤；`header` 內容原樣保留
- ROS 邊界對外送出：ROS 輸出埠設定 `stamp: envelope`（含 header 的型別預設，以信封時間戳記寫入 `header.stamp`）或 `stamp: message`（保留處理函式寫入的值）；不含頂層 header 的型別設 `envelope` 為載入錯誤。實作見 §4.12
- 跨行程框與 tap 錄製不經過 `header`：信封時間戳記另外攜帶（§4.3 跨行程框、§4.10），訊息內容原樣傳遞
- 讀資料時間用 `Msg<T>::stamp()`；`header.stamp` 是使用者自己的欄位，框架不保證它等於信封時間戳記
- 框架內的 `sync`、延遲統計只看信封；無 `header` 的型別同樣適用

#### 錯誤處理

- 排程器維持**單一集中呼叫點**，所有 block 經此呼叫，以便日後加入錯誤處理
- 捕捉 block 拋出的例外，記錄後跳過該次執行，並計入 block 健康狀態（§5）
- 出錯後的處理（回報、重啟、整框停止）依圖描述檔的 `on_error` 設定（§5）
- 後期：watchdog、deadline 監控（於同一呼叫點加入）
- 段錯誤無法於框架層處理，只能靠行程框隔離；崩潰後的處理見 §5 `on_crash`

#### 輸出送出時機與 latest 無值

- 輸出一律在**函式返回、釋放資源鎖之後**才送出；不會在呼叫中遞迴觸發下游，也不會在持鎖狀態下觸發下游
- `latest` 埠尚未收到任何資料時，**用到它的處理函式**預設不執行，等它用到的 `latest` 埠皆有值，期間觸發資料處於「受阻」狀態（見「資料的狀態」）；其他處理函式照常執行。以下兩種例外：
  - 埠宣告 `INIT(value)` 初始值
  - 參數宣告為 `fw::Optional<const T&>` 或 `fw::Optional<Msg<T>>`，無值時為空，由演算法自行處理

#### 環

允許圖中有環（迴路閉合、回饋控制、ack 等）。`fw_container` 載入時與編輯器皆做靜態檢查：

| 規則 | 防止的問題 |
|---|---|
| R1 環上至少一條 `latest` 連線 | 無限觸發 |
| R2 環上的 `latest` 埠必須有 `INIT`，或每個 `USES` 它且位在環上的處理函式都宣告為 `fw::Optional`（`const T&` 或 `Msg<T>`）；違反時報錯，並提示到該 block 的註冊加上 `INIT` 或改參數型別。由「保證初值」的 filesystem 資料來源（§4.8）餵入的 `latest` 埠視為已初始化（activate 時必定先送出初值，見 §5），不需 `INIT` | 啟動時互相等待（死鎖） |
| R3 `sync` 埠不可在環上 | 永遠對不齊 |
| R4 輸出於返回後送出（見上） | 重入遞迴、持鎖觸發下游 |
| R5 不提供阻塞式佇列策略；環上連線可能丟資料時（如佇列深度 1）編輯器警示 | 背壓死鎖、回饋事件遺失 |
| R6 EOS 判定只看 `trigger` / `sync` 連線，以輸出埠為單位；等待圖（含 `ON_EOS` / `PERIOD` 送出的輸出）有環即載入錯誤（見下方 EOS） | 結束時互相等待 |

- **以處理函式為單位分析**：R1–R3 中「輸入 → 輸出」的邊，只在「由該輸入觸發的處理函式 `EMITS` 該輸出，或 `USES` 該呼叫埠」時成立。R6 的 EOS 判定同樣以處理函式（輸出埠）為單位：以 block 為單位時，R1 允許的「回饋送到另一個處理函式」會讓兩個 block 互等
- 編譯期融合同樣以 `latest` 連線切開環後排序
- 回饋資料過時（例如根據舊地圖算出的修正量）由演算法處理；輸出繼承觸發輸入的時間戳記，接收端可據此判斷

#### 結束訊號（EOS）與 job 模式

- driver 呼叫 `ctx.eos()` 送出 EOS（例如 mcap 讀完、資料集讀完），沿連線往下游傳遞
- 跨行程框：資料 topic 為 fw 信封（§4.3），EOS 走控制 topic `/fw/<box>/flow`，以目前狀態標明各連線是否已結束及最後一筆的序號；接收端收到該序號的那筆才視為結束（資料與控制為不同 topic，到達順序不保證）。job 模式下跨框連線使用 reliable QoS；任何模式都以逾時作為保險（service 模式的 best_effort 連線可能丟資料，最後一筆收不到時逾時結束並記錄）
- **判定規則**：只看 `trigger` / `sync` 連線，`latest` 連線一律不計（參數來源等永遠不會送出 EOS）：
  - block 的所有 trigger / sync 上游皆送出 EOS 後，依「資料的狀態」的排空程序處理完自己的佇列，再呼叫其 `ON_EOS` 處理函式收尾（存檔、輸出結果；可 `USES` / `EMITS`，§4.1）
    - `ON_EOS` 用到的 latest 埠沒有值時不呼叫它（框架不補值）：block 健康狀態轉為 error 並記錄原因；`mode: job` 以非零結束碼結束
  - 沒有 trigger / sync 上游的 block（`PERIOD`、只有 latest 輸入）：等所有資料源頭皆送出 EOS、框內所有佇列清空且沒有進行中的呼叫後才結束
  - 呼叫連線：呼叫者等自己發出的呼叫都收到回應才呼叫 `ON_EOS`；提供者在所有呼叫者都送出 EOS、手上的 `Responder` 都已回應（或逾時）後才收尾
  - 共享資源：寫入者的 `ON_EOS` 先於讀取者
  - 一般處理函式的環已由 R1 排除，`ON_EOS` / `PERIOD` 送出的輸出所成的環由 R6 載入檢查排除，判定一定會結束
- 所有 block 完成 `ON_EOS` 且行程框閒置（tap 已錄完）後，行程框結束；圖描述檔可設定 `mode: job`（全部結束即退出行程）或 `mode: service`（預設，常駐）
- 用途：離線批次處理（如 HBA）、mcap 重播結束時輸出軌跡與評估結果
- **源頭是否會結束**：只有呼叫 `ctx.eos()` 的 driver（mcap、資料集）會結束；即時感測器 driver、ROS 輸入、`tf_in`、`ros_service_in`、filesystem 資料來源永不送出 EOS。`mode: job` 卻接有永不結束的觸發源頭時，編輯器與載入時警示
- **永遠不會被呼叫的 `ON_EOS`**：等待鏈（R6 的等待圖；沒有需等待的處理函式的 block，其結束節點等待同框所有觸發源頭與跨框的 trigger 輸入，框內沒有任何觸發源頭時永不結束）接到 ROS 輸入、`ros_service_in` 或沒有觸發源頭的框的 block，其 `ON_EOS` 永遠不會被呼叫（例如提供 `/finish_trajectory` 的 `SERVES` 處理函式要等所有呼叫者做完，而 `ros_service_in` 永不結束）。任何模式都於載入時警示，訊息列出整條等待鏈；框架不替使用者結束它們。文件說明：要在資料結束時存檔或做最終優化，另存一份不含這些源頭的 job 圖，或把收尾放進 `ON_DEACTIVATE`（停止時一定會呼叫）
- **`PERIOD` 隨 block 結束而停止**：block 結束時先停止 `PERIOD` 再呼叫 `ON_EOS`，結束後不再觸發。只在 `ON` 緩衝、在 `ON_PERIOD` 才處理的 block（如 robot_localization 的濾波更新、LIO-SAM `loop_closure` 的最後一次搜尋），最後一段資料要在 `ON_EOS` 裡處理完（文件說明）
- **實作規則（M3 定案）**：
  - **以輸出埠為單位判定**（與 R1 同為處理函式層級；以 block 為單位時，R1 允許的「修正回饋送到另一個處理函式」會讓兩個 block 互等）。一個輸出在所有可能 `EMITS` 它的處理函式都做完時結束：
    - 一般處理函式：它的 trigger / sync 輸入都已收到 EOS，且佇列中沒有它的資料
    - `CALLS` 回應處理函式：`USES` 該呼叫埠的處理函式都做完，且呼叫都已回應
    - `SERVES` 處理函式：所有呼叫者對它的呼叫埠都已做完，且沒有尚未回應的請求
    - `PERIOD` / `ON_PERIOD` 與 `ON_EOS` 送出的輸出：block 結束時才結束
  - 輸入埠的 EOS 即其上游輸出結束（一個輸入埠只有一條上游，§4.3）；沒有接上游的 trigger 埠不需等待
  - **block 結束**：`PERIOD` 以外的處理函式都做完，且受阻資料收尾完畢（對該 block 套用排空的 a / b / c 步驟。時機：受阻資料等的 latest 埠，其上游輸出已結束、沒有接上游、或上游是 ROS 輸入時，值不會再來，立即收尾；上游是框內仍在執行的 block（含只送 latest 的 driver）時一直等它，因為之後仍可能送值；跨框的 latest 無法得知，等框內所有觸發源頭都結束且框**靜止**才收尾）→ 停止 `PERIOD`、呼叫 `ON_EOS`（時間戳記為當下 ROS 時鐘）、結束其餘輸出。沒有任何需等待的處理函式的 block（只有 `PERIOD` 或只有 latest 輸入）等框內所有觸發源頭（接到 trigger / sync 埠的 driver 與 ROS 輸入，框內或別框的埠都算；`ros_service_in`；跨框 trigger 輸入）都結束且框靜止。只接 latest 埠的源頭不算，跨框也一樣（只接別框 latest 埠的 ROS 輸入或即時 driver 不會讓自己的框結束不了），與 `mode: job` 的警示同一標準；**框沒有任何源頭時永不結束**（如心跳，跑到被停止）
  - **R6 的載入檢查**：以「輸出 → 它等待的輸入 / 呼叫者」建立等待圖（沒有需等待的處理函式的 block，其結束等待同框的觸發源頭與跨框 trigger 輸入的上游輸出；源頭本身不等待任何東西），有環即載入錯誤，訊息列出環上各段並提示改為 latest 或不從 `ON_EOS` / `PERIOD` 送出該輸出。一般處理函式的環已由 R1 排除；仍可能形成環的是 `ON_EOS` / `PERIOD` 送出的輸出。M4 的資源（寫入者先於讀取者）加入同一張等待圖
  - driver：`ctx.eos()` 後再 `emit` 為錯誤（拋出例外），之後返回 `run()` 為正常結束。未呼叫 `ctx.eos()` 即結束（error）時視為「資料流帶錯誤結束」，照樣往下游送 EOS；設 `on_error: restart` 且仍會重啟時不送，放棄重啟時才送
  - `ON_EOS` 用到的 latest 沒有值而不呼叫、拋出例外、或 block 因重啟失敗沒有實例時：block 為 error，照樣結束並往下游送 EOS
  - deactivate 期間不再呼叫新的 `ON_EOS`（停止不是資料流結束），執行中的照常完成；再次 activate 時 EOS 狀態全部重設（driver 重新執行 `run()`，等於重新跑一輪）
  - **跨框**：每個框以 `/fw/<box>/flow` 發布**目前狀態**（`fw_msgs/msg/Flow`：每個跨框輸出是否已結束及最後一筆的序號），reliable、transient_local、depth 1，狀態改變時與每次 activate 時重新發布（activate 時只重設「已結束」；序號跨輪累計不歸零，接收端拿它和信封序號比對）。只保留目前狀態而非事件歷史：transient_local 的歷史由送出端行程自己保存，晚加入的接收端收到的必為活著的送出端的最新狀態，不會收到上一輪的 EOS。接收端看到序號等於回報序號的那筆資料，且該筆已送進框內（或被拒收）之後，即視為該連線結束（EOS 不會超前最後一筆資料）（中間遺失的照常計入傳輸遺失）；最後一筆本身遺失時，於行程框設定 `eos_timeout`（實際時間，預設 5 s）後結束並記錄缺少的筆數。送出端開始新的一輪時，接收端已結束的 block 不會恢復，需重新 activate（文件說明）。**送出端行程重啟**（M4 S8 定案）：每個行程（`fw_container` 內層）啟動時產生 64-bit 隨機 run id，寫入每筆信封（`Envelope` 欄位順序 `stamp, seq, run, type, payload`，三個 8-byte 欄位在前）與 Flow 的每個輸出（回報 (run, 最後序號)）。接收端以 (run, 序號) 比對：只在收到 run 相同、序號等於回報值的那筆（已送進框內或被拒收）時結束，其他 run 的資料不影響 EOS 判斷；否則等 `eos_timeout`。M3 以「回報序號小於已見序號」推斷重啟的規則刪除，原本「新一輪結束序號剛好等於舊的已見序號」的缺口因此補上。mcap 中的舊格式信封 channel 依 schema 的訊息定義判斷（定義中沒有 `run` 即以舊排列解碼，run 視為 0）；新錄的檔一律為新格式job 模式下所有跨框連線為 reliable
  - **job 的跨框起跑**（M6 定案）：Flow 與資料的歷史都隨送出端行程消失，接收端若比送出端的結束還晚就緒，資料與 EOS 都收不到。因此 `mode: job` 的框在 activate 時依序：開始收資料但先不執行處理函式（跨框的 trigger / sync 訂閱也改在此時建立，所以「配對到」即代表對方能收資料）→ 等每個跨框 trigger / sync 輸出與 Flow 都配對到圖上所有接收框 → 才開始執行處理函式、啟動計時器與 driver。訂閱先於等待，框之間互相有連線也不會互等；中間框在等下游時收到的資料留在佇列。等待上限為行程框設定 `connect_timeout`（實際時間，預設 30 s），逾時則 activate 失敗（結束碼 1）並列出沒就緒的框；等待中收到停止訊號則正常結束。結束時，deactivate 後等已送出的資料與 Flow 都被確認收到（上限 `eos_timeout`，逾時記錄警告）才關閉。latest 連線不等：其訂閱本來就在 activate 之後才建立，互等會卡住；送出端若先結束，接收端的 latest 埠沒有值，依 `ON_EOS` 的既有規則報錯而不會卡住
  - **框結束**：所有 block 結束且框閒置。`mode: service` 留在 active；`mode: job` 由 `fw_container` 依序 deactivate、cleanup 後結束，結束碼 0（全部正常）或 4（任一 block 為 error）。job 模式的 launch 檔在任一框以非零結束碼結束時停止所有框
  - 之後加入時的約束：每個 block 的收尾與 deactivate 的排空共用同一組函式（M5 的 sync / `SYNC_TIMEOUT` 兩邊同時生效）；資源的等待關係加入同一張等待圖（M4）；編譯期融合須通過同一組 EOS 測試（M7）；`lossless` 重播的 `ON_EOS` 時間戳記為最後一筆資料的時間（M3 mcap driver）

#### block 內部執行緒

框架無法阻止 block 自行開執行緒，因此採「宣告 + 預算 + 偵測」：

- 註冊時宣告：`OPTIONS(THREADS(4))`，預設 1（不開額外執行緒）。n 是 block 執行時**總共**可用的執行緒數，含執行它的那條 worker，額外的是 n−1 條；可重入 block 的多次同時執行共用這份預算
- 圖描述檔可針對實例覆寫：`gba: { algorithm: global_ba, threads: 2 }`（至少 1）；`ctx.threads()` 回傳覆寫後的值
- **`fw::parallel_for(ctx, begin, end, fn [, grain])`**（建議寫法）：每個 block 一個 n−1 條執行緒的池，第一次呼叫時建立、cleanup 時銷毀；呼叫端也參與運算（`THREADS(1)` 即循序執行，同時呼叫不會死結）；巢狀呼叫在內層循序執行；切塊拋出的例外保留第一個，全部結束後在呼叫端重新拋出
- `ctx.threads()` 也可供 OpenMP / TBB 設定，但文件說明：libgomp 為每條呼叫它的執行緒各保留一組執行緒，block 在不同 worker 上執行時 OpenMP 的執行緒可能累積到 worker 數 ×（n−1），`omp_set_num_threads` 限制不了；偵測會提示改用 `fw::parallel_for`
- 預算檢查：目標機器核心數由圖描述檔的 `cores` 宣告（對應 `GraphSpec::cores`，未設時取本機核心數並於訊息註明）；**worker 數 + Σ(THREADS − 1)**（`THREADS` 已含執行它的 worker，不重複計算；driver、計時器、tap、DDS 執行緒多在等待，不計入）超過核心數時，編輯器與啟動時警示，逐框與全部框合計各檢查一次（目前假設所有框在同一台機器）
- **configure 時偵測**（一律開啟；同一行程有多個框時停用，理由同下方的整體檢查）：建立 block 實例、`ON_CONFIGURE`、`ON_ACTIVATE` 本來就逐一循序執行，前後各讀一次行程的執行緒數，增加量超過 n−1 時警示並指出 block（如在建構子或 `ON_CONFIGURE` 建立自己的執行緒池）
- **執行中的整體檢查**（一律開啟）：每個統計視窗讀一次整個行程的執行緒數（Linux `/proc/self/status`，macOS mach `task_threads`），以 activate 完成後的數量為基準，增量超過「宣告了但基準時還沒建立的執行緒數」時警示（`fw::parallel_for` 的池算進該 block 自己的 `THREADS`，否則用了池的 block 還能再自開 n−1 條而不被發現）「行程框超出執行緒預算」，不指出來源，訊息列出常見來源（OpenMP、OpenCV `cv::parallel_for_`、TBB 等多在第一次使用時建立）；只在剛超過時警示，回到預算內後再超過才再警示
  - 一個行程內有多個行程框時（測試，或使用者自行建立多個 `Container`；正式部署為一框一行程）無法區分各框的執行緒，此檢查停用並記錄一次
  - DDS 可能在 activate 後建立執行緒而誤報：只警示、附上實際數字與預算，不設寬限值（那是替使用者猜）
- 不做「第一次執行獨占行程框」的偵測：它會序列化排程，且第二次才建立、或在背景建立的執行緒都抓不到，整體檢查已涵蓋
- 統計：每個 block 的 threads、`parallel_for` 池大小、configure 時偵測到的增量；每個框的行程執行緒數、基準、預算

### 4.4 共享狀態

大型、需多方存取的狀態（如 RAM 中的地圖）提供兩種正式用法（快照與 `fw::Shared<T>`，共用同一套 copy-on-write 型別 `fw::TiledMap`）；另有由 filesystem 層提供的檔案資源 `fw::File`（見本節末）：

| | 快照（COW 型別經輸出埠流動） | `fw::Shared<T>` |
|---|---|---|
| 模型 | 不可變快照，切塊 copy-on-write | 可原地修改的共享資源，讀寫鎖 |
| 寫入者 | 單一 | 多個 |
| 傳遞 | 經一般輸出埠流動 | 宣告為資源埠，不流動 |
| 範圍 | 僅限同一行程框（行程內型別）；跨框需由 block 另行輸出可序列化版本（§4.5） | 僅限同一行程框 |
| 適用 | 讀多寫少、更新局部（建圖 → 定位／規劃） | 多寫入者、高頻原地更新（大型稠密 voxel 融合） |

#### 快照：COW 型別經輸出埠流動

```
v1 ──► [tile0][tile1][tile2][tile3]     每個 tile = shared_ptr<const Tile>
v2 ──► [tile0][tile1'][tile2][tile3]    只複製被改的 tile，其餘共用
```

- **沒有獨立的 `Snapshot` 型別**（M4 S5 定案）：輸出埠本來就以指標傳 `Msg<const T>`，快照即「COW 型別的值從輸出埠送出、讀取端以 `latest` 取用」。同一個型別（如 `VoxelGrid`）可作為資源、block 輸出、地圖 plugin 輸出，型別 ID 一致，下游不需區分來源
- 寫入者（通常是 block 自己持有的成員）修改後以 `out = map_` 送出：複製只複製索引的根，tile 共用；之後再修改時才複製被改到的 tile
- 讀取者持有中的舊版本在放開前不會被釋放，無需鎖
- 單一寫入者由結構保證（一個輸出只屬於一個 block、fan-in 禁止），不另做檢查；下游收到後修改再送出是新的一條系譜
- 多個來源要更新同一份狀態時，建議模式為「各來源輸出編輯指令 → 單一 owner block 合併」；若無法如此拆分，改用 `fw::Shared<T>`（可搭配 `versioned`）

#### `fw::TiledMap<Key, Tile, Hash>` 與 COW 型別（M4 S5 定案）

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

#### `fw::Shared<T>`：多寫入者共享資源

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

#### `fw::File`：檔案資源（函式庫自行讀寫檔案時）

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

### 4.5 型別系統與 IDL

ROS 2 topic 只能傳遞以 `.msg` 定義、有序列化程式碼的型別。以下情況需要序列化：

1. 連線跨行程框
2. 錄製為 mcap（§5 可觀測性）
3. 經 transport 對外

做法：

- **前期以 `.msg` 作為 IDL**：使用者直接使用 ROS 產生的 struct 作為內部型別，不需轉換
- 重型別由框架提供 **Type Adaptation（REP 2007）** 轉接，同行程內傳原生型別，序列化時才轉換：
  - 影像：`fw::Image { cv::Mat mat; std::string encoding; std::string frame_id; }` 轉接 `sensor_msgs/Image`（轉換以 `cv_bridge` 實作，獨立目標，找到 OpenCV 與 `cv_bridge` 時才建置）；`cv::Mat` 本身沒有 `encoding` 與 `frame_id`，跨框會遺失資訊，因此只能作為行程內型別
  - 點雲：以 `sensor_msgs/PointCloud2` 為主要型別，行程內同樣零複製；PCL（`pcl::PointCloud<T>`）轉接視需要再做
- **型別識別**：埠的型別檢查與型別擦除後的轉換以穩定的型別 ID 進行，不依賴 `typeid`（分別 `dlopen` 的 `.so` 之間不可靠）
  - `.msg` 型別（含 `.srv` 的 Request / Response）自動取得 ID，不需註冊，ID 為 ROS 完整名稱（`sensor_msgs/msg/Image`、`std_srvs/srv/SetBool_Request`），與 `ros2 topic info`、mcap 記錄的型別字串一致；對 `.msg` 型別使用 `FW_REGISTER_TYPE` 為編譯期錯誤
  - 其餘型別以 `FW_REGISTER_TYPE(Atlas, "slam/Atlas")` 註冊；名稱不可含 `/msg/`、`/srv/`（避免與 `.msg` 撞名，編譯期檢查）
  - 有 `.msg` 形式的自訂型別以第三個參數宣告：`FW_REGISTER_TYPE(fw::Image, "fw/Image", sensor_msgs::msg::Image)`；轉換沿用 ROS 標準的 `rclcpp::TypeAdapter` 特化（REP 2007），未提供時編譯期錯誤
  - 行程內型別可改以第三個參數宣告**檢視**，供 tap 使用：`FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(slam_msgs::msg::AtlasSummary, &atlas_summary))`，轉換函式為 `void atlas_summary(const slam::Atlas&, slam_msgs::msg::AtlasSummary&)`（同 TypeAdapter 的方向與參數順序）。檢視是單向、可有損的（如只取關鍵幀位姿、轉成 `visualization_msgs/MarkerArray` 給 RViz），型別仍是行程內型別：不可跨框、tap 錄下的內容不能重播回原型別。`.msg` 形式與檢視擇一宣告
- **行程內型別**：沒有 `.msg` 形式（不是 `.msg` 型別、也未以 `FW_REGISTER_TYPE` 宣告 `.msg` 形式）的型別即為行程內型別，由框架自動判定，不需標記：`slam/Atlas`、`cv::Mat`、`fw::TiledMap` 與 COW 型別、內建數值型別（`fw/int32` 等）皆是。行程內型別不可跨行程框；宣告了檢視才可 tap（錄製 / 發佈檢視內容）。需重播或跨行程時，由 block 另行輸出可序列化版本
- **跨框型別**：須具 `.msg` 形式（行程內型別不可跨框，載入時檢查）；信封時間戳記由 fw 信封另外攜帶，不要求型別含 Header（§4.3）。描述子仍記錄 `.msg` 形式最上層是否含 `std_msgs/Header header`（巢狀欄位中的 Header 不算），供 ROS 邊界 `stamp: envelope` 使用
- 自訂 IDL 產生器（同時產生 C++ 結構、`.msg`、TypeAdapter、protobuf/JSON）延至 transport 階段，視需要再做

### 4.6 內建演算法

| 名稱 | 語意 |
|---|---|
| `fw/Gate` | 輸入 `in`（trigger）、`when`（bool，latest）；輸出 `out`。`when` 為 true 才轉送，否則**不產生訊息** |
| `fw/Switch` | 輸入同 `Gate`；輸出 `on_true`、`on_false`，依 `when` 擇一送出，未選中的路徑**不產生訊息** |
| `fw/Select` | 輸入 `when`（bool，trigger）、`a`、`b`（latest）；輸出 `out`。`when` 每到一筆就輸出選中的值，下游一定觸發 |
| `fw/Merge` | 輸入 `a`、`b`（trigger）；輸出 `out`。依到達順序轉送，用來合併多個上游（更多路時串接），全部 EOS 才結束 |
| 算術 | `fw/Add`、`Sub`、`Mul`、`Div` |
| 比較 | `fw/Eq`、`Ne`、`Lt`、`Le`、`Gt`、`Ge`，輸出 bool |
| 邏輯 | `fw/And`、`Or`、`Not`（bool） |
| `fw/Compare` | 與參數值比較：輸入 `a`（trigger）、`k`（參數埠，欄位 `value`，可熱更新）；輸出 `out`（bool）。比較方式由圖上的 `op: lt / le / gt / ge / eq / ne` 指定 |

- **泛型埠**：框架內建 `.so` 編譯時使用者型別尚不存在，無法事先實例化 `Gate<OrbFeatures>`。`Gate` / `Switch` / `Select` 不讀資料內容，以型別擦除實作，只轉送指標；描述子的埠型別可為型別變數 `T`，載入與接線時依連線決定並檢查一致。型別檢查在載入時完成，執行期成本僅為指標複製
- 基本運算需讀取數值，只支援框架內建的數值型別
- **實作規則**（M5 定案）：
  - 泛型埠只供框架內部使用（Z1），暫不開放使用者註冊泛型 block；內建 block 編入 `libfw_core`，不另做 `.so`，圖上寫 `algorithm: fw/Gate`
  - 轉送時保留原信封與時間戳記（同 `Msg<T>` 轉送）
  - `when` 沒有值時資料受阻（一般規則）。圖上可對實例宣告 `init: { when: true }`（Z3），效果同埠的 `INIT`，R2 視為已初始化；只能用於內建 block 的 `when` 埠
  - **型別變數的解析**（Z4）：載入時沿連線傳遞直到沒有變化（內建 block 可相接）；衝突或解析不出來都是載入錯誤。解析後，具體埠的 `type`、`wire`、`codec`、`view` 複製到該實例調整後的描述子，跨框與 tap 不需特別處理。`STREAM(n)` 同樣穿過泛型 block 傳遞，否則下游會變成深度 1 而悄悄丟資料。`fw manifest` 顯示型別變數 `T`
  - **實作**（M5 S3 定案）：每個實例一個型別變數；兩個泛型埠相連即併成一組（union-find），接到具體埠就決定該組的型別，近線性於 block 與連線數；解析出的型別連同 `init:` 寫入 `Model::owned` 中該實例自己的描述子，之後的檢查、跨框與 tap 看到的就是一般的埠。URI 連線（`gate.out -> out://x`、`state://x -> gate.in`）在建立 plugin 前用同一套解析，型別由該實例的其他連線決定，決定不了為載入錯誤
  - **`STREAM(n)` 的傳遞**：輸出的 `n` 為各 **trigger 輸入**上游之和（一筆觸發輸入最多產生一筆輸出）；沒宣告 `STREAM` 的 trigger 輸入以預設深度 1 計，全部都沒宣告則不傳遞；latest 輸入不計（`Select` 的 `a` / `b` 不影響，只看 `when`）。依上游到下游的順序計算一次，線性；環上的 block 算不到，但全 trigger 的環本來就被 R1 擋下
  - **`Select`**：`a`、`b` 都要有值才執行（一般規則），未選中的一路沒有值時同樣受阻；因此 `when` 一旦可執行就一定有輸出
  - **`fw manifest`**：不帶參數的合併文件多一個頂層 `builtin` 陣列列出內建 block，埠型別顯示 `T`；各套件自己的 manifest 不變
  - **基本運算**（Z5）：數值運算只接受 int32、int64、float32、float64；埠為 `a`（trigger）、`b`（latest），兩者型別相同，不做隱式轉換；`Not` 只有 `a`。型別集合封閉，載入時依解析出的型別選定函式
  - **邊界行為**（Z6）：整數除以零不輸出並回報 degraded；整數溢位定義為環繞；浮點數依 IEEE 754
  - **`fw/Compare`**（Z7）：`value` 為 float64，整數輸入與它的比較是精確的（不先轉成 float64）；`op` 在載入時檢查，不可熱更新
  - **實作**（M5 S4 定案）：T 解析後，內建 block 依型別選定函式（描述子的 `specialize`），執行期沒有型別分派。輸出沿用 `a` 的時間戳記；`b` 沒有值時 `a` 依一般規則等待。比較運算與 `fw/Compare` 的 `out` 是具體的 `fw/bool`，`And`、`Or`、`Not` 全部是 `fw/bool`；這些 block 同樣傳遞 `STREAM(n)`
  - **除以零**：degraded 維持到下一次除法成功，同一段連續的除以零只回報一次；最小值 / -1 環繞成最小值（硬體會當掉，不交給硬體）
  - **`fw/Compare` 的 `k`**：`value` 沒有 `DEFAULT`（門檻值由圖提供），`k` 未接為載入錯誤。float32 輸入無損轉成 float64 後比較，因此 `0.1f` 與 `0.1` 不相等；`value` 為 NaN 時只有 `ne` 成立

### 4.7 drivers

- 放置於 `$project_root/drivers/<name>/`，資料夾名稱即 driver 名稱
- 以 `FW_REGISTER_DRIVER` 宣告輸出埠與參數；driver 只有輸出埠，不接其他 block 的輸入
- **參數**：只能綁定 filesystem plugin 的資料來源（`config://`、`calib://` 等），於 configure 時交給 `run(ctx, params)`；需熱更新時以 `ctx.params()` 取最新值
- **主動式**：框架為每個 driver 配置獨立執行緒，driver 自行跑迴圈並呼叫 `emit()`：

  ```cpp
  void run(fw::DriverContext& ctx, const CamParams& p) {
      while (ctx.ok()) {          // deactivate / shutdown 時轉為 false
          auto frame = cam.read();
          ctx.emit("image", std::move(frame), stamp);
      }
  }
  ```

  阻塞式讀取需能於 deactivate 時返回（設定逾時或由 `ctx` 提供的停止通知中斷）
- **結束**：資料有限的 driver（如讀檔）呼叫 `ctx.eos()` 後返回 `run()`，視為正常結束；未呼叫 `ctx.eos()` 即返回或拋出例外，視為錯誤，依 `on_error` 處理（§5）
- **時間戳記來源**：
  - fw tap 錄製的 channel（channel metadata 標示）：`publish_time` 即信封時間戳記，直接使用；`header` 為原內容，可能刻意與信封不同，不採用
  - 其他 bag：有 `header.stamp` 時使用之；否則使用訊息的 `publish_time`（`ros2 bag record` 錄的 bag 其值等於記錄時間），`publish_time` 為 0 時使用 bag 記錄時間
  - fw 信封型別的 channel（以 `ros2 bag record` 錄下的 `/fw/...` topic）：自動解開，以內容型別送出，信封時間戳記取自信封
  - ROS 輸入：見 §4.3「時間戳記」的 ROS 邊界
- **既有 ROS 2 節點的資料**：比照 mcap driver 提供固定埠模板，各埠對應的 topic 名稱在圖描述檔綁定（block 實例的 `topics`；§4.8「接到哪裡」的分界）：

  ```cpp
  FW_REGISTER_ROS_INPUT(velodyne_in, OUTPUTS(("points", PointCloud2)));
  ```
  - **邊界 block**：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out` 在圖上與一般 block 相同（有埠、屬於某個行程框），但沒有處理函式；核心只把它們的埠列為端點，由 ROS 層建立 subscription / publisher / service，核心仍不依賴 ROS
  - 埠型別須有 `.msg` 形式（含 TypeAdapter 型別），編譯期檢查；接收在 executor callback 上反序列化後送入（同跨框接收），信封時間戳記依埠的 `stamp` 設定（§4.3「時間戳記」）
  - 逐埠設定：topic、`stamp`、QoS（預設 reliable / volatile / depth 10，即 rclcpp 預設，可覆寫 reliability、depth、durability）
  - 與外部 publisher 的 QoS 不相容時（如對方是 best_effort 的感測器 driver），以 rclcpp 的 incompatible QoS 事件警示、計入統計並回報 degraded，否則「收不到資料」看不出原因
  - 統計：received、zero_stamp、malformed、not_active、qos_incompatible
- **TF 輸入**：拆成兩個 block，重播時以 mcap driver 的 TFMessage 埠取代 `tf_in`（埠一致可互相替換）
  - `tf_in`：ROS 輸入，輸出 `tf`、`tf_static`（`tf2_msgs/TFMessage`），QoS 同 tf2_ros 的 listener
  - `tf_buffer`：一般演算法 block，輸入 `tf`、`tf_static`，輸出行程內型別 `fw::TfBuffer`，演算法以 `latest` 讀取；行程內型別不可跨框，因此每個用到它的行程框各一份
  - `fw::TfBuffer` 為不可變的值：每條 parent→child 邊的歷史切成小塊，更新時只複製最後一塊（快照做法），讀取的 block 拿到該時刻一致的 TF 樹。不使用 `tf2::BufferCore`（可變、無法便宜複製）；`fw::TiledMap` 完成後維持現有實作（M4 S5 決定，改寫沒有好處）
  - 查詢 `lookup(target, source, time)` 語意比照 tf2：`time = 0` 為兩者共同的最新時間，線性內插與 slerp；失敗回傳原因（未知 frame、不相連、超出時間範圍）。參數 `cache` 預設 10 s（tf2 預設）
  - 每筆 TFMessage 更新一次，信封時間戳記取該筆中最新的 transform 時間；只有 static 時取接收當下的 ROS 時鐘
  - 用於接入只以 TF 發布的資料（如只發 odom→base_link TF 的底盤）；框架內的感測器外參仍以 `calib://` 為準
- **ROS service**：外部 service 經內建 block 接入呼叫連線（§4.3），圖內外使用同一套 API：
  - `ros_service_in`：提供 ROS service 伺服端，收到外部請求後**代為呼叫**圖內 `SERVES` 的 block，回應送回外部呼叫者（rclcpp 延遲回應，不卡住 executor）。永不送出 EOS（同 ROS 輸入）
    - 有一個 `CALLS` 埠 `call`；圖上的 `timeout` **必須設定**（ROS 端沒有可沿用的預設，不替使用者猜），`max_inflight` 預設同一般 `CALLS`；沿呼叫鏈的逾時檢查涵蓋它
    - 請求的信封時間戳記為接收當下的 ROS 時鐘
    - 外部 ROS service 沒有錯誤通道，非 ok 的結果（failed / timeout / unavailable / busy / abandoned，含行程框未啟用、deactivate 中）：註冊時有提供 `on_error(CallStatus, const std::string&, Srv::Response&)` 則由它填好回應後送出（如 `std_srvs/Trigger`、`ResponseStatus` 的 `success` 欄位）；未提供則**不回應**，計入 `unanswered`，載入時警示一次。不回預設建構的 Response（對呼叫者看似成功）
    - deactivate 開始後新到的請求依上一條處理；已在處理中的請求隨排空完成並正常回應
  - `ros_service_out`：本身是 `SERVES` 的 block（埠 `serve`），以 `async_send_request` 把呼叫轉為非同步的外部 ROS 呼叫
    - 外部 service 未就緒時立即回 `unavailable` 並回報 degraded，連上後恢復 ok
    - 不經 `Responder`：呼叫送到 `ros_service_out` 時由核心直接交給 ROS 層，外部回應或逾時時直接結束該呼叫；外部 service 持有呼叫期間與提供者取走請求相同，計入靜止判定
    - 呼叫者先逾時：晚到的回應依既有規則計入 late，並以 `remove_pending_request` 清除 client 端的待處理項
  - 比照 ROS 輸入模板：service 型別在註冊時固定（埠型別須在編譯期確定才能做型別檢查），service 名稱在圖描述檔綁定（block 實例的 `service`）：

    ```cpp
    FW_REGISTER_ROS_SERVICE_IN(initialize_in, autoware_adapi_v1_msgs::srv::InitializeLocalization, &fill_error);
    FW_REGISTER_ROS_SERVICE_OUT(global_loc_out, hdl_global_localization::srv::QueryGlobalLocalization);
    ```
  - 兩者的埠與圖內 block 一致，可互相替換（例如重播時以自寫的模擬 block 取代 `ros_service_out`）；`ros_service_in` 也可直接接 `ros_service_out`（代理外部 service）
  - service 型別相關的操作（建立 server / client、送出、`on_error`）在 block 的 `.so` 中產生，經描述子以不透明指標提供，核心不依賴 ROS
  - 統計：`requests`、`unanswered`（`ros_service_in`）、`unavailable`（`ros_service_out`）；呼叫本身照常計入 `CALLS` 統計
  - 行程框的啟用 / 停用仍走 Lifecycle 標準 service（§4.11），不經此機制
- mcap 讀取器視為一種 driver，底層直接使用 mcap 函式庫（`mcap_vendor`，與 tap 錄製相同；Humble 的 rosbag2 讀取介面不提供 `publish_time` 與 channel metadata，重播 fw tap 需要兩者），只支援 `.mcap`（`.db3` 以 `ros2 bag convert` 轉換）。框架提供**固定埠模板**，使用者只宣告埠，埠本身在編譯期固定，不支援動態埠；讀哪個檔案（URI）與各埠對應的 topic 在圖描述檔綁定，播放行為（`rate`、`lossless`）是參數：

  ```cpp
  FW_REGISTER_MCAP_DRIVER(slam_bag,
      OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", ImuSample)));
  ```
  ```yaml
  bag: { driver: slam_bag, file: bags://corridor.mcap,
         topics: { left: /cam/left, right: /cam/right, imu: /imu } }
  # 播放參數（rate、lossless）與其他 driver 一樣以連線接到參數埠（M4）：
  #   edges: [ config://drivers/slam_bag.yaml -> bag.params ]
  ```

  - **播放模式**：預設依 bag 記錄時間即時播放（`rate` 可調）。`lossless: true` 時，driver 等行程框內沒有待處理工作才送出下一筆，可在不丟資料的前提下以最快速度跑完（離線評估、job 模式）。保證範圍是可執行的資料；受阻的資料依佇列策略處理並計入統計（§4.3「資料的狀態」）。流量控制放在資料源頭而非佇列，driver 不在任何環上，不違反 R5
    - 「沒有待處理工作」即 §4.3 的閒置（靜止且 tap 佇列已清空，錄製因此不會在 `lossless` 下丟資料；重播速度受錄製速度限制）：受阻資料不計入（它等的可能正是下一筆輸入，計入的話 driver 會永遠等下去）；進行中的呼叫計入（含經 `ros_service_out` 的外部呼叫）
    - 實作約束：上游送出 latest 時，排程器先更新下游處理函式是否可執行，再把上游的工作標記為完成，避免 driver 在兩者之間誤判靜止
    - `lossless` 只保證該 driver 所在行程框不丟資料；下游若在其他行程框仍可能丟棄，job 圖建議使用單一行程框
    - `lossless` 強制使用模擬時間：真實時間下 `PERIOD` 會持續產生工作，行程框永遠不會靜止
    - 文件說明：`lossless` 重播時各 block 都跑完才送下一筆，執行時序與現場不同（現場會丟資料、會有處理延遲），適合驗證演算法結果，不適合評估即時效能
  - **送出順序**：多個 topic 依 **bag 記錄時間**（接收時間）排序送出，重現現場的到達順序與延遲（如 GNSS 晚到的量測）；送出的 `Msg<T>` 信封時間戳記仍依上方「時間戳記來源」規則
  - **每張圖只用一個 mcap driver**：資料分在多個檔案（如 LiDAR 與相機分開錄製）時，以 `file: [a.mcap, b.mcap]` 交給同一個 driver，依 bag 記錄時間合併送出
  - **必須使用模擬時間**：圖上有 mcap driver 卻未設 `use_sim_time: true` 為載入錯誤（時間戳記來自 bag，時鐘卻是系統時間時，資料年齡與依時間戳記的判斷都不成立，沒有非這樣用不可的情況）。mcap driver 依記錄時間發布 `/clock`，並直接設定本框的時鐘（本框不必繞經 DDS；其他框照常經 `/clock` 更新）
  - **M3 的實作規則**：
    - 圖上綁定：`file`（一個或多個；`bags://` 對應專案的 `bags/`，§5）、`topics`（埠 → topic，每個埠必須綁定）、`params`（`config://`）。只有 mcap driver 可寫 `file` / `topics`；其他 driver 的 `params` 隨 M4
    - 播放參數：M4 的參數系統之前，由 mcap driver 自己的最小讀取器讀 `params` 指向的 YAML（`rate`，大於 0，預設 1.0；`lossless`，預設 false；不認得的鍵為錯誤），M4 改由參數系統提供時 YAML 檔不變
    - configure 時檢查：topic 不在檔案中（列出檔案中的 topic）、型別與埠不符、tap 錄的是 `VIEW`（檢視型別無法還原為原型別）、參數檔錯誤 → configure 失敗；檔案中未綁定的 topic 忽略
    - `lossless` 期間不計資料年齡；`ON_EOS` 的時間戳記為最後一筆送出資料的時間
    - 有 header 的型別若 `header.stamp` 為 0，視為沒有時間，依序改用 `publish_time`、記錄時間（tap channel 不受影響，用 `publish_time`）

### 4.8 filesystem 與參數系統

- **定址**：統一 URI，例如 `config://sensors/lidar.yaml#/extrinsic/rotation`；前綴決定由哪個 plugin 處理
- **plugin 機制**（M4 定案，不用 pluginlib）：以註冊巨集宣告（與 block 同一套），放在 `filesystem/plugins/`，由 `fw_add_blocks()` 收集進 package 的 `.so`，寫進 manifest，經 ament index 發現、依 manifest 只載入用到的 `.so`、做同一套載入時檢查與 ABI 版本檢查。理由：pluginlib 不知道埠型別，仍須另做型別註冊（資訊重複兩處），且需另寫 XML、錯誤要到執行期才發現；代價是 `ros2 plugin list` 看不到，現成的 pluginlib plugin 須包一層（filesystem plugin 是框架專屬介面，不會有現成 plugin 符合）。plugin 內部實作自由，但對外能力必須註冊為具型別的埠，框架依宣告得知各埠角色，不猜測：`OUTPUTS` 為資料來源、`INPUTS` 為寫入埠（trigger 輸入，plugin 因此是 EOS 的下游；`ON_EOS` 等背景寫入完成才返回，即「寫完才結束」）、`SERVES` 為寫入確認：
  - **資料來源型**（參數、標定、地圖）：圖上為輸出埠，演算法當一般輸入使用
  - **輸入驅動型**（如依 pose 提供周邊地圖）：有輸入埠的資料來源，見下方 disk–RAM 共構
- **請求 / 回應**：使用呼叫連線（§4.3）。定期執行、只需讀最新結果的請求者，也可用一般連線表達，其中一條須為 `latest`（否則違反 R1）
- **執行期形式**：每個 (URI, 行程框) 一個框內節點，統計與健康狀態照一般 block 處理，名稱為 URI（同一 URI 用在多個框時為 `URI@框名`）；輸出不計資料年齡（參數與檔案不是感測資料）。plugin 在所有 block configure 之前 configure、activate 之前 activate，deactivate / cleanup 在 block 之後。只接 latest 埠的來源不是觸發源頭，不影響框的結束（§4.3）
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

#### disk–RAM 共構（資料大於 RAM）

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

#### 參數結構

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

#### 執行中變更與存檔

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

#### 資料檔輸出（地圖、軌跡、狀態）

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
- **資源的 `store:`**：M4 S7 與 `data://` 一起定案，見 §4.4 `fw::File` 的實作規則（F13）
- `fw_agent` 只擁有參數檔與 `.fw/`，資料檔由容器內的 plugin 寫入，兩者的檔案範圍不重疊；唯一例外是行程框停止時的手動還原（`fw data restore`），此時沒有 plugin 持有該檔案

### 4.9 components：圖形化編輯器

- 讀取 **manifest（JSON）** 取得所有可用 driver、algorithm、filesystem 項目、共享資源及其埠與參數
- 拖拉 block、拉線連接埠；型別不符時即時提示
- **行程框**：同一框內的 block 由同一個 `fw_container` 執行（框架直接傳遞、零複製）；跨框連線標示為「會序列化」
- 檢查規則以附錄 C 為準，`fw_container` 載入時做同一套檢查；編輯器另顯示各處理函式的 `USES` / `EMITS`
- 指定哪些輸出要暴露給 transport 層
- **產出**：圖描述檔 + ROS 2 launch 檔（每個行程框一個 `fw_container` 行程；不含 `fw_agent`，由容器確保它在跑，§4.11；不含參數值），改圖不需重新編譯
- 可將行程框「凍結」為編譯期融合（§4.10 B，M7）
- **替換 block**：埠名稱與型別相容時一鍵替換（例如相機 driver ↔ mcap driver），live 與重播版各存一份圖描述檔，不做圖檔繼承
- 「未儲存的參數變更」面板（§4.8）
- 支援為尚未存在的 block 產生原始檔骨架（`.cpp`，含註冊巨集），使用者只填函式本體；既有檔案不覆蓋

manifest 產生方式：提供 `fw manifest` 工具，載入所有 `.so` 後輸出 registry 內容；建置時亦自動輸出 manifest JSON（由 `fw_add_blocks()` 安裝至 `share/<pkg>/fw_manifest.json`，見 §5「專案結構」）。只能在特定平台編譯的 block（如僅有 arm64 版 SDK 的 driver）不會出現在其他平台的建置中，編輯器的 extension host 跑在目標機器上（見下），直接以 `fw manifest` 讀取該機器的 manifest。

#### VS Code extension 架構（M6 定案）

編輯器是 VS Code extension（`fw/editor/`，TypeScript + React Flow），不做獨立網頁版。遠端一律經 VS Code Remote（SSH / Dev Container），框架不開任何網路連接埠。

```
webview（React Flow，畫面）
   ⇅ postMessage
extension host（Node；extensionKind: workspace，跑在專案所在的機器或容器內）
   ├ unix socket（§4.11 現有協定）⇄ fw_agent ⇄ fw_container
   └ 子行程：fw check --json、fw manifest、fw launch
```

- **圖檔**：以 `CustomTextEditor` 開啟 `*.graph.yaml`，文件即真值；復原、未存標記、存檔、外部變更偵測由 VS Code 處理。改圖以 JS `yaml` 的 Document API 轉成文字編輯，保留註解與順序
- **版面**：節點座標存於版面檔（`foo.graph.yaml` 對應 `foo.graph.layout.json`，內容為 `{ "version": 1, "nodes": { 名稱: {x, y} } }`，鍵排序、座標取整數，git diff 乾淨；建議納入版本控制），不進圖檔（hash 與未知鍵檢查不受影響）；版面檔遺失或對不上時自動排版，不是錯誤（S4 定案）
  - 拖完節點就直接寫版面檔，與圖檔的存檔無關（不把內容沒變的圖檔標成未存）；代價是復原不了移動
  - 沒有座標的節點才自動排版；另有「重新排版」按鈕。在畫布上做的第一個改動會把所有節點目前的位置一併寫入，否則新連線會讓自動排的節點跳動；只改文字時維持自動排版
  - 名稱要等圖檔存檔才從版面檔移除，復原刪除或改名時節點回到原位
- **改圖只動相關的行**（S4 定案）：以 Document API 找位置，再對那幾行做文字編輯，不重新輸出整份檔案（`String(doc)` 會破壞對齊），其他行逐字元不變。新連線一律加在 `edges` 尾端、寫成 `- a.out -> b.in`；刪除 `a.out -> [b.x, c.x]` 的其中一條時只移除該目標
- **行程框**（S5 定案）：框的大小由成員（block、資源）的外框算出，不存座標，版面檔格式不變；URI 畫在框外（同一個 URI 可能接到多個框）。只有標題列可以拖動，拖了整框一起移；框內空白處穿透，照常平移畫布
  - 移框：放開時游標落在另一個框裡，就把 block 或資源移到那個框（改圖檔、可復原、不另外確認），拖曳時目標框亮起；拖到空白處只移動位置。跟著 block 的資源不自動搬，違反規則由 `fw check` 報告。復原只放回原來的框，座標不變（移動復原不了）
  - 工具列「New box」新增框，雙擊框名改名，選取標題列按 Delete 刪框及框內的 block、資源與它們的連線和 tap（可復原）。空框畫成佔位框，放在所有框下方；最後一個 block 移走後框仍保留（框上可能有設定）
  - 框的設定（`workers`、`priority` 等）不做表單，以文字編輯
  - 跨框連線畫成虛線，游標移上去顯示會序列化；只比較兩端所在的框，不重寫規則
- **自動排版**（S5 定案）：整張圖由左到右分欄，每個框占一條橫帶（框不重疊），URI 在最上方的橫帶。只有個別節點沒座標時放在該框同一欄的最下面，不保證不重疊。欄內預設照檔案順序，換個順序能減少交叉時才換（依上下游埠的平均高度排序，只動沒座標的節點；有座標的不動，順序只在排版時決定，不存）
- **連線高亮**：游標在節點、埠或連線上時，相關的線加粗顯示在節點之上，其他線變淡；沒有游標時改看選取的節點與連線；埠只帶出自己的線。只影響顯示。沒有相關的線時不變淡，拉新連線時暫停。線本身不避開節點（直角走線與繞線討論過，先不做）
- **規則標示**（S5 定案）：`fw check` 的結果標到畫布，錯誤紅、警告黃：block、資源與框為外框加數量徽章，連線與埠改變顏色，游標移上去看完整訊息。畫布右上角的按鈕列出所有問題，點項目移到該位置並選取（Problems 面板點進來沒有行號，靠它定位）。經過 URI 的環，URI 那一段的連線在圖內是 plugin 實例的名稱，對不上檔案裡的寫法，不會標出
- **CPU 預算**（S5 定案）：`fw check --json` 輸出 `budget`（`cores`、`cores_declared`、`total`、每框的 `workers` 與 `threads`），前端不重算；框標題顯示執行緒數，工具列顯示 `總數 / cores`，超過標紅，沒寫 `cores` 時註明是本機核心數；圖解析不過（如型別不符）時沒有 `budget`，工具列不顯示
- **詳情面板**（S5 定案）：選取 block 時顯示每個處理函式的觸發埠、`USES`、`EMITS`、`CALLS`、資源，以及 `THREADS`、`reentrant`，資料來自 manifest
- **面板**（S4 定案）：開圖時跑 `fw manifest`，依 package 與種類分組。setup script 或 install 下的 `fw_manifest.json` 變更時重讀 manifest 並重跑 `fw check`；`fw manifest` 失敗時以橫幅說明，畫布照常。`fw_manifest.json` 以每秒比對時間戳記的方式發現（`install/share/*/` 與 `install/*/share/*/`，只看 setup script 所在資料夾），不用 VS Code 的遞迴檔案監看：它在 Linux 容器內不觸發（S6a 發現）；連續兩次相同才算建置結束。manifest 的輸入與輸出埠帶 `generic`（型別為該實例的 `T`），前端據此放行
  - 新 block 看放下的位置（S5）：放在框內進那個框；放在框外時，檔案沒有框就建立 `main`，已有框則詢問新框名稱，取消就不新增。名稱自動產生（`not_1`）；只寫種類鍵，必填項（如 `fw/Compare` 的 `op:`）不猜預設值，由 `fw check` 報告
  - 資源從面板新增，寫入所選框的 `resources:`。URI 不進面板：在埠上按右鍵「連接 URI…」，輸入後寫成連線（URI 節點靠連線存在）
- **埠**（S4 定案）：依 manifest 顯示全部的埠，游標移上去看型別。manifest 裡找不到的 block 只畫連線用到的埠並標示；manifest 沒有、但連線用到的埠照畫並標紅，連線不消失
- **拉線**（S4 定案）：兩端都是具體型別且不同時拒絕並提示兩邊的型別；任一端為泛型即放行。其他規則（如 fan-in）交給 `fw check`
- **刪除與改名**（S4 定案）：Delete 鍵刪除 block、資源或連線，雙擊名稱改名；`edges`、`taps` 與版面一併更新，刪 block 時也移除它的連線與 tap
- **檢查**：`fw check --json` 由 extension host 以子行程執行，從 stdin 讀尚未存檔的內容（路徑仍需給定，用於找專案根目錄），debounce 約 300 ms。agent 不 `dlopen` 使用者的 `.so`，block 崩潰只影響該子行程。前端只在拉線當下比對型別是否相同，其他規則不重寫，以 `fw check` 為準
- **診斷**：`LoadReport` 改為結構化的 `Diagnostic { severity, code, message, line, column, blocks, ports, edges, boxes, resources }`，原有文字訊息不變；`code` 只給編輯器要個別處理的規則（R1–R6、`type_mismatch`、`stream_depth`、`call_chain`、`file_writer` 等），其餘為空。環的規則（R1、R3、R6）列出環上的連線；埠層級的問題（R2、R5、`stream_depth`、`unconnected`）列出埠（`block.port`）及接到它的連線；`call_chain` 列出兩條呼叫連線，`file_writer` 列出兩個寫入端的連線（S5）。編輯器據此標示 block 與連線，並列入 VS Code 的 Problems 面板
- **檢查沒跑成時**（S3 定案）：`fw check` 崩潰、逾時（30 s）、找不到 `fw`、輸出格式版本不符、setup script 不存在或失敗，都在畫布頂端的橫幅說明原因，並清掉先前的診斷（舊結果可能已不成立）；畫布照常顯示。setup script 出現或變更、`fw.setupScript` 改變時自動重新檢查。文字不是合法 YAML 時畫布保留上一張可解析的圖並以橫幅提示，行號由 `fw check` 放進 Problems。關閉該圖的最後一個分頁時清除其診斷
- **畫布只讀圖檔的形狀，不做第二套解析**（S3 定案）：指到檔案裡沒有的 block 的連線不畫，由 `fw check` 報告。從 Problems 點進去會開在畫布（沒有行的概念），因此編輯器標題列提供「以文字開啟」（`fw.openAsText`）；問題標在 block 與連線上，並可從畫布的問題清單定位（S5）
- **測試**（S3 定案）：`fw/editor` 的 `npm test` 含型別檢查、不需 VS Code 的單元測試，以及在真實 VS Code 內的整合測試（`@vscode/test-electron`，首次下載約 1 GB 到 `.vscode-test/`，對真實 `fw check`）。頁面只在 extension 的測試模式才回應探測訊息，正式版不含此路徑的行為
- **子行程的環境**：`fw check`、`fw manifest`、`fw launch` 都需要專案的建置結果（`AMENT_PREFIX_PATH`），因此 extension host 以 VS Code 視窗的環境再 source `install/setup.bash` 取得環境，快取後於該檔變更時更新（`colcon build` 後不必重開視窗）。路徑為 VS Code 設定 `fw.setupScript`，預設相對工作區的 `install/setup.bash`；專案位於較大的 workspace 內時由使用者改設定。檔案不存在時提示先 build
- **啟停（整張圖）**（S6 定案）：工具列 Run / Stop。extension host 以上述環境執行 `fw launch <圖>`（自己的 session），輸出寫到專案的 `.fw/launch/<圖>-<路徑 hash>.log`（每次 Run 清空，資料夾內有 `.gitignore`），由 Pseudoterminal 跟著檔案顯示在終端面板：不用 pipe，因為圖要活過視窗重載，pipe 關閉會影響還在寫的行程。在終端按 Ctrl-C 等同 Stop，關閉終端只關畫面、圖繼續跑；文件有未存變更時先問「存檔並啟動 / 取消」，不自動存檔。一個 extension host 共用一條 agent 連線：agent 不在就在背景啟動，斷線重連，連不上時以橫幅說明、畫布照常
  - 狀態只看 agent（依 `graph` 比對這張圖）：未執行、啟動中、執行中、停止中；`fw launch` 在框出現前結束就回到未執行，輸出留在終端
  - 停止時對 `launch_pid` 送 SIGINT（由 `fw launch` 轉送給 `ros2 launch`，沿用既有的排空與升級流程），停止中按鈕停用、不重複送訊號。`fw launch` 以環境變數 `FW_LAUNCH_PID` 傳給容器，容器於 `hello` 回報，視窗重載後可據此接回並停止，輸出也從檔案接回（`.pid` 檔與回報的值相同才接，別處啟動的 `fw launch` 沒有輸出可看）；送訊號前以 `ps` 確認該 PID 仍是 `fw launch`，不是就拒絕並說明（框可能比啟動者活得久，號碼可能已被別的行程使用）；直接以 `ros2 launch` 啟動的圖沒有此值，編輯器只顯示狀態、不提供停止
  - 執行中圖的 sha256 與編輯中的文字不同時顯示黃色提示：執行中的不是這份，重啟才生效
  - 單框啟用 / 停用沿用 Lifecycle service（§4.11），編輯器不提供按鈕；改圖後重啟整張圖
- **即時統計**（S6 定案）：有開圖的分頁才訂閱。畫布只放少量資訊：框標題顯示 lifecycle 狀態，block 顯示健康狀態，有丟資料的連線變色、游標移上去看速率與丟棄數；詳細數字放詳情面板（含 sync 埠的未配對數 `unpaired`；跳過是常態，所以不讓連線變色）。速率由前端以前後兩次的差值計算。不做歷史曲線與 log 檢視器
  - **實作規則**（S6b）：時間取 extension host 收到的時刻（頁面被擋住時計時不準）；只有一筆、換了 PID 或計數倒退（重新 configure）時速率未知，顯示 `–`。agent 斷線時數字全部收掉，不留舊值
  - 連線的數字取接收埠（`PortStats`，跨框也是）；變色的條件是自行程啟動累計 `dropped` + `discarded` + 跨框的 `lost` 大於 0，不是「此刻正在丟」：丟過一次就留著，游標移上去看目前速率與各項數字。`coalesced` 不算丟棄（§4.8）。`lost` 是整個訂閱的數字，同框多個輸入接同一輸出時各自都顯示。連到 URI 的線對到該框的 plugin 實例（`uri` 或 `uri@box`），有寫 `uri:port` 就看該埠，沒寫就加總實例的所有埠（統計分不出寫入埠與 serve 埠）；資源連線沒有佇列，沒有數字
- **tap 開關**（S6 定案）：在詳情面板的每個輸出上，只切換執行中的狀態、不改圖檔（要保留就寫進 `taps:`）；資源 tap 的 `period` 以輸入框詢問，不猜預設值。編輯器事先拿不到不可 tap 的原因，因此按下被拒後顯示原因，並停用該開關到下次啟動
  - **實作規則**（S6b）：每個輸出有 `record`、`publish` 兩個開關，只在框為 active / inactive 時顯示。被拒只停用按下的那一個（`record` 可能只是框沒有 `tap_record`，`publish` 仍可用），「下次啟動」指該框換了 PID。開關先顯示要求的值，等統計一致才改看統計；agent 沒回覆成功就回到原值。選取資源時詳情面板顯示其統計與開關；`period` 統計裡沒有，因此同一行程內記住輸入過的值，開第二個開關不再問，由圖檔 `taps:` 開啟的則要問
- **崩潰紀錄**（S6 定案）：agent 寫入 `agent_dir()/crashes.jsonl`（上限 50 筆，因為框崩潰後若沒有連線，agent 60 秒就結束，只存記憶體會遺失），訂閱回覆附上。工具列顯示這張圖的筆數與清單（框、pid、時間）。agent 只看得到斷線，沒有結束碼或原因，要看終端輸出
  - **實作規則**（S6c）：每筆 `{box, pid, graph, time}`，`time` 為 agent 看到斷線的時刻（epoch 秒）。agent 自己因超過上限而斷開的框不算崩潰（`box_down.crashed` 為 false，日誌另外說明，框可能還在跑、會再連回來）；其他沒有 `bye` 就斷線的都算，包含被 `kill -9` 或停止升級流程殺掉的框。連上 agent 之前就崩潰的框（`AgentLink` 建立之前）不會留下紀錄。上限 50 筆是全部的圖合計，最舊的先丟。讀檔時略過讀不懂的行並重寫檔案，寫不進去只記日誌，不影響 agent。檔案在 `agent_dir()`，通常重開機就消失（`XDG_RUNTIME_DIR` 或 `/tmp`）。工具列只在有紀錄時顯示 `N crashes`，清單新的在前。清單內的 Clear 清除這張圖的紀錄（`clear_crashes {graph}`，不確認、不影響其他圖），agent 改寫檔案並推送 `crashes_cleared {graph}`，開著同一張圖的其他視窗一起更新
- **未儲存的參數變更面板**（S6 定案）：在畫布工具列，依檔案與群組勾選，顯示舊值 → 新值與 `PERSIST(never)`、衝突等標記，批次 commit / discard，被拒的項目顯示原因。暫存是整個專案共用的，面板會列出其他圖的參數並註明。參數修改表單不在 M6（見 TODO），改值用 `fw params set`
  - **實作規則**（S6d）：一個群組是（檔案、片段、群組名稱），面板以 `commit` / `discard {root, units: [{file, scope, group}]}` 精確指定；原本的 `file` / `scope` / `group` 欄位以空字串表示「全部」，無法單獨指定預設群組，CLI 仍用它們、行為不變。`units` 為空時什麼都不選。同一次請求內，同一檔案的多個群組只改一次檔、在 `.fw/history/` 留一份備份
  - 暫存有變（`set`、提案、實際寫入或捨棄了內容的 commit / discard）時，agent 推送 `pending_changed {root}` 給訂閱者，`fw params` 在終端機的改動也會更新面板。編輯器收到後重新問 `diff`，最多每 250 ms 一次（演算法可能每幀提案）；另外在連上 agent、開啟分頁、打開面板、儲存 YAML 時也問一次。YAML 被編輯器以外的程式修改時 agent 不知道，衝突標記要到打開面板或 commit 被拒時才更新
  - 預設不勾選任何群組（commit 改檔，discard 改變執行中的值）；檔案列的勾選框一次切換該檔所有群組。Commit 只送 `PERSIST(never)` 以外的群組，只勾到這類群組時按鈕停用；Discard 都可送。commit / discard 都不再跳確認。被拒的群組保持勾選並顯示原因；寫回的附註（如清單改為單行、註解消失）顯示到面板關閉為止
  - 群組內有任一行衝突即標示整組（群組須一起存）；演算法提案（`applied: false`）標示於該行。「不屬於這張圖」的判斷：檔案不在這張圖的 `config://` URI 中，同時排在後面
  - 已知限制：commit 寫入的是當下暫存的最新值，每幀提案的演算法可能在畫面更新與按下按鈕之間又改了值；實際寫入的值以回覆與 `.fw/history/` 為準
- **替換 block**（S6 定案）：右鍵選單列出候選；目前有接線的埠新 block 都要有，且型別相同或為泛型，不相容的列出但不可選並附原因。只改種類那一行，名稱與其他設定不動，多出來的鍵由 `fw check` 報告
  - **實作規則**（S6e）：入口是 block 的右鍵選單「Replace block...」，清單用 VS Code 的 QuickPick（可搜尋），相容的排前面。QuickPick 沒有停用的列，因此不相容的列標上圖示與原因，按 Enter 不關閉、不做事。比對時，埠本身有具體型別就用它；泛型或 manifest 沒有這個 block 時，改用連線另一端的型別（可能有多個，都要相符）；另一端是 URI 時沒有資訊，只比埠名。呼叫埠與 serve 埠比「request -> response」，資源比資源型別；輸入側的候選含 serve 與資源埠，輸出側含呼叫埠。沒接線的埠（含 `taps:` 用到的輸出）不算，由 `fw check` 報告。種類可以跨（driver 換 algorithm），鍵名隨候選改變；還原用編輯器的 undo
- **匯出**（S6 定案）：指令執行 `fw launch --no-run`，在圖旁產生 launch 檔，未存變更的處理同 Run；圖描述檔本身就是檔案，不另外匯出
  - **實作規則**（S6e）：指令 `fw: Export the launch file`，在命令面板與編輯器標題列的「…」選單。成功時以通知顯示路徑，失敗時在畫布上方的橫幅顯示原因（有多個錯誤時顯示第一個與其餘數量）。圖執行中也可匯出；`fw new` 的 `.gitignore` 忽略 `graphs/*.launch.py`，要納入版本控制須自行調整
- **block 骨架**（S6 定案）：範本放在 `fw` CLI 的子命令（與 `fw new` 同樣只有一份），既有檔案不覆蓋。入口為面板的「New block…」與 manifest 找不到的 block 的右鍵選單；右鍵時埠名取自連線、型別取自另一端，不知道的型別寫成無法編譯的 TODO，不猜
  - **實作規則**（S6e）：`fw scaffold <name> --kind algorithm|driver [--input 埠[=型別]]... [--output 埠[=型別]]... [--resource 埠[=型別]]... [--root 專案]`，檔案為 `algorithms/<name>/<name>.cpp` 或 `drivers/<name>/<name>.cpp`（`fw_add_blocks()` 自動收集，不改 CMake，重建後 manifest 輪詢會讓它出現在面板）。專案由目前資料夾往上找 `package.xml`
  - 能確定 C++ 名稱的型別只有內建 `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string` 與 `<pkg>/msg/<Name>`（一併 include，並以註解說明 CMake 與 `package.xml` 要補的項目，不改這兩個檔）；其他寫成 `TODO_<型別>`，沒有型別時為 `TODO_type`，`FW_REGISTER_TYPE` 的 C++ 名稱與標頭無從得知，不猜
  - 同樣不猜、寫成無法編譯的 TODO：兩個以上輸入各自的 `trigger` / `latest`（只有一個輸入時為 `trigger`）、資源的讀寫模式、沒有輸入時的 `PERIOD`。呼叫埠不產生 `CALLS` / `SERVES`，當成型別未知的一般埠，由使用者改寫
  - 拒絕且不寫檔：名稱不是 C++ 識別字、同一 block 的埠同名（框架本來就禁止）、driver 有 `params` 以外的輸入或有資源、檔案已存在。右鍵選單只在 manifest 找不到該 block 時出現；`ros` 與 `transport` 沒有自己的原始檔，按下時說明。面板的「New block…」問種類與名稱，以 `in` / `out` 兩個 TODO 型別的埠示範寫法（driver 只有 `out`），名稱已在 manifest 就拒絕（block 名稱全域唯一）；成功後在旁邊開啟檔案
- **端對端測試**（S6 定案）：macOS 建置沒有 ROS 與 `fw_container`，VS Code 整合測試以真的 `fw_agent` 配假的框與假的 `fw launch`；另有 `docker/Dockerfile.editor`（`fw-dev` 加 Node、xvfb 與 VS Code 需要的函式庫）與 `docker/test_editor.sh`，跑少量真實端對端測試（真的 `fw launch`、統計、tap、`kill -9` 留下崩潰紀錄、Stop），`--all` 另跑有替身的那套
- **開發環境**：`fw new` 產生 `.devcontainer/`：薄 Dockerfile（`FROM` 基底映像）與 `devcontainer.json`，`runArgs` 預設 `--network=host --ipc=host --cap-add SYS_NICE --ulimit rtprio=99`，裝置由使用者自行加入。基底映像每個 fw 版本一份（ROS 2 + fw，arm64 / amd64）。本機沒有 fw 時，extension 以 `docker run <基底映像> fw new` 建立專案（`--user` 為本機使用者），範本只有一份
  - devcontainer 是預設而非必要：Remote-SSH 連到原生安裝的機器同樣可用，找不到 `fw` 時明確報錯。macOS 的 Docker 在 VM 內，host network 碰不到實體感測器，只用於開發與重播；接硬體時 Remote-SSH 到機器人
  - 正式部署仍為 `ros2 launch`，不依賴 VS Code
  - **實作規則**（S7）：
    - 基底映像 `fw-humble:<版本>`（`docker/Dockerfile.base`）由 `ros:humble-ros-base` 裝上 `.deb` 而成，並放入 `/usr/local/share/fw/fw-editor.vsix`。`docker/build_base.sh [arm64|amd64]` 依序產生 `.deb`、`.vsix`、映像，只建一種架構（同一台機器上兩種架構共用同一個標籤，後建的蓋過先建的）；`docker/accept_base.sh` 為驗收。entrypoint 載入 ROS 與 fw，互動 shell 由 `/etc/bash.bashrc` 載入
    - 容器內的使用者為 `fw`（uid 1000，免密碼 sudo），`devcontainer.json` 以 `remoteUser` 指定，Linux 主機上 Dev Containers 會把 uid 調成與本機相同，專案檔案不會變成 root 的
    - `fw new` 把自身版本寫進 `.devcontainer/Dockerfile` 的 `FROM`。extension 版本與 `project(fw VERSION)` 相同（單元測試與 `build_base.sh` 都檢查），`fw.baseImage` 可覆寫映像名稱
    - extension 隨映像提供：`devcontainer.json` 的 `extensions` 指向映像內的 `.vsix`，不需要 marketplace。本機視窗要用「fw: New project」時則手動安裝同一個 `.vsix`
    - 「fw: New project」問資料夾與名稱：`PATH` 上有 `fw` 就用它，否則 `docker run --user <本機使用者> <映像> fw new`，兩者都沒有時明確報錯；成功後開啟該資料夾，是否 Reopen in Container 由使用者決定
    - 專案資料夾本身就是 colcon 的工作區（在其中 `colcon build`，`fw.setupScript` 預設的 `install/setup.bash` 即在此）。開啟容器時不自動建置
    - 專案的 `.gitignore` 排除 `.fw/`（這台機器的暫存參數、歷史與執行輸出）與 `graphs/__pycache__/`。`runArgs` 不含 `SYS_PTRACE`，要用 gdb 時自行加入（`fw/docs/usage.md`）
- **分發**：M6 為本地建置的基底映像與 `.vsix`。預計供內部團隊使用，registry 與 extension 上架方式待定（§8）

### 4.10 融合

#### A. 執行期融合（預設）

- `fw_container` 載入各 `.so`，從 registry 取得描述子，依圖描述檔中該行程框的子圖，在記憶體內直接串接
- 框內連線直接傳遞 `shared_ptr<const T>`；trigger、latest、sync、Gate 等語意由框架排程器實作
- 只有跨框連線建立 ROS 2 pub/sub
- 每個行程框為一個 LifecycleNode，框內 block 經描述子取得 configure / activate 等回呼
- 保留「改圖不需重新編譯」；每條邊的成本為一次間接呼叫

#### B. 編譯期融合（選用）

- `fw freeze graph.yaml --box=<name>`：將行程框子圖產生為單一 `.cc`，以框架模板串成直接呼叫，讓編譯器 inline
- 適用 kHz 等級控制迴圈；代價為該框改圖需重新編譯
- 需演算法以原始碼或 header 提供才能 inline；僅有 `.so` 時效益接近 A

#### 可觀測性

框內連線不是 ROS topic，`ros2 topic echo` 看不到。框架提供 **tap**：可選擇將內部資料同步發佈至 ROS 2 或錄製至 mcap，只在開啟時序列化。
- **tap 的對象是輸出埠**（`block.port`）而不是連線：同一輸出接到多個輸入時資料相同，不重複錄製。driver、ROS 輸入的輸出也可 tap；跨框連線在來源框 tap；未接任何連線的輸出也可 tap
- **設定**：圖上的 `taps`（`{ output, record, publish }`）為初始狀態，不可 tap 時為載入錯誤；執行中以 `Container::set_tap(output, {record, publish})` 切換（M6 的控制通道使用它），不可 tap 時拒絕並回傳原因，與載入檢查同一套
- 可 tap 的輸出：型別具 `.msg` 形式（錄完整內容），或行程內型別宣告了檢視（錄檢視內容，§4.5）。`fw::Shared<T>` 是資源、不經輸出埠流動，以下方的資源 tap 觀測
- 不可 tap 時一律說明原因與改法：圖描述檔的 `taps` 於載入時報錯、控制通道的 tap 請求被拒並回傳原因、編輯器停用該輸出的 tap 開關並以相同訊息提示，例如 `output 'map.atlas' carries the in-process type 'slam/Atlas' (no .msg form); to tap it, declare a view: FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(SomeMsg, &to_msg))`；另有「該 block 不含 ROS 編譯」「輸出不存在」「設了 `record` 但行程框沒有 `tap_record`」
- **名稱**：發佈的 topic 與錄製的 channel 皆為 `/fw/tap/<box>/<block>/<port>`（不用跨框的 `/fw/<box>/<block>/<port>`：同名掛兩種型別，DDS 會衝突），重播時名稱一致
- **執行緒與佇列**：worker 在送出輸出時（block 仍占用，順序即執行順序）只檢查旗標並把訊息指標放入行程框的 tap 佇列（**無鎖**有界佇列，configure 時配好 `tap_queue` 格：送出端以原子操作取得一格寫入，不等待任何執行緒，tap 執行緒被中斷或優先權較低都不會擋住 worker，即時行程框因此沒有優先權反轉；只有佇列真的滿了才丟棄並計數。送出端取得一格後被中斷時，tap 執行緒等它寫完才往下處理，延後的只是錄製）；每框一條 tap 執行緒做檢視轉換、序列化（錄製與發佈共用一份）、寫 mcap、publish。tap 不反壓資料流
  - 佇列上限 `tap_queue`（行程框設定，預設 256 筆；存的是指標，但會占住影像等大物件），滿了丟棄並計入 `tap_dropped`、警示一次
  - tap 佇列中的項目屬於「未完成的工作」：計入閒置判定（§4.3），`lossless` driver 等錄完才送下一筆，job 模式等錄完才結束。tap 執行緒不依賴框內資料、每項必定結束（錄完或失敗計數後移除），不會讓 driver 永遠等待，也不在任何環上
  - deactivate：框內排空（只看靜止）完成後，在剩餘的 `stop_timeout` 內等 tap 佇列清空，等不完則丟棄並計數、警示，照常完成；tap 不會造成 `restart_required`。tap 丟棄的是觀測紀錄，不算已進框的資料（§5）
  - 文件說明：tap 佇列持有訊息參照，tap 開啟時取值參數的下游不再是唯一持有者，大型資料可能由移交改為複製（§4.2）；tap 統計標示此影響
- 檢視轉換只在 tap 開啟時執行，於 tap 的背景執行緒進行（框內資料不可變，交出不需複製），不延後排程；轉換拋出的例外計入 tap 統計並記錄，不影響資料流
- **mcap 錄製**：
  - 行程框設定 `tap_record: out://taps/{box}-{start}.mcap`（M4 S6 起取代 `tap_dir`，舊鍵為未知鍵錯誤；須為 `out://` 的 `.mcap`，不可有片段或埠）：位置受「前綴即資料夾」與單一寫入者檢查管理，路徑規則同 `out://`（`{start}` 為 configure 時的系統時間，每次 configure 一個新檔；寫到 `.partial`，關檔時改名，同名舊檔被取代）；每次 configure 後第一筆錄製時建檔，cleanup 時關閉並寫入索引；沒有錄製就不建檔。錄製本身維持 tap 執行緒的實作
  - zstd chunk 壓縮；行程異常結束時已寫入的 chunk 可用 `mcap recover` 救回
  - schema 為 `ros2msg`：由 ament index 讀 `share/<pkg>/msg/*.msg`，遞迴展開依賴型別（與 rosbag2 相同的 `MSG: pkg/Type` 格式）；找不到定義時照常錄製並警示一次（Foxglove 無法解碼）
  - `log_time` 為寫入當下的 ROS 時鐘、`publish_time` 為信封時間戳記（為負時寫 0 並計入 `stamp_invalid`），`sequence` 每個 channel 遞增；channel metadata 標示 `fw_tap=1`、`fw_box`、`fw_block`、`fw_port`、`fw_type`（埠型別），檢視另標 `fw_view=1`（重播時據此以 `publish_time` 為信封時間戳記，並拒絕把檢視當原型別重播，§4.7）；訊息內容（含 `header`）原樣錄製，不覆寫
  - 多個行程框各自一個檔案，重播時以 `file: [a.mcap, b.mcap]` 合併（§4.7）；執行中新開的 tap 在已開啟的檔案新增 channel
- **發佈至 ROS 2**：原型別（或檢視型別）、內容原樣，QoS reliable / volatile / depth 10（`ros2 topic echo`、RViz 預設以 reliable 訂閱，best_effort 的 publisher 會不相容），於 tap 執行緒 publish，供觀察
- **統計**：每個 tap 的 `queued`、`recorded`、`published`、`dropped`、`failed`、`bytes`；行程框的 mcap 路徑與大小
- **資源 tap**（M4 S9 定案，T1–T8）：
  - **圖上的寫法**（T1）：`taps: [{ resource: atlas, period: 1s, record: true, publish: false }]`；`period` 必填（框架不猜），`output` 與 `resource` 只能擇一，`period` 只用於 `resource`。topic 與 channel 為 `/fw/tap/<box>/<資源>`（資源與 block 共用名稱空間，不會撞名），channel metadata 另標 `fw_resource`
  - **可 tap 的條件**（T2）：同輸出 tap，資源型別需有 `.msg` 形式或宣告 `VIEW`，否則載入錯誤並附宣告 `VIEW` 的寫法；`fw::File` 不可 tap
  - **取值**（T3）：在 tap 執行緒進行。`versioned` 固定最新發布版本，不擋任何人；`writer_pref` 經 FIFO 等待名單取讀鎖（與一般讀取者同樣排隊，計入資源的讀取與持有統計），COW 型別於鎖內 O(1) 複製後立即放鎖、在鎖外轉換，非 COW 型別在轉換與序列化期間持有讀鎖、會擋住寫入者（文件說明）；tap 持有讀鎖期間算未完成的工作（等它的 block 不會讓行程框被判定為靜止）
  - **時鐘**（T4）：依行程框的 ROS 時鐘（同 PERIOD，重播時跟著模擬時間），錯過的取樣直接跳過，時鐘倒退時重新起算；排程從 activate（或 `set_resource_tap`）當下起算，第一筆在一個 `period` 之後，還沒收到第一筆 `/clock` 時從收到後起算
  - **沒變就不取樣**（T5）：以資源的變更計數判斷，自上次取樣後沒有寫入（含生命週期回呼的寫入）即跳過，計入 `unchanged`
  - **時間戳記**（T6）：`publish_time` 為產生該版本的寫入的觸發時間戳記（同 `.version` 埠；生命週期回呼的寫入沒有觸發時間，為 0）；`log_time` 為寫入 tap 檔的當下
  - **結束時取樣**（T7）：資源結束（所有寫入者結束）時，若自上次取樣後有變更，補取一次，因此 job 模式錄到最終狀態；這一筆計入 tap 佇列（閒置判定）
  - **執行期開關**（T8）：`Container::set_tap` 也接受資源名稱與 `period`（`set_resource_tap(resource, record, publish, period)`）；只在 active 期間定期取樣；統計沿用 tap 統計，另加 `sampled`、`unchanged`

### 4.11 除錯控制介面與 fw_agent

控制分為兩種使用者，走不同通道：

| 使用者 | 操作 | 通道 |
|---|---|---|
| 工程師除錯（編輯器、CLI） | 執行統計、開關輸出的 tap、暫存參數 diff / commit、健康狀態 | unix socket（經 `fw_agent`；編輯器由 extension host 連線，§4.9） |
| 機器人上的其他程式 | 執行期啟用 / 停用行程框 | ROS 2 Lifecycle 標準 service（行程框本身即 LifecycleNode，不另做自訂 service） |

- 執行期由程式修改參數時，走 filesystem plugin 的「參數提案」輸入埠（§4.8），同樣進入暫存層
- 其他程式要對圖內演算法下指令（結束建圖、全域定位等），經 `ros_service_in` 呼叫圖內 `SERVES` 的 block（§4.3、§4.7），屬資料流的一部分，不是控制介面
- **`fw_agent`**：每台機器一個常駐程式；以 unix socket 與本機各 `fw_container`、CLI、編輯器溝通；負責參數 YAML、`.fw/pending/`、`.fw/history/`（為唯一寫入者；圖描述檔由 VS Code 或手動編輯，資料檔由容器內的 plugin 寫入，見 §4.8）、崩潰紀錄，以及在編輯器與容器之間轉發統計與 tap 開關；不開啟行程（啟停見 §4.9，重啟見 §5）。目前只支援單機
- **agent 的輸出不阻塞**（M6 定案）：agent 只有一條執行緒，每個客戶端有獨立的發送緩衝；未送出的資料超過 1 MiB 時略過統計（下一秒有新的），超過 16 MiB 即斷線，慢的客戶端不影響其他連線。等待容器回覆 `checked` 也不阻塞迴圈
- **統計推送**（M6 定案）：容器只在有編輯器訂閱時才每秒推送；`hello` 帶 pid、圖檔路徑、圖的 sha256、`FW_LAUNCH_PID`，agent 重啟後依容器重新連線的 `hello` 重建狀態。tap 開關轉給 `set_tap` / `set_resource_tap`，被拒時原樣傳回原因
  - **協定**（M6 S2 定案）：編輯器送 `subscribe`（回覆帶目前的框：`box`、`pid`、`graph`、`sha256`、`launch_pid`）/ `unsubscribe`、`tap {pid, output | resource, record, publish, period_s}`；框以 pid 指定（不同專案的框可能同名）。訂閱者另收到推送 `stats {box, pid, state, stats}`、`box_up {info}`、`box_down {box, pid, crashed, crash}`（`crash` 只在崩潰時附上，內容同崩潰紀錄）、`crashes_cleared {graph}`、`pending_changed {root}`（S6d）；訂閱回覆另帶 `crashes`（最舊的在前）；推送有 `op`、回覆沒有，回覆仍依請求順序。`stats` 含 `BoxStats` 全部欄位（健康狀態在內，時間以 ns 為單位、欄位名加 `_ns`），`state` 為 lifecycle 狀態；agent 不解析、原樣轉發。訂閱不分專案，由 extension 依 `graph` 篩選
- **`fw_agent` 的啟動與存活**（M4 S3 定案）：
  - 不放進 launch 檔：每台機器只有一個，若是某個 launch 的子行程，該 launch 停止時會連帶停掉其他專案正在用的 agent
  - **誰需要誰確保**：每個 `fw_container` 在 configure 時確保 agent 在跑（不存在就在背景啟動，保持連線）；`fw params`、編輯器亦同。崩潰記錄（S8）必須事先在場，因此不能只在有請求時才啟動。agent 掛掉時容器偵測到斷線即重新啟動並重連；單一實例以鎖檔保證；socket 為 `$XDG_RUNTIME_DIR/fw/agent.sock`，只有本人可讀寫
  - 容器不依賴 agent 也能執行（重新啟動只讀 YAML），agent 只負責線上修改、存檔與崩潰記錄（重啟由 `fw_container` 外層執行，§5）
  - **結束條件**：沒有任何連線、而且手上沒有待辦（進行中的檔案寫入），兩者同時成立持續 60 秒才結束；倒數中有人連線或出現新待辦即取消，條件再次成立時重新計時。結束時先關閉監聽 socket、釋放鎖檔再退出，此時來連線的一方連不上，自行啟動新的 agent
  - **崩潰的判斷不靠時間**：正常結束前容器先告知 agent，沒告知就斷線即崩潰（作業系統在行程結束時關閉其 socket），agent 立即處理；卡住而未崩潰屬 watchdog（§8）
  - 協定：unix socket 上一行一個 JSON 訊息（解析用 yaml-cpp）。容器連上後回報持有的 URI（路徑、片段、參數型別），agent 把暫存層的變動推給持有該 URI 的容器；多個客戶端時後寫覆蓋，每次變動推給所有連線中的客戶端
  - 每個框只疊上它連線期間被 set 的暫存（框連上時回報已套用的值，agent 依此記錄、重啟後亦可重建）：後來才啟動的框不因別人 commit / discard 而套用它啟動時沒有的暫存，與「啟動只讀 YAML」一致
  - agent 啟動後先關閉繼承來的所有檔案描述子（3 以上）：它由忙碌行程（如 `fw_container`）的執行緒啟動且長期存在，繼承到的 pipe / socket 會讓另一端一直等不到結束
  - **與 `ros2 launch` 的分工**（M4 S8 定案）：行程的重啟不由 agent 執行，而由 `fw_container` 外層（§5「行程框監看」）執行：外層是 launch 的子行程，內層崩潰時 launch 看到的行程不變，Ctrl-C / SIGTERM 照常經外層轉送。agent 只觀察：內層斷線且未道別即記錄為崩潰（供 `fw status` / 編輯器查詢）；外層與重啟不依賴 agent
- **權限**（M6 定案）：沒有網路連接埠，只有本人可讀寫的 unix socket；不需要 token。遠端經 VS Code Remote
- **圖一致性**：容器回報執行中的圖描述檔 hash，與編輯器開啟的版本不同時提示
- **不支援執行中改圖**：新增、移除 block 或改連線需重啟該行程框；參數可熱更新
- **不影響即時性**：控制請求在容器內獨立的低優先執行緒處理；統計在有編輯器訂閱時每秒推送一次
- **多客戶端**：同時修改同一參數時後寫覆蓋，並通知其他已連線的客戶端

### 4.12 transport

- 每個外部協定一個 adapter（ROS 2 msg、gRPC/protobuf、WebSocket/JSON），方向為對外送出；接收既有 ROS topic 見 §4.7 的 ROS 輸入模板
- ROS 2 對外送出：`FW_REGISTER_ROS_OUTPUT(name, INPUTS(("odom", Odometry, trigger)))`（埠照一般輸入埠寫出 `trigger`），topic、`stamp`、QoS 逐埠在圖上設定（同 ROS 輸入；durability 可設 transient_local，如 `/map`）。送出路徑同跨框：在遞送該訊息的執行緒上序列化並 publish（上游處理函式返回後的 worker，或跨框 / ROS 接收的執行緒），本身沒有佇列，埠上設定佇列或 `MAX_WAIT` 為載入錯誤
- `stamp: envelope`（§4.3「時間戳記」）不修改共享的不可變資料，依型別：
  - TypeAdapter 型別（`fw::Image`）：本來就要轉成 ROS 型別，直接寫在轉出的物件上，無額外成本
  - `header` 位置固定的 `.msg`（`header` 之前的最上層欄位皆為固定大小，由 rosidl introspection 判斷；`header` 是第一個欄位時必然成立，`sensor_msgs` / `geometry_msgs` / `nav_msgs` 皆是）：第一次送出時以該訊息的複本分別寫入兩個不同的特殊 stamp 並序列化，比對兩者找出 stamp 所在的 8 bytes 與 byte 順序（不假設 RMW 的編碼方式），之後每筆序列化後直接覆寫這 8 bytes。兩份結果長度不同、或差異不是正好一段連續的 8 bytes 時判定探測失敗
  - 其他（含探測失敗）：每筆複製一份、寫入 stamp 後再序列化
  - 信封時間戳記為負或超出 `int32` 秒數時該筆計入 failed
- 前期以 `.msg` 為來源；後期以 IDL 自動產生欄位一致的對外轉換程式（§4.5）
- 僅語意不同的映射（座標系、單位換算）需手寫
- 在圖上為最外圈的特殊 block
- **TF 輸出**：`FW_REGISTER_TF_OUTPUT(name, INPUTS(("odom", TransformStamped, trigger), ...))`，固定埠，Nav2 等以 TF 取得位姿的下游直接使用
  - 型別為 `geometry_msgs/TransformStamped`（本身帶 parent / child frame，可跨框），也接受 `tf2_msgs/TFMessage`
  - static 標在**埠**上（圖上逐埠 `static`）而不是連線上：每個輸入埠只有一條上游，兩者等價，連線因此不必帶只有 `tf_out` 用到的屬性
  - TransformStamped 預設 `stamp: envelope`；TFMessage 沒有頂層 header，只能 `message`
  - `/tf_static`：保留每個 child frame 最新的 static transform，每次重送完整集合（transient_local、depth 1，同 tf2_ros 的 StaticTransformBroadcaster），否則晚加入的訂閱者只收到最後一筆
  - `/tf`：reliable、depth 100（tf2 預設）；同一框內所有 `tf_out` 共用一個 `/tf` publisher

### 4.13 behavior block（行為樹子系統）

> 狀態：設計定案（2026-11-10），尚未實作。節點語意以 BehaviorTree.CPP v4 為準；本節引用的 v4 行為是憑記憶整理，實作前須對照其原始碼確認一次（§8）

內建的 `fw/Gate`、`Switch`（§4.6）不適合把狀態機拉到 block 層。behavior block 是一種特殊 block：對外和一般 block 一樣有輸入輸出、可放進大圖；內部用行為樹把**專為行為樹註冊的 algorithm**（以下稱 BT algorithm）串成子系統。原則是盡量符合 BT.CPP 的語意，只在它與資料驅動模型衝突的地方另訂規則。

#### 兩種 algorithm 在編譯期分開

| 原版 | fw 寫法 | 處理函式被呼叫的時機 | 可回傳 |
|---|---|---|---|
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START(&fn), ON_RUNNING(&fn), ON_HALTED(&fn))` | 從 IDLE 被 tick 時呼叫 start；RUNNING 中被 tick 時呼叫 running；被 halt 時呼叫 halted | SUCCESS、FAILURE、RUNNING（halted 回傳 `void`） |
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |

- 處理函式回傳 `fw::bt::Status`，不綁成員 enum。IDLE 與 SKIPPED 由框架設定，節點不能回傳；回傳不允許的狀態（如 Condition 回傳 RUNNING）視為 FAILURE 並計入錯誤統計
- **輸入一律 `latest`**，寫成 `trigger` / `sync` 為編譯期錯誤。`USES`、`EMITS`、`RESOURCES`、參數埠、`fw::Context&` 照一般 algorithm 的寫法；`ON_HALTED` 可 `EMITS`（如送出停止指令）
- BT algorithm 只能放進樹，一般 algorithm 只能放在大圖，兩者混用為載入錯誤；manifest 註明種類，palette 依此分開
- **in-out 埠** `fw::InOut<T>`（對應 BT.CPP 的 `BidirectionalPort`，只限 BT algorithm）：讀改寫同一個 blackboard 鍵，直接在原處修改。該值仍被別人持有時（`Msg` 參考計數大於 1，例如已送出或被 tap），框架先複製一份再交給處理函式
- 首版只做上面三種。`ThreadedAction` 先不做：長時間的計算放在大圖的資料流 block，樹用 StatefulAction 當 client（start 送出請求、running 檢查結果輸入是否到了、halted 送出取消），比照 Nav2 的 action client。BT action 宣告 `CALLS` 也先不做

```cpp
class MoveTo {
 public:
  fw::bt::Status start(const Pose& goal, const Pose& pose, Cmd& cmd);
  fw::bt::Status running(const Pose& goal, const Pose& pose, fw::Optional<Cmd>& cmd);
  void halted(Cmd& cmd);  // send a stop command
};
FW_REGISTER_BT_ACTION_CLASS(MoveTo,
  INPUTS((goal, Pose, latest), (pose, Pose, latest)),
  OUTPUTS((cmd, Cmd)),
  ON_START(&MoveTo::start, USES(goal, pose), EMITS(cmd)),
  ON_RUNNING(&MoveTo::running, USES(goal, pose), EMITS(cmd)),
  ON_HALTED(&MoveTo::halted, EMITS(cmd)));
```

#### 沒有值的輸入

- 宣告為 `fw::Optional` 的輸入由節點自己處理（同 BT.CPP 的 `getInput()` 回傳 `Expected`）
- 宣告為 `const T&` 等於宣告「這個輸入一定要有」：tick 時該鍵沒有值，框架不呼叫處理函式、直接判 FAILURE，計入 `missing_input` 統計
- `fw::Optional` 輸出沒設值：不寫入該鍵、不送出，不影響回傳的狀態

#### 節點種類

| 類別 | 首版內建 |
|---|---|
| Control | `Sequence`、`SequenceWithMemory`、`ReactiveSequence`、`Fallback`、`ReactiveFallback`、`Parallel`、`ParallelAll`、`IfThenElse`、`WhileDoElse`、`Switch2`～`Switch6` |
| Decorator | `Inverter`、`ForceSuccess`、`ForceFailure`、`Repeat`、`RetryUntilSuccessful`、`KeepRunningUntilFailure`、`Timeout`、`Delay`、`RunOnce`、`Precondition`、`SkipUnlessUpdated`、`WaitValueUpdate`、`SubTree` |
| Leaf | BT algorithm；內建 `AlwaysSuccess`、`AlwaysFailure`、`Sleep`、`SetBlackboard` |

- 不做：`Script`、`ScriptCondition`、節點上的 pre / post condition（`_skipIf`、`_onSuccess` 等），因為它們是一套小語言，要另訂語法與型別檢查
- halt 照原版：父節點不再需要 RUNNING 中的子節點時（reactive 節點的條件改變、`Timeout` 到期、`Parallel` 已有結果、整棵樹停止）遞迴 halt。被 halt 的 StatefulAction 不再呼叫 running，改呼叫一次 halted，然後回到 IDLE
- **型別化的鍵與 enum**：`Switch` 的 case 與 `SetBlackboard` 的值是常值，載入時轉成鍵的型別。enum 以 `FW_ENUM(slam::TrackState, NOT_INITIALIZED, OK, RECENTLY_LOST, LOST)` 提供名稱對照表，case 寫的名稱不存在為載入錯誤

#### 對外埠與 tick

對外埠在樹檔的 `inputs:` / `outputs:` 宣告。**對外埠的名稱就是 blackboard 的鍵名**，不另外做對應。

| 對外輸入 | 到達時 |
|---|---|
| `latest` | 只更新鍵，不 tick |
| `trigger` | 更新鍵，然後 tick 一次；每筆一次 tick、依到達順序，不合併 |
| `sync` 組 | 配對成功時一次更新整組的鍵，然後 tick 一次；未配對的資料照 §4.3 的規則略過 |

- **tick 的來源**：trigger 埠、sync 組、選用的 `tick: { period: t }`（只用在本來就以時間為主的樹，如定期監控），以及框架計時器（`Delay`、`Sleep`、`Timeout` 到期時補一次 tick，對應 BT.CPP 的 `emitWakeUpSignal`）。完全沒有 tick 來源是載入錯誤
- **沒有 `tickWhileRunning` 式的輪詢**：fw 是資料驅動，判斷「完成了沒」需要的資料應該接成 trigger，資料一來就 tick，running 自然被呼叫。root 停在 RUNNING、又沒有資料進來，和一般 block 等不到資料是同一回事，要逾時就照 BT 的做法套 `Timeout`。統計顯示 root 已 RUNNING 多久
- 高頻 trigger（如 100 Hz 的 `pose`）會讓樹以同樣的頻率 tick，閒置時也一樣。任務式的樹要在樹裡自己擋住重跑（例如 root 下放 `SkipUnlessUpdated(goal)`），框架不替你判斷
- **tick 一次只跑一個**：所有來源進同一個佇列依序執行，每次都從 root 開始。behavior block 對排程器而言是不可重入的 block，一次 tick 是一個工作；阻塞偵測以整個 tick 計時
- **trigger 埠的佇列必須明寫**（`queue:`，同 plugin 寫入埠的規則，§4.8），沒寫是載入錯誤。溢出時每次 activate 警示一次並轉 degraded，附丟棄次數與提示：「tick 處理不及；只需要最新值時改用 latest 埠加 `tick: period`」。這條規則只用在 behavior block
- **對外輸出**：leaf 寫入一個對應對外輸出的鍵時，在該 leaf 返回後立刻送出（同一般處理函式的 `EMITS`）
- **時間戳記**（§4.3）：leaf 的輸出繼承觸發這次 tick 的那筆資料的時間戳記；sync 用第一個宣告的 sync 埠；`period` 與計時器觸發的 tick 用當下的 ROS 時鐘
- **條件判斷用資料的時間，不用時鐘**：例如「遺失超過 5 秒」比較的是這一幀的 `Msg<T>::stamp()` 與記在鍵裡的時間。這樣重播與 `lossless` 下的行為才和現場一致
- **root 完成之後**：照原版，root 回傳 SUCCESS 或 FAILURE 後整棵樹回到 IDLE，下次 tick 從頭開始，不另設 stop / hold 模式。內建對外輸出 `status`（`fw_msgs/msg/BtStatus`：結果與 tick 序號）只在 root 完成時送出一筆，RUNNING 不送；可以不接

#### blackboard

- 每個 behavior block 實例一份 blackboard。鍵只存最新值（`Msg<T>`，不複製），沒有佇列
- **型別**：共用同一個鍵的 leaf 埠、對外埠必須同型別，載入時檢查（BT.CPP v4 建樹時也做同樣的檢查）
- **內部鍵**：跨 tick 保留的狀態（如 `track_state`、`last_frame`）在樹檔的 `blackboard:` 段宣告型別與初值，例如 `track_state: { type: slam/TrackState, init: NOT_INITIALIZED }`。沒宣告的鍵由第一個寫入它的埠推出型別，初值是「沒有值」
- **remap 與常值**：埠的值寫成 `"{key}"` 是接到鍵，其他寫法是常值（同原版），沿用 `init:` 的 YAML 轉換，載入時檢查型別，轉換失敗為載入錯誤
- 宣告為 `const T&` 的輸入沒接鍵、沒填常值、也沒有 `INIT`：每次 tick 都一定 FAILURE，載入錯誤
- 多個 leaf 寫入同一個鍵是允許的，後寫的覆蓋先寫的

#### 共享資源

樹檔在 `resources:` 宣告 behavior block 的資源埠（名稱與型別），大圖上照一般資源接線（§4.4）。leaf 的 `RESOURCES` 依名稱接到這些資源埠，讀或寫由 leaf 的宣告決定。

| 策略 | 一個 tick 內 |
|---|---|
| `versioned` | **tick 開始時固定一個版本**：框架持有已發布版本的 `shared_ptr`，tick 結束才放開，tick 內所有讀它的 leaf 看到同一版。不複製任何資料，與單一處理函式現在的作法相同（§4.4「`versioned` 實作規則」），只是持有的時間從一次呼叫拉長到一次 tick；期間被新版本取代的 tile 由參考計數留到 tick 結束，計入 `retained` |
| `versioned` 的寫入 | leaf 照一般寫入者取得最新版本的 COW 副本，返回時發布。**同一個 tick 讀得到自己的寫入**：發布後，這個 tick 固定的版本改成剛發布的那版，後面的 leaf 看得到修改（也會看到其他寫入者在這之前發布的內容） |
| `writer_pref` | 排程器在分派 tick 時，依樹內所有 leaf 對該資源的存取（有任何寫入即為寫）一次取鎖，tick 結束才放。tick 中途不能等鎖（等鎖不占 worker 的規則，§4.4），所以不是逐 leaf 取鎖；代價是整個 tick 擋住寫入者，文件建議改用 `versioned` |

#### 檔案與在大圖上的寫法

- 樹檔放在 `graphs/trees/<name>.tree.yaml`，大圖上以 `tree:` 引入，和 `algorithm:` 一樣是一個 block：`nav: { tree: trees/nav.tree.yaml }`。同一個樹檔用兩次就是兩個實例，各有自己的 blackboard
- 樹內所有 leaf 都在 behavior block 所在的行程框執行
- 樹檔格式同圖檔：YAML、頂層 `version: 1`、不認得的鍵為載入錯誤並標出行列號，版面另存 `.layout.json`
- 每個節點有實例名稱，樹內唯一（預設 `MoveTo`、`MoveTo_2`，可改名），統計與 tap 依此命名，匯入匯出時對應 XML 的 `name` 屬性
- `SubTree` 引用另一個樹檔，埠來自該樹檔的對外介面；樹檔之間的引用有循環為載入錯誤

```yaml
version: 1
inputs:
  goal: { type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  pose: { type: geometry_msgs/PoseStamped, mode: trigger, queue: { depth: 1, policy: drop_oldest } }
outputs:
  cmd:  { type: geometry_msgs/Twist }
blackboard:
  attempts: { type: fw/int32, init: 0 }
tick: { period: 100ms }          # optional
root:
  Sequence:
    - SkipUnlessUpdated: { entry: goal, child: { MoveTo: { goal: "{goal}", pose: "{pose}", cmd: "{cmd}" } } }
```

上例的鍵名是示意，正式寫法實作時定，並補進附錄 B。

**與 BT.CPP XML 互通（盡量做到，不強求）**：

| 項目 | 匯入（XML → fw） | 匯出（fw → XML） |
|---|---|---|
| 樹的結構、Control / Decorator 及其參數（如 `num_attempts`、`msec`） | 一對一 | 一對一 |
| leaf 的 ID 與埠的 remap（`goal="{goal}"`） | ID 對到同名的 BT algorithm，埠名照用 | algorithm 名稱即 ID |
| 常值（`distance="1.5"`） | 載入時依埠的型別轉換 | 原樣輸出 |
| `SubTree` 及其 remap | 每個 `<BehaviorTree>` 存成一個樹檔 | 一個樹檔一個 `<BehaviorTree>` |
| 找不到同名 algorithm 的 leaf | 保留成佔位節點並標示錯誤，可用 `fw scaffold` 產生骨架 | — |
| `Script`、pre / post condition | 不支援，匯入時列出 | — |
| 對外埠、`tick`、`queue`、`blackboard:` 的型別 | 需要使用者補上 | 丟棄，並列出沒有匯出的資訊 |

#### 編輯器

- 大圖上是一般 block 的外觀；雙擊打開 `graphs/trees/xxx.tree.yaml`，在新的 editor 分頁編輯，操作與大圖一致（palette 拖入、右鍵選單、undo）
- **兩個分頁，同一份樹**：

  | | 控制分頁 | 資料分頁 |
  |---|---|---|
  | 顯示 | 父子結構，自動排版（由上往下；子節點順序即畫面順序，只能拖動插入或調換，不能自由擺放） | leaf、blackboard 鍵、對外埠之間的資料流 |
  | 編輯 | 新增或刪除節點、調換順序、Control / Decorator 的參數 | 埠的 remap（接線）、新增或改名鍵、常值 |
  | 執行中 | 每個節點的狀態（SUCCESS / FAILURE / RUNNING / IDLE，類似 Groot） | 每個鍵的目前值與更新次數、leaf 的統計（沿用大圖的連線數字） |

- 兩個分頁的選取與刪除同步，undo 共用一條歷史
- **節點只在控制分頁新增**（leaf 一定要有父節點）；palette 只出現在控制分頁，只列 BT algorithm 與內建節點
- **資料分頁裡鍵是節點**：接線是「寫入的埠 → 鍵 → 讀取的埠」，不是埠對埠，因為多個 leaf 可以寫同一個鍵，而且鍵本身會被 decorator 參考（如 `SkipUnlessUpdated(entry: goal)`）。對外埠是特殊標示的鍵。從埠拖到空白處會建立以該埠命名的鍵並接上；拖到既有的鍵上即接線，接上時檢查型別；沒接線的輸入埠在屬性面板填常值。版面照大圖的排版規則，存在 `.layout.json`
- `SubTree` 在資料分頁裡像一個 leaf；在控制分頁雙擊它就打開那個樹檔

#### 可觀測性與生命週期

- 每個 leaf 有一般 block 的統計與 tap，名稱為 `<behavior block>/<節點實例名稱>`；blackboard 的鍵可以 tap，寫法同資源 tap（§4.10）
- 行為樹特有的統計：每個節點的狀態與各狀態次數、`missing_input`、不允許的回傳狀態次數、root 目前 RUNNING 多久、trigger 佇列的丟棄次數
- **activate**：整棵樹為 IDLE；blackboard 清空後套用 `INIT` 與 `blackboard:` 的 `init`
- **deactivate**：對整棵樹 halt（RUNNING 中的節點收到 `ON_HALTED`），然後清空 blackboard。這和一般 block 在 deactivate 時保留 latest 值（§5）不同，重新 activate 等於重新初始化

#### 範例：ORB-SLAM3 的 Tracking

前提：Atlas 是 COW 型別（`FW_COW_TYPE`）、資源設為 `versioned`。改寫 Atlas 的評估與步驟見 `fw/docs/orbslam3_atlas_cow.md`。教學（`fw/docs/orbslam3_tutorial.md`）目前的 Atlas 仍是 `writer_pref`，等 behavior block 實作後再一起改。

原版 `Tracking::Track()`（`src/Tracking.cc:1794` 起）以 `mState` 在 NOT_INITIALIZED / OK / RECENTLY_LOST / LOST 之間切換，整段持有 `mMutexMapUpdate`。stereo-inertial 模式下，RECENTLY_LOST 不做重新定位，只用 `PredictStateIMU()` 推估再試 `TrackLocalMap()`，最多 5 秒；LOST 時地圖少於 10 個 keyframe 就重置目前的地圖，否則在 Atlas 開新地圖。

```text
Sequence (root)                                      ← tick once per matched frame + preint pair
├─ Fallback
│  ├─ Inverter ─ Condition NeedsMapRestart           ← imu_bad, stamp going backwards, gap > 1 s
│  └─ Action    RestartMap                           ← writes atlas: reset the active map or create a new one
└─ Switch4 (variable: {track_state})
   ├─ NOT_INITIALIZED → Action StereoInitialization  ← writes atlas: first keyframe; track_state = OK
   ├─ OK →
   │   Fallback
   │   ├─ Sequence
   │   │  ├─ Fallback
   │   │  │  ├─ Sequence [Condition HasVelocity, Action TrackWithMotionModel]
   │   │  │  └─ Action TrackReferenceKeyFrame
   │   │  ├─ Action TrackLocalMap
   │   │  └─ Action FinishFrame                       ← velocity, NeedNewKeyFrame → new_kf, last_frame, pose
   │   └─ Action MarkLost                            ← > 10 KF: RECENTLY_LOST and lost_since, else LOST
   ├─ RECENTLY_LOST →
   │   Fallback
   │   ├─ Sequence [Condition LostFor(< 5s), PredictStateIMU, TrackLocalMap, FinishFrame,
   │   │            SetBlackboard(track_state = OK)]
   │   └─ SetBlackboard(track_state = LOST)
   └─ LOST → Action RestartMap
```

- **對外介面**：sync 組 `frame` + `preint`；latest 的 `vocab`、`cam`、`lm_done`、`imu_bad`；資源 `atlas`（versioned）。輸出 `pose`、`state`、`new_kf`。和教學的 `Tracking` block 埠相同，大圖上可直接替換
- **內部鍵**：`track_state`（`FW_ENUM`，初值 NOT_INITIALIZED）、`last_frame`、`velocity`、`lost_since`、`ref_kf`；`current`（這一幀的位姿與配對）以 `fw::InOut` 在 `TrackWithMotionModel` → `TrackLocalMap` → `FinishFrame` 之間傳遞，不複製
- **用到的規則**：每個 tick 固定一個 Atlas 版本，`TrackWithMotionModel` 找到的 map point 到 `TrackLocalMap` 時一定還在；`StereoInitialization`、`RestartMap` 直接寫 Atlas，同一個 tick 後面的 leaf 看得到；`LostFor` 比較 `frame` 的 stamp 與 `lost_since`
- **效果**：「先試 motion model，不行再試 reference keyframe，再不行就判定遺失」成為看得見的 Fallback；每個 leaf 有自己的統計與 tap；之後加 localization-only 模式只要多一個 latest 輸入和一個 `IfThenElse` 分支
- **限制**：`Track()` 本質上是跨幀的狀態機，BT 擅長的是同一幀內依序嘗試、失敗就退回。狀態轉移仍由 leaf 寫 `track_state`（如 `MarkLost`），`Switch` 只讓分派看得見
- 同樣適合改成行為樹的還有 LocalMapping 的 IMU 初始化階段（約 2 s、5 s、15 s 的三次 visual-inertial BA）與 LoopClosing 的分支（同一張地圖的迴路 / 不同地圖的合併）。ORB 抽取、雙目匹配、預積分、local BA、`map_export` 是連續的資料流，留在大圖

---

## 5. 橫切關注點

- **生命週期**：每個行程框（`fw_container`）為 ROS 2 Lifecycle Node（configure → activate → deactivate → shutdown），統一處理參數載入失敗、感測器斷線；框內 block 經描述子收到對應回呼
- **生命週期語意**：
  - **deactivate 是正常停止，已進框的資料完整處理**：停止 driver、計時器與 `ros_service_in` 接收新請求 → 整個行程框排空（§4.3「資料的狀態」）→ 呼叫 `ON_DEACTIVATE`。停止源頭（含等待進行中的外部送入）、driver join 與排空合計受行程框 `stop_timeout` 限制（預設 5 s）；含長時間處理函式（全域 BA、最終優化）的行程框應自行調大
  - deactivate → activate：佇列已在排空時處理完；block 內部狀態與 `latest` 值保留，跨框的 latest 於 activate 時重新取得上游最後一筆（§4.3）；排空後仍被提供者持有的 `Responder` 失效（其呼叫者已收到逾時），activate 後不會收到舊呼叫的回應
    - 文件說明：保留的狀態可能已過時（如 ESKF 的上一筆時間、追蹤中的目標）；對時間敏感的演算法應宣告 `ON_ACTIVATE` 自行重置
  - **activate 順序**：filesystem 資料來源中已有初值者（「保證初值」的來源必定有，`state://` 有檔案時也有）先送出所有初值，再啟動 driver 執行緒與 `PERIOD` / `ON_PERIOD` 計時；block 第一次執行時這些值必定已到位
  - cleanup → configure（**乾淨重啟**）：框架銷毀所有 block 實例、共享資源、佇列與 `latest` 值，join 所有 driver 執行緒後重新建立，保證不殘留前一次的狀態
  - 同一行程內無法保證乾淨的情況，改為重啟整個行程（由 `fw_container` 外層重新啟動內層，見下方「行程框監看」）：停止源頭（含等待進行中的外部送入）、driver join 與排空未在 `stop_timeout` 內完成（執行緒無法強制終止；這是唯一會丟失已進框資料的停止方式，屬異常。tap 未錄完而丟棄的是觀測紀錄，不算已進框資料，也不會因此重啟，§4.10），或 block 宣告 `OPTIONS(RESTART_PROCESS)`（使用了無法由框架清除的全域 / static 狀態）
- **行程框崩潰**（段錯誤、被系統終止）：`fw_container` 外層監看內層，處理方式由圖描述檔逐框設定，預設只回報、不自動重啟；要自動重啟時，由使用者明確設計退避與上限：

  ```yaml
  boxes:
    vo:     { on_crash: report }                                         # 預設：回報 error，不重啟
    fusion: { on_crash: restart, restart_backoff: 2s, max_restarts: 3, restart_window: 10m }
  ```

  - 重啟走乾淨啟動流程（configure → activate），不保留崩潰前的狀態；需要接續的狀態由演算法寫入 `state://`（§4.8）
  - 超過上限即停止重啟並回報 error；其他行程框不受影響，收到它資料的 trigger 埠若設了 `input_timeout`，逾時即轉為 degraded
  - `mode: job` 下任一行程框崩潰且不再重啟時，整個 job 以失敗結束（非零結束碼），不會無限等待它的 EOS
  - **行程框監看**（M4 S8 定案，X1–X6）：
    - `fw_container` 分兩層：外層不初始化 ROS，以 fork + exec 執行同一支程式的內層（`--child`），轉送 SIGINT / SIGTERM，依 `on_crash` 重啟內層，並以內層的結束碼結束。外層被 SIGKILL 時內層一併結束：兩者以 socketpair 相連，內層讀到斷線即照 SIGTERM 正常停止（實作時決定：兩平台同一機制，不用 Linux 的 `PR_SET_PDEATHSIG`）
    - **崩潰**：內層被訊號終止，或以 0 / 1 / 3 / 4 以外的碼結束。結束碼 1（載入、啟動錯誤）不重啟（重啟也會再錯）
    - `on_crash: restart`：每次重啟前等固定的 `restart_backoff`（必填，不做指數退避）；`restart_window` 內超過 `max_restarts` 次即停止重啟，外層以結束碼 5 結束（寫入 `FW_LAUNCH_STATUS`，`fw launch` 與 job 模式因此看得出失敗）。實作時決定：`on_crash: report` 的崩潰同樣以結束碼 5 結束；退避中收到停止訊號即不再重啟，結束碼 5
    - 重啟後回到崩潰前最後一個穩定狀態（unconfigured / inactive / active，內層每次轉換後經 pipe 告知外層），由外層要求內層走到該狀態；`--autostart` 只影響第一次啟動
    - 結束碼 3（`stop_timeout` 內停不下來）：整體停止（收到 SIGINT / SIGTERM）時不重啟、照常結束；外部經 Lifecycle 要求的 deactivate 時一律重啟並回到 inactive，不受 `on_crash` 與上限影響（屬 §5 生命週期語意，不是崩潰處理）。文件說明：此時 deactivate 原本保留的 block 狀態不會保留
    - `RESTART_PROCESS`：含宣告它的 block 的框收到 cleanup 時內層以結束碼 3 結束，外層重啟後停在 unconfigured，外部再照常 configure。文件說明：重啟期間 Lifecycle service 短暫消失
- **block 健康狀態**：每個 block 有 `ok / degraded / error` 狀態，來源為框架自動偵測（各來源見下方「依來源記錄」與「自動偵測」）與 block 主動回報（`ctx.report(degraded, "imu timeout")`）。框架不猜測，出錯時的處理由圖描述檔逐 block 設定：

  ```yaml
  imu:      { driver: imu, on_error: restart, restart_backoff: 2s }  # 重新執行 run()
  tracking: { algorithm: tracking, on_error: stop_box }              # 整框轉入 error
  export:   { algorithm: map_export, on_error: report }              # 只回報（預設）
  fusion:   { algorithm: ekf, input_timeout: { imu: 50ms } }         # 50 ms 沒有 IMU 即 degraded
  ```

  - **依來源記錄**，block 的狀態為各來源中最差者，每個來源只清除自己：`report`（`ctx.report`）、`exceptions`、`driver`、`lifecycle`、`input`（`input_timeout`）、`ros`（QoS 不相容、`zero_stamp`、外部 service 未就緒）。統計列出狀態與每個非 ok 的來源及訊息；狀態改變時寫一次日誌
  - **自動偵測**：
    - 處理函式拋出例外 → degraded（「上個統計視窗內 N 次例外，最後一次：…」），一個完整統計視窗沒有例外即恢復。框架不設例外次數門檻（那是替使用者猜）：認為某種例外代表 block 已壞時，由使用者捕捉後 `ctx.report(error)`（文件說明）
    - driver 未呼叫 `ctx.eos()` 即返回 `run()` 或拋出例外 → error
    - `ON_DEACTIVATE` / `ON_CLEANUP` 拋出例外 → error（下次 `ON_CONFIGURE` 成功後恢復）
    - `input_timeout`（逐埠，只能設在 trigger / sync 埠）：activate 起、每筆資料到達時重新計時，超過即 degraded，資料到達即恢復；用 ROS 時鐘（重播暫停或放慢時不誤報）。該埠收到 EOS 或 block 已結束後停止計時，已逾時的 `input` 來源隨之清除（上游正常結束不是異常）
    - deadline 仍為後期項目（§8）
  - **對外**：行程框把健康狀態發布到 ROS 標準的 `/diagnostics`（`diagnostic_msgs/DiagnosticArray`，每個 block 一筆，ok / degraded / error 對應 OK / WARN / ERROR，附各非 ok 來源），狀態改變時立即發布、平時每秒一次；`rqt_robot_monitor` 等工具可直接顯示
  - **`on_error`** 在 block 進入 error 時觸發（degraded 不觸發）：
    - `report`（預設）：只回報
    - `stop_box`：整框自行 deactivate（正常停止、排空），停在 inactive、框的健康狀態為 error，`fw_container` 不結束（可由 Lifecycle 狀態與統計看出原因，外部可再啟用）；`mode: job` 以非零結束碼結束。stop 是處理已知問題的正常流程，與崩潰（`on_crash`）分開
    - `restart`：必須同時設 `restart_backoff`（載入錯誤，框架不替使用者決定等待時間）；選填 `max_restarts`、`restart_window`（同 `on_crash`；未設則不設上限，每次之間有退避），超過上限即停止重啟並維持 error。只在框 active 時進行
      - driver：退避後由新的 driver 執行緒重新執行 `run()`；deactivate 時取消（停止源頭）
      - algorithm：block 不再領取新工作（資料照常排隊）→ 退避 → 等目前的處理函式與其輸出結束（R4）→ 在 worker 上依序呼叫舊實例 `ON_DEACTIVATE`、`ON_CLEANUP`（例外只記錄）、解構，建構新實例、`ON_CONFIGURE`、`ON_ACTIVATE`（失敗算一次失敗的重啟，退避後再試）→ 清除舊實例的 `report` / `exceptions` / `lifecycle` 來源、恢復領取。重啟期間與處理函式互斥（佔住 block）。從決定重啟到完成計入「進行中的工作」，排空與 `lossless` 會等它
      - 保留：輸入佇列、latest 值、統計（另計 `restarts` 與 `restart_time`）、`fw::parallel_for` 的池；尚未被取走的請求留給新實例。舊實例持有的 `Responder` 解構時為 abandoned；舊實例發出的呼叫以實例世代辨識，其回應照常結算狀態與 `MAX_INFLIGHT`，但不交給新實例，計入 `orphaned`（回應佇列中舊世代的項目一併清除並計入）
      - deactivate 時尚在退避的重啟立即執行（跳過剩餘退避，排空由新實例處理；退避是為了避免執行中反覆空轉，停止時不需要）。重啟失敗而沒有實例時資料不被領取，依排空的「其餘受阻資料」丟棄並計數
      - 等目前的處理函式超過 `stop_timeout` 仍未結束即放棄這次重啟、之後不再嘗試、維持 error，提示只能重啟整個行程（`fw_container` 外層，§5）；卡住的處理函式若最後返回，block 以舊實例繼續
      - 恢復時佇列中項目的可執行起點重設為恢復當下，跨處理函式阻塞偵測不會把重啟時間算成被其他處理函式阻擋（等待時間統計因此不含重啟時間，文件說明）；重啟時不做 configure 時的執行緒偵測（其他 block 同時在執行，差值無法歸屬），由執行中的整體檢查涵蓋
      - 載入錯誤：宣告 `RESTART_PROCESS` 的 block（行程內重建不乾淨；cleanup 時整個行程重啟，見「行程框監看」）與 ROS 邊界 block（沒有實例）設 `restart`
- **可觀測性**：內部資料經輸出埠的 tap 可錄製為 mcap，形成「錄製 → 重播 → 除錯」閉環（重現輸入資料，不保證確定性）
- **執行統計**：計數器與直方圖以 atomic 更新（寫入在排程器既有的 block 鎖內，不另加鎖），讀取統計不取排程器的鎖，控制通道讀取不會延後排程；預設佇列會丟資料，統計讓丟棄不再無聲無息。內容：
  - 每個輸入埠：收到筆數、佇列溢出、排空丟棄；**等待時間**（可執行 → 開始執行，實際時間，即排程器造成的延遲）與**受阻時間**（到達 → 可執行，只計等過 latest 的資料），兩者分開
  - 每個輸出埠：送出筆數、**資料年齡**（送出時的 ROS 時鐘 − 信封時間戳記），包含框架之前的感測器與 driver 延遲；只在實際時間且時鐘與時間戳記同步時有意義，時間戳記被演算法覆寫、`Msg<T>` 轉送、`PERIOD` 輸出時意義不同（文件說明）；時間戳記晚於 ROS 時鐘時另計次數，不計入年齡；`lossless` 重播時不計（M3）
  - 每個處理函式：呼叫次數、例外次數、執行時間、合併與排空丟棄的 `PERIOD` 觸發
  - 每個 `CALLS` 埠：送出筆數、各種回應結果的次數、遲到的回應；每個 `SERVES` 埠：逾時後才輪到、未執行的請求
  - 跨框：每個跨框輸出的送出筆數、序列化失敗次數、序列化時間與序列化大小（總量、最大值）；每條跨框連線的收到筆數、傳輸遺失（序號缺口）、依原因的拒收（`not_active` 即 deactivate 期間拒收、`type_mismatch`）、反序列化失敗次數
  - 延遲以固定大小的對數直方圖統計平均、p95、最大值（解析度約 12%，記憶體固定）；樣本少於 20 筆時 p95 即最大值，顯示時附樣本數
  - **框架主動丟棄的資料一律依原因計入**：佇列溢出、sync 未配對、排空時的受阻資料、遲到的回應、逾時後才輪到的請求。編輯器將其標示於連線與 block 上
- **拆分粒度指引**（說明文件）：緊耦合的估測器（如 FAST-LIVO2 的 ESIKF，每幀共用完整狀態與地圖）做成單一 block，地圖為私有狀態；只在能帶來並行、重用、可觀測性或行程隔離時才拆分。**例外：高頻輸出與慢速計算不可放在同一 block**（如 IMU 傳播與 40 ms 的滑動視窗優化），否則高頻輸出被不重入擋住；拆成兩個 block，傳播端以 `latest` 讀取最新狀態。框架會以跨處理函式阻塞偵測（§4.3）提示。範例專案比文件更有說服力，以 ORB-SLAM3、LeGO-LOAM、FAST-LIVO2 範本示範
- **發布形式**：框架以 **installed package** 發布（例如 `.deb`，安裝至 `/opt/fw`，提供 arm64 與 amd64 兩種架構），使用者看不到也不需要框架原始碼。內容包含 header、函式庫、CMake config（`find_package(fw)`）、`fw` CLI（`new` / `manifest` / `editor` / `launch` / `params` / `data`）、`fw_container` 執行檔、內建 block 與 filesystem plugin。使用者專案以 `fw new <name>` 產生骨架，專案內不含任何框架檔案
  - **安裝內容**（M3）：套件 `fw-humble`（版本同 `project(fw VERSION)`，架構隨建置機器），全部裝在 `/opt/fw`：`bin/fw`、`bin/fw_container`、`lib/`（`libfw_core` 等，RPATH 指向 `/opt/fw/lib`）、`include/fw/`、`share/fw/cmake/`（`find_package(fw)` 匯入 `fw::core` / `fw::ros` / `fw::tf` / `fw::image` / `fw::fw`（CLI）並提供 `fw_add_blocks()`）、內建 block（以 ament index `fw_blocks` 登記，manifest 於打包時產生）、`fw_msgs`（跨框信封與 EOS 狀態，同一前綴）與 `setup.bash`。不寫入 `/opt/ros`，移除套件後 `/opt/fw` 不留檔案
  - **環境**：`source /opt/ros/humble/setup.bash && source /opt/fw/setup.bash`，再 source 專案的 `install/setup.bash`。`setup.bash` 只在前面加上 `PATH`、`LD_LIBRARY_PATH`、`AMENT_PREFIX_PATH`、`CMAKE_PREFIX_PATH`（與 `fw_msgs` 的 Python 路徑），重複 source 不重複加入；`ROS_DISTRO` 不是 `humble` 時報錯。同一內容另裝為 `local_setup.bash`（colcon 依 `AMENT_PREFIX_PATH` 找各前綴的 `local_setup.*`）
  - **相依**：`ros-humble-ros-base` 與 `dpkg-shlibdeps` 由 ELF 推出的系統函式庫套件。以 `cmake --install` 安裝至暫存目錄後由 `dpkg-deb` 打包（`docker/package.sh`）；arm64 / amd64 各在該架構的 `fw-dev:humble` 中建置
  - **驗收**（`docker/accept.sh`）：乾淨的 `ros:humble-ros-base` 容器（無框架原始碼）→ `apt install` 套件 → `fw new demo` → colcon 建置 → `fw check` 兩張範例圖 → `fw launch` 服務範例（以背景工作啟動，SIGINT 被 shell 忽略的情況下送 SIGINT，30 秒內結束、結束碼 0）與 job 範例（自行結束，結束碼 0）→ `apt remove` 後 `/opt/fw` 不留執行檔
  - **連結**：ament 的 `<pkg>_LIBRARIES` 會重複列出同一批型別支援函式庫，GNU ld 因此連結數分鐘；框架與 `fw_add_blocks()` 連結前先去除重複（不影響執行效能）
- **`fw new <name> [--path <dir>]`**：在 `<dir>/<name>`（預設目前資料夾）產生 ament_cmake package：`package.xml`（相依 `fw`）、`CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）、`.gitignore`、範例 driver `drivers/example_count/`（數到 20 後 `eos()`）與 `drivers/example_pulse/`（每 500 ms 一筆直到停止）、範例 algorithm `algorithms/example/`（`ExamplePrint`，`ON_EOS` 印出筆數）、`graphs/example.graph.yaml`（service）與 `graphs/example_job.graph.yaml`（job），以及空的 `types/`、`params/`、`config/`、`bags/`；M6 起另有 `.devcontainer/`（§4.9）。名稱須為合法 ROS package 名稱；目標資料夾存在且不是空的時不寫入任何檔案（結束碼 1）
- **專案結構**（使用者不指定任何路徑，只依下列規則放置；不另設專案設定檔）：
  - 專案是一個 ament_cmake package，由 `fw new <name>` 產生 `package.xml` 與 `CMakeLists.txt`（`find_package(fw)` + `fw_add_blocks()`）
  - 程式碼放在固定資料夾，`fw_add_blocks()` 不帶參數自動收集，新增檔案不需改 CMake；其他資料夾不收集：`drivers/<name>/`（資料夾名稱即 driver 名稱）、`algorithms/`（子資料夾自由，block 名稱來自註冊巨集）、`types/`、`params/`、`filesystem/plugins/`
  - 資料 URI 前綴對應固定資料夾（前綴即資料夾名稱，§4.8：`config://` → `config/`、`bags://` → `bags/`）；大型資料放在其他磁碟時以 symlink 放進對應資料夾，框架不提供路徑設定（M4 確認）
  - 圖描述檔放在 `graphs/`，副檔名 `*.graph.yaml`。**執行時的專案根目錄**＝從圖描述檔往上找到的第一個 `package.xml` 所在資料夾；資料 URI 相對它解析，參數存檔（§4.8）寫回的也是這裡的 YAML，不是 install 目錄的複本。`fw_container` 啟動時依圖的位置自行推出，launch 檔不另外記錄
  - 以 colcon 建置，執行前 source `install/setup.bash`（ROS 標準流程）
  - **block 函式庫的定位**：`fw_add_blocks()` 建出 `.so` 並安裝至 `lib/<pkg>/`、產生該 package 的 manifest（`share/<pkg>/fw_manifest.json`）、在 ament index 登記資源類型 `fw_blocks`。`fw_container` 從 ament index 找出所有登記的 package，依 manifest 只載入圖中用到的 block 所在的 `.so`（載入時檢查作用於整張圖）。找不到 block 時報錯並列出搜尋過的 package；同名 block 出現在兩個 package 時報錯；`dlopen` 後該 `.so` 未註冊 manifest 所列的 block（manifest 過期）時報錯並提示重新建置
  - block 可來自其他 fw package（同 workspace 或 underlay），block 名稱須全域唯一
  - 部署：把專案資料夾放到機器上（如 git clone）→ 建置 → source → `fw launch`，不需修改任何路徑
- **`fw` CLI**：單一 C++ 執行檔，功能為子命令（`manifest` 需 `dlopen` block，`launch` 與 `fw_container` 共用圖解析器與載入時檢查）。M3 實作 `manifest`、`check`、`launch`、`new`；`params`、`data` 隨 M4；`scaffold` 隨 M6（§4.9）；不提供 `fw editor`（編輯器是 VS Code extension，§4.9）
- **`fw_container`**：`fw_container --graph <file> --box <name> [--autostart]`。讀圖並推出專案根目錄 → 依 ament index 與 manifest 載入全圖用到的 `.so` → 整張圖的載入時檢查（錯誤即以結束碼 1 離開）→ 建立 LifecycleNode（依 `use_sim_time`）→ MultiThreadedExecutor（每個 subscription / service 各一個 callback group；executor 的執行緒由 `fw_container` 自己建立（沿用 MultiThreadedExecutor 的 `run`），全部建好才 configure，建好的時點是確定的、不靠逾時或計數；否則同時建立的執行緒會被 configure 時偵測算到 block 頭上）。SIGINT / SIGTERM 時 deactivate → cleanup → shutdown，結束碼 0；deactivate 超過 `stop_timeout` 時結束碼 3（需重啟整個行程，§5 生命週期）。M4 S8 起分為外層（監看、重啟、轉送訊號）與內層（`--child`，實際的行程框），`on_crash` 停止重啟時結束碼 5（§5「行程框監看」）
- **`fw manifest`**（不帶參數）：依 `AMENT_PREFIX_PATH` 合併所有登記 `fw_blocks` 的 package，輸出 `{"fw_manifest": 1, "packages": [...]}`；同名 block 出現在兩個 package 時結束碼 1
- **`fw launch` 的停止**：`ros2 launch` 是 `fw launch` 的子行程（自己的行程群組），`fw launch` 收到 SIGINT / SIGTERM 時轉送給它；啟動它時把 SIGINT / SIGTERM 恢復為預設處理（shell 的背景工作、`nohup` 等繼承「忽略 SIGINT」，Python 的 `ros2 launch` 繼承後會忽略轉送的停止）
- **`fw check <graph>`**：只做解析與整張圖的載入時檢查，不啟動；供 CI 與 `fw launch` 產生前使用。`fw check --json <graph>`（M6）輸出結構化診斷、可由 stdin 讀內容，供編輯器使用（§4.9）
- **行程框優先權**（`priority`）：
  - `nice: n`（-20–19，負值需權限）：一般排程中多分 CPU，仍會被其他程式中斷
  - `realtime: n`（SCHED_FIFO，1–99）：執行緒可執行時立即搶占所有一般程式，只有更高優先權的即時執行緒與硬體中斷能插隊（軟即時）；與 `nice` 擇一。選填 `cpus: [..]`（綁定核心，搭配開機參數 `isolcpus`，系統設定由文件說明）、`lock_memory: true`（`mlockall`，避免換頁）
  - 套用於 worker、driver、計時器與 executor 執行緒（executor 在已設定的執行緒上啟動，其執行緒繼承）；`fw::parallel_for` 池與 block 自開的執行緒自動繼承。tap、統計、控制通道與 DDS 內部執行緒維持一般排程
  - 沒有權限（無 `CAP_SYS_NICE` 或 rtprio 限額）時為載入錯誤，訊息說明開啟方式（`limits.conf` 的 `rtprio`、Docker 的 `--cap-add SYS_NICE --ulimit rtprio=99`）；不默默降級。macOS 不支援 `realtime`、`cpus`、`lock_memory`（載入錯誤），`nice` 可用
  - 框架不保證延遲上限（硬即時）：需 PREEMPT_RT 核心、處理路徑不配置記憶體、支援優先權繼承的鎖，與 DDS 延遲無關於框架；文件說明
  - **框架內 worker 不等待一般執行緒**：tap 佇列無鎖（§4.10）；閒置計數（靜止判定、tap 佇列）以 atomic 計數，歸零的一方不取鎖即通知，等待端以 2 ms 短逾時重新檢查補償漏接的通知；健康狀態由框內執行緒寫入（彼此互斥），統計讀取不取鎖（不可變快照，無讀取者時才釋放舊快照）。其餘共用的鎖只在生命週期轉換時取用
  - **框架改不了的影響**（文件說明；都不影響結果正確性，只影響延遲，或在 CPU 被占滿時影響其他執行緒）：
    - DDS：即時 worker 送出（跨框、ROS 輸出）時與 DDS 內部執行緒（一般排程）共用 DDS 的鎖，送出可能延遲。即時執行緒占滿 CPU 時，同一行程的 DDS 接收、tap、控制通道執行緒拿不到 CPU：外部輸入晚到，best_effort 連線可能丟資料（計入傳輸遺失），tap 佇列滿而丟棄（計數），統計推送延遲。建議以 `cpus` 把框綁在部分核心、留核心給其他執行緒；即時處理函式不可忙等。Linux 預設保留 5% CPU 給一般執行緒（RT throttling），關閉它時忙等的即時執行緒可能卡住整台機器。DDS 執行緒的優先權依 RMW 設定（Cyclone DDS 可設定；Humble 的 Fast DDS 2.6 不支援）
    - 日誌：寫日誌取 rcutils 的鎖並寫到 stdout。框架的警示同一件事只寫一次、之後計數；使用者在即時處理函式中頻繁寫日誌會造成延遲
    - 記憶體配置：malloc 內部的鎖、大塊配置時的 mmap 會造成延遲抖動；`lock_memory` 只避免換頁，不避免配置本身（硬即時待辦，§8）
- **`fw launch <graph> [-o <file>]`**：先做與 `fw check` 相同的檢查（有錯誤即停，不產生檔案），在圖旁產生 `<name>.launch.py`（`-o` 可指定位置），再以 `ros2 launch` 執行：作為子行程（在自己的行程群組，終端機的 Ctrl-C 由 `fw launch` 轉送一次），每個框結束時把結束碼寫入 `fw launch` 指定的檔案（`FW_LAUNCH_STATUS`），`fw launch` 以其中最大的結束碼結束（全部為 0 時為 0；`ros2 launch` 本身恆為 0，job 失敗時外層因此看得出來）。產生的檔案也可直接 `ros2 launch`（§4.9 正式部署）：各框的結束碼只見於 log，部署時的狀態由 `fw_agent` 掌握（M4）
  - 每個行程框一個 `ExecuteProcess`：`fw_container --graph <圖> --box <框> --autostart --graph-sha256 <雜湊>`。`fw_container` 由 PATH 找、圖以相對 launch 檔的路徑表示，不含絕對路徑，隨專案搬移仍可用
  - 停止等待依各框 `stop_timeout` 加餘裕設定（`ros2 launch` 預設 5 s 後即送 SIGTERM，會打斷正常的排空）；不設 respawn（崩潰重啟由 `fw_container` 外層，§5）；一個框結束時其他框照常執行（job 模式的整體結束隨 EOS）
  - `fw_container` 比對 `--graph-sha256` 與目前的圖，不一致時結束碼 1 並提示重新執行 `fw launch`（避免改圖後沿用舊 launch 檔、新框沒有啟動卻無提示）；直接執行 `fw_container` 不帶此參數時不比對
  - 檔頭註明由哪個圖產生、不要手改、重新產生的指令
- **M4 之前的啟動**：`fw_container --autostart` 啟動後自行 configure → activate，產生的 launch 檔預設開啟；M4 S8 起 launch 檔仍沿用 `--autostart`（重啟後的狀態由外層恢復，§5「行程框監看」）；編輯器啟動整張圖見 §4.9。外部程式仍可經 Lifecycle 標準 service 啟用 / 停用（§4.11）
- **ABI**：採**固定工具鏈**，綁定 ROS 2 發行版的官方平台（目前為 Humble → Ubuntu 22.04 + GCC 11，arm64 與 amd64 各自建置；ABI 版本號含架構），不做 C ABI 邊界。描述子帶 ABI 版本號，`fw_container` 載入時版本不符即拒絕並明確報錯
- **第三方函式庫整合原則**：函式庫的行為違反框架設計（自帶參數儲存、自行決定檔案路徑、自開未宣告的執行緒、阻塞式等待外部資料等）且可以修改時（設定旗標、初始化參數、少量修改），**在 block 包裝層改掉**，不只靠文件提醒。例：RTAB-Map 以 `rtabmap_.init(params_, db.path(), /*loadDatabaseParameters=*/false)` 初始化。無法修改的才以文件說明，並在範本中示範
- **行程切分原則**：大資料、緊密串接、共用 `Shared` 資源的放同行程；控制與安全相關獨立行程並提高優先權；實驗性演算法隔離

---

## 6. 里程碑

### M1：描述子與執行期融合容器（已結案 2026-11-02，程式碼於 `fw/`；含審查後的修正：阻塞偵測記憶體固定、`push` 與生命週期同步、延遲統計）
- [x] `FW_REGISTER_ALGORITHM` 巨集，從函式簽名推導埠型別，產生描述子並寫入 registry
- [x] `fw_container`：依子圖描述串接 block，框架排程器實作 `trigger` / `latest` / `PERIOD`
- [x] 輸入埠佇列策略、`STREAM(n)` 輸出埠與自動深度、跨埠到達順序 FIFO、預設不重入（範圍為所有處理函式，`FW_REENTRANT` 例外）、`fw::Optional<T>` 輸出
- [x] 多個資料處理函式的 `ON` 分派與 `USES` / `EMITS`（逐處理函式的 latest 無值判定、取鎖範圍）、`ON_PERIOD`、`ON_EOS` 與生命週期回呼宣告、`Msg<T>` 轉送輸出與 `stamp()`、`latest` 埠的 `fw::Optional<Msg<T>>`
- [x] `Msg<T>` 信封時間戳記與自動繼承；信封結構保留擴充空間（供日後 batch 等資訊使用，不破壞 ABI）
- [x] 輸出於返回後送出、`latest` 無值規則（`INIT`、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`）
- [x] 環的靜態檢查 R1、R2（錯誤）與 R5（警示）於 `fw_container` 載入時執行，以處理函式為單位；R4 為執行期行為（輸出於返回後送出）。R3 隨 sync 於 M5，R6 隨 EOS 於 M3（M1 以拒絕 sync 埠的方式暫時排除 R3）
- [x] 排程器單一呼叫點、例外捕捉
- [x] 主動式 driver 介面（`DriverContext`、`emit`）
- [x] 描述子 ABI 版本檢查
- [x] 型別 ID 與 `FW_REGISTER_TYPE`
- [x] 執行統計計數器（丟棄次數、執行時間、延遲）與跨處理函式阻塞偵測（`MAX_WAIT`）
- [x] 驗證三種簽名（`const T&` / `Msg<T>` / `T`）的所有權與零複製語意
- [x] 行程框 LifecycleNode 與 block 生命週期回呼；deactivate 排空、cleanup 與乾淨重啟（含 `stop_timeout` 逾時處理）
- [x] 範例：假 driver → 兩個 algorithm，於單一容器內執行

### M2：型別與 ROS 2 邊界
- [x] `.msg` 作為 IDL（型別 ID 自動取得）；`fw::Image` 的 TypeAdapter（`cv_bridge`）；點雲以 `sensor_msgs/PointCloud2` 為主要型別，不需轉接
- [x] 跨行程框連線轉為 ROS 2 pub/sub，兩個 `fw_container` 互通；QoS 由連線宣告推導
- [x] `Container::push` 改回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端依原因計入統計（`not_active` 即「deactivate 期間拒收」）
- [x] 輸出埠的 tap 與 mcap 錄製（`publish_time` 存信封時間戳記、tap 佇列計入閒置、`set_tap`）；行程內型別的 `VIEW` 檢視與不可 tap 時的原因說明
- [x] block 內部執行緒：`THREADS` 宣告與圖上覆寫、`ctx.threads()`、`fw::parallel_for`、預算檢查、configure 時偵測與執行中的整體檢查
- [x] 行程內型別判定（無 `.msg` 形式即行程內型別）
- [x] 跨框信封 `fw_msgs/msg/Envelope`（信封時間戳記、序號與傳輸遺失統計、內容型別、CDR 內容）；行程內型別不可跨框的載入檢查
- [x] 呼叫連線（`CALLS` / `SERVES`、`fw::Reply`、`fw::Responder`、逾時與 `MAX_INFLIGHT`、排空時的處理）與處理函式的 `fw::Context&`（`call` / `report` / `threads`）；EOS 規則隨 M3
- [x] ROS 邊界 block：`FW_REGISTER_ROS_INPUT` / `FW_REGISTER_ROS_OUTPUT`（`stamp` 設定、QoS 與不相容警示）、`tf_in` / `tf_buffer` / `tf_out`、`ros_service_in` / `ros_service_out`

### M3：manifest、圖描述檔與 launch

實作順序：S1 manifest → S2 圖描述檔解析與 `fw_container` 主程式 → S3 launch 產生器 → S4 健康狀態與 `on_error` → S5 EOS 與 job 模式 → S6 模擬時間的 `PERIOD` → S7 mcap driver → S8 打包與 `fw new`

- [x] registry → `fw manifest` 輸出 JSON；建置時自動輸出（`fw_add_blocks()`，描述子帶原始碼位置，ABI 4）
- [x] 圖描述檔格式定案與解析（附錄 B）、`fw check`、合併的 `fw manifest`、`fw_container` 主程式（依 manifest 載入、callback group、`--autostart`）、行程框 `priority`、tap 佇列無鎖化、閒置計數與健康狀態讀取不取鎖
- [x] 圖描述檔 → ROS 2 launch 檔產生器（`fw launch`：每框一個 `fw_container`、依 `stop_timeout` 的停止等待、圖的 SHA-256 比對）
- [x] `FW_REGISTER_MCAP_DRIVER` 固定埠模板（mcap 函式庫）、即時 / `lossless` 播放模式（強制模擬時間）、依 bag 記錄時間合併送出、發布 `/clock`；fw tap channel 以 `publish_time` 為信封時間戳記、自動解開 fw 信封 channel；M4 前的播放參數讀取器；`lossless` 不計資料年齡
- [x] `PERIOD` 依 ROS 時鐘排程（`/clock` 喚醒）、模擬時間跳躍時的跳過 / `catchup`（排定時間為時間戳記）、向後跳躍重新起算、收不到 `/clock` 的警示
- [x] `ctx.eos()`、EOS 傳遞（以輸出埠為單位）、`ON_EOS`、`mode: job / service`（結束碼、launch）、`eos_timeout`、R6 等待圖檢查；跨框 EOS 控制 topic；R6（EOS 判定只看 trigger / sync 連線）；呼叫連線的 EOS 規則（呼叫者等自己的呼叫都收到回應才 `ON_EOS`，提供者等所有呼叫者 EOS 且 `Responder` 都已回應）
- [x] block 健康狀態（依來源記錄、例外、driver 結束、生命週期例外、`input_timeout`、`/diagnostics`）與 `on_error: report / restart / stop_box`（driver 與 algorithm 的重啟）
- [x] installed package 打包（`.deb`，arm64 / amd64，`docker/package.sh`）與 `fw new` 專案骨架；乾淨環境驗收（`docker/accept.sh`，兩種架構皆通過）

### M4：filesystem 與共享狀態

實作順序：S1 URI、plugin 介面、`config://` 參數來源、`FW_PARAMS` 與 schema 驗證、保證初值 → S2 熱更新 → S3 `fw_agent` 核心、暫存層、YAML 寫回、`fw params` → S4 `fw::Shared<T>` 與排程器取鎖 → S5 `versioned` / `fw::TiledMap` / COW 型別（快照） → S6 寫入埠（`out://`、`state://`、`fw::WriteFile<T>`）→ S7 `fw::File` 與 `data://`、`fw data` → S8 `fw_agent` 重啟行程、run id → S9 disk–RAM 工作集（G1–G9）、資源 tap（T1–T8）

- [x] URI 定址與 plugin 介面（註冊巨集 + manifest，不用 pluginlib）：`FW_REGISTER_FS_PLUGIN`、`PluginContext`、URI 連線展開為框內節點、`uri:port`、前綴即資料夾、manifest 與套件索引的前綴對應（S1）
- [x] 內建 YAML 參數 plugin `config://`（以輸出埠送出參數，每個行程框各一份實例；片段、載入時解碼並列出所有錯誤）、driver 的 `PARAMS(T)` / `ctx.params<T>()`、參數埠未接時的 `DEFAULT`、生命週期回呼的保證初值檢查；mcap 播放參數改走參數埠（S1）
- [x] `fw_agent` 核心：unix socket、專案檔案唯一寫入者；由需要它的程式確保在跑（容器、`fw params`），不放進 launch 檔；閒置結束、崩潰（未道別即斷線）記錄（S3）
- [x] 行程重啟（`RESTART_PROCESS`、driver 執行緒無法收回時）由 `fw_container` 外層執行；行程框崩潰監看與 `on_crash: report / restart`（退避、上限、結束碼 5、回到崩潰前狀態）；agent 記錄崩潰（S8，X1–X6）
- [x] 信封與 Flow 加上行程的 run id（跨框 EOS 以 (run id, 序號) 比對，補上送出端重啟後「新一輪結束序號剛好等於舊的已見序號」的缺口，§4.3）；mcap 中舊格式信封 channel 的相容讀取（S8，X7–X8）
- [x] ROS 層 `fw_container` + `fw params` 端到端測試（S8，X9；`tests/check_fw_supervise.py`）
- [x] 熱更新與參數 schema 驗證：每框一條監看執行緒（Linux inotify 監看資料夾、`IN_CLOSE_WRITE` / `IN_MOVED_TO`；macOS 輪詢），同檔案解析一次、只送自己片段的變更，失敗保留舊值並轉 degraded，使用者 plugin 的 `ON_FILE_CHANGED`（S2）
- [x] `FW_PARAMS`：欄位、群組、`PERSIST` 宣告與 schema（manifest 的 `params`）；`PERSIST` 的存檔行為隨 S3 的暫存層（S1）
- [x] 參數暫存層、`.fw/pending/` 落地、批次 commit、衝突偵測、`.fw/history/` 備份（S3；演算法提案埠隨 S6）
- [x] `fw params set / diff / commit / discard`（S3）
- [x] 保留註解與格式的 YAML 寫回（寫後重新解析比對，不符即不寫）（S3）
- [x] 快照：`fw::TiledMap<Key, Tile, Hash>`（持久化 hash trie、token copy-on-write、`for_each_changed`）、`FW_COW_TYPE` 與成員編譯期檢查、registry / manifest 的 COW 標示（S5）
- [x] `fw::Shared<T>`：資源埠、排程器分派時取鎖（取不到即延後、不占 worker）、全取或不取、FIFO 等待名單、版本事件埠、寫入者先於讀取者結束、統計（S4；`versioned` 隨 S5，`store:` 隨 S7）
- [x] 鎖策略 `versioned`（讀取者固定版本不等待、寫入者 COW 副本與發布、例外不發布）、留住的 tile 統計與 `max_retained_tiles` 警示（S5）
- [x] `writer_pref`、非阻塞讀取（S4）
- [x] 資源 tap：`taps` 的 `resource` / `period`、tap 執行緒取樣（`versioned` 固定版本、`writer_pref` 經 FIFO 取讀鎖，COW 型別鎖內複製）、沒變不取樣、結束時補取、`set_resource_tap`（S9，T1–T8）
- [x] disk–RAM 工作集：`fw::WorkingSet` / `fw::WorkingSetLoader`、plugin 的 `PARAMS(T)` 與 URI 接 URI 的參數連線、`ctx.keep()`、`ONE_INSTANCE`（S9，G1–G9）
- [x] 資料檔寫入埠：plugin 寫入埠與寫入執行緒、連線上的 `queue` 覆寫、通用 `out://`（`.mcap` / `.yaml`、`.partial`、`{start}` / `{box}`）、`state://`（CDR）、EOS 時寫完才結束、單一寫入者（實際路徑）、統計、`tap_record` 取代 `tap_dir`、演算法參數提案埠（S6）
- [x] `fw::File` 檔案資源與 `data://` plugin（`create_if_missing`、`backup_on_open` 保留 N 份與 clean / after_crash 標示、`after_crash`、驗證函式、`copy_on_open`、資料夾）、靜態獨占檢查、生命週期回呼的資源參數；`fw data backups / restore`；資源 `store:`（S7，F1–F13 定案；`fw::Mmap<T>` 延後）
- [x] 寫入 plugin 的 `SERVES` 寫入確認（`fw::WriteFile<T>`）（S6）

### M5：內建演算法與同步
設計於 2026-11-05 定案（Y1–Y9、Z1–Z7），步驟：S1 配對與 `ON_SYNC`、R3 → S2 `SYNC_TIMEOUT` 與排空 / EOS → S3 泛型埠與路由 block → S4 基本運算、`fw/Compare`。
- [x] S1：`sync` 觸發策略、配對器（Approximate、Exact、`SYNC_SLOP`）、`ON_SYNC`（含 `MAX_WAIT`）、就緒組佇列、統計；R3（sync 埠不可在環上，含 latest 連線與呼叫連線，`SYNC_TIMEOUT` 的 `EMITS` 也算邊）的載入檢查
- [x] S2：`SYNC_TIMEOUT` 逾時處理函式；排空第 2 步 a（交給 `SYNC_TIMEOUT`）；EOS 收尾
- [x] S3：`fw/Gate`、`Switch`、`Select`、`Merge`（泛型埠、型別擦除、`init:`）
- [x] S4：基本運算、`fw/Compare`（`op:`）

### M6：圖形編輯器與 fw_agent（已結案 2026-11-06；自動測試碰不到的項目在試用中確認，清單見 `fw/editor/test/manual/README.md`）
實作順序：S1 agent 不阻塞輸出、結構化診斷、`fw check --json` → S2 容器控制通道 → S3 extension 骨架（先驗證 webview 內的 React Flow，再做 `CustomTextEditor`、Problems 面板）→ S4 block 面板、拖拉、拉線、版面 → S5 行程框與規則標示 → S6（S6a agent 連線與啟停 → S6b 即時統計與 tap → S6c 崩潰紀錄 → S6d 參數面板 → S6e 替換、匯出、骨架）→ S7 基底映像、`.devcontainer`、`.vsix`、驗收。

- [x] `fw_agent` 不阻塞輸出（每客戶端發送緩衝、`checked` 非同步；S1）
- [x] 結構化診斷（`Diagnostic`）、`fw check --json`（S1）
- [x] job 的跨框起跑與結束時確認（`connect_timeout`，修正 `fw_job` 偶發卡住，§4.3）
- [x] 容器控制通道：統計訂閱與推送、tap 開關、健康狀態、圖描述檔 hash、`FW_LAUNCH_PID`（S2）
- [x] VS Code extension 骨架：React Flow 在 webview CSP 下可用（不需 `unsafe-inline`）、`CustomTextEditor`、Problems 面板（S3）
- [x] 讀 manifest、面板、拖拉 block、拉線、型別比對、刪除與改名、資源與 URI、版面檔（S4）
- [x] VS Code extension：整張圖啟停（S6a）
- [x] 行程框、跨框成本標示、共享資源與行程內型別規則檢查（S5）
- [x] 環的規則檢查與標示、環上可能丟資料的連線警示、`STREAM` 輸出接到深度 1 的警示、呼叫連線規則與逾時鏈、資料檔單一寫入者、CPU 預算顯示（S5）
- [x] 匯出圖描述檔與 launch 檔、產生 block 骨架（S6e）
- [x] 替換 block（埠相容檢查）（S6e）
- [x] 未儲存的參數變更面板（依群組勾選、批次寫回）（S6d）
- [x] 崩潰紀錄查詢（S6c）：agent 保留有上限的最近崩潰紀錄，訂閱回覆附上，視窗重載後仍查得到（目前只有即時的 `box_down`）
- [x] 即時統計與 tap 開關（S6b）
- [x] 真實端對端測試：Linux 映像內的 VS Code，真的 `fw launch`、統計、tap、崩潰、停止
- [x] `.devcontainer` 範本與基底映像（`fw new`）、`.vsix` 打包與驗收（S7）

### M7：transport 與編譯期融合
- [ ] 內部型別 IDL 與程式碼產生（視需要）
- [ ] ROS 2 對外 adapter、gRPC、WebSocket adapter
- [ ] `fw freeze` 編譯期融合

### M8：behavior block（§4.13；設計定案 2026-11-10，未開始）
- [ ] 對照 BehaviorTree.CPP v4 原始碼確認 §4.13 引用的節點語意（halt 的順序、`Switch` / `SkipUnlessUpdated` / `WaitValueUpdate` 的細節）
- [ ] 註冊巨集（`FW_REGISTER_BT_*`、`ON_TICK` / `ON_START` / `ON_RUNNING` / `ON_HALTED`）、`fw::bt::Status`、`fw::InOut<T>`、`FW_ENUM`
- [ ] 樹的執行器：內建節點、blackboard、tick 佇列與計時器、對外埠轉接、`status` 輸出、資源的每 tick 版本固定
- [ ] 樹檔解析與載入時檢查（附錄 C）；大圖的 `tree:` block
- [ ] 編輯器：控制 / 資料兩個分頁、節點狀態顯示
- [ ] BT.CPP XML 匯入匯出
- [ ] ORB-SLAM3 的 Tracking 改寫（需先完成 `fw/docs/orbslam3_atlas_cow.md`）

### TODO：effector（致動器）
- [ ] 獨立的 effector 型別（馬達、機械手臂、雲台等），可接收命令輸入並回送回授；driver 維持只有輸出

### TODO：編輯器的參數修改表單
- [ ] 依 manifest 的 `FW_PARAMS` schema 在編輯器產生參數表單（§4.8）；M6 只有未儲存變更面板，改值用 `fw params set`

### TODO：GPU 資源預算
- [ ] 比照 `THREADS`，block 可宣告 GPU 使用（裝置、記憶體上限、stream 數）；行程框載入時檢查總量，超出時警示

### TODO：多機
- [ ] 行程框指定 `host:`，各機分別啟動所屬行程框（M6 起 agent 不開行程，啟動方式隨多機設計再定）

### TODO：批次處理（事後加入成本低，不影響既有 API）
- [ ] `fw::Stream<T>&` 輸出：一次呼叫輸出多筆，返回後依序送出，每筆繼承時間戳記
- [ ] 信封 `batch{id, index, count}`：由 `Stream` 產生，經一進一出的 block 自動繼承；跨框時由 fw 信封攜帶（`fw_msgs/msg/Envelope` 加欄位）
- [ ] 內建 `Collect` block：收齊同一 batch 的 count 筆後輸出；需有逾時或錯誤傳遞，避免資料遺失時永久等待

---

## 7. 風險與對策

| 風險 | 影響 | 對策 |
|---|---|---|
| 自有排程器需自行維護 | 開發與除錯成本增加 | M1 即以實測驗證；執行統計協助定位問題 |
| 框內連線不可被 ROS 工具觀察 | 除錯不便 | tap 機制可選擇發佈至 ROS 2 或錄製 mcap |
| 跨行程仍需序列化 | 大資料跨行程延遲高 | 行程切分原則；後期評估支援共享記憶體的 RMW（rmw_zenoh、iceoryx 系列） |
| `fw::Shared<T>` 鎖爭用 | 長時間演算法拖慢其他存取者 | 屬使用者責任，框架不阻擋；區域鎖介面；`versioned` 或非阻塞讀取保護即時讀取端；優先使用快照 |
| 排程不保證確定性 | 重播結果可能不完全一致 | 非目標：實際運行本身就不是確定性的，重播用於重現輸入資料，不保證逐訊息一致 |
| rclcpp 額外開銷 | 跨框的高頻連線不適合 | 高頻路徑放同一行程框，必要時用編譯期融合 |
| Humble 於 2027-05 EOL | 之後無安全更新 | 遷移成本主要在 CMake、套件版本、少量 rclcpp / rosbag2 API；ROS 依賴集中在邊界層與 mcap driver，控制遷移範圍 |
| 常見 C++ YAML 函式庫寫回時遺失註解 | 使用者的設定檔格式被破壞 | 寫回時只修改對應 key 的文字；M4 先驗證可行性 |
| C++ ABI 相容性 | 使用者端崩潰難除錯 | 固定工具鏈；描述子 ABI 版本檢查，不符即明確報錯 |
| 巨集與模板推導複雜 | 錯誤訊息難讀 | 以 `static_assert` 提供清楚錯誤；保持巨集表面簡單 |

---

## 8. 待決事項

- [ ] arm64 具體板子（Jetson / RK3588）與對應的壓力測試計畫
- [ ] RMW 選擇（發行版已定為 Humble）
- [x] 圖描述檔格式與版本管理：YAML，頂層必填 `version: 1`（M3 定案，附錄 B）
- [x] 編輯器技術選型：VS Code extension + React Flow（M6 定案，§4.9）
- [ ] 基底映像的 registry 與 extension 上架方式（預計供內部團隊使用，是否對外未定）
- [ ] 後期是否自訂 IDL（自訂、FlatBuffers 或持續沿用 `.msg`）
- [ ] `fw::Shared<T>` 區域鎖介面的設計
- [ ] 錯誤處理後期項目：watchdog、deadline
- [ ] 硬即時：PREEMPT_RT 核心實測（併入 arm64 板子的壓力測試）、處理路徑不配置記憶體、支援優先權繼承的鎖
- [ ] 是否需要 Python 撰寫 algorithm 的支援
- [ ] **（TODO，待討論後實作）編輯器內的資料可視化**：tap 已能錄製 / 發布（§4.10），但在 VS Code 內看不到內容。方向是結合 Foxglove，盡量重用其官方套件，在 extension 內另開一個 webview 顯示圖表或其他面板；原則是「能 tap 的就要能看」。待討論：重用哪些套件（授權、是否能脫離 Foxglove app 單獨嵌入）、資料來源（即時 `publish` 的 topic 或錄下的 `.mcap`）、webview 與 extension host 之間怎麼傳資料（沿用 §4.9 不開網路埠的原則）、型別解碼（`ros2msg` schema 已寫入 mcap）
- [x] behavior block（行為樹子系統）：設計定案於 §4.13（2026-11-10），實作排在 M8（§6）
- [ ] behavior block 後續：`ThreadedAction`、BT action 宣告 `CALLS`、`Script` 系列是否要做
- [x] Atlas 改成 COW 的風險 1（計算期間地圖已變）與風險 3（暫存欄位搬錯不易察覺）：對策定案於 `fw/docs/orbslam3_atlas_cow.md` 第 7 節（2026-11-10）

---

## 附錄 A：註冊 API 速查

**註冊巨集**

| 巨集 | 用途 | 章節 |
|---|---|---|
| `FW_REGISTER_ALGORITHM(fn, ...)` | 純函式 block | §4.1 |
| `FW_REGISTER_ALGORITHM_CLASS(Cls, ...)` | 有狀態 block（`operator()` 或 `ON` 指定的成員函式） | §4.1 |
| `FW_REGISTER_DRIVER(run, PARAMS(T), OUTPUTS(...))` | 主動式 driver | §4.7 |
| `FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...))` | mcap 重播固定埠模板 | §4.7 |
| `FW_REGISTER_ROS_INPUT(name, OUTPUTS(...))` / `FW_REGISTER_ROS_OUTPUT(name, INPUTS(...))` | 既有 ROS topic 固定埠模板（接收 / 送出） | §4.7 §4.12 |
| `FW_REGISTER_TF_OUTPUT(name, INPUTS(...))` | TF 輸出固定埠模板 | §4.12 |
| `FW_REGISTER_ROS_SERVICE_IN(name, SrvType [, &on_error])` / `FW_REGISTER_ROS_SERVICE_OUT(name, SrvType)` | ROS service 接入呼叫連線 | §4.7 |
| `FW_COW_TYPE(T, 成員...)` | 宣告 COW 型別：依宣告順序列出全部成員，成員只能是 `fw::TiledMap`、COW 型別或 trivially copyable（編譯期檢查） | §4.4 |
| `FW_REGISTER_TYPE(T, "pkg/Name" [, RosMsg \| VIEW(RosMsg, &fn)])` | 非 `.msg` 型別的穩定型別 ID；第三個參數宣告其 `.msg` 形式（需 `rclcpp::TypeAdapter<T, RosMsg>` 特化），或供 tap 使用的單向檢視 | §4.5 §4.10 |
| `FW_PARAMS(T, GROUP(...), FIELD(...), ...)` | 參數結構（同時給型別 ID；用於全域命名空間） | §4.8 |
| `FW_REGISTER_FS_PLUGIN(Cls, PREFIX("x"), OUTPUTS(...), ON_CONFIGURE(&Cls::fn), ...)` | filesystem plugin（`x://` → `<專案根目錄>/x/`）；回呼為 `void fn(fw::PluginContext&)` | §4.8 |
| `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ...)` | 行為樹的 action（SyncAction 用 `ON_TICK`；StatefulAction 用 `ON_START` / `ON_RUNNING` / `ON_HALTED`），只能放進樹（設計定案，未實作） | §4.13 |
| `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ...)` | 行為樹的 condition，只能回傳 SUCCESS / FAILURE（設計定案，未實作） | §4.13 |
| `FW_ENUM(T, 名稱...)` | enum 的名稱對照表，供樹檔的 `Switch` case、`SetBlackboard` 與 `init` 以名稱寫常值（設計定案，未實作） | §4.13 |

**註冊巨集內的子句**

| 子句 | 意義 | 章節 |
|---|---|---|
| `INPUTS((name, T, trigger / latest / sync, ...))` | 輸入埠 | §4.3 |
| `OUTPUTS((name, T [, STREAM(n)] [, GUARANTEED]))` | 輸出埠；`STREAM(n)` 逐筆資料流；`GUARANTEED`（只限 plugin）configure 完成時必定有值 | §4.3 §4.8 |
| `PARAMS(T)` | driver 的參數埠 `params`（latest，`T` 為 `FW_PARAMS` 結構）；algorithm 以型別為 `FW_PARAMS` 結構的 latest 輸入接收參數 | §4.7 §4.8 |
| `PREFIX("x")` | plugin 的 URI 前綴（即資料夾名稱；小寫字母、數字、`_`，`bags` 為內建） | §4.8 |
| `ONE_INSTANCE` / plugin 的 `PARAMS(T)` | plugin 全系統一份（依實際路徑）/ plugin 的參數埠 `params` | §4.8 |
| `ON((name, T, trigger), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | trigger 埠的處理函式 | §4.1 |
| `ON_SYNC(((name, T), ...), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | 一組 sync 埠的處理函式 | §4.1 §4.3 |
| `USES(name, ...)` / `EMITS(name, ...)` | 處理函式用到的 latest 埠、資源、呼叫埠 / 可能送出的輸出 | §4.1 |
| `ON_EOS(&Cls::fn [, USES] [, EMITS])`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP(&Cls::fn [, USES(資源)])` | 生命週期回呼 | §4.1 §5 |
| `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])` / `PERIOD(t [, catchup])` | 定時處理函式 / 只有定時觸發的 block | §4.1 §4.3 |
| `SYNC_TIMEOUT(t, &Cls::fn [, USES] [, EMITS])` | `sync` 逾時處理函式 | §4.3 |
| `ON_TICK(&Cls::fn [, USES] [, EMITS])`、`ON_START` / `ON_RUNNING(&Cls::fn [, USES] [, EMITS])`、`ON_HALTED(&Cls::fn [, EMITS])` | BT algorithm 的處理函式；輸入只能是 `latest`（未實作） | §4.13 |
| `CALLS((name, Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]), &Cls::on_reply [, USES] [, EMITS])` | 呼叫者 | §4.3 |
| `SERVES((name, Srv), &Cls::serve [, USES] [, EMITS])` | 提供者 | §4.3 |
| `RESOURCES((name, T, read / write [, NONBLOCKING]))` | 共享資源；`fw::File` 用 `read` / `read_write` | §4.4 |
| 埠選項 `INIT(v)`、`QUEUE(n, drop_oldest / drop_newest)`、`MAX_WAIT(t / fw::unbounded)` | 初值、佇列、容許等待時間 | §4.3 |
| `OPTIONS(FW_REENTRANT, THREADS(n), RESTART_PROCESS, SYNC_EXACT, SYNC_SLOP(t), MAX_WAIT(t))` | block 層級選項 | §4.1 §4.3 |
| `GROUP(name, PERSIST(ask / never) [, APPLY(immediate)], FIELD(...))`、`FIELD(x [, DEFAULT(v)] [, RANGE(lo, hi)] [, DESC("...")] [, KEY("yaml_key")])` | 參數群組與欄位（`RANGE` 對清單逐元素檢查；不在 `GROUP` 內的欄位屬預設群組） | §4.8 |

**執行期型別與介面**

| 名稱 | 用途 | 章節 |
|---|---|---|
| `Msg<T>` | 信封（時間戳記 `stamp()`），持有 / 轉送零複製 | §4.2 §4.3 |
| `fw::Optional<T>&`（輸出）、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`（latest 輸入） | 可選輸出、無值輸入 | §4.1 §4.3 |
| `fw::Read<T>`、`fw::Write<T>`、`fw::Optional<fw::Read<T>>` | `fw::Shared<T>` 存取 | §4.4 |
| `fw::TiledMap<Key, Tile, Hash>`（`find`、`edit` → `fw::TileRef<Tile>`、`erase`、`size`、`for_each`、`for_each_changed`） | copy-on-write 切塊容器，快照與 `versioned` 資源共用 | §4.4 |
| `fw::File`（`path()`、`uri()`；`fw::Mmap<T>` 延後）、`FW_REGISTER_FILE_VALIDATOR(name, fn)`、`fw_save` / `fw_load`（`store:`） | 檔案資源 | §4.4 |
| `fw::Reply<Srv>`（`ok()`、`status()`、`request()`、`response()`、`error()`）、`fw::Responder<Srv>`（`reply()`、`fail()`，可移動、不可複製）、`fw::WriteFile<T>` | 呼叫連線、寫入確認 | §4.3 §4.8 |
| `fw::TfBuffer`（`lookup(target, source, time)`） | `tf_buffer` 的輸出 | §4.7 |
| `fw::DriverContext`：`ok()`、`emit()`、`eos()`、`params<T>()`（回傳 `Msg<T>` 快照） | driver | §4.7 §4.8 |
| `fw::PluginContext`：`uri()`、`path()`、`fragment()`、`target()`、`emit()`、`report()`、`params<T>()`、`keep()` | filesystem plugin 的回呼 | §4.8 |
| `fw::WorkingSet<Key, Tile, Hash>`（`find`、`state`、`size`、`for_each`、`for_each_changed`）、`fw::WorkingSetLoader<Key, Tile, Hash>`（`start`、`want`、`apply`、`erase`、`flush`、`stop`、`stats`） | disk–RAM 工作集 | §4.8 |
| `fw::Context& ctx`（處理函式的第一個參數，選用）：`call()`、`report()`、`threads()`；`fw::parallel_for` | block 執行期 | §4.1 §4.3 §5 |
| `fw::bt::Status`（`SUCCESS`、`FAILURE`、`RUNNING`）、`fw::InOut<T>`（只限 BT algorithm 的讀改寫埠） | 行為樹（未實作） | §4.13 |
| 生命週期回呼（以 `ON_CONFIGURE` 等宣告，不依名稱偵測） | 可 `USES` 資源與 latest 埠（非保證初值來源須為 `fw::Optional`）；`ON_EOS` 另可 `EMITS` | §4.1 §4.8 §5 |

## 附錄 B：圖描述檔中已出現的鍵

格式為 YAML（M3 定案）：頂層必填 `version`，版本不認得即載入錯誤；**不認得的鍵一律為載入錯誤**並標出行列號（打錯字的鍵不會被悄悄忽略）；尚無執行者的鍵（M4 的資源）寫了即報錯並註明支援的里程碑；`on_crash: restart` 由 `fw_container` 外層執行（M4 S8）。以下為設計中已用到的內容：

寫法（M3 定案）：

```yaml
version: 1                 # 必填
ros_distro: humble         # 必填；與 fw_container 建置時的發行版不同即錯誤
boxes:                     # 必填，至少一個框
  slam:
    workers: 6
    stop_timeout: 60s
    blocks:                # block 實例名稱整張圖唯一
      cam:   { driver: stereo_camera }
      gate:  { algorithm: fw/Gate, init: { when: true } }   # init: 只限內建 block 的 latest `when` 埠（§4.6）
      near:  { algorithm: fw/Compare, op: lt }              # op: 只限 fw/Compare，lt / le / gt / ge / eq / ne（§4.6）
      orb_l: { algorithm: orb_extract, threads: 2,
               queue: { image: 1 },                      # 只改深度，策略沿用程式碼宣告（未宣告為 drop_oldest）
               max_wait: { image: 50ms } }
      lba:   { algorithm: local_ba, queue: { window: { depth: 1, policy: drop_newest } } }
      scan:  { ros: scan_in, topics: { scan: /scan } }   # 字串為簡寫，只綁定 topic
      odom:  { ros: odom_out, topics: { odom: { topic: /odom, stamp: message,
                                               qos: { reliability: best_effort, depth: 5 } } } }
      init:  { ros: initialize_in, service: { name: /localization/initialize, timeout: 2s } }
edges:
  - cam.left -> orb_l.image
  - match.frame -> [tracking.frame, preint.frame]
  - { from: tracking.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }   # 跨框 QoS 覆寫
taps:
  - { output: orb_l.features, record: true, publish: false }
```

- 時間一律帶單位（`ns`、`us`、`ms`、`s`、`m`、`h`），只寫數字為錯誤
- 錯誤一次全部列出，每則附檔名與行列號（拼錯的鍵附「did you mean」提示，不自動更正）；解析無誤後才做附錄 C 的載入時檢查
- 來源為 URI 的連線（`config://...`）、`resources` 隨 M4，`file` 隨 M3 的 mcap driver；在此之前寫了即報錯並註明。參數一律以連線接到參數埠（§4.8），block 實例沒有 `params` 鍵

| 層級 | 鍵 | 章節 |
|---|---|---|
| 圖 | `version`、`ros_distro`、`use_sim_time`、`mode: service / job`、`cores`（目標機器核心數） | §4.3 §4.7 |
| 行程框 | `blocks`、`workers`、`priority`（`nice` 或 `realtime` / `cpus` / `lock_memory`，§5）、`stop_timeout`、`eos_timeout`、`connect_timeout`、`tap_record`（`out://` URI）、`tap_queue`、`stats_window`、`detection_min_samples`、`on_crash: report / restart`、`restart_backoff`、`max_restarts`、`restart_window` | §4.3 §5 |
| block 實例 | 種類鍵 `algorithm` / `driver` / `tree`（behavior block 的樹檔路徑，相對於 `graphs/`，§4.13）/ `ros`（ROS 邊界 block：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out`）/ `transport`，須與註冊的種類一致、`topics` / `service`（外部名稱；ROS 邊界埠另有 `stamp`、`qos`、`static`（`tf_out`）；`ros_service_in` 的 `service` 另有 `timeout`（必填）、`max_inflight`）、`file`（mcap driver 的資料 URI）、`threads`、佇列深度、`MAX_WAIT`、`on_error: report / restart / stop_box`、`restart_backoff`、`max_restarts`、`restart_window`、`input_timeout`（逐埠）、`init`（內建 block 的 `when` 埠）、`op`（`fw/Compare`）| §4.3 §5 §4.6 |
| 資源 | `type`、`policy: writer_pref / versioned`、`max_retained_tiles`（只限 `versioned`）、`store`；`fw::File`：`plugin`（`data://` URI，`/` 結尾為資料夾）、`create_if_missing`、`backup_on_open`、`keep`（`backup_on_open` 時必填）、`after_crash: use_as_is / restore_last_clean`、`copy_on_open`、`validate` | §4.4 |
| 連線 | 端點、URI 來源與終點（URI 接 URI 只限參數來源接 plugin 的 `params`）、跨框 QoS 覆寫、`queue`（只限終點為 URI 寫入埠） | §4.3 §4.8 |
| 其他 | `taps`（`output` 或 `resource`（須設 `period`）、`record`、`publish`）、`expose`（transport 對外名稱） | §4.10 §4.12 |
| 樹檔（`graphs/trees/*.tree.yaml`，設計定案，鍵名實作時定） | `version`、`inputs`（`type`、`mode: trigger / latest / sync`、trigger 必填 `queue`、`init`）、`outputs`、`resources`、`blackboard`（`type`、`init`）、`tick`（`period`）、`root`；節點的實例名稱、remap（`"{key}"`）與常值 | §4.13 |

## 附錄 C：載入時檢查（編輯器與 `fw_container` 共用同一套）

| 檢查 | 結果 | 章節 |
|---|---|---|
| 埠型別一致、泛型埠型別變數一致 | 錯誤 | §4.5 §4.6 |
| 跨框連線的型別須有 `.msg` 形式（行程內型別不可跨框）；呼叫連線不可跨框 | 錯誤 | §4.3 §4.4 §4.5 |
| block 指定的行程框不存在；行程框、block、埠名稱不能作為 ROS 名稱的一段（限英數字與底線、字母開頭） | 錯誤 | §4.3 |
| 圖上的跨框 QoS 覆寫削弱 `STREAM(n)`（best_effort 或 depth 小於 n）；接 latest 埠的連線不檢查（latest 只保留最後一筆，沒有佇列，同框內的規則） | 錯誤 | §4.3 |
| 圖上把接 latest 埠的跨框連線覆寫為 best_effort（後啟動的框可能拿不到值） | 警示 | §4.3 |
| `taps` 指定的輸出不可 tap（行程內型別且未宣告檢視、不含 ROS 編譯、輸出不存在、`record` 但行程框無 `tap_record`） | 錯誤，訊息附宣告 `VIEW` 的寫法 | §4.10 |
| 行程框命名為 `tap`（與 `/fw/tap/...` 混淆） | 錯誤 | §4.3 §4.10 |
| R1 環上至少一條 `latest`；R2 環上 `latest` 有初值；R3 `sync` 不在環上（含 latest 連線；呼叫連線視為 trigger；`SYNC_TIMEOUT` 的 `EMITS` 也算邊；以處理函式為單位分析） | 錯誤（R2 附修改提示） | §4.3 |
| 多個 `trigger` 埠未以 `ON` 指定處理函式；一般函式形式同時有 `PERIOD` 與 trigger / sync 埠 | 編譯期 `static_assert` | §4.1 附錄 D |
| 一般函式形式的 block 沒有任何觸發來源（trigger / sync 埠或 `PERIOD`） | 編譯期 `static_assert` | 附錄 D |
| 多個資料處理函式時 `INPUTS` 含 trigger / sync 埠；`USES` / `EMITS` 引用不存在或不允許的名稱；latest 埠無人 `USES`、輸出無人 `EMITS`；兩組以上 sync | 編譯期錯誤 | §4.1 |
| 處理函式呼叫未 `USES` 的呼叫埠 | 執行期錯誤（依 block 例外處理） | §4.1 |
| 輸入埠接兩條以上上游（fan-in） | 錯誤 | §4.3 |
| 生命週期回呼 `USES` 的 latest 埠未接到「保證初值」來源，且不是 `fw::Optional`（四個回呼皆同） | 錯誤 | §4.1 §4.8 |
| URI 連線：前綴沒有對應的 plugin（列出已知前綴）；路徑為空、以 `/` 開頭、含 `..` 或 `:`；多輸出的 plugin 沒寫 `:port` 或埠名不存在；URI 是連線的終點；`bags://` 當成來源；圖沒有專案根目錄 | 錯誤 | §4.8 |
| `config://` 接到非參數埠；同一 URI 接到不同 `FW_PARAMS` 結構的埠 | 錯誤 | §4.8 |
| 參數檔：讀不到、片段不存在、YAML 語法錯誤、不認得的鍵（附 did you mean）、重複的鍵、缺少沒有 `DEFAULT` 的欄位、型別不符（加引號的數值也算）、超出 `RANGE`（全部列出，附檔名與行列號） | 錯誤 | §4.8 |
| 參數埠沒接連線且有欄位沒有 `DEFAULT` | 錯誤 | §4.8 |
| plugin 的 `GUARANTEED` 輸出在 `ON_CONFIGURE` 後沒有值 | configure 錯誤 | §4.8 |
| 兩個 plugin 宣告同一前綴；前綴不是合法資料夾名稱或為內建前綴；`GUARANTEED` 用在 plugin 以外；`FW_PARAMS` 有重複的鍵或群組 | 拒絕載入（registry 錯誤） | §4.8 |
| 多個資料處理函式的 block 宣告 `FW_REENTRANT` | 編譯期錯誤 | §4.1 |
| `INIT` 寫在 trigger / sync 埠上 | 編譯期錯誤 | §4.3 |
| 註冊巨集的子句、觸發策略、選項不是已知關鍵字（含埠型別有頂層逗號造成的錯位） | 編譯期錯誤，提示以 `using` 取別名 | 附錄 D |
| 資料檔單一寫入者（依實際路徑；同一寫入 URI 在兩個框）；`fw::File` 單一 `read_write` | 錯誤 | §4.4 §4.8 |
| plugin 寫入埠沒寫 `QUEUE` | 編譯期錯誤 | §4.8 |
| `ONE_INSTANCE` 的 plugin 同一實際路徑有兩個實例（兩個框、兩種 URI 寫法）；URI 接 URI 的終點不是 plugin 的參數埠 | 錯誤 | §4.8 |
| 資源 tap：資源不存在或不在本框、型別無 `.msg` 形式且未宣告檢視、`fw::File`、沒設 `period`、`period` 不大於 0、`output` 與 `resource` 同寫、`period` 用在輸出 tap、`record` 但行程框無 `tap_record` | 錯誤 | §4.10 |
| 連線的 `queue` 用在終點不是 URI 寫入埠；`out://` 的副檔名不支援或型別不是 `.msg`；`state://` 型別不是 `.msg`；提案埠型別與同 URI 讀取端不同 | 錯誤 | §4.8 |
| 資源同寫 `type` 與 `plugin`；`plugin` 不是 `data://`；`data://` 接到一般埠；`restore_last_clean` 沒有 `backup_on_open`；`copy_on_open` 與 `backup_on_open` / `after_crash` / `create_if_missing` 同用；只有 `read` 使用者卻寫寫入選項；`backup_on_open` 沒寫 `keep`；`validate` 未註冊；跨框 `read` 綁定寫了 `plugin` 以外的鍵；`store:` 用在沒有 `fw_save` / `fw_load` 的型別或寫了 `after_crash` | 錯誤 | §4.4 |
| `policy: versioned` 用在非 COW 型別；`policy` 值不合法；`max_retained_tiles` 用在 `writer_pref` | 錯誤 | §4.4 |
| `FW_COW_TYPE` 漏列成員、順序不符、成員型別不是 `fw::TiledMap` / COW 型別 / trivially copyable | 編譯期錯誤 | §4.4 |
| 呼叫連線：單一提供者、同框、不可呼叫自己 | 錯誤 | §4.3 |
| 呼叫鏈逾時外層不大於內層 | 警示 | §4.3 |
| ROS 邊界 block：埠未綁定 topic、綁定不存在的埠、非邊界 block 寫了綁定；埠型別無 `.msg` 形式或不含 ROS 編譯；`stamp` 與方向或型別不符（無 header 卻設 `header` / `envelope`）；QoS depth 為 0；ROS 輸出埠上的佇列或 `MAX_WAIT` | 錯誤（型別無 `.msg` 形式、ROS 輸出埠設 latest / sync 為編譯期錯誤） | §4.3 §4.7 §4.12 |
| ROS 輸出埠未連線 | 警示 | §4.12 |
| `ros_service_in` 未設 `timeout`；service 名稱未設；非 service block 寫了 service 綁定；`ros_service_out` 設了 `timeout` / `max_inflight`（屬呼叫者）；service block 不含 ROS 編譯 | 錯誤 | §4.7 |
| `ros_service_in` 未提供 `on_error`（失敗時外部呼叫者收不到回應） | 警示 | §4.7 |
| `on_error: restart` 或 `on_crash: restart` 未設 `restart_backoff`；設在宣告 `RESTART_PROCESS` 的 block 或 ROS 邊界 block；`input_timeout` 設在 trigger / sync 以外的埠 | 錯誤 | §5 |
| `ON_SYNC` 少於 2 個埠；`SYNC_TIMEOUT` 搭配簡寫形式或沒有 `ON_SYNC`；`SYNC_SLOP` 與 `SYNC_EXACT` 並用 | 編譯期錯誤 | §4.3 |
| sync 埠沒有接上游 | 錯誤 | §4.3 |
| 內建 block 的型別變數衝突或解析不出來；數值運算接到非數值型別；`init:` 用在內建 block 的 `when` 埠以外；`fw/Compare` 的 `op:` 缺少或不合法、用在其他 block | 錯誤 | §4.6 |
| R6：EOS 等待圖有環（`ON_EOS` / `PERIOD` 送出的輸出經 trigger / sync 連線回到同一 block 等） | 錯誤 | §4.3 |
| `mode: job` 接有永不結束的觸發源頭（ROS 輸入、`tf_in`、`ros_service_in`） | 警示 | §4.3 |
| mcap driver：未設 `use_sim_time: true`；一張圖兩個以上；埠未綁定 topic；`file` 為空或非 `bags://`；非 mcap driver 寫了 `file` / `topics`；播放參數照一般參數檢查 | 錯誤 | §4.7 |
| `STREAM(n)` 接到明確設得更小的佇列；環上連線可能丟資料 | 警示 | §4.3 |
| `mode: job` 接有永不結束的資料源頭 | 警示 | §4.3 |
| worker 數 + Σ(`THREADS` − 1) 超過核心數（逐框與全部框合計）；圖上 `threads` 小於 1 為錯誤 | 警示 | §4.3 |
| 描述子 ABI 版本不符 | 拒絕載入 | §5 |
| BT algorithm 的輸入不是 `latest`；Condition 宣告 `ON_START` 等 stateful 子句；`fw::InOut` 用在 BT algorithm 以外 | 編譯期錯誤 | §4.13 |
| 行為樹（設計定案，未實作）：BT algorithm 放在大圖或一般 algorithm 放進樹；沒有任何 tick 來源；trigger 埠沒寫 `queue`；共用一個鍵的埠型別不一致；常值轉不成埠的型別；`Switch` case 不是 `FW_ENUM` 的名稱；`const T&` 輸入沒接鍵、沒填常值也沒有 `INIT`；節點實例名稱重複；`SubTree` 循環引用；leaf 的資源埠沒有對應的樹檔資源 | 錯誤 | §4.13 |
| behavior block 的 trigger 埠溢出（每次 activate 一次，轉 degraded） | 執行期警示 | §4.13 |

## 附錄 D：實作約定（M1 起）

| 項目 | 約定 |
|---|---|
| 程式碼語言 | 原始碼註解、編譯期與執行期錯誤訊息、警示一律使用英文；設計文件維持中文 |
| ROS 依賴範圍 | 核心（描述子、registry、排程器）不依賴 ROS 2，可在任何平台建置與測試；LifecycleNode、ROS 時鐘、pub/sub 為獨立目標，於 Humble 環境建置 |
| 時間戳記 | `fw::Time` 為 ROS 時鐘的 int64 奈秒，可與 `builtin_interfaces/Time` 無損互轉 |
| 函式參數順序 | 依位置對應，型別與宣告不符時編譯期報錯。第一個參數可選擇宣告 `fw::Context& ctx`（依型別辨識、不對應任何埠，§4.1），其餘順序接在它之後。單一處理函式：`INPUTS` 依序 → `RESOURCES` 依序 → `OUTPUTS` 依序；多個處理函式：見 §4.1 參數順序表 |
| 內建數值型別 ID | `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string`（皆為行程內型別） |
| `.msg` 型別的偵測 | 標頭以 `__has_include` 偵測 rosidl：有 ROS 的編譯單元才啟用 `.msg` 型別 ID，核心不依賴 ROS。rosidl 的型別名稱不是 `constexpr`，`fw::type_id<T>()` 為一般函式 |
| 埠的型別資訊 | 描述子中每個埠帶 `{ id, wire（.msg 形式的 ID，行程內型別為空）, stamped（.msg 形式最上層含 Header，供 ROS 邊界使用） }`；M2 起描述子 ABI 版本加一 |
| 多框圖 | `GraphSpec` 是整張圖的內部結構（M3 起由圖描述檔解析產出）：宣告行程框與各框設定（`workers`、`stop_timeout`、`stats_window`、`detection_min_samples`），每個 block 屬於一個框；`Container(graph, box)` 只執行該框，載入檢查作用於整張圖。未宣告任何框時全部 block 屬於同一個隱含的框（只限程式碼建圖的測試與範例；圖描述檔必須宣告 `boxes`） |
| 跨框收發 | 核心不依賴 ROS：跨框輸出於處理函式返回後交給送出介面，接收經 `push_any`；ROS 層（`BoxNode`）於 configure 建立 `rclcpp::GenericPublisher` / `GenericSubscription`、cleanup 時釋放。序列化函式在 block 的 `.so` 中產生（需知道實際型別，含 TypeAdapter 轉換），經描述子提供；不含 ROS 編譯的 block 其埠不能跨框（載入時說明） |
| `fw_msgs` | 信封等框架訊息型別為獨立的 ament 套件 `fw_msgs`（rosidl 產生），隨 installed package 發布；只供測試的訊息（如 header 位置不同的型別）放在 `fw/tests/fw_test_msgs`，不發布 |
| ROS 邊界的序列化 | `WireCodec` 的 `to_cdr` 可帶要寫入的 `header.stamp`、`from_cdr` 可取出 `header.stamp`（描述子 ABI 版本 3）。`header.stamp` 的位置每個型別探測一次並快取（§4.12） |
| ROS 邊界的執行緒 | subscription 與 service 的 callback（含大型訊息的反序列化）都在 executor 執行緒上；M3 的 `fw_container` 主程式改用 MultiThreadedExecutor，每個 subscription 與 service / client 各自一個 callback group（MutuallyExclusive：彼此並行，同一個 subscription 依序），避免一張大影像卡住其他 topic。callback group 在 BoxNode 建構時（節點加入 executor 之前）依圖算出上限一次建好、節點存在期間不銷毀，cleanup 後重新 configure 時依序重用：Humble 的 executor 不一定撿到 spin 中才建立的 group，且以原始指標持有其 guard condition，spin 中銷毀會存取已釋放的記憶體 |
| mcap 讀寫 | Humble 的 rosbag2 訊息結構只有一個時間（寫入時 `log_time` 與 `publish_time` 相同），tap 錄製與 mcap driver 因此直接使用 `mcap_vendor` 的 mcap 函式庫，schema / 編碼沿用 ROS 2 慣例（`ros2msg` + `cdr`），`ros2 bag` 與 Foxglove 照常可讀 |
| Linux 驗證環境 | `fw/docker/Dockerfile`：以 `ros:humble-ros-base` 為底，加上 `cv_bridge`、OpenCV、`rosbag2_storage_mcap` 等開發依賴；`fw/docker/test.sh` 建置 `fw_msgs`、`fw_test_msgs` 與 fw 並執行全部測試 |
| 不可重入 block 的輸出順序 | block 從執行開始到輸出全部送出（含跨框序列化）都維持占用，下一次執行不會搶先送出，下游與跨框序號因此依執行順序；阻塞偵測的忙碌時間只計處理函式本身 |
| `INIT(v)` 時間戳記 | 0 |
| 一般函式形式的觸發來源 | 恰好一個（單一 trigger 埠、一組 sync 埠或 `PERIOD`）；零個或多個皆為編譯期錯誤，多個時改用 `FW_REGISTER_ALGORITHM_CLASS` 搭配 `ON` / `ON_PERIOD` |
| `Msg<T>&` 輸出 | 用於轉送收到的訊息，或以 `fw::make_msg(v, stamp)` 明確指定時間戳記；未設值時拋出例外（依一般 block 例外處理），可能不輸出時改用 `fw::Optional<Msg<T>>&` |
| ABI 標記 | 版本號 + 架構 + 編譯器主版本（如 `1/arm64/gcc11`），三者皆須相符 |
| 註冊巨集的關鍵字 | 子句、觸發策略、選項不是全域巨集（以 token 黏接轉為內部巨集，不汙染命名空間）；每個位置都檢查是否為已知關鍵字，拼錯即編譯期報錯 |
| 埠型別的逗號 | 埠型別不可含頂層逗號（如 `std::map<K, V>`），須先以 `using` 取別名；錯位會被關鍵字檢查抓到並提示改法。`INIT(...)` 的值可含逗號（由 `INIT` 的括號保護） |
| M1 的子圖描述 | 圖描述檔格式於 M3 定案為 YAML（附錄 B），M1 先以程式碼中的 `GraphSpec` 結構建圖（測試與範例使用）；R1–R6 等載入時檢查作用於 `GraphSpec`，M3 的檔案解析產出同一結構 |
| `ON_PERIOD` 的語法順序 | `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])`：處理函式固定在第二個位置，選項在後（與 `ON` 一致）。前處理器無法分辨第二個參數是 `catchup` 還是 `&Cls::fn`（對 `&` 做 token 黏接會編譯失敗），因此 `catchup` 放在選項位置 |
| activate 內的順序 | `ON_ACTIVATE` → filesystem 來源送出初值（M4）→ 啟動計時器與 driver；block 在第一筆資料前完成重置 |
| `PERIOD` 的時鐘（M3 定案） | 依 ROS 時鐘排程：實際時間時換算成實際時間的等待；模擬時間時由 BoxNode 訂閱 `/clock`，每則喚醒計時器（mcap driver 自行發布時在行程內直接喚醒）。前一次觸發尚未執行時，新的觸發合併並計入統計（`coalesced_ticks`）；向前跳躍或落後超過一個週期時只觸發一次並跳過錯過的週期；宣告 `catchup` 時逐一補發（前一次執行完才發下一次，時間戳記為原本排定的時間，不合併）。向後跳躍（bag 重播、循環、系統校時往回調）時從新的時間重新起算、不補發並記錄一次；模擬時間尚未收到 `/clock`（時間為 0）時不觸發；activate 後 5 s（實際時間）仍未收到 `/clock` 時警示一次。呼叫逾時、`stop_timeout`、統計視窗、重啟退避、`eos_timeout` 仍為實際時間 |
| 跨處理函式阻塞偵測的視窗 | 每個 `stats_window`（預設 1 s）結束時評估一次；判定所需的樣本數規則見 §4.3。到達間隔只記筆數與首末時間，不保留每筆時間，記憶體固定 |
| 未連線的輸入 | 載入時警示：trigger 埠未連線（永不觸發）、latest 埠未連線且無 `INIT` 又被非 Optional 參數使用（處理函式永不執行） |
| 需要重啟行程時的容器 | `stop_timeout` 內未停止的執行緒無法收回；容器保留其內部狀態直到行程結束（不釋放，避免執行緒存取已釋放的記憶體），由 `fw_container` 外層重啟（M4 S8，§5） |
| 外部送入資料 | `Container::push("block.input", Msg<T>)` 由行程框外送入資料，M2 的跨框接收端與測試使用。只收 `Msg<T>`（由 `fw::make_msg` 建立），確保資料本體不是 const 物件，取值參數移交所有權時才合法（§4.2）。與生命週期同步：只在 active 時接收，deactivate 一開始即停止接收，與 cleanup 互斥。停止接收以旗標實作，push 在取鎖前後各檢查一次，deactivate 只需等待已進行中的少數 push（不受讀寫鎖偏向讀取端影響），這段等待計入 `stop_timeout`。M2 起 push 回傳列舉（`accepted` / `not_active` / `no_such_port` / `type_mismatch`），跨框接收端在回傳 `not_active` 時以「deactivate 期間拒收」計入統計 |
| 生命週期回呼拋出例外 | 可回復的轉換（`ON_CONFIGURE`、`ON_ACTIVATE`）失敗即中止轉換；無法回復的轉換（`ON_DEACTIVATE`、`ON_CLEANUP`，資料已排空、源頭已停）照常完成，例外記入日誌與該回呼的統計，交由健康狀態處理（M3） |
| 阻塞偵測的紀錄範圍 | 只在偵測會生效的埠上記錄（不可重入、兩個以上資料處理函式的 block 的 trigger 埠，且非 `MAX_WAIT(fw::unbounded)`），紀錄量以一個統計視窗為上限 |
