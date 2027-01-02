# 4.3 執行與觸發模型

> fw 框架計畫 · [目錄](README.md)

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
  - **多組**：一個 class 可有多個 `ON_SYNC`，各為獨立的一組：各自配對、佇列、逾時與統計（`SyncStats.handler`）。一個埠只屬於一組。`ON_SYNC` 內可寫 `SYNC_EXACT` 或 `SYNC_SLOP(t)`，沒寫的用 `OPTIONS` 的；描述子記錄每組解析後的結果。有兩組以上時，`SYNC_TIMEOUT` 必須緊接在它等待的 `ON_SYNC` 之後（編譯期檢查）。函式形式與 behavior tree 維持一組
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
  - 沒有下游可接續而 block 自己還有下一筆可執行時，同一執行緒接著跑它；連續 16 次後若 pool 裡有工作在等，改為排到 pool 尾端（2026-11-13）。否則每次執行完都還有下一筆的 block（每次 tick 都再要求 tick 的 `Repeat(-1)` 樹、進來的速度不低於處理速度的輸入）會一直佔住該 worker，已排進 pool 的其他工作永遠輪不到；`workers: 1` 時整個框停住
  - **在 worker 上等資源**（2026-11-13）：`ON_EOS`、行為樹結束時的 halt、重啟時的生命週期回呼不經由 claim，而是在 worker 上等到資源為止。claim 一成立就持有資源，但它的工作可能還在 pool 裡排隊；所有 worker 都在這樣等時（`workers: 1` 時只要一個）那份工作永遠不會執行，框鎖死。因此 worker 進入等待時 pool 補一條替身執行緒（套用同樣的框優先權）接手 pool 裡的工作，原 worker 拿到資源後替身做完手上那件就離開。只用於框的 worker pool；plugin 的寫入執行緒不補（它的回呼必須留在同一條執行緒上）
    - 2026-11-16 補定：替身是框架自己的執行緒，行程執行緒數的檢查（下方「執行緒預算」的執行期檢查）要扣掉執行中的替身。原本沒扣：兩個以上的 worker 同時在等資源、而且等過一個 `stats_window` 時，框會印出 `exceeds its thread budget`，把人引向 OpenMP 之類不相干的方向（讀程式發現，以 `threads` 的 `a_stand_in_is_not_a_thread_over_the_budget` 重現：修正前 3/3 失敗）。統計中的 `process_threads.current` 也因此不含替身。替身離開時先減計數、執行緒才真的結束，中間有極短的時間多算一條
    - 較乾淨的做法（未做，下次改到這一帶時再評估）：讓 `ON_EOS`、halt、重啟的回呼也成為 claim 處理的待執行工作（如同 `tick_pending`），和一般工作排同一個 FIFO 等待名單、不占 worker，替身與 1 ms 的輪詢就都不需要。要動到 EOS 與重啟的時序
- **跨行程框**：邊界轉為 ROS 2 pub/sub，接收端再進入框架排程器
  - topic 名稱 `/_fw/<來源框>/<block>/<port>`，每個輸出埠一個 topic；同一輸出接到多個框時共用該 topic，各接收框各自訂閱（依用途最多兩個，見 QoS）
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
- **同機快速連線 `link: shm`**（2026-11-18 定案，§6「同機快速連線」）：跨框連線可改走框架自己的共享記憶體 ring，不經 DDS。仍是兩個行程，框的隔離（崩潰、優先權、生命週期、函式庫、單框重啟）不變。動機：`ekf_nav` 的感測器資料（265 筆/秒）一筆的傳輸成本，Mac VM 上 rclcpp / Fast DDS 約 209 µs、ring 約 51 µs，延遲 p50 205 µs → 79 µs；ring 剩下的幾乎只有跨行程的那一次喚醒
  - **宣告**：連線長格式的 `link: shm | ros`。沒寫的跨框連線依這次執行的 **profile**：`dev`（預設）走 ros、`prod` 走 shm；寫了就固定，不隨 profile。profile 是執行的設定，不寫在圖裡：`fw launch --profile dev|prod`；產生的 launch 檔有 launch 參數 `profile`，預設為產生時給的值（`ros2 launch <file> profile:=dev` 可臨時切換），由它傳給每個 `fw_container --profile`。編輯器的 Run 一律 dev。profile 只決定這一件事；要讓 prod 改變其他行為須另外定案並寫在這裡
  - **只限同一台機器**：跨機台之後由 transport 層交握（§4.12），不經此路徑
  - `link` 只能寫在兩個框之間的連線上，寫在框內連線、URI 或 ROS 邊界上為載入錯誤。`fw check --profile` 印出每條跨框連線實際用的傳輸
  - **兩種傳輸的語意相同，只換傳輸**：ring 裡存的就是信封的位元組（時間戳記、序號、run id、型別名稱、內容），接收端走同一段程式（序號與遺失、run id、型別核對、EOS、統計、經 IngressLane 在 worker 上反序列化；小訊息由收件的執行緒直接投遞，見附錄 A「ROS 邊界的執行緒」）。flow（EOS 狀態）照舊走 DDS
  - **ring**：送出端擁有，每個輸出一條（接到多個框也只寫一次）；每個接收端（框 × 用途，同上方 subscription 的規則）在 ring 上有自己的登記與讀取位置。寫滿覆寫最舊的，送出端從不等接收端，卡住或崩潰的接收端不影響送出端。深度為連線推導的 depth，等同 DDS 的 keep_last(depth)；同機沒有傳輸遺失，reliable 與 best_effort 結果相同。被覆寫而沒讀到的，以序號缺口計入傳輸遺失
  - **訊息就地寫、就地讀**（2026-12-23 改；原本是「深度」個固定的格子，送出端與接收端各多複製一次）：資料區是一池緩衝區，加上「最近 depth 筆各在哪個緩衝區」的表。送出端直接序列化進緩衝區；接收端取一筆時登記自己持有它，反序列化完才放開，中間沒有複製。送出端寫下一筆時，取編號最小、沒有人需要的緩衝區：不是最後一筆、每個接收端都取過（或已被 depth 筆更新的蓋過）、沒有人持有。緩衝區的數量讓它一定找得到（depth + 接收端數 × (depth + 3) + 1），仍然從不等接收端；接收端持有超過 depth + 2 筆時，下一筆複製出來就放開。誰可以用哪個緩衝區由編號與持有數決定，規則寫成 TLA+ 模型（`fw/tests/model/ring.tla`），改之前先改模型：接收端要先核對編號才能說「取過了」，順序反了會掉資料，這一點測試十次才遇到一次，模型一秒就指出。接收端崩潰時持有的緩衝區，由同一框的下一個行程登記時放開（以 run id 認）
  - **占用的 `/dev/shm`**：緩衝區第一次用到才保留它的 pages（`posix_fallocate`），所以跟得上的接收端只占兩、三筆訊息的大小，落後的才占到深度那麼多；原本一開始就占「深度 × 最大訊息大小」（1080p 影像 `STREAM(8)` 約 50 MB，現在約 12 MB）。`/dev/shm` 不夠時：configure 失敗；執行中則最舊的一筆讓出位置（落後的接收端失去它），一個位置都沒有時該筆遺失；都只記錄一次，不會是寫入時的 SIGBUS
  - **沒有大小上限**：訊息超過緩衝區大小時，送出端換一段新的資料區，緩衝區至少加倍、且不小於該訊息（以 4 KB 為單位），並在舊資料區標記它的結尾，接收端讀完即換過去；兩種 profile 因此都沒有大小限制。容器內 `/dev/shm` 預設 64 MB，但 `fw new` 的開發容器以 `--ipc=host` 執行，用主機的 `/dev/shm`（`--shm-size` 此時被忽略，2026-11-18 實測：6.8 GB 對 64 MB），範本不必改
  - **latest（transient_local）**：接收端 activate 時從 ring 的最後一筆開始讀；非 latest 從登記當下的位置開始，不收登記之前的資料（同 volatile）
  - **交握**（2026-11-18 實作補定：改由 flow 帶，不另開 `/fw/<box>/links`）：每個輸出在 `fw_msgs/msg/FlowOutput` 多兩個欄位，`over_ros`（是否在 DDS 上送）與 `ring`（ring 的名稱，沒有時為空）。接收框本來就訂閱每個送出框的 flow（reliable、transient_local、depth 1），不必多一個 topic 與它的 entity。有 ring 的框在 configure 時就發一次 flow（原本只在 activate 與 EOS 時），job 的接收框才能在 activate 前接上。接收端自己的 doorbell 名稱寫在 ring 上它那一格，送出端看到就開啟。送出端行程重啟時 ring 名稱改變（新的 flow），接收端換過去，序號依 run id 重新起算（同 DDS）。接收端比對每個輸入：自己走 shm 而對方沒有 ring，或自己走 DDS 而對方 `over_ros` 為否，即兩邊的 profile 不同：記錄錯誤，收到這條連線的 block health 為 error（source `ros`），不會悄悄收不到；兩個方向都由接收端發現。`/dev/shm` 不可用時 configure 失敗並說明，不退回 DDS（框架不猜）
  - **喚醒**：每個接收框一個 doorbell（共享記憶體中的 futex 字）；送出端寫完一筆，接收端正在睡時才喚醒它。有 shm 輸入的框多一條 shm 收件執行緒：醒來後取出各 ring 的新資料，交給該輸入的 IngressLane（同 DDS 從資料執行緒進來）。這條執行緒屬框架（同 tap 執行緒），不計入執行緒預算
  - **job 模式**：「等接收框都就緒」看接收端在 ring 上的登記；結束前「等已送出的被收到」看各接收端的讀取位置，上限同為 `eos_timeout`
  - **清理**（2026-11-18 實作補定：名稱帶 pid 與 ROS domain，不帶 run id）：segment 名稱為 `/fw.<uid>.d<ROS_DOMAIN_ID>.<box>.<pid>.<n>.<ring|data|bell>`。外層行程知道內層的 pid（run id 是內層自己抽的），內層結束後即刪除該 pid 的 segment；新的內層 configure 時刪除同一框、其行程已不存在的 segment。domain 在名稱裡：ctest 平行跑的測試各在自己的 domain，同名的框不會互刪。物件（ring、doorbell）釋放時刪除自己的 segment
  - **job 的 activate 與 flow**（2026-11-18 實作時發現）：`Container::activate` 持有 lifecycle 鎖呼叫 `before_start`（等接收框就緒），而資料執行緒的 flow callback 在 `apply_flow` 裡讀 `state()` 要同一把鎖，於是 activate 期間到達的 flow 卡住資料執行緒。走 DDS 時 `before_start` 不靠 flow，看不出來；shm 的接收端要從 flow 取得 ring 才接得上，兩框互相送資料的 job 會互等到 `connect_timeout`（`ros_eos_fuzz_shm` 的 seed 1025）。`apply_flow` 改讀不等待的 `state_now()`（核心的狀態改為 atomic）：activate 期間到達的 EOS 狀態由 `on_activate` 結束時再套用一次（原本就有）
  - 不做（之後另議）：接收端在被喚醒的執行緒上直接執行處理函式，再少一次交接
- 時鐘：統一走 ROS 2 時鐘（支援 `use_sim_time`），重播 mcap 時使用模擬時間。**原則**：與資料語意有關的時間（時間戳記、`PERIOD` / `ON_PERIOD`、`SYNC_TIMEOUT`、`input_timeout`）用 ROS 時鐘；防止卡死的逾時與效能量測（呼叫 `TIMEOUT`、`stop_timeout`、跨框 EOS 逾時 `eos_timeout`、阻塞偵測）用實際時間，因為模擬時間在 `lossless` 下會凍結

## 時間戳記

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
  | `SAFE_STOP` | 同 `ON_EOS`，但不早於這個致動者自 activate 以來處理過的最後一筆命令：lockstep 下 ROS 時鐘可能比資料晚一步，停止值不讓它送出的時間倒退（2026-12-21 起；[問題筆記](../issues/2026-12-21-isaac-s7-last-command-unread.md)） |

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

## 錯誤處理

- 排程器維持**單一集中呼叫點**，所有 block 經此呼叫，以便日後加入錯誤處理
- 捕捉 block 拋出的例外，記錄後跳過該次執行，並計入 block 健康狀態（§5）
- 出錯後的處理（回報、重啟、整框停止）依圖描述檔的 `on_error` 設定（§5）
- 後期：watchdog、deadline 監控（於同一呼叫點加入）
- 段錯誤無法於框架層處理，只能靠行程框隔離；崩潰後的處理見 §5 `on_crash`

## 輸出送出時機與 latest 無值

- 輸出一律在**函式返回、釋放資源鎖之後**才送出；不會在呼叫中遞迴觸發下游，也不會在持鎖狀態下觸發下游
- `latest` 埠尚未收到任何資料時，**用到它的處理函式**預設不執行，等它用到的 `latest` 埠皆有值，期間觸發資料處於「受阻」狀態（見「資料的狀態」）；其他處理函式照常執行。以下兩種例外：
  - 埠宣告 `INIT(value)` 初始值
  - 參數宣告為 `fw::Optional<const T&>` 或 `fw::Optional<Msg<T>>`，無值時為空，由演算法自行處理

## 環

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

## 結束訊號（EOS）與 job 模式

- driver 呼叫 `ctx.eos()` 送出 EOS（例如 mcap 讀完、資料集讀完），沿連線往下游傳遞
- 跨行程框：資料 topic 為 fw 信封（§4.3），EOS 走控制 topic `/_fw/<box>/flow`，以目前狀態標明各連線是否已結束及最後一筆的序號；接收端收到該序號的那筆才視為結束（資料與控制為不同 topic，到達順序不保證）。job 模式下跨框連線使用 reliable QoS；任何模式都以逾時作為保險（service 模式的 best_effort 連線可能丟資料，最後一筆收不到時逾時結束並記錄）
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
- **不停的迴圈接在依來源規則結束的 block 之後**（2026-11-14）：沒有需等待的處理函式的 block（例如只有 `PERIOD`）要等框內來源都結束且框靜止才結束；樹裡每次 tick 都再要求 tick 的迴圈讓框一直不靜止，而迴圈要等上游結束才被 halt，兩邊互等，框不結束。迴圈會不會自己停（子節點失敗或成功）從樹檔看不出來，自己會停的迴圈是合理用法且實測會正常結束，所以載入時只警示（任何模式，code `endless_loop`），不報錯。條件：樹沒有 `tick: period`；有 `num_cycles: -1` 的 `Repeat`、`num_attempts: -1` 的 `RetryUntilSuccessful` 或 `KeepRunningUntilFailure`，且其子樹內沒有會等待的節點（`Sleep`、`Delay`、`WaitValueUpdate`、stateful 的 leaf；等待期間框是靜止的）；樹的結束經等待圖接到一個依來源規則結束、且其來源會結束的 block（含樹本身沒有接任何 trigger 的情況）。訊息指出迴圈節點與那個 block，建議給迴圈上限、加會等待的子節點，或給那個 block 一個 trigger 輸入。測試：`eos_fuzz` 的 `a_loop_without_a_limit_behind_a_period_block`（會停的、會等的實際跑到結束；不會停的只驗證警示）
- **永遠不會被呼叫的 `ON_EOS`**：等待鏈（R6 的等待圖；沒有需等待的處理函式的 block，其結束節點等待同框所有觸發源頭與跨框的 trigger 輸入，框內沒有任何觸發源頭時永不結束）接到 ROS 輸入、`ros_service_in` 或沒有觸發源頭的框的 block，其 `ON_EOS` 永遠不會被呼叫（例如提供 `/finish_trajectory` 的 `SERVES` 處理函式要等所有呼叫者做完，而 `ros_service_in` 永不結束）。任何模式都於載入時警示，訊息列出整條等待鏈；框架不替使用者結束它們。內建的寫入器（`out://`、`state://`）也有 `ON_EOS`，但只在等待鏈上沒有已被警示的 block 時才警示（2026-11-16）：接在已警示的 block 後面時，原因已經說過了，而且它在 cleanup 時一樣會關檔；單獨出現時，它是資料永不結束（job 不會自己結束）的唯一訊號。測試 `ros_writers` 的 `writer_on_eos_warning`。文件說明：要在資料結束時存檔或做最終優化，另存一份不含這些源頭的 job 圖，或把收尾放進 `ON_DEACTIVATE`（停止時一定會呼叫）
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
  - **跨框**：每個框以 `/_fw/<box>/flow` 發布**目前狀態**（`fw_msgs/msg/Flow`：每個跨框輸出是否已結束及最後一筆的序號），reliable、transient_local、depth 1，狀態改變時與每次 activate 時重新發布（activate 時只重設「已結束」；序號跨輪累計不歸零，接收端拿它和信封序號比對）。只保留目前狀態而非事件歷史：transient_local 的歷史由送出端行程自己保存，晚加入的接收端收到的必為活著的送出端的最新狀態，不會收到上一輪的 EOS。接收端看到序號等於回報序號的那筆資料，且該筆已送進框內（或被拒收）之後，即視為該連線結束（EOS 不會超前最後一筆資料）（中間遺失的照常計入傳輸遺失）；最後一筆本身遺失時，於行程框設定 `eos_timeout`（實際時間，預設 5 s）後結束並記錄缺少的筆數。**2026-11-21 補定**：連線結束之後才到的資料（逾時之後才到）一律拒收，不送進框內：它會觸發的 handler 已視為完成，其輸出可能已結束，執行即為「結束之後再送出」。實作上每個跨框輸入有一道閘（mutex 與 closed 旗標）：`push_remote` 在閘內檢查並送進佇列，`remote_input_ended` 先在閘內關閉、再推進 EOS，因此一筆資料若非在 EOS 評估前已在佇列中，即被拒收（`PushResult::ended`，計入 `after_end`，每輪警示一次）；activate 時重新開啟。不在 `deliver` 加檢查：框內的資料依不變量不會晚於結束，加檢查只會掩蓋 `FW_EOS_CHECK` 應抓到的錯誤。送出端開始新的一輪時，接收端已結束的 block 不會恢復，需重新 activate（文件說明）。**送出端行程重啟**（M4 S8 定案）：每個行程（`fw_container` 內層）啟動時產生 64-bit 隨機 run id，寫入每筆信封（`Envelope` 欄位順序 `stamp, seq, run, type, payload`，三個 8-byte 欄位在前）與 Flow 的每個輸出（回報 (run, 最後序號)）。接收端以 (run, 序號) 比對：只在收到 run 相同、序號等於回報值的那筆（已送進框內或被拒收）時結束，其他 run 的資料不影響 EOS 判斷；否則等 `eos_timeout`。M3 以「回報序號小於已見序號」推斷重啟的規則刪除，原本「新一輪結束序號剛好等於舊的已見序號」的缺口因此補上。mcap 中的舊格式信封 channel 依 schema 的訊息定義判斷（定義中沒有 `run` 即以舊排列解碼，run 視為 0）；新錄的檔一律為新格式job 模式下所有跨框連線為 reliable
  - **job 的跨框起跑**（M6 定案）：Flow 與資料的歷史都隨送出端行程消失，接收端若比送出端的結束還晚就緒，資料與 EOS 都收不到。因此 `mode: job` 的框在 activate 時依序：開始收資料但先不執行處理函式（跨框的 trigger / sync 訂閱也改在此時建立，所以「配對到」即代表對方能收資料）→ 等每個跨框 trigger / sync 輸出與 Flow 都配對到圖上所有接收框 → 才開始執行處理函式、啟動計時器與 driver。訂閱先於等待，框之間互相有連線也不會互等；中間框在等下游時收到的資料留在佇列。等待上限為行程框設定 `connect_timeout`（實際時間，預設 30 s），逾時則 activate 失敗（結束碼 1）並列出沒就緒的框；等待中收到停止訊號則正常結束。結束時，deactivate 後等已送出的資料與 Flow 都被確認收到（上限 `eos_timeout`，逾時記錄警告）才關閉。「每個 block 都結束」（`eos_done()`）要等所有跨框輸出的結束都已交給 Flow 才成立：結束先在 EOS 鎖內記下、鎖外才送出，若行程在兩者之間就看到全部結束而關閉，最後那筆 Flow 會因 publisher 已關而沒送出，接收端永遠等不到該輸出的 EOS（2026-11-11 修，`fw_job` 偶發卡住，main 上既有）。Flow 的狀態取得與送出在同一把鎖內依序進行：Flow 只留最後一筆（KeepLast(1)），兩個執行緒各自送出時，先取得、後送出的舊狀態會蓋掉新的（例：`relay.out` 已結束，最後一筆卻說未結束），接收端同樣永遠等下去（同日修，同一個偶發卡住的另一個原因）。latest 連線不等：其訂閱本來就在 activate 之後才建立，互等會卡住；送出端若先結束，接收端的 latest 埠沒有值，依 `ON_EOS` 的既有規則報錯而不會卡住
  - **框結束**：所有 block 結束且框閒置。`mode: service` 留在 active；`mode: job` 由 `fw_container` 依序 deactivate、cleanup 後結束，結束碼 0（全部正常）或 4（任一 block 為 error）。job 模式的 launch 檔在任一框以非零結束碼結束時停止所有框
  - 之後加入時的約束：每個 block 的收尾與 deactivate 的排空共用同一組函式（M5 的 sync / `SYNC_TIMEOUT` 兩邊同時生效）；資源的等待關係加入同一張等待圖（M4）；編譯期融合須通過同一組 EOS 測試（M7）；`lossless` 重播的 `ON_EOS` 時間戳記為最後一筆資料的時間（M3 mcap driver）
  - 已知成本（2026-11-13 review E9）：任一來源結束後（`eos_any`），每個 handler 跑完都會取全框的 `eos_mu`、把所有 block 掃到不再變化（`eos_eval`），等於所有 worker 在這裡排成一列。job 模式只影響收尾；service 模式下只要一個來源先結束（bag 播完、driver 只送有限筆），狀態會持續到停止。實測（`bench_hot eos`：4 條鏈、每條 5 個 block、4 個 worker）一個無關的 driver 結束後吞吐量剩 28%（Linux）到 36%（macOS）。可能的做法：先只在「這個 block 有上游已結束」時才呼叫，再改成只重算受影響的 block。動之前要先補齊各種結束情況的測試（`ON_EOS`、等全框靜止才結束的 block、跨框輸出），確認結束時機不變
    - 2026-11-13 已做第一步：handler 完成後只在該 block 可能讓 EOS 前進時才評估（`eos_may_move`：有輸入已結束或沒有上游，或有 call、serve、資源、sync、行為樹、沒有資料 handler、不是 algorithm）。`bench_hot eos` 一個 driver 結束後回到 100%。重啟完成（成功，或到 `max_restarts` 放棄）也會自己評估一次，不再依賴其他 handler 的完成。融合型 block 仍整框評估；「只重算受影響的 block」等有實際案例再做
    - 2026-11-13 第二步：handler 完成後只評估該 block，call 結束後只評估呼叫端和提供者（`eos_eval_at`），有變化才評估整框。依據是：別的 block 的評估從它讀到的東西都在 `eos_mu` 下、只在評估時改變。`bench_hot eos` 中間換成融合 block、帶資源的 block、會 call 服務的 block，有來源結束後分別是 94–98%、97–98%、84–90%（只做第一步時 33–51%）；結束的輸入或來源變多、同一個框反覆啟用停用，都不會更慢。框閒置而 EOS 尚未完成時另外整框評估一次：漏掉的評估只會讓結束變晚，不會卡住
    - 同時修正的結束規則：handler 的佇列裡還有能執行的資料、或被擋住但 latest 值還可能來的資料（含 reply、request、sync 組）時不算完成，它的輸出不結束；確定等不到的才算完成，照舊在 block 結束時丟棄並警告。ROS 輸入的 latest 要等所有來源結束且框靜止才放棄。跨框的 latest（2026-11-14）：接收框也訂閱該送出框的 Flow，對方回報那個輸出已結束、且回報的最後一筆已送進框內（或一筆都沒送過，或等到 `eos_timeout`）時，就視為這個值不會再來，等它的資料照「確定等不到」處理；latest 訂閱在每次 activate 重新建立並重新收到對方的最後一筆，所以「已看到的序號」每次 activate 歸零。對方一直沒回報結束時（行程已不在、或是舊版）仍照原規則，等本框所有來源結束且框靜止才放棄。latest 訂閱略過的筆數不算遺失，`eos_timeout` 到期也只記一則警告、不計入遺失。原本只有後者這條規則，框與框互相有資料往來時會互等：框 B 等框 A 一個已結束、從沒送過值的輸出，B 的另一個來源在 A，而 A 在等 B。重啟失敗到 `max_restarts` 而沒有 instance 的 block，佇列裡的資料在 EOS 時丟棄並警告，block 結束（`ON_EOS` 不呼叫，記為 error）；它若是提供者，佇列裡的 request 立刻回 `abandoned`，不等呼叫端逾時
    - 驗證工具：環境變數 `FW_EOS_CHECK`（測試用）讓框在每個跳過整框評估的地方、以及每次變成閒置時實際評估整框，若還能前進就印出 block 並中止；設成檔案路徑時把檢查次數寫進去。`eos_fuzz` 以固定種子產生隨機圖（鏈、融合、等 latest、call、資源、sync、PERIOD、途中重啟的 block；driver 在不同時間結束；部分圖停用後再啟用跑第二輪），檢查框一定結束、每個 `ON_EOS` 剛好一次且之後沒有 handler、資料筆數不少（PERIOD 與兩個不同來源的 sync 之後筆數無法預知，只檢查結束）（`FW_FUZZ_N`、`FW_FUZZ_SEED`）；行為樹（每筆 tick 一次、停在 RUNNING 的葉節點由結束 halt、`Repeat(-1)`、`AsyncSequence`、帶資源、途中重啟）與檔案系統 plugin（寫入埠當終點、保證初值當 latest 來源）也在其中。跨框另有 `ros_eos_fuzz`（需 ROS）：2 到 3 個框，job 與 service 各半，檢查每個框都結束、`ON_EOS` 剛好一次、框與框之間沒有遺失、筆數不少。半數的圖讓框排成一直線，另一半讓框與框互相有資料往來。一個已知會互等、產生器因此避開的組合：靠來源規則結束的 block（只有 PERIOD）下游接 `Repeat(-1)` 樹，前者等框靜止，後者在輸入結束前不停 tick；載入時警示（上面「不停的迴圈」一條）。注意來源規則要等框靜止：PERIOD 比它的下游處理得快時框永遠不靜止，靠來源規則結束的 block 就不會結束

## block 內部執行緒

框架無法阻止 block 自行開執行緒，因此採「宣告 + 預算 + 偵測」：

- 註冊時宣告：`OPTIONS(THREADS(4))`，預設 1（不開額外執行緒）。n 是 block 執行時**總共**可用的執行緒數，含執行它的那條 worker，額外的是 n−1 條；可重入 block 的多次同時執行共用這份預算
- 圖描述檔可針對實例覆寫：`gba: { algorithm: global_ba, threads: 2 }`（至少 1）；`ctx.threads()` 回傳覆寫後的值
- **`fw::parallel_for(ctx, begin, end, fn [, grain])`**（建議寫法）：每個 block 一個 n−1 條執行緒的池，第一次呼叫時建立、cleanup 時銷毀；呼叫端也參與運算（`THREADS(1)` 即循序執行，同時呼叫不會死結）；巢狀呼叫在內層循序執行；切塊拋出的例外保留第一個，全部結束後在呼叫端重新拋出
- `ctx.threads()` 也可供 OpenMP / TBB 設定，但文件說明：libgomp 為每條呼叫它的執行緒各保留一組執行緒，block 在不同 worker 上執行時 OpenMP 的執行緒可能累積到 worker 數 ×（n−1），`omp_set_num_threads` 限制不了；偵測會提示改用 `fw::parallel_for`
- 預算檢查：目標機器核心數由圖描述檔的 `cores` 宣告（對應 `GraphSpec::cores`，未設時取本機核心數並於訊息註明）；**worker 數 + Σ(THREADS − 1)**（`THREADS` 已含執行它的 worker，不重複計算；driver、計時器、tap、DDS 執行緒多在等待，不計入）超過核心數時，編輯器與啟動時警示，逐框與全部框合計各檢查一次（目前假設所有框在同一台機器）
- **configure 時偵測**（一律開啟；同一行程有多個框時停用，理由同下方的整體檢查）：建立 block 實例、`ON_CONFIGURE`、`ON_ACTIVATE` 本來就逐一循序執行，前後各讀一次行程的執行緒數，增加量超過 n−1 時警示並指出 block（如在建構子或 `ON_CONFIGURE` 建立自己的執行緒池）
- **執行中的整體檢查**（一律開啟）：每個統計視窗讀一次整個行程的執行緒數（Linux `/proc/self/status`，macOS mach `task_threads`），以 activate 完成後的數量為基準，增量超過「宣告了但基準時還沒建立的執行緒數」時警示（`fw::parallel_for` 的池算進該 block 自己的 `THREADS`，否則用了池的 block 還能再自開 n−1 條而不被發現）「行程框超出執行緒預算」，不指出來源，訊息列出常見來源（OpenMP、OpenCV `cv::parallel_for_`、TBB 等多在第一次使用時建立）；只在剛超過時警示，回到預算內後再超過才再警示。2026-12-16 補定：執行緒數只算活著的。Linux 的 `/proc/self/status` `Threads:` 在 `join()` 回傳後還會短暫算進剛結束的執行緒（實測 2 萬次 `join` 後立刻讀，5–8% 多一條），基準或檢查落在這時就多算一條；CI 的 2 核心 arm64 上 `threads` 因此偶發失敗。改為逐一讀 `/proc/self/task/<tid>/stat`，略過 `PF_EXITING` 或 Z/X 狀態的（同樣實測 0 次）。替身的計數也改為 join 之後才減。2026-12-18 補定：當時「先讀行程執行緒數、再讀替身數，兩者之間的變化只會少算」不對：替身在兩次讀取之間結束時，已算進行程執行緒數、讀替身數時卻已被回收而不扣，多算一條（CI 上仍偶發）。改為扣掉讀取期間任一時刻活著的替身：讀之後的開始數減讀之前的 join 數（`WorkerPool::without_stand_ins`），期間開始或結束的只會少算。macOS 的 `task_threads` 是否也含正在結束的執行緒，尚未查證
  - 一個行程內有多個行程框時（測試，或使用者自行建立多個 `Container`；正式部署為一框一行程）無法區分各框的執行緒，此檢查停用並記錄一次
  - DDS 可能在 activate 後建立執行緒而誤報：只警示、附上實際數字與預算，不設寬限值（那是替使用者猜）
- 不做「第一次執行獨占行程框」的偵測：它會序列化排程，且第二次才建立、或在背景建立的執行緒都抓不到，整體檢查已涵蓋
- 統計：每個 block 的 threads、`parallel_for` 池大小、configure 時偵測到的增量；每個框的行程執行緒數、基準、預算

## 控制迴圈 group（2026-11-25；2026-11-26 sampler 由 device 取代）

> 設計與分期：[2026-11-25-plan-effector-and-group.md](../2026-11-25-plan-effector-and-group.md)，sampler 的部分由 [2026-11-26-plan-device.md](../2026-11-26-plan-device.md) 取代。本節為實作後的規則。

控制迴圈要求「讀回授 → 計算 → 控制 → 致動」每週期依序跑完、週期固定。group 讓同框的一串 block 在 group 自己的執行緒上、每週期依序執行一次，並量測抖動；group 本身就是時鐘（ros2_control 的 read → update → write）。

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [arm, pid, motors]      # 順序不拘：每週期先讀 device，再呼叫 PERIOD，再依 group 內的 trigger 連線排序
    jitter_warn: 10%                # 選填，預設 10%
    rt_priority: 80                 # 選填：SCHED_FIFO 1..99
    cpu: 3                          # 選填：綁定的 CPU
```

**group 的執行**

- 每個 group 一條執行緒（計入框的執行緒預算），activate 時所有成員都 activate 後才開始；每週期：(1) 會讀的 device（§4.7）依序讀取；(2) 成員的 `PERIOD` / `ON_PERIOD` 處理函式各呼叫一次；(3) 其他成員依 group 內 trigger 連線的拓撲順序，各自處理這週期收到的資料。全在這條執行緒上，不經 worker pool
- group 內的 `PERIOD` / `ON_PERIOD` 是「每週期一次」，註冊的週期不用（不上框的 timer）；所以沒有回授的開迴路 group 也成立
- 送到 device 的值當場寫入（§4.7），不排序也不排隊；拓撲排序不計入連到 device 的線，會讀的 device 排在最前
- 成員只由自己 group 的執行緒執行；例外是致動者待執行的 `SAFE_STOP`（watchdog 等）與緊急停止埠的資料，在哪裡都可以先執行，不等下一個週期（§4.7；仍與它的其他處理函式互斥）；它送出的停止值當場寫進 device。device 因此可能正忙於這樣的寫入，group 讀它時等它空閒
- 成員送到 group 內的資料，在同一週期輪到下游時處理；送到 group 外的照一般方式分派，不影響週期；latest 輸入可來自任何地方
- 週期用 ROS 時鐘；落後超過一個週期時跳過錯過的週期，計入 `skipped`。模擬時間下由 `/clock` 推進（`Container::clock_changed` 喚醒）
- **資源鎖**：成員取不到鎖時，group 在自己的執行緒上等，等待時間算進這週期，由抖動與超時呈現。group 有 `rt_priority` 時，等待期間框的 worker 以 `rt_priority - 1` 執行（`WorkerPool::Raised`，週期結束時還原；`rt_priority: 1` 沒有更低的可用，不提升）：持有鎖的工作可能在執行、被搶占或還在佇列裡，提升全部 worker 就都涵蓋，也不必知道是哪一條。低一級，是為了 group 拿到鎖就能立刻接手。2026-12-23 以 `bench_group_rt` 的 G6 量測（滿載、1 kHz，一般 block 每次持有 300 µs）：最長的週期由 4.8 ms 降為 0.36 ms，超時由 20 秒三百多次降為 0。先讀喚醒計數再看一次鎖：反過來時，在兩者之間歸還的鎖要等 1 ms 的輪詢才被發現（0.3.0-rc.4 以前如此）
- **例外**：成員（含 device 的讀）拋例外時，這週期之後的成員不跑（它們這週期收到的資料丟棄，計入 `discarded`），group 內的致動者立即 `SAFE_STOP(error)`，停止值在同一週期寫入；該成員之後依自己的 `on_error`。計入 `aborted`
- **EOS**：group 內任一 device 的讀呼叫 `ctx.eos()` 時，group 跑完這個週期即停止，其他會讀的 device 一起結束
- **抖動與超時**：起始延遲超過 `jitter_warn × period`（`late_starts`）、整個週期超過 `period`（`overruns`）各自警示，同一種每秒最多一則，不改變健康狀態；模擬時間下不量測
- **即時排程**：`rt_priority`、`cpu` 只套用到 group 的執行緒（在框的 `priority` 之後）；沒有權限時警示一次，以一般排程繼續。框裡有這樣的 group 時，它的執行緒會取的排程鎖（block、資源、group、worker pool、EOS、計時器）都支援優先權繼承（`internal::inherit_priority`，§5「優先權繼承」）
- **deactivate**：先停 group、等進行中的週期跑完（不超過 `stop_timeout`，超過則需重啟行程），成員還沒處理的 trigger 資料丟棄，group 內的致動者 `SAFE_STOP(deactivate)`（停止值寫入 device），然後照一般排空與 `ON_DEACTIVATE`
- **載入錯誤**：成員不存在、在兩個 group、跨框；成員不是 device / algorithm（driver 有說明：它讀的東西應寫成 device）；成員有 `CALLS`、`SERVES`、`ON_SYNC`、`SYNC_TIMEOUT`；group 沒有每週期都會執行的成員（會讀的 device 或 `PERIOD`）；成員的 trigger 輸入來自 group 外（致動者的緊急停止埠除外；group 內的 device 因此只由 group 寫入）；會讀的 device 在 group 內又寫了 `period:`；group 名稱不是 ROS 名稱片段；`period`、`blocks` 必填，`jitter_warn` 介於 0%（不含）與 100%
- **統計**（`groups`）：`period`、`cycles`、`late_starts`、`overruns`、`skipped`、`aborted`、`start_delay`、`cycle_time`
- 不做：group 之間的同步；硬體中斷驅動的週期（EtherCAT 同步信號）
