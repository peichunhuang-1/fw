# 機器人開發框架計畫（以 ROS 2 為底層）

> 狀態：設計定案，準備進入 M1 實作（2026-11-01）
> 底層：ROS 2 Humble（Ubuntu 22.04，arm64 / amd64；之後可遷移至 Jazzy）
> 主要語言：C++17（GCC 11）
>
> 相關文件：
> - ORB-SLAM3 使用範本（資料夾結構、編輯器畫面、程式碼）：https://claude.ai/artifact/H5V3WaZkXoe23SvzBsxyfX
> - 感測融合走查（16 個常見演算法對照本計畫的規則，58 項定案的來由）：https://claude.ai/artifact/MeXzHQHAUVKNZ2gke6Ku7j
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
      OUTPUTS(("map_data", MapData), ("map_to_odom", Transform)),
      ON_SYNC((("rgb", Image), ("depth", Image), ("odom", Odometry)), &Rtabmap::on_frame,
              USES("params", "db"), EMITS("map_data", "map_to_odom")),
      SERVES(("reset", Reset), &Rtabmap::on_reset, USES("db")),
      ON_CONFIGURE(&Rtabmap::on_configure, USES("params", "db")),
      OPTIONS(SYNC_EXACT));
  ```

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
| `sync` | 多埠依時間戳對齊後觸發；預設 ApproximateTime，`OPTIONS(SYNC_EXACT)` 改為 ExactTime |

- 單一 `trigger` 埠（或一組 `sync` 埠）有資料即執行，該處理函式 `USES` 的 latest 埠取最新值；多個資料處理函式時依宣告分派（§4.1）
- **定時觸發**：block 可宣告 `PERIOD(10ms)`，依 ROS 2 時鐘週期執行（支援模擬時間），此時輸入埠通常皆為 `latest`；模擬時間跳躍（如快速重播）時預設只觸發一次並跳過錯過的週期，宣告 `PERIOD(1s, catchup)` 則逐一補發
- **一個輸入埠只接一條上游連線**（不支援 fan-in）；多個上游時開多個輸入埠，或以內建 `Select` 合併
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
  - **`lossless` 的閒置**即靜止（§4.7）
  - **靜止**：整個行程框沒有可執行或執行中的資料，且沒有進行中的呼叫（瞬間狀態，由排程器判定）
  - **排空（drain）**：源頭不再送入新資料後，把框內資料處理完。EOS 與 deactivate 共用同一程序：
    1. 可執行的資料照常處理，產生的新資料在框內繼續處理；進行中的呼叫等到回應（成功或逾時）
    2. 框內**靜止**後，剩下的受阻資料才確定不會再轉為可執行（latest 可能由框內其他 block 產生，靜止前不能判定）：未配對的 sync 組若宣告了 `SYNC_TIMEOUT` 且它可執行，逐組交給它；其餘丟棄並記錄警示；被丟棄的 `SERVES` 請求回 `abandoned`。這些處理又可能產生新資料，回到第 1 步，直到靜止且沒有受阻資料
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

  - **每次呼叫恰好一個回應**：成功，或 `timeout` / `unavailable` / `busy` / `abandoned` 其中之一，由框架保證，呼叫者不會無限等待。deactivate 時進行中的呼叫隨排空完成（§5）；唯一例外是排空超過 `stop_timeout` 而重啟整個行程，此時行程內的一切隨之消失
    - 提供者回應太晚：呼叫者已收到 `timeout`，遲到的回應丟棄並計入統計
    - 提供者沒回應就丟掉 `Responder`（或 block 被銷毀）：框架自動回 `abandoned`
    - 請求在排空時仍受阻而被丟棄（見「資料的狀態」）：同樣回 `abandoned`
  - **逾時以實際時間計算**（時鐘原則，見下方「時鐘」）。預設 1 s，可宣告 `TIMEOUT(...)`
  - **同時進行的呼叫數**：`MAX_INFLIGHT(n)`（預設 1），超過時立即回 `busy`。提供者的請求佇列長度因此有上限（各呼叫者 `MAX_INFLIGHT` 之和），請求不會被丟棄
  - **圖上是一條「呼叫者 → 提供者」的連線**，回應不另成一條：R1 / R6 將它視為該方向的 trigger 連線。因此呼叫連線構成的環（A 呼叫 B、B 又呼叫 A）在載入時即被 R1 擋下，不會出現互等到逾時的情況
  - 一個 `CALLS` 埠只能接一個提供者（同「輸入埠只接一條上游」，§4.3）；一個提供者可服務多個呼叫者；block 不可呼叫自己；呼叫連線限同一行程框（跨框改用 `ros_service_in` / `out`）
  - `ctx.call()` 與 `res.reply()` 比照輸出，於函式返回後才送出（R4）；`on_align`、`serve` 都是處理函式，適用不重入、到達順序、`MAX_WAIT`、`USES` / `EMITS`；`ctx.call()` 只能在 `USES` 該呼叫埠的處理函式中使用（§4.1）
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
  - **QoS 由連線宣告推導**：上游輸出宣告 `STREAM(n)` → reliable、depth n；其餘 → best_effort、depth 與接收端佇列深度相同；`mode: job` 一律 reliable（見 EOS）；圖描述檔可逐連線覆寫。DDS 層與接收端佇列的深度一致，`STREAM` 的「每筆都要」不會在進入框架前失效
- 時鐘：統一走 ROS 2 時鐘（支援 `use_sim_time`），重播 mcap 時使用模擬時間。**原則**：與資料語意有關的時間（時間戳記、`PERIOD` / `ON_PERIOD`、`SYNC_TIMEOUT`）用 ROS 時鐘；防止卡死的逾時與效能量測（呼叫 `TIMEOUT`、`stop_timeout`、跨框 EOS 逾時、阻塞偵測）用實際時間，因為模擬時間在 `lossless` 下會凍結

#### 時間戳記

**唯一依據為 `Msg<T>` 信封上的時間戳記**，型別內的 `header` 僅在 ROS 邊界鏡像：

- driver 於 `emit` 時設定（感測器取樣時間）
- 處理函式的輸出預設繼承**觸發它的那筆資料**的時間戳記；沒有觸發資料的取當下 ROS 時鐘時間。使用者可明確覆寫（`Msg<T>&` 輸出搭配 `fw::make_msg`）：

  | 觸發來源 | 輸出的時間戳記 |
  |---|---|
  | trigger 埠 | 該筆輸入 |
  | sync 組 | 對齊後的時間 |
  | `SYNC_TIMEOUT` | 已到資料中最早者 |
  | `CALLS` 回應 | 回應的時間戳記（即原請求的） |
  | `SERVES` 請求 | 請求的時間戳記 |
  | `PERIOD` / `ON_PERIOD`、`ON_EOS` | 當下的 ROS 時鐘時間（`lossless` 重播的 `ON_EOS` 即最後一筆資料的時間） |

- 呼叫連線：請求繼承呼叫當下觸發輸入的時間戳記，回應繼承請求的時間戳記
- 以 `Msg<T>` 轉送的訊息保留原本的信封（含時間戳記），不繼承觸發輸入的時間戳記
- **讀取輸入的時間戳記**：輸入參數宣告為 `Msg<T>`（或 `const Msg<T>&`）時可呼叫 `stamp()`；`latest` 埠可宣告為 `fw::Optional<Msg<T>>`（無值時為空）。`const T&` 仍為最簡寫法，不需要時間戳記時使用
- `latest` 上的事件型回饋（如重定位結果）每次執行都會讀到同一筆，演算法以時間戳記判斷是否為新值；文件提供範例
- ROS 邊界進入：信封時間戳記取自 `header.stamp`；送出：以信封時間戳記覆寫 `header.stamp`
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
| R6 EOS 判定只看 `trigger` / `sync` 連線；由 R1，扣除 `latest` 連線後的圖必無環（見下方 EOS） | 結束時互相等待 |

- **以處理函式為單位分析**：R1–R3 中「輸入 → 輸出」的邊，只在「由該輸入觸發的處理函式 `EMITS` 該輸出，或 `USES` 該呼叫埠」時成立。R6 的 EOS 判定仍以 block 為單位
- 編譯期融合同樣以 `latest` 連線切開環後排序
- 回饋資料過時（例如根據舊地圖算出的修正量）由演算法處理；輸出繼承觸發輸入的時間戳記，接收端可據此判斷

#### 結束訊號（EOS）與 job 模式

- driver 呼叫 `ctx.eos()` 送出 EOS（例如 mcap 讀完、資料集讀完），沿連線往下游傳遞
- 跨行程框：資料 topic 維持原型別不變，EOS 走控制 topic `/fw/<box>/flow`，事件標明連線並附帶該連線已送出的筆數；接收端收齊筆數才視為結束（資料與控制為不同 topic，到達順序不保證）。job 模式下跨框連線使用 reliable QoS；任何模式都以逾時作為保險（service 模式的 best_effort 連線可能丟資料，筆數收不齊時逾時結束並記錄）
- **判定規則**：只看 `trigger` / `sync` 連線，`latest` 連線一律不計（參數來源等永遠不會送出 EOS）：
  - block 的所有 trigger / sync 上游皆送出 EOS 後，依「資料的狀態」的排空程序處理完自己的佇列，再呼叫其 `ON_EOS` 處理函式收尾（存檔、輸出結果；可 `USES` / `EMITS`，§4.1）
    - `ON_EOS` 用到的 latest 埠沒有值時不呼叫它（框架不補值）：block 健康狀態轉為 error 並記錄原因；`mode: job` 以非零結束碼結束
  - 沒有 trigger / sync 上游的 block（`PERIOD`、只有 latest 輸入）：等所有資料源頭皆送出 EOS、框內所有佇列清空且沒有進行中的呼叫後才結束
  - 呼叫連線：呼叫者等自己發出的呼叫都收到回應才呼叫 `ON_EOS`；提供者在所有呼叫者都送出 EOS、手上的 `Responder` 都已回應（或逾時）後才收尾
  - 共享資源：寫入者的 `ON_EOS` 先於讀取者
  - 由 R1，扣除 `latest` 連線後的圖必無環，判定一定會結束
- 所有 block 完成 `ON_EOS` 後，行程框結束；圖描述檔可設定 `mode: job`（全部結束即退出行程）或 `mode: service`（預設，常駐）
- 用途：離線批次處理（如 HBA）、mcap 重播結束時輸出軌跡與評估結果
- **源頭是否會結束**：只有呼叫 `ctx.eos()` 的 driver（mcap、資料集）會結束；即時感測器 driver、ROS 輸入、`tf_in`、`ros_service_in`、filesystem 資料來源永不送出 EOS。`mode: job` 卻接有永不結束的觸發源頭時，編輯器警示

#### block 內部執行緒

框架無法阻止 block 自行開執行緒，因此採「宣告 + 預算 + 偵測」：

- 註冊時宣告：`OPTIONS(THREADS(4))`，預設 1（不開額外執行緒）
- 圖描述檔可針對實例覆寫：`gba: { algorithm: global_ba, threads: 2 }`
- 框架提供 `ctx.threads()` 供 OpenMP / TBB 設定，並提供使用該預算的 `fw::parallel_for`（建議寫法）
- 預算檢查：`fw_project.yaml` 宣告目標機器核心數；行程框的 worker 數加上所有 `THREADS` 超過核心數時，編輯器與啟動時警示
- debug 模式偵測：比較 block 首次執行前後的執行緒數，增加時警示「block 建立了未宣告的執行緒」

### 4.4 共享狀態

大型、需多方存取的狀態（如 RAM 中的地圖）提供兩種正式 API；另有由 filesystem 層提供的檔案資源 `fw::File`（見本節末）：

| | `fw::Snapshot<T>` | `fw::Shared<T>` |
|---|---|---|
| 模型 | 不可變快照，切塊 copy-on-write | 可原地修改的共享資源，讀寫鎖 |
| 寫入者 | 單一 | 多個 |
| 傳遞 | 經一般輸出埠流動 | 宣告為資源埠，不流動 |
| 範圍 | 僅限同一行程框（行程內型別）；跨框需由 block 另行輸出可序列化版本（§4.5） | 僅限同一行程框 |
| 適用 | 讀多寫少、更新局部（建圖 → 定位／規劃） | 多寫入者、高頻原地更新（大型稠密 voxel 融合） |

#### `fw::Snapshot<T>`：切塊不可變快照

```
Snapshot v1 ──► [tile0][tile1][tile2][tile3]     每個 tile = shared_ptr<const Tile>
Snapshot v2 ──► [tile0][tile1'][tile2][tile3]    只複製被改的 tile，其餘共用
```

- 寫入者每次更新只複製被改動的 tile，輸出新的 `Msg<const Snapshot<T>>`（傳遞成本為一個指標）
- 讀取者以 `latest` 埠取用；持有中的舊版本在放開前不會被釋放，無需鎖
- 圖層級規則：同一快照只能有一個寫入者，由編輯器檢查
- 多個來源要更新同一快照時，建議模式為「各來源輸出編輯指令 → 單一 owner block 合併」；若無法如此拆分，改用 `fw::Shared<T>`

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

  `versioned` 要求型別支援 copy-on-write（如框架提供的 `fw::TiledMap<T>`）；寫入者經 `fw::Write<T>` 取得的是 copy-on-write 編輯器，而非原地修改
  - **複製成本**：只複製單次寫入改到的 tile，未改動的 tile 新舊版本共用，舊版本在最後一個讀取者釋放後以參考計數回收；成本與單次寫入範圍成正比，不隨地圖大小或執行時間累積。同一次函式呼叫內的多次修改合併為一個版本，同一 tile 只複製一次；tile 大小由 `fw::TiledMap<T>` 設定
  - 文件說明：會一次改寫大範圍的資源（如迴路閉合後整張地圖修正）改用 `writer_pref`，或在演算法設計上避免大範圍改寫（如以子圖位姿表達修正，tile 內容不動）
  - 框架統計各資源同時存活的版本數，超過門檻時警示（通常是讀取者長時間持有舊版本）

  另可於 block 註冊時宣告非阻塞讀取 `RESOURCES(("atlas", Atlas, read, NONBLOCKING))`：參數型別為 `fw::Optional<fw::Read<T>>`，寫入者持鎖時不等待、參數為空，由演算法自備替代方案。適用任何資料結構（如指標交錯的 Atlas），不需複製

  ```yaml
  resources:
    atlas: { type: Atlas, policy: writer_pref }
    grid:  { type: VoxelGrid, policy: versioned }
  ```
- 可選擇輸出「版本變更」事件埠，讓讀取者以 `trigger` 在資源更新後執行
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
  db: { plugin: "data://maps/site.db", create_if_missing: true, backup_on_open: true }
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
- 函式庫在檔案中另存參數時（如 RTAB-Map 可從資料庫載入上次的參數），block 包裝層必須關閉該行為，參數只來自 `cfg://`（見 §5 第三方函式庫整合原則）
- 跨行程框：各行程框以各自的資源節點綁定同一 URI，獨占規則跨框一併檢查

### 4.5 型別系統與 IDL

ROS 2 topic 只能傳遞以 `.msg` 定義、有序列化程式碼的型別。以下情況需要序列化：

1. 連線跨行程框
2. 錄製為 mcap（§5 可觀測性）
3. 經 transport 對外

做法：

- **前期以 `.msg` 作為 IDL**：使用者直接使用 ROS 產生的 struct 作為內部型別，不需轉換
- 重型別（`cv::Mat`、點雲）由框架提供 **Type Adaptation（REP 2007）** 轉接，同行程內傳原生型別，序列化時才轉換
- **型別識別**：埠的型別檢查與型別擦除後的轉換以穩定的型別 ID 進行，不依賴 `typeid`（分別 `dlopen` 的 `.so` 之間不可靠）。`.msg` 型別以其名稱為 ID；其餘型別（行程內型別、`cv::Mat` 等）以 `FW_REGISTER_TYPE(Atlas, "slam/Atlas")` 註冊
- **跨框型別須帶時間戳記**：信封時間戳記跨框時只能經 `header.stamp` 傳遞，因此跨框連線的型別必須含 `std_msgs/Header`，由編輯器與 `fw_container` 載入時檢查
- **行程內型別**：`Snapshot`、`Shared` 等含共享指標的結構可標記為行程內型別，編輯器禁止其跨行程框連線；需錄製或跨行程時，由 block 另行輸出可序列化版本
- 自訂 IDL 產生器（同時產生 C++ 結構、`.msg`、TypeAdapter、protobuf/JSON）延至 transport 階段，視需要再做

### 4.6 內建演算法

| 名稱 | 語意 |
|---|---|
| `Gate` / `Switch` | 依條件路由至 A 或 B 輸出，未選中的路徑**不產生訊息**（下游不觸發） |
| `Select` | 兩輸入擇一輸出，下游一定觸發 |
| 基本運算 | 加減乘除、比較、邏輯運算等 |

- **泛型埠**：框架內建 `.so` 編譯時使用者型別尚不存在，無法事先實例化 `Gate<OrbFeatures>`。`Gate` / `Switch` / `Select` 不讀資料內容，以型別擦除實作，只轉送指標；描述子的埠型別可為型別變數 `T`，載入與接線時依連線決定並檢查一致。型別檢查在載入時完成，執行期成本僅為指標複製
- 基本運算需讀取數值，只支援框架內建的數值型別

### 4.7 drivers

- 放置於 `$project_root/drivers/<name>/`，資料夾名稱即 driver 名稱
- 以 `FW_REGISTER_DRIVER` 宣告輸出埠與參數；driver 只有輸出埠，不接其他 block 的輸入
- **參數**：只能綁定 filesystem plugin 的資料來源（`cfg://`、`calib://` 等），於 configure 時交給 `run(ctx, params)`；需熱更新時以 `ctx.params()` 取最新值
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
- **時間戳記來源**：有 `header.stamp` 時使用之；否則 mcap driver 使用 bag 記錄時間，ROS 輸入使用接收時間
- **既有 ROS 2 節點的資料**：比照 mcap driver 提供固定埠模板，topic 名稱由參數決定：

  ```cpp
  FW_REGISTER_ROS_INPUT(velodyne_in, OUTPUTS(("points", PointCloud2)));
  ```
- **TF 輸入**：內建 `tf_in`，訂閱 `/tf`、`/tf_static`，輸出行程內型別 `fw::TfBuffer`（可依時間查詢，以 `Snapshot` 形式更新），演算法以 `latest` 讀取；比照參數來源，每個用到它的行程框各一份。用於接入只以 TF 發布的資料（如只發 odom→base_link TF 的底盤）；框架內的感測器外參仍以 `calib://` 為準
- **ROS service**：外部 service 經內建 block 接入呼叫連線（§4.3），圖內外使用同一套 API：
  - `ros_service_in`：提供 ROS service 伺服端，收到外部請求後**代為呼叫**圖內 `SERVES` 的 block，回應送回外部呼叫者；行程框未啟用時直接回錯誤。永不送出 EOS（同 ROS 輸入）
    - deactivate 開始後，`ros_service_in` 對新到的外部請求直接回錯誤；已在處理中的請求隨排空完成並正常回應
  - `ros_service_out`：本身是 `SERVES` 的 block，把呼叫轉為非同步的外部 ROS 呼叫；外部 service 不存在時立即回 `unavailable` 並回報 degraded
  - 比照 ROS 輸入模板：service 型別在註冊時固定（埠型別須在編譯期確定才能做型別檢查），service 名稱由參數綁定：

    ```cpp
    FW_REGISTER_ROS_SERVICE_IN(initialize_in, autoware_adapi_v1_msgs::srv::InitializeLocalization);
    FW_REGISTER_ROS_SERVICE_OUT(global_loc_out, hdl_global_localization::srv::QueryGlobalLocalization);
    ```
  - 兩者的埠與圖內 block 一致，可互相替換（例如重播時以自寫的模擬 block 取代 `ros_service_out`）
  - 行程框的啟用 / 停用仍走 Lifecycle 標準 service（§4.11），不經此機制
- mcap 讀取器視為一種 driver，底層使用 rosbag2。框架提供**固定埠模板**，使用者只宣告埠，埠名稱對應的 topic 由參數決定，埠本身在編譯期固定，不支援動態埠：

  ```cpp
  FW_REGISTER_MCAP_DRIVER(slam_bag,
      OUTPUTS(("left", cv::Mat), ("right", cv::Mat), ("imu", ImuSample)));
  ```
  ```yaml
  params: { file: bags/corridor.mcap, topics: { left: /cam/left, right: /cam/right, imu: /imu } }
  ```

  - **播放模式**：預設依 bag 記錄時間即時播放（`rate` 可調）。`lossless: true` 時，driver 等行程框內沒有待處理工作才送出下一筆，可在不丟資料的前提下以最快速度跑完（離線評估、job 模式）。保證範圍是可執行的資料；受阻的資料依佇列策略處理並計入統計（§4.3「資料的狀態」）。流量控制放在資料源頭而非佇列，driver 不在任何環上，不違反 R5
    - 「沒有待處理工作」即 §4.3 的靜止：受阻資料不計入（它等的可能正是下一筆輸入，計入的話 driver 會永遠等下去）；進行中的呼叫計入（含經 `ros_service_out` 的外部呼叫）
    - 實作約束：上游送出 latest 時，排程器先更新下游處理函式是否可執行，再把上游的工作標記為完成，避免 driver 在兩者之間誤判靜止
    - `lossless` 只保證該 driver 所在行程框不丟資料；下游若在其他行程框仍可能丟棄，job 圖建議使用單一行程框
    - `lossless` 強制使用模擬時間：真實時間下 `PERIOD` 會持續產生工作，行程框永遠不會靜止
    - 文件說明：`lossless` 重播時各 block 都跑完才送下一筆，執行時序與現場不同（現場會丟資料、會有處理延遲），適合驗證演算法結果，不適合評估即時效能
  - **送出順序**：多個 topic 依 **bag 記錄時間**（接收時間）排序送出，重現現場的到達順序與延遲（如 GNSS 晚到的量測）；送出的 `Msg<T>` 信封時間戳記仍依上方規則取 `header.stamp`
  - **每張圖只用一個 mcap driver**：資料分在多個檔案（如 LiDAR 與相機分開錄製）時，以 `file: [a.mcap, b.mcap]` 交給同一個 driver，依 bag 記錄時間合併送出
  - 使用模擬時間時，由 mcap driver 發布 `/clock`

### 4.8 filesystem 與參數系統

- **定址**：統一 URI，例如 `cfg://sensors/lidar.yaml#/extrinsic/rotation`；前綴決定由哪個 plugin 處理
- **plugin 機制**：以 `pluginlib` 載入；plugin 內部實作自由，但對外能力必須註冊為具型別的埠：
  - **資料來源型**（參數、標定、地圖）：圖上為輸出埠，演算法當一般輸入使用
  - **輸入驅動型**（如依 pose 提供周邊地圖）：有輸入埠的資料來源，見下方 disk–RAM 共構
- **請求 / 回應**：使用呼叫連線（§4.3）。定期執行、只需讀最新結果的請求者，也可用一般連線表達，其中一條須為 `latest`（否則違反 R1）
- **參數來源每框一份**：參數類來源（`cfg://`、`calib://` 等）在每個用到它的行程框中各建一份實例，參數連線永遠在框內（`FW_PARAMS` 結構不是 `.msg`，無法跨框）；調參時由 `fw_agent` 送往所有持有該 URI 的行程框
- **保證初值**：資料來源型 plugin 的型別宣告 configure 完成時是否必定有值（參數來源、`calib://`、`map://`、`vocab://` 等是；`state://` 與輸入驅動型不是）。接到這類來源的 latest 埠：R2 豁免（§4.3）、activate 時先於 driver 送出（§5）、可被 `ON_CONFIGURE` / `ON_ACTIVATE` 等生命週期回呼 `USES`（§4.1）。filesystem 資料來源先於 block configure
- **大型資料 plugin 全系統一份**：地圖工作集、詞袋等大型資料 plugin 只能有一個實例，避免記憶體與 IO 加倍；其輸出為行程內型別，用到它的 block 必須與它同框，由編輯器檢查
- **參數即資料**：參數不使用 ROS 參數機制。`cfg://` 節點讀取使用者格式的 YAML，以輸出埠送出，演算法以 `latest` 輸入接收，型別由 `FW_PARAMS` 宣告；使用者不需撰寫 `ros__parameters` 格式
- **唯一真值**：參數值只來自 YAML 檔（與執行中的暫存層），圖描述檔與 launch 只綁定 URI，不能覆寫參數值
- **執行中熱更新**：plugin 監看檔案變更 → 送出新值 → 下游以 `latest` 取得
- **型別驗證**：演算法註冊時宣告參數結構，啟動時自動驗證 YAML，編輯器據此產生參數表單
- **大型資源**：plugin 統一作為「快照提供者」，輸出 `fw::Snapshot<T>`，與建圖演算法輸出相同型別，下游不需區分來源

#### disk–RAM 共構（資料大於 RAM）

採**推送式工作集**，演算法不自行從 disk 拉取：

```
pose ──► [Map plugin] ──► Snapshot（只含已載入 RAM 的 tiles）──► 定位／規劃
            │  依 pose 預載周邊 tiles、LRU 淘汰
            ▼
          disk（tile 檔 / mmap）
```

- plugin 在背景執行緒做 IO 與預載，輸出的快照只含已在記憶體中的 tile；演算法不會因 disk IO 阻塞
- 缺少的 tile 明確標示為「不在工作集」，由演算法決定處理方式
- 淘汰：cache 以 `weak_ptr` 管理，仍被快照持有的 tile 不會被釋放
- 寫回：tile 不可變，可於背景將變更過的 tile 寫回 disk（write-behind），存檔不需暫停系統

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

- `FIELD`：成員名稱即 YAML key（可另指定），選填 `DEFAULT`、`RANGE`、`DESC`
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
- **檔案擁有者**：`fw_agent` 是 YAML、`.fw/pending/`、`.fw/history/` 的唯一寫入者；容器內的參數提案經 unix socket 交給 `fw_agent`，`fw params` CLI 亦經由 `fw_agent`
- 衝突：暫存期間檔案被外部修改時，差異畫面標示衝突，不直接覆蓋
- 寫檔前備份舊版本至 `.fw/history/`，可退回
- 演算法提出的值：filesystem plugin 可有「參數提案」輸入埠，提案同樣進入暫存層等待確認，生效時機見上方
  - 參數提案埠同樣是 EOS 的下游：收到 EOS 後，plugin 等 `fw_agent` 回報已寫入 `.fw/pending/` 才算收尾，`mode: job` 不會在提案送達前退出；連不上 `fw_agent` 時逾時，提案內容完整記入行程框日誌以免遺失
- 寫回時只修改對應 key 的文字，保留使用者的註解與格式

#### 資料檔輸出（地圖、軌跡、狀態）

參數以外的檔案（存檔的地圖、位姿圖、軌跡、評估結果、上次位姿等）**經 filesystem plugin 的寫入埠**輸出，block 不自行決定路徑、不直接開檔；函式庫必須在運算中自行讀寫檔案時，改用 `fw::File` 資源（§4.4）：

```
pose_graph ──ON_EOS 輸出 PoseGraphFile──► [out://maps/site/] ──► disk
amcl ──每 2 s 輸出 Pose──► [state://amcl_last_pose] ──► disk ──latest──► amcl（下次啟動）
```

- 路徑由 URI 決定，圖描述檔綁定，與參數同樣可在編輯器中看見與更換；寫入格式由 plugin 決定（框架提供通用的 `out://`：`.msg` 型別序列化為 mcap / YAML，其他型別由使用者以 plugin 擴充）
- 寫入在 plugin 的背景執行緒進行，block 不因 IO 阻塞；EOS 時 plugin 寫完才結束（plugin 也是 EOS 的下游）
- **需要寫入確認時**：寫入埠是送出即不管，block 不知道何時真正寫好。寫入 plugin 另提供 `SERVES`，block 以呼叫連線寫入，plugin 寫入並 fsync 後才回應（失敗時回錯誤）；例如「存檔」service 據此在檔案確實寫好後才回覆呼叫者：

  ```cpp
  CALLS(("save", fw::WriteFile<TsdfMap>, TIMEOUT(30s)), &MapSaver::on_saved)
  ```
- **狀態不是參數**：`state://` 寫入即生效、不經暫存層、不需確認，下次啟動直接讀取；參數則維持暫存層與 commit 流程
  - 第一次執行時檔案不存在、沒有值，讀取端應宣告 `fw::Optional`（`state://` 不是「保證初值」來源，不適用 R2 豁免）
- 同一資料檔只能有一個寫入者（寫入埠或 `read_write` 的 `fw::File`），由編輯器與 `fw_container` 載入時檢查；以**解析後的實際路徑**比對，不是 URI 字串（`out://maps/a.db` 與 `data://maps/a.db` 可能是同一個檔案）
- `fw_agent` 只擁有參數與專案設定（YAML、`.fw/`、manifest），資料檔由容器內的 plugin 寫入，兩者的檔案範圍不重疊；唯一例外是行程框停止時的手動還原（`fw data restore`），此時沒有 plugin 持有該檔案

### 4.9 components：圖形化編輯器

- 讀取 **manifest（JSON）** 取得所有可用 driver、algorithm、filesystem 項目、共享資源及其埠與參數
- 拖拉 block、拉線連接埠；型別不符時即時提示
- **行程框**：同一框內的 block 由同一個 `fw_container` 執行（框架直接傳遞、零複製）；跨框連線標示為「會序列化」
- 檢查規則以附錄 C 為準，`fw_container` 載入時做同一套檢查；編輯器另顯示各處理函式的 `USES` / `EMITS`
- 指定哪些輸出要暴露給 transport 層
- **產出**：圖描述檔 + ROS 2 launch 檔（每個行程框一個 `fw_container` 行程，另含 `fw_agent`；不含參數值），改圖不需重新編譯。正式部署直接以 `ros2 launch` 執行時，`fw_agent` 同樣會啟動
- 可將行程框「凍結」為編譯期融合（§4.10 B）
- **替換 block**：埠名稱與型別相容時一鍵替換（例如相機 driver ↔ mcap driver），live 與重播版各存一份圖描述檔，不做圖檔繼承
- 「未儲存的參數變更」面板（§4.8）
- 支援為尚未存在的 block 產生 `.cc` 骨架（含註冊巨集），使用者只填函式本體；既有檔案不覆蓋

manifest 產生方式：提供 `fw manifest` 工具，載入所有 `.so` 後輸出 registry 內容；建置時亦自動輸出 manifest JSON。只能在特定平台編譯的 block（如僅有 arm64 版 SDK 的 driver）不會出現在其他平台的建置中，編輯器可透過 `fw_agent` 讀取目標機器上的 manifest。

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

框內連線不是 ROS topic，`ros2 topic echo` 看不到。框架提供 **tap**：可選擇將任一內部連線同步發佈至 ROS 2 或錄製至 mcap，只在開啟時序列化。

### 4.11 除錯控制介面與 fw_agent

控制分為兩種使用者，走不同通道：

| 使用者 | 操作 | 通道 |
|---|---|---|
| 工程師除錯（編輯器、CLI） | 執行統計、開關 tap、暫存參數 diff / commit、讀寫專案檔案、啟動與停止整張圖、健康狀態 | WebSocket（經 `fw_agent`） |
| 機器人上的其他程式 | 執行期啟用 / 停用行程框 | ROS 2 Lifecycle 標準 service（行程框本身即 LifecycleNode，不另做自訂 service） |

- 執行期由程式修改參數時，走 filesystem plugin 的「參數提案」輸入埠（§4.8），同樣進入暫存層
- 其他程式要對圖內演算法下指令（結束建圖、全域定位等），經 `ros_service_in` 呼叫圖內 `SERVES` 的 block（§4.3、§4.7），屬資料流的一部分，不是控制介面
- **`fw_agent`**：每台機器一個常駐程式；對內以 unix socket 與本機各 `fw_container` 溝通，對外提供 WebSocket；負責讀寫機器上的專案設定檔（YAML、`.fw/pending/`、`.fw/history/`、manifest，為唯一寫入者；資料檔由容器內的 plugin 寫入，見 §4.8）與啟動、停止行程框；包含於產生的 launch 檔中。目前只支援單機
- **權限**：預設只接受本機連線；遠端連線需 token
- **圖一致性**：容器回報執行中的圖描述檔 hash，與編輯器開啟的版本不同時提示
- **不支援執行中改圖**：新增、移除 block 或改連線需重啟該行程框；參數可熱更新
- **不影響即時性**：控制請求在容器內獨立的低優先執行緒處理；統計每秒推送一次
- **多客戶端**：同時修改同一參數時後寫覆蓋，並通知其他已連線的客戶端

### 4.12 transport

- 每個外部協定一個 adapter（ROS 2 msg、gRPC/protobuf、WebSocket/JSON），方向為對外送出；接收既有 ROS topic 見 §4.7 的 ROS 輸入模板
- 前期以 `.msg` 為來源；後期以 IDL 自動產生欄位一致的對外轉換程式（§4.5）
- 僅語意不同的映射（座標系、單位換算）需手寫
- 在圖上為最外圈的特殊 block
- **TF 輸出**：內建 `tf_out`，把 `Transform`（含 parent / child frame）輸出為 `/tf`，標記為 static 的連線輸出為 `/tf_static`；Nav2 等以 TF 取得位姿的下游直接使用

---

## 5. 橫切關注點

- **生命週期**：每個行程框（`fw_container`）為 ROS 2 Lifecycle Node（configure → activate → deactivate → shutdown），統一處理參數載入失敗、感測器斷線；框內 block 經描述子收到對應回呼
- **生命週期語意**：
  - **deactivate 是正常停止，已進框的資料完整處理**：停止 driver、計時器與 `ros_service_in` 接收新請求 → 整個行程框排空（§4.3「資料的狀態」）→ 呼叫 `ON_DEACTIVATE`。停止源頭（含等待進行中的外部送入）、driver join 與排空合計受行程框 `stop_timeout` 限制（預設 5 s）；含長時間處理函式（全域 BA、最終優化）的行程框應自行調大
  - deactivate → activate：佇列已在排空時處理完；block 內部狀態與 `latest` 值保留；排空後仍被提供者持有的 `Responder` 失效（其呼叫者已收到逾時），activate 後不會收到舊呼叫的回應
    - 文件說明：保留的狀態可能已過時（如 ESKF 的上一筆時間、追蹤中的目標）；對時間敏感的演算法應宣告 `ON_ACTIVATE` 自行重置
  - **activate 順序**：filesystem 資料來源中已有初值者（「保證初值」的來源必定有，`state://` 有檔案時也有）先送出所有初值，再啟動 driver 執行緒與 `PERIOD` / `ON_PERIOD` 計時；block 第一次執行時這些值必定已到位
  - cleanup → configure（**乾淨重啟**）：框架銷毀所有 block 實例、共享資源、佇列與 `latest` 值，join 所有 driver 執行緒後重新建立，保證不殘留前一次的狀態
  - 同一行程內無法保證乾淨的情況，改為重啟整個行程（由 `fw_agent` 重新啟動該行程框）：停止源頭（含等待進行中的外部送入）、driver join 與排空未在 `stop_timeout` 內完成（執行緒無法強制終止；這是唯一會丟失已進框資料的停止方式，屬異常），或 block 宣告 `OPTIONS(RESTART_PROCESS)`（使用了無法由框架清除的全域 / static 狀態）
- **行程框崩潰**（段錯誤、被系統終止）：`fw_agent` 監看所有行程框，處理方式由圖描述檔逐框設定，預設只回報、不自動重啟；要自動重啟時，由使用者明確設計退避與上限：

  ```yaml
  boxes:
    vo:     { on_crash: report }                                         # 預設：回報 error，不重啟
    fusion: { on_crash: restart, restart_backoff: 2s, max_restarts: 3, restart_window: 10m }
  ```

  - 重啟走乾淨啟動流程（configure → activate），不保留崩潰前的狀態；需要接續的狀態由演算法寫入 `state://`（§4.8）
  - 超過上限即停止重啟並回報 error；其他行程框不受影響，收到的跨框 trigger 輸入逾時時依健康狀態規則轉為 degraded
  - `mode: job` 下任一行程框崩潰且不再重啟時，整個 job 以失敗結束（非零結束碼），不會無限等待它的 EOS
- **block 健康狀態**：每個 block 有 `ok / degraded / error` 狀態，來源為框架自動偵測（例外頻率、driver 未呼叫 `ctx.eos()` 即結束、trigger 輸入逾時無資料、deadline）與 block 主動回報（`ctx.report(degraded, "imu timeout")`）。框架不猜測，出錯時的處理由圖描述檔逐 block 設定：

  ```yaml
  imu:      { driver: imu, on_error: restart, restart_backoff: 2s }  # 重新執行 run()
  tracking: { algorithm: tracking, on_error: stop_box }              # 整框轉入 error
  export:   { algorithm: map_export, on_error: report }              # 只回報（預設）
  ```
- **可觀測性**：內部連線經 tap 可錄製為 mcap，形成「錄製 → 重播 → 除錯」閉環（重現輸入資料，不保證確定性）
- **執行統計**：計數器與直方圖以 atomic 更新（寫入在排程器既有的 block 鎖內，不另加鎖），讀取統計不取排程器的鎖，控制通道讀取不會延後排程；預設佇列會丟資料，統計讓丟棄不再無聲無息。內容：
  - 每個輸入埠：收到筆數、佇列溢出、排空丟棄；**等待時間**（可執行 → 開始執行，實際時間，即排程器造成的延遲）與**受阻時間**（到達 → 可執行，只計等過 latest 的資料），兩者分開
  - 每個輸出埠：送出筆數、**資料年齡**（送出時的 ROS 時鐘 − 信封時間戳記），包含框架之前的感測器與 driver 延遲；只在實際時間且時鐘與時間戳記同步時有意義，時間戳記被演算法覆寫、`Msg<T>` 轉送、`PERIOD` 輸出時意義不同（文件說明）；時間戳記晚於 ROS 時鐘時另計次數，不計入年齡；`lossless` 重播時不計（M3）
  - 每個處理函式：呼叫次數、例外次數、執行時間、合併與排空丟棄的 `PERIOD` 觸發
  - 延遲以固定大小的對數直方圖統計平均、p95、最大值（解析度約 12%，記憶體固定）；樣本少於 20 筆時 p95 即最大值，顯示時附樣本數
  - **框架主動丟棄的資料一律依原因計入**：佇列溢出、sync 未配對、排空時的受阻資料、遲到的回應。編輯器將其標示於連線與 block 上
- **拆分粒度指引**（說明文件）：緊耦合的估測器（如 FAST-LIVO2 的 ESIKF，每幀共用完整狀態與地圖）做成單一 block，地圖為私有狀態；只在能帶來並行、重用、可觀測性或行程隔離時才拆分。**例外：高頻輸出與慢速計算不可放在同一 block**（如 IMU 傳播與 40 ms 的滑動視窗優化），否則高頻輸出被不重入擋住；拆成兩個 block，傳播端以 `latest` 讀取最新狀態。框架會以跨處理函式阻塞偵測（§4.3）提示。範例專案比文件更有說服力，以 ORB-SLAM3、LeGO-LOAM、FAST-LIVO2 範本示範
- **發布形式**：框架以 **installed package** 發布（例如 `.deb`，安裝至 `/opt/fw`，提供 arm64 與 amd64 兩種架構），使用者看不到也不需要框架原始碼。內容包含 header、函式庫、CMake config（`find_package(fw)`）、`fw` CLI（`new` / `manifest` / `editor` / `launch` / `params` / `data`）、`fw_container` 執行檔、內建 block 與 filesystem plugin。使用者專案以 `fw new <name>` 產生骨架，專案內不含任何框架檔案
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
- [ ] `.msg` 作為 IDL；`cv::Mat`、點雲的 TypeAdapter
- [ ] 跨行程框連線轉為 ROS 2 pub/sub，兩個 `fw_container` 互通；QoS 由連線宣告推導
- [ ] 內部連線 tap 與 mcap 錄製
- [ ] block 內部執行緒：`THREADS` 宣告、`ctx.threads()`、`fw::parallel_for`、預算檢查、debug 偵測
- [ ] 行程內型別標記
- [ ] 跨框型別須含 `Header` 的檢查
- [ ] `FW_REGISTER_ROS_INPUT` 固定埠模板、`tf_in` / `tf_out`、呼叫連線（`CALLS` / `SERVES`、`fw::Reply`、`fw::Responder`、逾時與 `MAX_INFLIGHT`、EOS 規則）、`ros_service_in` / `ros_service_out`

### M3：manifest、圖描述檔與 launch
- [ ] registry → `fw manifest` 輸出 JSON；建置時自動輸出
- [ ] 圖描述檔格式定案；圖描述檔 → ROS 2 launch 檔產生器
- [ ] `FW_REGISTER_MCAP_DRIVER` 固定埠模板、即時 / `lossless` 播放模式、依 bag 記錄時間合併送出、發布 `/clock`
- [ ] `PERIOD` 於模擬時間跳躍時的跳過 / `catchup` 行為
- [ ] `ctx.eos()`、EOS 傳遞、`ON_EOS`、`mode: job / service`；跨框 EOS 控制 topic；R6（EOS 判定只看 trigger / sync 連線）
- [ ] block 健康狀態（例外頻率、driver 執行緒結束、`ctx.report`）與 `on_error: report / restart / stop_box`
- [ ] installed package 打包（`.deb`，arm64 / amd64）與 `fw new` 專案骨架

### M4：filesystem 與共享狀態
- [ ] URI 定址與 plugin 介面（pluginlib）
- [ ] 內建 YAML 參數 plugin（以輸出埠送出參數，每個行程框各一份實例）
- [ ] `fw_agent` 核心：unix socket、專案檔案唯一寫入者；自本里程碑起納入產生的 launch 檔
- [ ] 行程重啟（`RESTART_PROCESS`、driver 執行緒無法收回時）由 `fw_agent` 執行；行程框崩潰監看與 `on_crash: report / restart`（退避、上限）
- [ ] 熱更新與參數 schema 驗證
- [ ] `FW_PARAMS`：欄位、群組、`PERSIST` 策略
- [ ] 參數暫存層、`.fw/pending/` 落地、批次 commit、衝突偵測、`.fw/history/` 備份
- [ ] `fw params diff / commit / discard`
- [ ] 保留註解與格式的 YAML 寫回
- [ ] `fw::Snapshot<T>` 切塊快照
- [ ] `fw::Shared<T>`：資源埠、排程器分派時取鎖（取不到即延後、不占 worker）、固定順序取鎖、版本事件
- [ ] 鎖策略 `writer_pref` / `versioned`（`fw::TiledMap<T>`、存活版本數警示）、非阻塞讀取
- [ ] disk–RAM 共構工作集 plugin
- [ ] 資料檔寫入埠：通用 `out://`、`state://` plugin，背景寫入，EOS 時寫完才結束
- [ ] `fw::File` 檔案資源與 `data://` plugin（`create_if_missing`、`backup_on_open` 保留 N 份與 clean / after_crash 標示、`after_crash`、驗證函式、`copy_on_open`）、靜態獨占檢查、生命週期回呼的資源參數；`fw data backups / restore`
- [ ] 寫入 plugin 的 `SERVES` 寫入確認（`fw::WriteFile<T>`）

### M5：內建演算法與同步
- [ ] Gate / Switch / Select（泛型埠、型別擦除）、基本運算
- [ ] `sync` 觸發策略、`ON_SYNC`、`SYNC_TIMEOUT` 逾時處理函式；R3（sync 埠不可在環上）的載入檢查

### M6：圖形編輯器與 fw_agent（M3 圖描述檔格式定案後可與 M4、M5 並行）
- [ ] `fw_agent` WebSocket 介面、遠端檔案讀寫、啟動 / 停止行程框、token 權限
- [ ] 容器控制通道：統計推送、tap 開關、健康狀態、圖描述檔 hash
- [ ] 讀 manifest、拖拉 block、拉線、型別檢查
- [ ] 行程框、跨框成本標示、共享資源與行程內型別規則檢查
- [ ] 環的規則檢查與標示、環上可能丟資料的連線警示、`STREAM` 輸出接到深度 1 的警示、呼叫連線規則與逾時鏈、資料檔單一寫入者、CPU 預算顯示
- [ ] 匯出圖描述檔與 launch 檔、產生 block 骨架
- [ ] 替換 block（埠相容檢查）
- [ ] 未儲存的參數變更面板（依群組勾選、批次寫回）

### M7：transport 與編譯期融合
- [ ] 內部型別 IDL 與程式碼產生（視需要）
- [ ] ROS 2 對外 adapter、gRPC、WebSocket adapter
- [ ] `fw freeze` 編譯期融合

### TODO：effector（致動器）
- [ ] 獨立的 effector 型別（馬達、機械手臂、雲台等），可接收命令輸入並回送回授；driver 維持只有輸出

### TODO：GPU 資源預算
- [ ] 比照 `THREADS`，block 可宣告 GPU 使用（裝置、記憶體上限、stream 數）；行程框載入時檢查總量，超出時警示

### TODO：多機
- [ ] 行程框指定 `host:`，各機 `fw_agent` 分別啟動所屬行程框

### TODO：批次處理（事後加入成本低，不影響既有 API）
- [ ] `fw::Stream<T>&` 輸出：一次呼叫輸出多筆，返回後依序送出，每筆繼承時間戳記
- [ ] 信封 `batch{id, index, count}`：由 `Stream` 產生，經一進一出的 block 自動繼承
- [ ] 內建 `Collect` block：收齊同一 batch 的 count 筆後輸出；需有逾時或錯誤傳遞，避免資料遺失時永久等待

---

## 7. 風險與對策

| 風險 | 影響 | 對策 |
|---|---|---|
| 自有排程器需自行維護 | 開發與除錯成本增加 | M1 即以實測驗證；執行統計協助定位問題 |
| 框內連線不可被 ROS 工具觀察 | 除錯不便 | tap 機制可選擇發佈至 ROS 2 或錄製 mcap |
| 跨行程仍需序列化 | 大資料跨行程延遲高 | 行程切分原則；後期評估支援共享記憶體的 RMW（rmw_zenoh、iceoryx 系列） |
| `fw::Shared<T>` 鎖爭用 | 長時間演算法拖慢其他存取者 | 屬使用者責任，框架不阻擋；區域鎖介面；`versioned` 或非阻塞讀取保護即時讀取端；優先使用 `Snapshot` |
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
- [ ] 圖描述檔格式（JSON 或 YAML）與版本管理
- [ ] 編輯器技術選型（Web：React Flow / Rete.js；或桌面：Qt NodeEditor）
- [ ] 後期是否自訂 IDL（自訂、FlatBuffers 或持續沿用 `.msg`）
- [ ] `fw::Shared<T>` 區域鎖介面的設計
- [ ] 錯誤處理後期項目：watchdog、deadline
- [ ] 是否需要 Python 撰寫 algorithm 的支援

---

## 附錄 A：註冊 API 速查

**註冊巨集**

| 巨集 | 用途 | 章節 |
|---|---|---|
| `FW_REGISTER_ALGORITHM(fn, ...)` | 純函式 block | §4.1 |
| `FW_REGISTER_ALGORITHM_CLASS(Cls, ...)` | 有狀態 block（`operator()` 或 `ON` 指定的成員函式） | §4.1 |
| `FW_REGISTER_DRIVER(run, PARAMS(T), OUTPUTS(...))` | 主動式 driver | §4.7 |
| `FW_REGISTER_MCAP_DRIVER(name, OUTPUTS(...))` | mcap 重播固定埠模板 | §4.7 |
| `FW_REGISTER_ROS_INPUT(name, OUTPUTS(...))` | 既有 ROS topic 固定埠模板 | §4.7 |
| `FW_REGISTER_ROS_SERVICE_IN(name, SrvType)` / `_OUT` | ROS service 接入呼叫連線 | §4.7 |
| `FW_REGISTER_TYPE(T, "pkg/Name")` | 非 `.msg` 型別的穩定型別 ID | §4.5 |
| `FW_PARAMS(T, GROUP(...), ...)` | 參數結構 | §4.8 |

**註冊巨集內的子句**

| 子句 | 意義 | 章節 |
|---|---|---|
| `INPUTS((name, T, trigger / latest / sync, ...))` | 輸入埠 | §4.3 |
| `OUTPUTS((name, T [, STREAM(n)]))` | 輸出埠；`STREAM(n)` 逐筆資料流 | §4.3 |
| `ON((name, T, trigger), &Cls::fn [, MAX_WAIT(t)] [, USES(...)] [, EMITS(...)])` | trigger 埠的處理函式 | §4.1 |
| `ON_SYNC(((name, T), ...), &Cls::fn [, USES(...)] [, EMITS(...)])` | 一組 sync 埠的處理函式 | §4.1 §4.3 |
| `USES(name, ...)` / `EMITS(name, ...)` | 處理函式用到的 latest 埠、資源、呼叫埠 / 可能送出的輸出 | §4.1 |
| `ON_EOS(&Cls::fn [, USES] [, EMITS])`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP(&Cls::fn [, USES(資源)])` | 生命週期回呼 | §4.1 §5 |
| `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])` / `PERIOD(t [, catchup])` | 定時處理函式 / 只有定時觸發的 block | §4.1 §4.3 |
| `SYNC_TIMEOUT(t, &Cls::fn [, USES] [, EMITS])` | `sync` 逾時處理函式 | §4.3 |
| `CALLS((name, Srv [, MAX_INFLIGHT(n)] [, TIMEOUT(t)]), &Cls::on_reply [, USES] [, EMITS])` | 呼叫者 | §4.3 |
| `SERVES((name, Srv), &Cls::serve [, USES] [, EMITS])` | 提供者 | §4.3 |
| `RESOURCES((name, T, read / write [, NONBLOCKING]))` | 共享資源；`fw::File` 用 `read` / `read_write` | §4.4 |
| 埠選項 `INIT(v)`、`QUEUE(n, drop_oldest / drop_newest)`、`MAX_WAIT(t / fw::unbounded)` | 初值、佇列、容許等待時間 | §4.3 |
| `OPTIONS(FW_REENTRANT, THREADS(n), RESTART_PROCESS, SYNC_EXACT, MAX_WAIT(t))` | block 層級選項 | §4.1 §4.3 |
| `GROUP(name, PERSIST(ask / never) [, APPLY(immediate)], FIELD(...))`、`FIELD(x, DEFAULT, RANGE, DESC)` | 參數群組與欄位 | §4.8 |

**執行期型別與介面**

| 名稱 | 用途 | 章節 |
|---|---|---|
| `Msg<T>` | 信封（時間戳記 `stamp()`），持有 / 轉送零複製 | §4.2 §4.3 |
| `fw::Optional<T>&`（輸出）、`fw::Optional<const T&>` / `fw::Optional<Msg<T>>`（latest 輸入） | 可選輸出、無值輸入 | §4.1 §4.3 |
| `fw::Read<T>`、`fw::Write<T>`、`fw::Optional<fw::Read<T>>` | `fw::Shared<T>` 存取 | §4.4 |
| `fw::Snapshot<T>`、`fw::TiledMap<T>` | 切塊快照、copy-on-write 容器 | §4.4 |
| `fw::File`（`path()`）、`fw::Mmap<T>` | 檔案資源 | §4.4 |
| `fw::Reply<Srv>`、`fw::Responder<Srv>`、`fw::WriteFile<T>` | 呼叫連線、寫入確認 | §4.3 §4.8 |
| `fw::TfBuffer` | `tf_in` 的輸出 | §4.7 |
| `fw::DriverContext`：`ok()`、`emit()`、`eos()`、`params()` | driver | §4.7 |
| `ctx`：`call()`、`report()`、`threads()`；`fw::parallel_for` | block 執行期 | §4.3 §5 |
| 生命週期回呼（以 `ON_CONFIGURE` 等宣告，不依名稱偵測） | 可 `USES` 資源；`ON_EOS` 另可 `USES` latest 並 `EMITS` | §4.1 §5 |

## 附錄 B：圖描述檔中已出現的鍵

格式（JSON / YAML）與版本管理仍待決（§8），以下為設計中已用到、格式定案時須涵蓋的內容：

| 層級 | 鍵 | 章節 |
|---|---|---|
| 圖 | `version`、`ros_distro`、`use_sim_time`、`mode: service / job` | §4.3 §4.7 |
| 行程框 | `workers`、`priority`、`stop_timeout`、`stats_window`、`detection_min_samples`、`on_crash: report / restart`、`restart_backoff`、`max_restarts`、`restart_window` | §4.3 §5 |
| block 實例 | `algorithm` / `driver` / `transport`、`params`（URI）、`threads`、佇列深度、`MAX_WAIT`、`on_error: report / restart / stop_box`、`restart_backoff` | §4.3 §5 |
| 資源 | `type`、`policy: writer_pref / versioned`、`store`；`fw::File`：`plugin`（URI）、`create_if_missing`、`backup_on_open`、`keep`、`after_crash: use_as_is / restore_last_clean`、`copy_on_open` | §4.4 |
| 連線 | 端點、URI 來源、跨框 QoS 覆寫、`static`（`tf_out`） | §4.3 §4.12 |
| 其他 | `taps`（錄製 / 發佈）、`expose`（transport 對外名稱） | §4.10 §4.12 |

## 附錄 C：載入時檢查（編輯器與 `fw_container` 共用同一套）

| 檢查 | 結果 | 章節 |
|---|---|---|
| 埠型別一致、泛型埠型別變數一致 | 錯誤 | §4.5 §4.6 |
| 跨框連線的型別含 `std_msgs/Header`；行程內型別、`Shared` 不可跨框 | 錯誤 | §4.4 §4.5 |
| R1 環上至少一條 `latest`；R2 環上 `latest` 有初值；R3 `sync` 不在環上（呼叫連線視為 trigger；以處理函式為單位分析） | 錯誤（R2 附修改提示） | §4.3 |
| 多個 `trigger` 埠未以 `ON` 指定處理函式；一般函式形式同時有 `PERIOD` 與 trigger / sync 埠 | 編譯期 `static_assert` | §4.1 附錄 D |
| 一般函式形式的 block 沒有任何觸發來源（trigger / sync 埠或 `PERIOD`） | 編譯期 `static_assert` | 附錄 D |
| 多個資料處理函式時 `INPUTS` 含 trigger / sync 埠；`USES` / `EMITS` 引用不存在或不允許的名稱；latest 埠無人 `USES`、輸出無人 `EMITS`；兩組以上 sync | 編譯期錯誤 | §4.1 |
| 處理函式呼叫未 `USES` 的呼叫埠 | 執行期錯誤（依 block 例外處理） | §4.1 |
| 輸入埠接兩條以上上游（fan-in） | 錯誤 | §4.3 |
| 生命週期回呼 `USES` 的 latest 埠未接到「保證初值」來源 | 錯誤 | §4.1 §4.8 |
| 多個資料處理函式的 block 宣告 `FW_REENTRANT` | 編譯期錯誤 | §4.1 |
| `INIT` 寫在 trigger / sync 埠上 | 編譯期錯誤 | §4.3 |
| 註冊巨集的子句、觸發策略、選項不是已知關鍵字（含埠型別有頂層逗號造成的錯位） | 編譯期錯誤，提示以 `using` 取別名 | 附錄 D |
| `Snapshot` 單一寫入者；資料檔單一寫入者（依實際路徑）；`fw::File` 單一 `read_write` | 錯誤 | §4.4 §4.8 |
| 呼叫連線：單一提供者、同框、不可呼叫自己 | 錯誤 | §4.3 |
| 呼叫鏈逾時外層不大於內層 | 警示 | §4.3 |
| `STREAM(n)` 接到明確設得更小的佇列；環上連線可能丟資料 | 警示 | §4.3 |
| `mode: job` 接有永不結束的資料源頭 | 警示 | §4.3 |
| worker 數 + `THREADS` 超過核心數 | 警示 | §4.3 |
| 描述子 ABI 版本不符 | 拒絕載入 | §5 |

## 附錄 D：實作約定（M1 起）

| 項目 | 約定 |
|---|---|
| 程式碼語言 | 原始碼註解、編譯期與執行期錯誤訊息、警示一律使用英文；設計文件維持中文 |
| ROS 依賴範圍 | 核心（描述子、registry、排程器）不依賴 ROS 2，可在任何平台建置與測試；LifecycleNode、ROS 時鐘、pub/sub 為獨立目標，於 Humble 環境建置 |
| 時間戳記 | `fw::Time` 為 ROS 時鐘的 int64 奈秒，可與 `builtin_interfaces/Time` 無損互轉 |
| 函式參數順序 | 依位置對應，型別與宣告不符時編譯期報錯。單一處理函式：`INPUTS` 依序 → `RESOURCES` 依序 → `OUTPUTS` 依序；多個處理函式：見 §4.1 參數順序表 |
| 內建數值型別 ID | `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string` |
| `INIT(v)` 時間戳記 | 0 |
| 一般函式形式的觸發來源 | 恰好一個（單一 trigger 埠、一組 sync 埠或 `PERIOD`）；零個或多個皆為編譯期錯誤，多個時改用 `FW_REGISTER_ALGORITHM_CLASS` 搭配 `ON` / `ON_PERIOD` |
| `Msg<T>&` 輸出 | 用於轉送收到的訊息，或以 `fw::make_msg(v, stamp)` 明確指定時間戳記；未設值時拋出例外（依一般 block 例外處理），可能不輸出時改用 `fw::Optional<Msg<T>>&` |
| ABI 標記 | 版本號 + 架構 + 編譯器主版本（如 `1/arm64/gcc11`），三者皆須相符 |
| 註冊巨集的關鍵字 | 子句、觸發策略、選項不是全域巨集（以 token 黏接轉為內部巨集，不汙染命名空間）；每個位置都檢查是否為已知關鍵字，拼錯即編譯期報錯 |
| 埠型別的逗號 | 埠型別不可含頂層逗號（如 `std::map<K, V>`），須先以 `using` 取別名；錯位會被關鍵字檢查抓到並提示改法。`INIT(...)` 的值可含逗號（由 `INIT` 的括號保護） |
| M1 的子圖描述 | 圖描述檔格式待 M3 定案（§8），M1 先以程式碼中的 `GraphSpec` 結構建圖（測試與範例使用）；R1–R6 等載入時檢查作用於 `GraphSpec`，M3 的檔案解析產出同一結構 |
| `ON_PERIOD` 的語法順序 | `ON_PERIOD(t, &Cls::fn [, catchup] [, USES] [, EMITS])`：處理函式固定在第二個位置，選項在後（與 `ON` 一致）。前處理器無法分辨第二個參數是 `catchup` 還是 `&Cls::fn`（對 `&` 做 token 黏接會編譯失敗），因此 `catchup` 放在選項位置 |
| activate 內的順序 | `ON_ACTIVATE` → filesystem 來源送出初值（M4）→ 啟動計時器與 driver；block 在第一筆資料前完成重置 |
| 即時時鐘下的 `PERIOD` | 前一次觸發尚未執行時，新的觸發合併並計入統計（`coalesced_ticks`）；落後超過一個週期時跳過錯過的週期。`catchup` 只在模擬時間跳躍時生效（M3） |
| 跨處理函式阻塞偵測的視窗 | 每個 `stats_window`（預設 1 s）結束時評估一次；判定所需的樣本數規則見 §4.3。到達間隔只記筆數與首末時間，不保留每筆時間，記憶體固定 |
| 未連線的輸入 | 載入時警示：trigger 埠未連線（永不觸發）、latest 埠未連線且無 `INIT` 又被非 Optional 參數使用（處理函式永不執行） |
| 需要重啟行程時的容器 | `stop_timeout` 內未停止的執行緒無法收回；容器保留其內部狀態直到行程結束（不釋放，避免執行緒存取已釋放的記憶體），由 `fw_agent` 重啟（M4） |
| 外部送入資料 | `Container::push("block.input", Msg<T>)` 由行程框外送入資料，M2 的跨框接收端與測試使用。只收 `Msg<T>`（由 `fw::make_msg` 建立），確保資料本體不是 const 物件，取值參數移交所有權時才合法（§4.2）。與生命週期同步：只在 active 時接收，deactivate 一開始即停止接收，與 cleanup 互斥。停止接收以旗標實作，push 在取鎖前後各檢查一次，deactivate 只需等待已進行中的少數 push（不受讀寫鎖偏向讀取端影響），這段等待計入 `stop_timeout`。M2 的跨框接收端在 push 回傳 false 時，以「deactivate 期間拒收」計入統計 |
| 生命週期回呼拋出例外 | 可回復的轉換（`ON_CONFIGURE`、`ON_ACTIVATE`）失敗即中止轉換；無法回復的轉換（`ON_DEACTIVATE`、`ON_CLEANUP`，資料已排空、源頭已停）照常完成，例外記入日誌與該回呼的統計，交由健康狀態處理（M3） |
| 阻塞偵測的紀錄範圍 | 只在偵測會生效的埠上記錄（不可重入、兩個以上資料處理函式的 block 的 trigger 埠，且非 `MAX_WAIT(fw::unbounded)`），紀錄量以一個統計視窗為上限 |
