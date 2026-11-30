# 4.13 behavior block（行為樹子系統）

> fw 框架計畫 · [目錄](README.md)

> 狀態：設計定案（2026-11-10），實作規則定案（2026-11-10，見「實作規則」），M8 已結案（2026-11-11）。節點語意以 BehaviorTree.CPP v4 為準，已對照 4.11.0 原始碼確認（M8 S0，見「節點語意（對照 BT.CPP 4.11.0）」）

內建的 `fw/Gate`、`Switch`（§4.6）不適合把狀態機拉到 block 層。behavior block 是一種特殊 block：對外和一般 block 一樣有輸入輸出、可放進大圖；內部用行為樹把**專為行為樹註冊的 algorithm**（以下稱 BT algorithm）串成子系統。原則是盡量符合 BT.CPP 的語意，只在它與資料驅動模型衝突的地方另訂規則。

**為什麼不直接嵌入 BehaviorTree.CPP 的執行器**（2026-11-16 補記；理由原本散在本節各處）：(1) fw 的 leaf 永遠不會被並行呼叫，而 BT.CPP 的 `Timeout` 等節點會在計時器執行緒上直接 halt 子節點；(2) tick 由資料（trigger、sync、wake）與框架計時器驅動，要與框的排程器、EOS、生命週期用同一套規則，BT.CPP 的 tick 迴圈與 `wake_up` 自成一套；(3) leaf 是 fw 的 block：有型別的埠（載入時檢查）、資源鎖與 `versioned` 資源、統計與 tap，blackboard 的值是 `Msg<T>`（零複製、帶時間戳記），BT.CPP 的 blackboard 與埠模型對不上。所以執行器自己實作（`fw/src/bt_exec.*`），語意逐節點對照 BT.CPP 4.11 的原始碼，並以 XML 匯入匯出和它互通。

## 兩種 algorithm 在編譯期分開

| 原版 | fw 寫法 | 處理函式被呼叫的時機 | 可回傳 |
|---|---|---|---|
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` / `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START(&fn), ON_RUNNING(&fn), ON_HALTED(&fn))` | 從 IDLE 被 tick 時呼叫 start；RUNNING 中被 tick 時呼叫 running；被 halt 時呼叫 halted | SUCCESS、FAILURE、RUNNING（halted 回傳 `void`） |
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(&Cls::fn))` | 每次被 tick | SUCCESS、FAILURE |

- 處理函式回傳 `fw::bt::Status`，不綁成員 enum。IDLE 與 SKIPPED 由框架設定，節點不能回傳；回傳不允許的狀態（如 Condition 回傳 RUNNING）視為 FAILURE 並計入錯誤統計
- **輸入一律 `latest`**，寫成 `trigger` / `sync` 為編譯期錯誤。`USES`、`EMITS`、`RESOURCES`、參數埠、`fw::Context&` 照一般 algorithm 的寫法；`ON_HALTED` 可 `USES` 與 `EMITS`（如依 goal id 送出取消）；halt 時一定呼叫，不論輸入有沒有值，所以它 `USES` 的輸入必須宣告為 `fw::Optional`（或 `fw::InOut`），寫成 `const T&` 為編譯期錯誤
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

## 沒有值的輸入

- 宣告為 `fw::Optional` 的輸入由節點自己處理（同 BT.CPP 的 `getInput()` 回傳 `Expected`）
- 宣告為 `const T&` 等於宣告「這個輸入一定要有」：tick 時該鍵沒有值，框架不呼叫處理函式、直接判 FAILURE，計入 `missing_input` 統計
- `fw::Optional` 輸出沒設值：不寫入該鍵、不送出，不影響回傳的狀態

## 節點種類

| 類別 | 首版內建 |
|---|---|
| Control | `Sequence`、`AsyncSequence`、`SequenceWithMemory`、`ReactiveSequence`、`Fallback`、`AsyncFallback`、`ReactiveFallback`、`Parallel`、`ParallelAll`、`IfThenElse`、`WhileDoElse`、`Switch2`～`Switch6` |
| Decorator | `Inverter`、`ForceSuccess`、`ForceFailure`、`Repeat`、`RetryUntilSuccessful`、`KeepRunningUntilFailure`、`Timeout`、`Delay`、`RunOnce`、`SkipUnlessUpdated`、`WaitValueUpdate`、`SubTree` |
| Leaf | BT algorithm；內建 `AlwaysSuccess`、`AlwaysFailure`、`Sleep`、`SetBlackboard` |

- 不做：`Script`、`ScriptCondition`、`Precondition`（BT.CPP 的 `if` 是 script；改用 Condition leaf 加 `IfThenElse` / `Sequence`）、節點上的 pre / post condition（`_skipIf`、`_onSuccess` 等），因為它們是一套小語言，要另訂語法與型別檢查
- **節點語意（對照 BT.CPP 4.11.0，M8 S0）**：
  - SKIPPED 由 `SkipUnlessUpdated`、`RunOnce`（`then_skip`）產生。Sequence / Fallback 跳過它、全部 SKIPPED 時回傳 SKIPPED；Reactive 系列 halt 該子節點；Parallel 計入；Inverter / Force* / Repeat / Retry 原樣傳上。root 回傳 SKIPPED 不算完成，不送 `status`
  - `SwitchN` 有 N+1 個子節點，最後一個是 default；`variable` 沒有值時走 default。每次 tick 重讀 `variable`，前一次 RUNNING 的分支與這次不同時先 halt
  - `SequenceWithMemory`：子節點 FAILURE 時不重設索引，下次 tick 從失敗的子節點重跑；被 halt 時也不重設
  - `AsyncSequence` / `AsyncFallback`：同 Sequence / Fallback，但每個子節點同步完成後即回傳 RUNNING 並請求框架 tick
  - `Parallel`：`success_count` 預設 -1（全部）、`failure_count` 預設 1，負值為 N+t+1；已完成的子節點在 Parallel 結束前不再 tick。`ParallelAll`：`max_failures` 預設 1
  - `Timeout`：計時在子節點第一次 tick 之前開始；到期時排一次框架 tick，在該 tick 內 halt 子節點並回傳 FAILURE（BT.CPP 在計時器執行緒上直接 halt；fw 讓 leaf 永不被並行呼叫）。`duration: 0` 為不設逾時
  - `Delay`：第一次 tick 回傳 RUNNING 且不 tick 子節點，到期後的 tick 才 tick 子節點
  - `SkipUnlessUpdated` / `WaitValueUpdate`（`entry`）：比較鍵的寫入序號（每次寫入加一，值相同也加）；鍵沒有值視為沒更新；子節點 RUNNING 期間不檢查，直接 tick 子節點
  - `RunOnce` 與 `SkipUnlessUpdated` 記住的狀態不因 halt 重設，只在 activate 時重設
  - `SetBlackboard`：`value`（常值，或 `{key}` 複製另一個鍵，須同型別）、`output_key`（鍵名）；常值載入時轉成鍵的型別
  - ReactiveSequence / Fallback 有多個子節點 RUNNING 不擋（BT.CPP 預設亦不擋）
  - StatefulAction 被 tick 時若狀態已是 SUCCESS / FAILURE（父節點尚未重設），原樣回傳不呼叫處理函式
  - **參數名稱**：時間參數以 fw 為準，帶單位：`Timeout`、`Sleep` 用 `duration`，`Delay` 用 `delay`；XML 匯入匯出時與 `msec` / `delay_msec` 換算。其餘沿用 BT.CPP：`num_cycles`、`num_attempts`、`success_count`、`failure_count`、`max_failures`、`then_skip`、`entry`、`variable`、`case_1`…`case_N`、`value`、`output_key`
- halt 照原版（子節點由前到後、遞迴；StatefulAction 只在 RUNNING 時呼叫 halted）：父節點不再需要 RUNNING 中的子節點時（reactive 節點的條件改變、`Timeout` 到期、`Parallel` 已有結果、整棵樹停止）遞迴 halt。被 halt 的 StatefulAction 不再呼叫 running，改呼叫一次 halted，然後回到 IDLE
- **型別化的鍵與 enum**：`Switch` 的 case 與 `SetBlackboard` 的值是常值，載入時轉成鍵的型別。enum 以 `FW_ENUM(slam::TrackState, NOT_INITIALIZED, OK, RECENTLY_LOST, LOST)` 提供名稱對照表，case 寫的名稱不存在為載入錯誤

## 對外埠與 tick

對外埠在樹檔的 `inputs:` / `outputs:` 宣告。**對外埠的名稱就是 blackboard 的鍵名**，不另外做對應。

| 對外輸入 | 到達時 |
|---|---|
| `latest` | 只更新鍵，不 tick |
| `trigger` | 更新鍵，然後 tick 一次；每筆一次 tick、依到達順序，不合併 |
| `sync` 組 | 配對成功時一次更新整組的鍵，然後 tick 一次；未配對的資料照 §4.3 的規則略過 |
| `wake` | 更新鍵，然後 tick 一次（同 trigger，`queue:` 必填）；但在 R1 / R6 / EOS 中視同 latest：不構成環、樹的結束不等它。用於回饋（action client 的結果、server 的回應） |

- **tick 的來源**：trigger 埠、sync 組、wake 埠、選用的 `tick: { period: t }`（只用在本來就以時間為主的樹，如定期監控），以及框架計時器（`Delay`、`Sleep`、`Timeout` 到期時補一次 tick，對應 BT.CPP 的 `emitWakeUpSignal`）。完全沒有 tick 來源是載入錯誤
- **沒有 `tickWhileRunning` 式的輪詢**：fw 是資料驅動，判斷「完成了沒」需要的資料應該接成 trigger，資料一來就 tick，running 自然被呼叫。root 停在 RUNNING、又沒有資料進來，和一般 block 等不到資料是同一回事，要逾時就照 BT 的做法套 `Timeout`。統計顯示 root 已 RUNNING 多久
- 高頻 trigger（如 100 Hz 的 `pose`）會讓樹以同樣的頻率 tick，閒置時也一樣。任務式的樹要在樹裡自己擋住重跑（例如 root 下放 `SkipUnlessUpdated(goal)`），框架不替你判斷
- **tick 一次只跑一個**：所有來源進同一個佇列依序執行，每次都從 root 開始。behavior block 對排程器而言是不可重入的 block，一次 tick 是一個工作；阻塞偵測以整個 tick 計時
- **trigger / wake 埠的佇列必須明寫**（`queue:`，同 plugin 寫入埠的規則，§4.8），沒寫是載入錯誤。溢出時每次 activate 警示一次並轉 degraded，附丟棄次數與提示：「tick 處理不及；只需要最新值時改用 latest 埠加 `tick: period`」。這條規則只用在 behavior block
- **對外輸出**：leaf 寫入一個對應對外輸出的鍵時，在該 leaf 返回後立刻送出（同一般處理函式的 `EMITS`）
- **時間戳記**（§4.3）：leaf 的輸出繼承觸發這次 tick 的那筆資料的時間戳記；sync 用第一個宣告的 sync 埠；`period` 與計時器觸發的 tick 用當下的 ROS 時鐘
- **條件判斷用資料的時間，不用時鐘**：例如「遺失超過 5 秒」比較的是這一幀的 `Msg<T>::stamp()` 與記在鍵裡的時間。這樣重播與 `lossless` 下的行為才和現場一致
- **root 完成之後**：照原版，root 回傳 SUCCESS 或 FAILURE 後整棵樹回到 IDLE，下次 tick 從頭開始，不另設 stop / hold 模式。內建對外輸出 `status`（`fw_msgs/msg/BtStatus`：結果與 tick 序號）只在 root 完成時送出一筆，RUNNING 不送；可以不接

## blackboard

- 每個 behavior block 實例一份 blackboard。鍵只存最新值（`Msg<T>`，不複製），沒有佇列
- **型別**：共用同一個鍵的 leaf 埠、對外埠必須同型別，載入時檢查（BT.CPP v4 建樹時也做同樣的檢查）
- **內部鍵**：跨 tick 保留的狀態（如 `track_state`、`last_frame`）在樹檔的 `blackboard:` 段宣告型別與初值，例如 `track_state: { type: slam/TrackState, init: NOT_INITIALIZED }`。沒宣告的鍵由第一個寫入它的埠推出型別，初值是「沒有值」
- **remap 與常值**：埠的值寫成 `"{key}"` 是接到鍵，其他寫法是常值（同原版），沿用 `init:` 的 YAML 轉換，載入時檢查型別，轉換失敗為載入錯誤
- 宣告為 `const T&` 的輸入沒接鍵、沒填常值、也沒有 `INIT`：每次 tick 都一定 FAILURE，載入錯誤
- 多個 leaf 寫入同一個鍵是允許的，後寫的覆蓋先寫的

## 共享資源

樹檔在 `resources:` 宣告 behavior block 的資源埠（名稱與型別），大圖上照一般資源接線（§4.4）。leaf 的 `RESOURCES` 依名稱接到這些資源埠，讀或寫由 leaf 的宣告決定。

| 策略 | 一個 tick 內 |
|---|---|
| `versioned` | **tick 開始時固定一個版本**：框架持有已發布版本的 `shared_ptr`，tick 結束才放開，tick 內所有讀它的 leaf 看到同一版。不複製任何資料，與單一處理函式現在的作法相同（§4.4「`versioned` 實作規則」），只是持有的時間從一次呼叫拉長到一次 tick；期間被新版本取代的 tile 由參考計數留到 tick 結束，計入 `retained` |
| `versioned` 的寫入 | leaf 照一般寫入者取得最新版本的 COW 副本，返回時發布。**同一個 tick 讀得到自己的寫入**：發布後，這個 tick 固定的版本改成剛發布的那版，後面的 leaf 看得到修改（也會看到其他寫入者在這之前發布的內容） |
| `writer_pref` | 排程器在分派 tick 時，依樹內所有 leaf 對該資源的存取（有任何寫入即為寫）一次取鎖，tick 結束才放。tick 中途不能等鎖（等鎖不占 worker 的規則，§4.4），所以不是逐 leaf 取鎖；代價是整個 tick 擋住寫入者，文件建議改用 `versioned` |

## 檔案與在大圖上的寫法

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
    name: main                   # optional instance name
    children:
      - SkipUnlessUpdated: { entry: goal, child: { MoveTo: { goal: "{goal}", pose: "{pose}", cmd: "{cmd}" } } }
```

- 節點寫成 `{ 節點種類: { ... } }`。Control 的子節點放 `children:`（list），Decorator 的子節點放 `child:`；leaf 的埠與節點參數放在同一層。保留字只有 `name`、`child`、`children`，BT algorithm 的埠名用到它們為編譯期錯誤（M8 定案，附錄 B）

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

## 編輯器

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

## 可觀測性與生命週期

- 每個 leaf 有一般 block 的統計與 tap，名稱為 `<behavior block>/<節點實例名稱>`；blackboard 的鍵可以 tap，寫法同資源 tap（§4.10）
- 行為樹特有的統計：每個節點的狀態與各狀態次數、`missing_input`、不允許的回傳狀態次數、root 目前 RUNNING 多久、trigger 佇列的丟棄次數
- **執行中的顯示**（M8 定案 2026-11-10，S4 / S6 實作）：
  - **同一份快照**（G1）：節點狀態、鍵的值與寫入次數放進該框的 `BoxStats`，與大圖統計同一筆推送（每秒一次）；大圖、樹分頁、子樹分頁永遠顯示同一刻
  - **分頁綁定實例**（G2）：從大圖雙擊 `nav` 開啟綁定實例 `nav`；從樹裡雙擊 SubTree 開啟綁定 `nav/approach`（分頁標題顯示實例路徑）；從檔案總管直接開啟則沒有執行資料，可從下拉選單選實例
  - **取樣看不到快速變化**（G3）：每個節點另推送「最後一次的結果」與「最後一次被 tick 的序號」；本輪 tick 跑到的節點以實色顯示、沒跑到的淡色（類似 Groot 的上一次 tick 路徑）
  - **逐 tick 紀錄**（G4，S4）：執行器在節點狀態改變時記下（節點索引、新狀態），tick 結束時若 tap 開著送出一筆 `fw_msgs/msg/BtTrace`（tick 序號、時間戳記、變化清單），沒開 tap 只多一次判斷；大圖 `taps:` 加 `{ trace: <behavior block>, record, publish }`，沿用 tap 佇列、mcap 錄製與發布；每次 activate 另送一筆 `fw_msgs/msg/BtTreeInfo`（索引 → 實例路徑、種類、樹檔 sha256）。編輯器的回放（時間軸）見 §6 M9
- **activate**：整棵樹為 IDLE；blackboard 清空後套用 `inputs:` 與 `blackboard:` 的 `init`（leaf 的 `INIT` 是該埠的後備值，不寫進鍵，S3 定案）
- **deactivate**：對整棵樹 halt（RUNNING 中的節點收到 `ON_HALTED`），然後清空 blackboard。這和一般 block 在 deactivate 時保留 latest 值（§5）不同，重新 activate 等於重新初始化

## 實作規則（M8 定案 2026-11-10）

- **執行模型**：一個 behavior block 在 container 中是一個 `BlockRt`（`BlockKind::behavior`），樹的執行器在它裡面；leaf 不是 `BlockRt`。排程器只看到一個不可重入的 block，R1 / R6、EOS、lifecycle 沿用 block 層的機制；leaf 的統計與 tap 掛在該 block 底下
- **R1**：一次 tick 可能跑到任何 leaf，所以保守地視為「每個 trigger / sync 輸入 → 每個輸出」都有邊（同一個處理函式）。回饋要接 `wake`
- **leaf 的描述子**：沿用 `BlockDescriptor` 與 `build_block`，新增 `bt_kind`（action / stateful / condition）；`ON_TICK` / `ON_START` / `ON_RUNNING` / `ON_HALTED` 是新的 `HandlerKind`。`USES` / `EMITS` 的編譯期檢查、`Optional`、參數埠照舊，輸入非 latest 為編譯期錯誤。manifest 加 `bt_kind`，ABI 版本加一
- **leaf 的參數埠**（`PARAMS(T)`）是一個 latest 輸入，在樹檔 remap 到鍵；該鍵宣告為樹的對外輸入，由大圖的 `config://` 接入。沒接時照 R2 取 DEFAULT
- **`THREADS`**：behavior block 的需求取所有 leaf 的最大值（leaf 依序執行）
- **`writer_pref` 資源**（樹裡有 leaf 用到的話）：分派 tick 時一次取鎖，tick 結束才放（見上方「共享資源」）；文件建議改用 `versioned`
- **EOS**：所有 trigger 埠、sync 組都結束，且沒有 `tick: period` 時才結束；wake 與 latest 不等。順序是：跑完佇列中剩下的 tick → halt 整棵樹（RUNNING 的節點收到 `ON_HALTED`，其 `EMITS` 仍送出）→ 所有輸出送 EOS。未到期的 `Delay` / `Timeout` / `Sleep` 直接取消，不再補 tick，所以 EOS 時進行中的等待會被截斷；收尾放 `ON_DEACTIVATE` 或大圖的 `ON_EOS`。有 `period` 的樹永不結束（既有的「`ON_EOS` 永遠不會被呼叫」警示適用）
  - **2026-11-20 補定（取代上面的「halt 整棵樹 → 所有輸出送 EOS」與下一條的「halted 的 `EMITS` 與 `status` 視同 `ON_EOS` 的輸出」）**：樹有自己的 EOS 狀態機 Draining → Halting → Closed → Ended。Draining 跑完佇列中的 tick、等正在執行的 wake / 框架 tick 結束，再取消計時器；根節點不是 RUNNING 時所有輸出立即結束；是 RUNNING 時，halt 送不出的輸出（含 `status`）先結束，再 halt，halt 完成後才結束「halt 可能送出的輸出」（stateful leaf 的 `ON_HALTED` 以 `EMITS` 列出的輸出、`USES` 的 `InOut` 埠，經鍵對應到的樹輸出）。**Halting 不等樹讀取的資源**（`ON_HALTED` 可能看到舊值），只有 Ended 等資源，所以讀 R 的樹經 `trigger` 餵給 R 的寫入者時 job 也能結束。validate（R6，`<block> (halts)` 節點）與 container 讀同一份摘要 `tree_halt_outputs`（`fw/src/tree_eos.hpp`）。`FW_EOS_CHECK=1` 時，輸出結束後再送出即 abort。實作計畫 `docs/plans/2026-11-20-gitnexus-plan-tree-eos-state-machine.md`，問題報告 `docs/plans/issues/2026-11-20-tree-eos-reader-hang.md`
- **R6 等待圖**：結束節點等待 trigger / sync 輸入的上游；halted 的 `EMITS` 與 `status` 視同 `ON_EOS` 的輸出加入等待圖。只有 wake / latest 輸入的樹，比照「沒有需等待的處理函式的 block」，等同框的觸發源頭與跨框 trigger 輸入
- **不會返回的 tick**：`Repeat`、`RetryUntilSuccessful`、`SequenceWithMemory`、`AsyncSequence` / `AsyncFallback` 在子節點同步完成後回傳 RUNNING 並請求框架 tick，同 BT.CPP（其 Tree 一定設 wake_up）；`KeepRunningUntilFailure` 在 BT.CPP 靠 `tickWhileRunning` 輪詢、不發 wake，fw 沒有輪詢，所以它在子節點 SUCCESS 時也請求框架 tick（唯一與 BT.CPP 不同處）。因此 `-1`（無限次）也不會占住 worker，可被 halt 與 EOS 打斷
- **框架 tick 的合併**：第 k 次 tick 期間提出的請求（計時器到期、上述節點）由第 k+1 次 tick 滿足，不論其來源；下一個執行的是資料 tick 就不再另補。同 BT.CPP 的 wake flag
- **例外**：leaf 丟出例外時該 leaf 判 FAILURE，計入 exceptions 統計，健康照一般 block 轉 degraded。`on_error` 作用在整個 behavior block：`restart` 比照 algorithm 的重啟：halt（輸出照送）→ deactivate → cleanup → 新的 leaf 實例 → configure → activate（S4 定案）；`stop_box` 照舊
- **計時器**（`Delay`、`Sleep`、`Timeout`）用 ROS 時鐘，同 PERIOD，支援 sim time；時鐘往回跳時，所有計時器以當下時間重新起算
- **SubTree 的 blackboard**：子樹的對外 `inputs` / `outputs` 是它的介面，在父樹 remap 到父樹的鍵，載入時解析為**別名**（同一份儲存，不複製、不需同步）；父樹的鍵若是根樹的對外輸出，寫入的 leaf 返回後即送出。子樹的內部鍵每個實例一份。不做 `_autoremap`
  - 子樹的 `inputs` 在子樹內唯讀，leaf 寫入（含 `InOut`）為載入錯誤；`outputs` 可讀可寫
  - 同一個樹檔可當根樹也可當 SubTree；當 SubTree 時 `mode`、`queue`、`tick` 不起作用（tick 來自父樹），有寫則忽略並由 `fw check` 給 info 提示
- **`status` 輸出**：`fw_msgs/msg/BtStatus`：`uint8 result`（值同 `fw::bt::Status`：SUCCESS=2、FAILURE=3，.msg 內寫常數，S4 定案）、`uint64 tick_seq`、`uint64 root_ticks`（這一輪從 IDLE 到完成共 tick 幾次）
- **BT.CPP XML 互通**放在 C++ CLI：`fw bt import <xml> <dir>`、`fw bt export <tree.yaml>`，編輯器呼叫它；XML 以 tinyxml2 解析（Humble 的 `tinyxml2_vendor`，macOS 用 brew）

## 註冊（M8 S1 定案 2026-11-10）

- **巨集**：`FW_REGISTER_BT_ACTION(fn, ...)`（函式即 `ON_TICK`）；`FW_REGISTER_BT_ACTION_CLASS(Cls, ...)` 只寫 `ON_TICK`，或 `ON_START` + `ON_RUNNING` + `ON_HALTED` 三者齊全（缺一為編譯期錯誤；StatefulAction 只有 class 形式）；`FW_REGISTER_BT_CONDITION(fn, ...)` / `FW_REGISTER_BT_CONDITION_CLASS(Cls, ..., ON_TICK(...))`
- **可用子句**：`INPUTS`（只限 latest 與 `inout`）、`OUTPUTS`、`RESOURCES`、`OPTIONS(THREADS(n))`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP`。`ON`、`ON_SYNC`、`ON_PERIOD`、`PERIOD`、`ON_EOS`、`CALLS`、`SERVES`、`SYNC_TIMEOUT`、`FW_REENTRANT`、`MAX_WAIT`、`RESTART_PROCESS`、`SYNC_*` 為編譯期錯誤
- **Condition 不能有輸出、不能寫資源**（`OUTPUTS` 或 `write` 資源埠為編譯期錯誤）；要寫入就註冊成 Action
- **描述子**：`kind` 仍為 `algorithm`，另有 `bt_kind`（none / action / stateful / condition）；`HandlerKind` 新增 `bt_tick`、`bt_start`、`bt_running`、`bt_halted`；thunk 把回傳的狀態寫入 `Invocation::status`。回傳型別編譯期檢查（`fw::bt::Status`；halted 為 `void`）。ABI 8
- **輸入與輸出**：`const T&` 必須有值、`fw::Optional<T>` 可沒有值、`Msg<T>` 可讀時間戳記，`INIT` 照舊。輸出 `T&` 在處理函式返回時寫入鍵，不論回傳的狀態（同 BT.CPP 的 `setOutput`）；失敗時不寫就宣告 `fw::Optional<T>&`；丟出例外時一律不寫
- **`fw::InOut<T>`**：在 `INPUTS` 以 `(name, T, inout)` 宣告（只限 BT algorithm，一般 algorithm 為編譯期錯誤）；參數 `fw::InOut<T>&`，介面 `has_value()`、`*`、`->`、`emplace(...)`、`reset()`。鍵沒有值時照樣呼叫。返回時 `has_value()` 即寫回鍵（寫入序號加一），`reset()` 過則清掉鍵的值。列在 `USES` 即表示讀寫，不另列 `EMITS`。T 須可複製（編譯期檢查）
- **樹的對外輸入鍵在整棵樹內唯讀**（含根樹，B10a 的延伸）：leaf 寫入或以 `InOut` 接到它為載入錯誤
- **`FW_ENUM(T, "pkg/Name", 名稱...)`**：只用於全域範圍、只接受 `enum class`；同時註冊型別 ID 與名稱對照表；為框架內部型別，不能跨框
- **常值轉換依型別 ID 查表**（埠的常值、`blackboard: init`、`SetBlackboard: value`、`Switch` case 共用）：內建 `fw/bool`、`int32`、`int64`、`float32`、`float64`、`string` 與 `FW_ENUM` 型別（寫名稱）可作常值，也可作 `Switch` 的 `variable`；`FW_PARAMS` 型別可作常值（YAML map，沿用現有 decoder），不可作 `variable`；其他型別寫常值為載入錯誤（「這個型別沒有常值形式，請接到鍵」）。manifest 列出 enum 名稱
- **保留字埠名**：`name`、`child`、`children` 為編譯期錯誤
- **leaf 實例**：樹中每個 leaf 節點一個物件。leaf 的 lifecycle 函式隨 behavior block 的 lifecycle 依樹的前序呼叫；任一 leaf 的 configure 丟例外即 behavior block configure 失敗
- **manifest** 加 `bt_kind`、四種 handler、enum 表；大圖 palette 不列 BT algorithm（S6）；`fw scaffold` 產生 BT leaf 骨架移到 S5
- **實作時補定（S1，2026-11-10）**：
  - `ON_HALTED` 可 `USES`，一定呼叫；其輸入須為 `fw::Optional` / `fw::InOut`（編譯期檢查）
  - `fw::InOut` 在鍵是唯一持有者時原地修改：處理函式改到一半丟出例外，已做的修改留在鍵上（不寫回、寫入序號不變，但值已變）。要「例外時完全不變」的處理函式應先改本地副本、最後才寫入 `*io`。值仍被別人持有時拿到的是副本，例外時鍵不變
  - Condition 不能有 `inout` 埠（寫回鍵即輸出，同 D3）；lifecycle 回呼不能 `USES` inout 埠（寫回鍵只在 tick 內）
  - BT algorithm 的埠寫 `QUEUE`、`MAX_WAIT`、`COALESCE`、`STREAM` 為註冊錯誤（載入時回報）：鍵只存最新值，這些選項沒有作用
  - `INIT` 仍只限 latest 埠，`inout` 埠的初值寫在樹檔的 `blackboard:`
  - `FW_ENUM` 最多 24 個名稱，名稱與值都不可重複；另一個 .so 以相同內容註冊同一型別時沿用第一份，內容不同為註冊錯誤

## 樹檔解析與載入時檢查（M8 S2 定案 2026-11-10）

- **兩階段**（同圖檔）：解析（`src/tree_file.cpp`：`parse_tree_file` / `parse_tree_text`）只看 YAML，檢查語法、不認得的鍵、內建節點參數、子節點數，不需 registry；載入時檢查（`src/tree_check.cpp`，由 `resolve` 呼叫）查 leaf 描述子：埠型別、常值、鍵、資源、循環。解析無誤才做載入時檢查
- **大圖上的表示**：`GraphSpec::Block` 的 `kind = "tree"`，帶 `std::shared_ptr<const TreeSpec>`（已展開 SubTree）；程式碼建圖用 `g.add_tree(name, TreeSpec)`
- **behavior block 的描述子**：載入時依樹檔的對外介面合成（`BlockKind::behavior`，新值加在最後，ABI 不變），存在 `Model::owned`，大圖既有的檢查（型別、fan-in、R1、R6、QoS、tap）照用：每個 trigger 埠一個處理函式、sync 組一個 `ON_SYNC`，皆 `EMITS` 全部輸出；wake 在描述子上視為 latest；另有內建輸出 `status`
- **S2 範圍**：`fw check`、`validate()` 完整檢查有樹的圖；`Container` configure behavior block 時報錯（S4 才執行），`fw launch` 照產生。`load_graph_libraries` 另納入樹（含 SubTree）中 leaf 的型別
- **路徑**：大圖 `tree:` 與 `SubTree` 的 `tree:` 都相對於 `graphs/`，須以 `.tree.yaml` 結尾，不可含 `..` 或以 `/` 開頭；`trees/` 是慣例不強制
- **SubTree 寫法**：`SubTree: { tree: trees/approach.tree.yaml, name: approach, goal: "{target}", speed: 0.5 }`，`tree`、`name` 以外的鍵是子樹的對外埠：`"{key}"` 為別名，輸入可填常值。沒寫的埠是該 SubTree 實例的私有鍵（輸入有 `init` 用 `init`，否則沒有值；輸出照寫但父樹看不到），不報錯
- **內建節點參數只收常值**（`num_cycles`、`num_attempts`、`duration`、`delay`、`success_count`、`failure_count`、`max_failures`、`then_skip`；時間帶單位）；指名鍵的參數除外：`Switch.variable`、`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry`（直接寫鍵名，不加大括號，同 BT.CPP；鍵須存在，型別不限）、`SetBlackboard` 的 `value`（可 `{key}`）與 `output_key`。BT.CPP 可 remap 這些參數，首版不做
- **子節點數**（解析時）：Decorator 恰 1；Control 至少 1；`IfThenElse` / `WhileDoElse` 2 或 3；`SwitchN` 恰 N+1 且 `case_1`…`case_N` 都要寫；leaf 不能有 `child` / `children`；`Parallel` 的 `success_count` / `failure_count` 換算後超出子節點數為錯誤（BT.CPP 在執行期才發現）
- **節點實例名稱**：樹檔內唯一；沒寫的依前序自動編號（`MoveTo`、`MoveTo_2`），手寫的先保留；限英數字與底線、字母開頭。SubTree 內的節點為 `<SubTree 實例>/<節點>`（如 `nav/approach/MoveTo`）
- **sync 組**：頂層 `sync: { slop: 20ms }` 或 `sync: { exact: true }`，有 sync 埠時必填；只能一組。不支援 `SYNC_TIMEOUT`（它是處理函式，樹檔沒有程式碼可呼叫）；逾時要處理就在大圖上游用一般 block。日後可加 `sync.timeout` 與內建鍵 `sync_timed_out`，不影響既有樹檔
- **`inputs` 的 `init`** 只限 latest；wake 不給初值（wake 帶資料，是事件：結果沒到就是沒有值）
- **名稱**：對外埠、鍵、資源名稱限英數字與底線。`status` 為保留字：對外輸出、對外輸入、`blackboard:` 宣告、remap 產生的鍵、`SetBlackboard.output_key`、資源都不能叫 `status`；規則在共用的載入時檢查，`fw check`、`fw_container`、編輯器（建立或改名鍵時即時擋）、`fw bt import` 都擋。leaf 自己的埠叫 `status` 不受限（remap 一定明寫）
- **`"{key}"`**：整個字串恰為 `{名稱}` 才是鍵，其餘為常值；`"{}"` 或名稱不合法為錯誤
- **型別名稱**：`type:` 寫型別 ID（manifest 顯示的字串），找不到為錯誤並附 did you mean
- **鍵的型別**：來自對外埠、`blackboard:` 宣告，或第一個寫入它的 leaf 埠（前序）；其他使用它的埠須同型別，不一致時列出兩邊的節點與埠。`SetBlackboard.output_key` 的型別須能由此確定（常值決定不了型別）；`value: "{key}"` 兩鍵須同型別
- **沒人寫也沒宣告的鍵**：接在 `const T&`、`Msg<T>` 輸入上為錯誤（每次 tick 一定 FAILURE），接在 `fw::Optional`（含 `fw::Optional<Msg<T>>`）輸入上為警示；都附 did you mean
- **leaf 埠沒寫**：`const T&` / `Msg<T>` 輸入有 `INIT` 用 `INIT`，否則錯誤；`fw::Optional` 輸入一律沒有值；輸出丟棄；`inout` 為錯誤；`PARAMS` 埠照 R2 取 DEFAULT（有欄位沒有 DEFAULT 為錯誤）
- **常值**：輸出與 `inout` 埠寫常值為錯誤；`PARAMS` 埠可填常值（YAML map）或接鍵；以 `decode_literal` 轉換，錯誤附行列號（標在該值上）
- **對外輸入唯讀**：leaf 寫入（含 `inout`、`SetBlackboard.output_key`）對外輸入鍵為錯誤，子樹內亦同
- **`Switch.variable`**：鍵型別須可作 variable；case 依該型別轉換，名稱不符附 did you mean
- **資源**：leaf 的資源埠預設接同名的樹檔資源，可寫 `atlas: "{map}"` 改接；型別須一致；子樹的 `resources:` 在 SubTree 節點上同樣 remap
- **tick 來源**：根樹沒有 trigger / sync / wake 也沒有 `tick.period` 為錯誤；trigger / wake 埠沒寫 `queue` 為錯誤
- **SubTree**：循環以 DFS 檢查，訊息列出整條鏈（`a.tree.yaml → b.tree.yaml → a.tree.yaml`），標在造成循環的 SubTree 節點；同一樹檔只解析一次（共用 `TreeSpec`），內部鍵每實例一份；當 SubTree 用的樹檔寫了 `mode` / `queue` / `tick` / `sync` 給 `Severity::info`（`fw check` 印 `note:`，`--json` 的 severity 為 `"info"`）
- **位置**：`Diagnostic` 加 `file`（空為大圖，樹檔為相對於 `graphs/` 的路徑），`--json` 加 `"file"`（`fw_check` 版本不變）；`Where` 加 `tree`、`nodes`（節點實例名稱）、`keys`；每個樹檔一張 positions 表（`node:`、`key:`、`input:` / `output:` / `resource:`），常值錯誤標在值上。子樹內的錯誤另在父樹的 SubTree 節點上附一則 info（「在 trees/x 中」），父樹的分頁才看得到
- **測試**：`tests/test_bt_tree.cpp`（每類解析錯誤、附錄 C 行為樹各項、SubTree 別名與循環），`fw check --json` 的 `file` 與行列號另以腳本檢查
- **實作時補定（S2，2026-11-10）**：
  - `inputs` 的 `mode` 可省略，預設 `latest`（不 tick，最保守）；否則每個當 SubTree 用的樹檔都得寫 `mode`，D3 的提示就永遠出現
  - `queue` 只用在 trigger / wake；sync 埠用一般 block 的預設（10），寫了 `queue` 為錯誤。大圖上 tree block 寫 `queue:` 為錯誤（佇列寫在樹檔）
  - E2 的提示改為每處一則：子樹有錯時，父樹的 SubTree 節點附一則 info；樹檔有錯時，大圖的 block 附一則 info（「錯誤在該檔案中」），不逐則複製
  - 位置直接記在 `TreeSpec` 的各結構上（節點、埠的值、宣告各有行列號），沒有另建 positions 表；診斷的 `where` 帶 `blocks`（用到該樹的 block）、`tree`、`nodes`（含 SubTree 前綴，如 `inc/scale`）、`keys`
  - 同一個樹檔被多個 block 或多個 SubTree 用到時只檢查一次、同一則訊息只報一次
  - 時間參數可寫不帶單位的 `0`（`Timeout: { duration: 0 }`，「不設逾時」），其他值須帶單位
  - 型別名稱查表的來源：內建常值型別、`FW_ENUM`、所有已註冊 block 的埠與資源埠的型別（registry 沒有獨立的型別表）；資源型別須出現在某個資源埠
  - 合成的描述子：名稱 `tree:<path>`；wake 為 latest、沒有佇列（S4 依樹檔處理）；內建輸出 `status` 型別 ID 為 `fw_msgs/msg/BtStatus`，`.msg` 與 codec 在 S4 補上，S2 時跨框接 `status` 會被當成行程內型別
  - 樹檔的錯誤使 `fw check` 失敗；`fw_container` configure 到 behavior block 時報錯（S4 前不執行）
  - 編輯器：`fw check --json` 帶 `file` 的診斷放到該樹檔（Problems 面板）；大圖畫布顯示 tree block 的埠要讀樹檔，留到 S6（S6e 已完成，見 E2）

## 樹的執行器（M8 S3 定案 2026-11-10）

S3 只做執行器本身（不接 container），以假的 host 測試；S4 由 behavior block 的 `BlockRt` 實作 host。

- **編譯後的樹**（H1）：載入時檢查同時產生 `internal::TreePlan`，掛在 `GraphSpec::Block::plan`（與 behavior 描述子並列），執行器只讀它、不再解析。節點依前序攤平成陣列（索引即 `BtTrace` 的節點索引），每個節點記種類、參數、子節點索引；leaf 每個埠記接到的 slot 或已解碼的值（常值、未接的 `PARAMS` 埠的 DEFAULT）。SubTree 保留為只往下傳的節點（halt、統計、實例路徑的落點）
- **介面**（H2）：`src/bt_exec.{hpp,cpp}`（fw_core 內部）的 `TreeExec`：`configure()`、`activate()`、`set_input(input, AnyMsg)`、`tick(stamp)`、`halt(stamp)`、`deactivate()`、`cleanup()`、`next_deadline()`、`wants_tick()`、`clock_reset(now)`。container 端由 `TreeHost` 提供：`now()`（ROS 時鐘）、`emit(output, AnyMsg)`、`status(result, tick_seq, root_ticks)`、`resource(index, write)`、`context()`、`tracing()`
- **執行緒**（H3）：執行器不加鎖；host 保證一次一個 tick，`set_input` 不與 tick 同時呼叫
- **blackboard**（J1）：`vector<{AnyMsg 值, uint64 寫入序號}>`，以 slot 為索引，別名已在載入時解析成同一索引；每次寫入（含清除、對外輸入的 `set_input`）序號加一，值相同也加
- **leaf 的 `INIT` 是該埠的後備值**（J2）：鍵沒有值時這個 leaf 拿到自己的 `INIT`，鍵仍是空的；兩個 leaf 對同一鍵的 `INIT` 不衝突。activate 只套用 `blackboard:`、`inputs:` 的 `init`（含 SubTree 沒接的輸入的 `init` 與 SubTree 節點上的常值）
- **呼叫 leaf**（J3）：必要輸入（handler 的 `USES` 中非 `Optional`）沒有值 → 不呼叫、判 FAILURE、`missing_input` 加一；返回後依序寫入輸出、`InOut` 寫回，寫到根樹對外輸出的鍵立刻 `host.emit`。輸出的時間戳記為該 tick 的 stamp。丟出例外 → FAILURE、exceptions 加一、什麼都不寫；回傳不允許的狀態 → FAILURE、`bad_status` 加一
- **`InOut` 的複製**（J4）：是否複製由 S1 的 thunk 依 `use_count` 判斷；執行器傳給 leaf 的是鍵內 `AnyMsg` 的位址本身，不經暫存。同一個 leaf 把同一鍵同時接到 `InOut` 與另一個埠時，執行器在呼叫期間多持有一份參考，強制複製（否則原地修改會讓另一個參數在函式中途改變）
- **資源**（J5）：S3 只做 leaf 資源埠 → 樹的資源的對應，呼叫時向 `host.resource()` 取指標；每 tick 固定版本、COW 發布、`writer_pref` 取鎖在 S4
- **節點語意**（K1）照「節點語意（對照 BT.CPP 4.11.0）」與原始碼；control 結束時重設子節點（`resetChildren`），Decorator 回傳非 RUNNING 時重設已完成的子節點（BT.CPP `DecoratorNode::executeTick` 的保護）
- **halt**（K2）：由前到後、遞迴；StatefulAction 只在 RUNNING 時呼叫 `ON_HALTED`，其 `EMITS` 照常寫鍵並送出；時間戳記：tick 內的 halt 用該 tick 的 stamp，deactivate / EOS 的 halt 用 `host.now()`；`ON_HALTED` 丟例外計入統計，其餘節點照常 halt
- **root 回傳 SKIPPED**（K3）：不送 `status`，這一輪結束（`root_ticks` 歸零），下次 tick 照常
- **Switch**（K4）：case 載入時已解碼成鍵的型別，以 `literal_equal` 精確比較（float 亦精確相等，文件建議用整數或 enum）
- **記憶的狀態**（K5）：`RunOnce`、`SkipUnlessUpdated` / `WaitValueUpdate` 記住的序號只在 activate 重設；`SequenceWithMemory` 被 halt 不重設索引
- **計時器**（L1）：每個節點最多一個到期時間，執行器提供 `next_deadline()`（最早者），host 只排一個計時器；tick 內以 `now >= deadline` 判斷到期（`now` 每 tick 取一次）
- **時鐘往回跳**（L2）：`clock_reset(now)` 讓進行中的計時器以 `now` 重新起算整段時間
- **框架 tick 合併**（L3）：`TickQueue<T>`：資料 tick 先進先出，另有一個框架 tick 旗標；取出任何 tick 都清旗標（第 k 次期間的請求由第 k+1 次滿足，下一個是資料 tick 就不另補）。host 在 tick 後依 `wants_tick()`、計時器到期時呼叫 `request_framework()`；框架 tick 的 stamp 用 `host.now()`
- **EOS / deactivate**（L4）：清除所有到期時間；EOS 的完整順序在 S4
- **統計**（M1）：每個節點各狀態次數、最後結果、最後被 tick 的序號（G3）、`missing_input`、`bad_status`、exceptions；root 進入 RUNNING 的時間。relaxed atomic（同 `stats.hpp`），放進 `BoxStats` 在 S4
- **BtTrace**（M2）：`host.tracing()` 為真時記下（節點索引、新狀態）的變化，`take_trace()` 取走；組成訊息在 S4
- **leaf 的 lifecycle**（M3）：每個 leaf 節點一個實例，configure / activate / deactivate / cleanup 依前序；configure 丟例外即失敗（訊息附節點實例路徑）
- **測試**（M4）：`tests/test_bt_exec.cpp`，測試用 BT algorithm 加假的 host，每種內建節點一組情境，預期值依 BT.CPP 4.11 原始碼手寫
- **實作時補定（S3，2026-11-10）**：
  - `init` 算一次寫入（activate 後序號為 1）：`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry` 有 `init` 時，activate 後第一次 tick 會跑子節點
  - `KeepRunningUntilFailure` 的子節點回傳 SKIPPED 時照 BT.CPP 回傳 RUNNING，但不請求框架 tick（等下一次資料 tick）
  - `Timeout` 到期時子節點不是 RUNNING（只可能是上次 SKIPPED）：到期作廢、不判逾時，同 BT.CPP 計時器只 halt RUNNING 的子節點
  - `SetBlackboard` 以 `{key}` 複製而來源鍵沒有值：FAILURE、`missing_input` 加一（BT.CPP 丟例外）；複製保留來源值的時間戳記，常值用該 tick 的 stamp
  - tick 序號（`status.tick_seq`、BtTrace）在 activate 時歸零
  - leaf 的 `ON_ACTIVATE` 丟例外同 `ON_CONFIGURE`，`activate()` 丟出附節點路徑的例外（S4 照一般 block 的 activate 失敗處理）；`ON_DEACTIVATE` / `ON_CLEANUP` 的例外計入 exceptions、交給 `host.leaf_error`，其餘 leaf 照常呼叫

## 接入 container（M8 S4 定案 2026-11-10）

- **結構**（N1）：`BlockRt` 加 `BehaviorRt`（`TreeExec`、`TreeHost` 的實作、快照），`inst` 為空。輸入、處理函式、sync、period 沿用 algorithm 的建構路徑（S2 合成的描述子），claim / run / 資源 / EOS 不分叉，只有執行處分到 tick
- **tick 佇列**（N2）：資料 tick 在既有的每埠佇列（各自的 `queue:` 深度、策略、丟棄統計），跨埠依全框到達序號取最早者；框架 tick 是一個額外的 tick 處理函式（同 PERIOD 的 pending 機制），取出任何 tick 都清掉它（L3）。S3 的 `TickQueue` 刪除
- **wake 與框架 tick**（N3）：wake 在執行期是有佇列的 trigger（佇列取自樹檔），它與框架 tick 的處理函式種類為 `bt_tick`，EOS 不等；描述子不變（wake 仍為 latest）。兩者的 `HandlerDesc` 由 `BehaviorRt` 持有，統計顯示為 `tick(wake:x)`、`tick(framework)`
- **latest 輸入**（N4）：到達時只更新最新值；tick 開始時，自上次 tick 後有新值的埠 `set_input` 一次（兩次 tick 之間到幾筆都只加一，對「有沒有更新」等價）。trigger / sync 的資料同樣先 `set_input` 再 tick
- **時間戳記**（N5）：trigger 用該筆；sync 用組的 stamp（第一個宣告的 sync 埠）；period 與框架 tick 用 ROS 時鐘
- **計時器**（N6）：每個 tick 結束時（worker 仍持有 block）抄下 `next_deadline()`，timer thread 到期就排框架 tick；sim time 同 PERIOD。時鐘往回跳時設旗標並排框架 tick，下一個 tick 在 worker 上先呼叫 `clock_reset(now)`（執行器只在 worker 上被碰）
- **輸出**（P1）：leaf 返回後立刻送出（tap、跨框、交給下游並 claim），下游可在 tick 進行中開始；已送出的輸出不因同一 tick 後面的失敗撤回（同 BT.CPP 的 `setOutput`）
- **`status` 與訊息**（P2、U1）：`fw_msgs` 加 `BtStatus`、`BtTrace`、`BtTreeInfo`，core 內手寫 CDR codec（不依賴 ROS），Linux 以 `rclcpp::Serialization` 逐 byte 比對。`BtStatus.result` 用 `fw::bt::Status` 的值。`BtTrace`：`uint64 tick_seq`、`int64 stamp`、`uint32[] node`、`uint8[] status`；`BtTreeInfo`：`string block`、`string tree`、`string sha256`、`string[] path`、`string[] kind`、`int32[] parent`（root 為 -1）
- **資源**（Q1）：tick 處理函式 `USES` 樹的所有資源（有 leaf 寫即為寫），claim 時全取或不取：`writer_pref` 的讀 / 寫鎖整個 tick 持有；`versioned` 讀在 claim 時固定版本（每 tick 一次 `shared_ptr` 複製，期間被換掉的 tile 留到 tick 結束，計入 `retained`）；`versioned` 寫在 claim 時占寫入者位置。leaf 的 lifecycle 以一個工作一次取全部
- **`versioned` 逐 leaf 發布**（Q2）：leaf 第一次以寫取用時從這個 tick 目前的版本做 COW 副本，返回後發布（送 `.version`），這個 tick 固定的版本換成新版；丟例外時丟棄副本。`TreeHost` 加 `leaf_done(node, ok)`。`writer_pref` 的寫入在 tick 結束送一次 `.version`
- **lifecycle**（R1）：configure / activate / cleanup 呼叫執行器的對應函式；configure、activate 失敗照一般 block。S2 的「behavior block 不執行」錯誤移除
- **deactivate**（R2）：drain 到 quiescent 後，對 root RUNNING 的樹各排一個 halt 工作（worker 上、持有資源、stamp 為 now），halted 的 `EMITS` 流到下游後再 drain；之後才呼叫 leaf 的 `ON_DEACTIVATE`、清空 blackboard。sources 停止後不再跑框架 tick、計時器不再觸發；佇列中的資料 tick 照常跑完
- **EOS**（R3）：所有 trigger 埠、sync 組結束且沒有 `tick: period` 時：跑完佇列中的資料 tick → **取消**待執行的框架 tick 與計時器（`AsyncSequence`、`Repeat` 等在最後一筆資料後未走完的部分被截斷，同 `Delay`）→ 持有資源 halt 整棵樹、送出輸出 → 所有輸出送 EOS。有 period 的樹不結束
- **例外**（R5）：leaf 在 tick 中丟例外計入該 block 的 exceptions，照一般 block 轉 degraded，每次記 log（`block 'nav' leaf 'main/MoveTo' threw: ...`）；`bad_status` 只計數，每次 activate 警示一次
- **佇列溢出**（R6）：trigger / wake 丟資料時每次 activate 警示一次並轉 degraded；健康來源新增 `ticks`（加在最後），activate 時清除
- **統計**（T1）：`BoxStats::trees`，每個 behavior block 一筆：樹檔路徑、sha256、tick 序號、root 狀態與 RUNNING 多久；`nodes[]`（路徑、種類、型別、狀態、最後結果、最後被 tick 的序號、各狀態次數、`missing_input` / `bad_status` / exceptions、leaf 的執行時間總和與最大值）；`keys[]`（名稱、型別、寫入次數、有無值、stamp、值的文字）。`stats_json` 加 `"trees"`
- **快照**（T2）：`stats()` 設請求旗標並回傳上一份；下一個 tick 結束時由 worker 產生（節點狀態與鍵同一刻）。樹閒置時（block 沒有在執行、沒有在重啟，框為 active）改排一個只產生快照、不 tick 的工作項，同樣獨占 block，所以停止 tick 的樹（EOS、輸入停了）下一次仍拿到最新的一份（M8 S6e 由 e2e 發現後補定）；這個工作項不算 handler 的呼叫次數。值的文字：常值型別用 `literal_text`，有 `to_yaml` 的 wire 型別截到 256 字元，行程內型別只寫型別
- **trace tap**（U2）：`taps: - { trace: nav, record, publish }`，topic `/fw/tap/<box>/nav/_trace` 與 `/fw/tap/<box>/nav/_tree_info`；每個 tick 一筆 `BtTrace`；`BtTreeInfo` 在每次 activate 與執行中打開 tap 時各送一筆（publish 用 transient_local depth 1）。執行中開關 `Container::set_trace_tap`，agent 有對應指令；編輯器 UI 在 S6
- **鍵的 tap**（U3）：`taps: - { key: nav/approach/target, record, publish }`（`<block>/<SubTree 路徑>/<鍵>`），每次寫入送一筆，topic `/fw/tap/<box>/nav/_key/approach/target`；型別規則同輸出 tap。`TreeHost` 加 `key_written(slot, msg)`，只對被 tap 的鍵呼叫
- **測試**（V2）：`tests/test_behavior.cpp`（container 層）；Linux 另測跨框 `status`、三種訊息的 CDR、`fw launch` 帶樹的端到端
- **文件**（V3）：`fw/docs/usage.md` 加 behavior block 一節
- **實作時補定（S4，2026-11-10）**：
  - `status` 的型別 ID 為 `fw/BtStatus`（C++ `fw::BtStatus`，`fw/bt_msgs.hpp`），.msg 形式 `fw_msgs/msg/BtStatus`；S2 暫定的 `fw_msgs/msg/BtStatus` 不能當 `FW_REGISTER_TYPE` 的名稱（`/msg/` 保留給 .msg 型別）。`BtTrace`、`BtTreeInfo` 同（`fw/BtTrace`、`fw/BtTreeInfo`）。型別可自帶 codec（`TypeName<T>::builtin_wire` 與 `codec()`），不需 ROS 也能跨框、tap
  - activate 時，block 持有的 latest 值（已接的上游送來的、未接 `PARAMS` 埠的 DEFAULT）在套用 `init` 後寫進鍵（序號再加一），與一般 block deactivate 後保留 latest 值一致；有 `init` 而從沒收過資料的埠不重寫
  - 框架 tick 的處理函式 `EMITS` 全部輸出（同 PERIOD / `ON_EOS`）：輸出在 block 結束時才送 EOS，EOS 時 halt 送出的輸出才到得了下游。**2026-11-20 改**：框架 tick 只 `EMITS` halt 可能送出的輸出（`tree_halt_outputs`），其他輸出在 Draining 完成時就結束（§4.13「實作規則」的 EOS 補定）
  - `on_error: restart` 的載入檢查放寬到 behavior block（原本只限 algorithm / driver）
  - deactivate 只對 root 為 RUNNING 的樹排 halt 工作，排了就再 drain 一次
  - 鍵的 tap：用到該鍵的任一埠（樹的對外埠或 leaf 的埠）有 .msg 形式或檢視即可 tap；行程內型別為載入錯誤。`set_trace_tap` 打開時補送一筆 `BtTreeInfo`
  - 統計的快照另在 activate、deactivate 後各產生一份；`TreeStats::snapshot_tick` 標出快照來自哪個 tick
  - 健康來源 `ticks` 加在 `HealthSource` 最後（`kHealthSources` 為 7）
  - leaf 的 `bad_status` 每次 activate 只記一次 log；執行器自己的檢查失敗（不該發生的狀態）當成例外計入

## BT.CPP XML 互通（M8 S5 定案 2026-11-10）

- **命令**（W1）：`fw bt import <xml> <dir> [--force] [--json]`、`fw bt export <tree.yaml> [-o <file>] [--json]`。`<dir>` 須在專案的 `graphs/` 底下（專案為往上找到的 `package.xml`，同 scaffold）；匯出的 `<tree.yaml>` 也須在 `graphs/` 底下。`--json` 輸出結構化報告（寫入的檔案、錯誤、警告、沒有轉過去的項目），給 S6 編輯器用；匯出沒給 `-o` 時 XML 寫到 stdout（`--json` 時 XML 放在報告的 `xml` 欄）
- **ID 為路徑，`/` 寫成 `__`**（W2，2026-11-11 改；原為「對 `graphs/` 的相對路徑」，BT.CPP 4.10 不接受 ID 含 `/`，子資料夾的樹匯出後讀不進）：匯出時 ID 為樹檔對 `graphs/` 的相對路徑去掉開頭的 `trees/` 與結尾的 `.tree.yaml`，`/` 寫成 `__`（`trees/common/approach.tree.yaml` → `common__approach`），根樹寫成 `main_tree_to_execute`；匯入時反過來，`ID="nav"` 存成 `<dir>/nav.tree.yaml`，`ID="common__approach"` 存成 `<dir>/common/approach.tree.yaml`。為了能還原，要匯出的樹檔路徑（資料夾與檔名）不可含 `__`，`/` 兩側也不可是 `_`（`a_/b` 與 `a/_b` 都會寫成 `a___b`，故 ID 含 `___` 為匯出錯誤），ID 含 BT.CPP 不接受的字元（`" & ' * . / : < > ? \ |` 與空白，實測 4.10）亦為匯出錯誤；兩個檔得到同一個 ID（`graphs/z.tree.yaml` 與 `graphs/trees/z.tree.yaml`）為匯出錯誤。匯入時 ID 含 `/`、`___`、空的段落（`a____b`、開頭或結尾的 `__`）或不能當檔名的字元為匯入錯誤，不自動改名。不同資料夾可有同名的樹檔；樹檔搬資料夾會改變它匯出的 ID。曾考慮「ID 即檔名、檔名全專案唯一」（子資料夾不能有同名樹）與單一 `_`（`a/b` 與 `a_b` 相撞、無法還原），未採用
- **沒寫 ID 的樹**（W5，2026-11-11）：BT.CPP 允許只有一棵樹時 `<BehaviorTree>` 不寫 ID。fw 匯入時，給的 XML 檔裡只有一個 `<BehaviorTree>`、它沒寫 ID、也沒有 include 進來的樹，就以 XML 的檔名（去掉 `.xml`）為 ID，並給警告說明；有多棵樹時沒寫 ID 為匯入錯誤，訊息說要補 `ID="..."`（它成為樹檔的檔名）
- **已存在的檔案**（W3）：預設任一目標檔已存在就一個都不寫（結束碼 1，同 scaffold）；`--force` 覆寫（「匯出 → Groot 編輯 → 匯入」的來回）。有任何錯誤時都不寫，所有錯誤一次列出；只有警告時照常寫
- **實作位置**（W4）：`src/bt_xml.{hpp,cpp}` 只編進 `fw` 執行檔與測試，不進 `fw_graph`（`fw_container` 與使用者的 block 不多出 tinyxml2 相依）；`package.xml` 加 `tinyxml2_vendor`，CMake `find_package(tinyxml2)`
- **只收 `BTCPP_format="4"`**（X1）：3 版或沒寫版本為匯入錯誤，提示用 Groot2 轉成 v4
- **節點寫法**（X2）：`<MoveTo .../>` 與 `<Action ID="MoveTo" .../>`（`Condition`、`Control`、`Decorator`、`SubTree` 同）都接受。`name` 對到實例名稱；重複或不是合法名稱（BT.CPP 常拿來寫說明文字，如 `"Go to goal"`）時改用預設名稱並列出。匯出一律寫 `name`
- **常值**（X3）：XML 屬性都是字串。匯入時 manifest 查得到埠的型別：`fw/string` 加引號，其他型別在可以不加引號時不加；查不到（leaf 不存在）：像數字或 bool 的不加引號，其他加引號。匯出原樣輸出；`FW_PARAMS` 的 map / list 常值放不進屬性，不匯出並列出
- **鍵**（X4）：`{key}` 照用，v4 的 `{=}` 展開成 `{埠名}`；`@key`（root blackboard）與不合法的鍵名為匯入錯誤
- **內建節點參數**（X5）：`msec` / `delay_msec` ↔ `duration` / `delay`（匯入寫成 `500ms`；匯出寫整數毫秒，不是整毫秒為匯出錯誤）。`Switch` 的 `variable` 兩邊都是 `{key}`；`SkipUnlessUpdated` / `WaitValueUpdate` 的 `entry` 與 `SetBlackboard` 的 `output_key` 匯入時去掉大括號，匯出時 `entry` 寫 `{key}`、`output_key` 寫鍵名（同 BT.CPP 文件）。內建參數接到鍵（`num_cycles="{n}"`）為匯入錯誤
- **SubTree**（X6）：`<SubTree ID="x" goal="{target}"/>` ↔ `SubTree: { tree: <路徑>, goal: "{target}" }`。`_autoremap="true"`：子樹的介面已知（見 Y3）時展開成同名 remap，不知道為匯入錯誤。`<include path="...">` 相對於該 XML 檔讀入，`ros_pkg` 為匯入錯誤
- **不支援的項目**（Y1，全部列出並附 XML 行號）：`Script` / `ScriptCondition` 留成佔位 leaf（種類照原名、`code` 留成常值，由 `fw check` 報沒有這個 BT algorithm）；不支援的 Control / Decorator（`Precondition`、`LoopInt`、`ManualSelector`、自訂的等：有子節點而不是內建節點）為匯入錯誤，留成佔位會改變結構；pre / post condition（`_skipIf`、`_failureIf`、`_successIf`、`_while`、`_onSuccess`、`_onFailure`、`_onHalted`、`_post`）為匯入錯誤，丟掉會改變行為；純資訊的屬性（`_description`、`_uid`、`_fullpath`）丟棄並列出
- **找不到的 leaf**（Y2）：對照 `fw manifest` 合併的 manifest（AMENT_PREFIX_PATH），找不到同名 BT algorithm 的 leaf 照原樣寫入（即佔位節點），報告附 `fw scaffold` 命令；XML 有 `<TreeNodesModel>` 時命令帶埠的方向與型別，沒有時只列埠名，方向由使用者填，不猜
- **樹的對外介面**（Y3）：根樹不寫 `inputs:`（BT.CPP 沒有對外介面，模式與 queue 只有使用者知道），報告列出「有節點讀、樹內沒有節點寫的鍵」作為候選，所以匯入的根樹會報「沒有 tick 來源」。子樹的介面名稱取所有 `<SubTree>` 呼叫的 remap 屬性加上 TreeNodesModel 的宣告；方向與型別先看 model，沒有就依子樹內節點在 manifest 的宣告推出（有節點寫為 output，只有讀為 input）；推不出型別寫 `type: TODO_type`（載入錯誤）
- **來回不失真**（Y4）：匯出時每個 `<BehaviorTree>` 內放一段 XML 註解 `<!-- fw: ... -->`，以 YAML 記 fw 才有的段落（`inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync`）；匯入時看到即原樣還原，此時不做 Y3 的推斷。BT.CPP 與 Groot 忽略註解；Groot 存檔是否保留註解要實測，不保留時退回 Y3
- **匯出的 TreeNodesModel**（Y5）：從 manifest 寫出用到的 BT algorithm 的埠（`input_port` / `output_port` / `inout_port`，`type` 為 fw 型別 ID）與子樹的介面；manifest 找不到的 leaf 不寫，列為警告。匯入時 model 的 `type` 含 `/` 即當成 fw 型別 ID
- **`fw scaffold` 的 BT leaf**（Z1）：`--kind bt_action|bt_stateful|bt_condition`，埠為 `--input`（latest）、`--inout`、`--output`，檔案為 `algorithms/<name>/<name>.cpp`；`bt_stateful` 一定是 class（`ON_START` / `ON_RUNNING` / `ON_HALTED`）；`bt_condition` 給 `--output` 或 `--inout` 為錯誤，`--resource` 照現有規則；匯入時 TreeNodesModel 的 C++ 型別名稱只轉 `double`、`float`、`int`、`int64_t`、`bool`、`std::string` 與 `pkg::msg::Name`，其他留給 scaffold 寫成 `TODO_`
- **測試**（Z2）：`tests/test_bt_xml.cpp`（對應表、時間換算、SubTree / include / autoremap、錯誤列表、`--force`、Y4 來回、匯出 → 匯入結構相等）；`check_fw_bt.py`（CLI 端到端，scaffold 出的 BT 骨架能編譯）；Linux 若 fwdev 有 BT.CPP 4.x，用它載入匯出的 XML，沒有就跳過
- **文件**（Z3）：usage.md 第 8 節加「與 BT.CPP / Groot 互通」
- **實作時補定（S5，2026-11-10）**：
  - fw 本身是一般 CMake 專案、沒有 `package.xml`：W4 改為 CMake 以 `find_path` / `find_library` 找 tinyxml2（Humble 的 `tinyxml2_vendor` 只是相依 `libtinyxml2-dev`，macOS 用 brew），`docker/Dockerfile` 加 `libtinyxml2-dev`；.deb 由 shlibs 自動相依 `libtinyxml2-9`。程式在 `fw_bt_xml`（靜態函式庫，不安裝），只連進 `fw` 與測試
  - 佔位 leaf（manifest 找不到）是警告不是錯誤：檔案照寫、結束碼 0，由 `fw check` 擋
  - 匯入的檔案第一行是註解 `# Imported from <xml> (BehaviorTree <ID>) by fw bt import`
  - 同一個檔被 include 兩次只讀一次；`<root>` 下不認得的元素為警告；`<SubTree>` 指到 XML 裡沒有的 ID 為警告，路徑照 W2 寫（該樹檔須已存在）；屬性名 `tree`（fw 的 SubTree 用來指檔案）與其他不認得的 `_` 屬性為匯入錯誤
  - 根樹的候選鍵只算方向確定的讀取（manifest 或 model 查得到的埠、內建節點的 `entry` / `variable` / `value`）；子樹介面上沒有節點用到、也沒有 model 的名稱當 input
  - Y4 的註解內容直接取樹檔裡這些段落的原文（含其中的註解）；原文含 `--`（XML 註解不能有）時不放註解、給警告並列為沒有轉過去的項目
  - 匯出時內建節點的參數全部寫出（含預設值，如 `Parallel` 的 `failure_count`）；`--json` 且沒給 `-o` 時 XML 放在報告的 `xml` 欄；樹檔有錯誤時不匯出（結束碼 1）
  - 樹檔不在 `graphs/trees/` 底下時 ID 是對 `graphs/` 的完整路徑（`z.tree.yaml` → `z`，`/` 同樣寫成 `__`）；兩個檔得到同一個 ID 為匯出錯誤
  - scaffold 的 BT 骨架：函式形式的輸出為 `T&`（不論回傳都寫入）；stateful 的三個處理函式輸出都是 `fw::Optional<T>&`，`halted` 的輸入是 `fw::Optional<const T&>`、不 `USES` 資源；保留字埠名（`name`、`child`、`children`）為錯誤

## 編輯器（M8 S6 定案 2026-11-10）

名詞：**分頁**指 VS Code 的檔案分頁（大圖一個、每個樹檔一個）；**視圖**指同一分頁畫布上的畫法（控制、資料）。上方「編輯器」一節的「兩個分頁」即兩個視圖。

- **開啟**（K1）：CustomTextEditor `fw.tree`（`*.tree.yaml`），文件即真值，undo 用 VS Code 的文件 undo（兩個視圖共用一條）。控制 / 資料兩個視圖在同一分頁、工具列切換，選取在同一份 state 中同步。大圖雙擊 tree block 開該樹檔的分頁；樹圖雙擊 SubTree 開子樹檔的分頁，雙擊 leaf 開其 `.cpp`（同大圖雙擊 block）
- **綁定實例**（K2）：同一檔只有一個分頁，綁定由工具列下拉選單決定：從大圖雙擊 `nav` 開啟（或聚焦）並切到 `nav`；雙擊 SubTree 切到 `nav/approach`；分頁標題為 `nav.tree.yaml — nav/approach`。選單列出開著的圖中用到此樹檔的所有實例（含 SubTree 展開路徑）；從檔案總管開啟預設不綁定
- **執行資料**（K3，G1）：不另外訂閱，取該圖 session 收到的 `LiveSample`，框的 `trees[]` 中 `block` 為根實例者，子樹以節點 path 前綴篩選。執行中樹檔的 `sha256` 與目前文件不同時顯示橫幅「執行中的是另一版樹檔」，仍依名稱對應顯示
- **未存的樹檔也要檢查**（K4）：`fw check --json --stdin-files <graph>`，stdin 為 `{"graph": 文字, "files": {"<相對 graphs/ 的路徑>": 文字}}`，有給文字的檔案不讀磁碟。圖 session 在它用到的樹檔（含 SubTree）文件改變時重跑 check。樹分頁的問題取自綁定實例所屬圖的 check 結果中 `file` 為本檔者；沒有綁定時跑 `fw check --json --tree <file>`，只做解析（不知道是根樹還是子樹，不做載入時檢查）
- **樹的結構由 C++ 給**（K5）：`fw check --json` 加 `trees`：每個樹檔的節點（行列號、實例名稱、種類、類別）、對外介面與鍵的推得型別；預設名稱與鍵型別的規則只在 C++ 一份。解析失敗時編輯器顯示上一份成功的結果加橫幅（同大圖 parseError）。`fw_check` 格式版本不變（只加欄位）
- **控制視圖**（K7）：由上往下自動排版、不存座標；拖動只能插入某父節點的第 i 個位置或調換順序，Decorator 只收一個子節點，Control 的子節點數由 `fw check` 報告；刪除節點連同子樹；屬性面板編輯 Control / Decorator 參數。改檔沿用大圖的作法（Document API 找位置、只改相關的行）；flow 寫法的節點要插入子節點時改寫成多行
- **資料視圖**（K8）：鍵是節點、對外埠是特殊外觀的鍵；從埠拖到空白處建立以埠名命名的鍵並接上，拖到既有鍵即接線，接上時以 manifest 的埠型別對照 K5 的鍵型別即時檢查（最終由 `fw check` 決定）；鍵改名一併改所有 `"{key}"` 與 `entry` / `variable` / `output_key`，`status` 與不合法名稱即時擋；沒接線的輸入在屬性面板填常值；版面存 `foo.tree.layout.json`（格式同大圖，鍵為 leaf 實例名稱或 `key:<名稱>`）；SubTree 畫成 leaf，埠取自子樹的介面
- **palette**（K9）：只在控制視圖，列 BT algorithm 與內建節點；內建節點表（種類、類別、參數、哪些參數是鍵名、子節點數）由 `fw manifest` 輸出 `bt_builtins`（取自 `tree_nodes.hpp`）。大圖 palette 移除 BT algorithm，另加「tree」一組列出 `graphs/` 下的 `*.tree.yaml`，拖入寫 `{ tree: ... }`
- **大圖上的 tree block**（K10）：埠取自 K5 的 `trees`（對外 `inputs` / `outputs` / `resources` 與內建 `status`），標題旁有樹的圖示並顯示根狀態與 RUNNING 多久；check 沒有結果時照舊畫成沒有埠的 block
- **執行中的顯示**（K11，G3；參考 Groot2 的慣例，外觀照大圖風格）：節點顏色依 `status`：RUNNING 橘、SUCCESS 綠、FAILURE 紅、IDLE 灰、SKIPPED 淡藍或虛線框；小點標 `last_result`；`last_tick == snapshot_tick` 實色，其餘淡色。節點卡片上排種類與實例名稱，下列埠的 remap（`goal ← {goal}`、`cmd → {cmd}`，常值直接顯示）。控制視圖右側可收合的鍵表（名稱、值、寫入次數）；資料視圖的鍵顯示值（截短，游標移上去看全文）、寫入次數與 stamp，leaf 的數字同大圖詳情面板。agent 斷線時全部收掉
- **tap 開關**（K12）：沿用 M6 S6b 的規則；大圖選取 tree block 時詳情面板有 trace 的 `record` / `publish`，資料視圖選取鍵時有鍵的 tap；用 S4 已有的 agent 指令
- **XML**（K13）：命令 `fw: Import BehaviorTree.CPP XML...`（選 XML 與 `graphs/` 下的資料夾）、`fw: Export as BehaviorTree.CPP XML`（樹分頁標題列「…」），呼叫 `fw bt ... --json`，結果以通知顯示，錯誤與沒轉過去的項目寫到 Output 頻道；目標已存在時詢問是否 `--force`
- **測試**（K14）：`unit.ts`（插入、調換、刪除、remap、鍵改名、flow 轉多行）；`editor.test.ts`（開分頁、視圖切換與選取同步、undo、palette 拖入、SubTree 雙擊綁定；假 agent 推 `trees` 驗證顏色、淡色、鍵值）；`check_fw_check_json.py`（`--stdin-files`、`--tree`、`trees`）；`test_editor.sh` 真實跑一棵樹看節點狀態
- **實作時補定（S6a，2026-11-10）**：
  - `--stdin-files` 的 stdin 只收 `graph`、`files` 兩個鍵（JSON 以 yaml-cpp 讀），其他鍵或格式不對時結束碼 2；`--stdin` 與 `--stdin-files` 擇一；`--tree` 只收 `files`。未存的文字由 `TreeTexts`（`parse_tree_file` 的新參數、`parse_graph_text` 的 `unsaved_trees`）帶入，SubTree 也先查它再讀磁碟
  - `trees` 每個樹檔一筆（SubTree 包含在內，依路徑排序）：`path`、`sha256`、`inputs`（含 `mode`）/ `outputs` / `resources` / `blackboard`（`name`、`type`、行列號；欄位號為值的位置）、`nodes`（前序，`name`、`kind`、`class`、`builtin`、`parent`（root 為 -1）、行列號、SubTree 的 `tree`）、`keys`（鍵名 → 型別 ID，推不出的為空字串；載入時檢查沒跑時為 `null`，`--tree` 一律 `null`）。樹檔有解析錯誤時不列（編輯器保留上一份）；圖檔本身有錯時樹照列（`GraphFileResult::trees`）
  - 鍵型別記在 `LoadReport::tree_keys`（Checker 推完型別、檢查內建節點後收集，有錯也記）；同一子樹檔用兩次取先遇到的
  - 驗證：macOS 107/107；Linux fwdev 128/129，`fw_supervise` 在 `-j6` 全跑時失敗一次，單獨重跑 3 次皆過，原始輸出被重跑覆蓋未保留（與 S6a 的改動無關：S6a 不碰行程監管）。**2026-11-10 查明並修正**，三個原因：(1) RESTART_PROCESS 的框 cleanup 後，`fw_container` 內層行程在 `_Exit(3)` 前仍呼叫 `node->shutdown()`，lifecycle 狀態短暫為 finalized，cleanup 後立刻查狀態可能讀到（探測 5 輪有 3 輪看到）；改為要重啟的行程不做 shutdown，狀態只會是 unconfigured 或服務暫時不在；(2) 測試沒有自己的 agent，靠別的測試留在 `/tmp/fw-<uid>` 的 agent，且 cleanup 後立刻 GetState 可能落在重啟空窗；改為測試設自己的 `XDG_RUNTIME_DIR` 與 `FW_AGENT_BIN`，cleanup 以回覆的 `success` 判斷，之後的狀態由 `state_becomes` 等待；(3) `fw_agent` 結束時無條件刪 socket 路徑，資料夾被刪掉重建後（登出清掉 `XDG_RUNTIME_DIR`、測試清 scratch）會刪到新 agent 的 socket；改為 bind 時記下 inode，只刪自己的。另修 `fw params` 連不上 agent 時 abort（`agent_request` 失敗回傳的是有定義的 null 節點，`!r` 擋不住），改回傳未定義節點，印出原因、結束碼 1。測試：`check_fw_supervise.py` 加「沒有 fw_agent 時 fw params 回報原因」，`test_agent.cpp` 加 `an_agent_leaving_takes_only_its_own_socket`（舊版會失敗）。修正後 Linux `ctest -j6` 全套連跑 8 次皆 129/129，macOS 107/107
  - `fw manifest` 的 `bt_builtins`：`kind`、`class`、`children {min, max}`（max -1 為不限）、`params[] {name, form, required, default}`；`form` 為 `count` / `duration` / `flag` / `key`（鍵名，不加大括號）/ `key_ref`（`"{key}"`）/ `value`（常值或 `"{key}"`）/ `literal`（Switch 的 case）。表與參數資訊在 `tree_nodes.hpp`（`child_limits`、`param_info`），解析也改用它們判斷必填參數與子節點數，只有一份
- **實作時補定（S6b，2026-11-10）**：
  - 檔案：`src/tree_editor.ts`（`TreeEditor` / `TreeSession`，`GraphEditor.trees`）、`src/tree_edits.ts`（改檔）、`src/tree_model.ts`（文字 + `fw check` 的 `trees` → 畫面資料）、`src/tree_layout.ts`（排版與拖放位置）、`src/tree_protocol.ts`、`webview/tree.tsx` + `tree.css`（另一個 bundle：`dist/tree.js`）（2026-11-28 改：`tree_layout.ts` 移到 `webview/`，`tree_protocol.ts` 移到 `shared/`；refactor 計畫第 4 階段）
  - 節點在畫面上以路徑（子節點索引，如 `1.0`）識別；結構取自目前的文字，名稱取自 `fw check`：兩者前序的種類序列相同才套用，否則沒寫 `name:` 的節點顯示「…」。此時從 palette 新增會被拒（「fw check has not named this tree's nodes yet」），因為新名稱可能與還不知道的隱含名稱相撞而讓別的節點改名
  - 改檔只動相關的行。節點以 flow 寫法（`{ ... }`）寫在路徑上、要加入或移除子節點時，路徑上的節點改寫成多行，其他子節點與設定保留原文字；Decorator 的新 `child:` 寫在下一行（block 寫法不能把 map 接在 `child:` 同一行）；沒有設定的目標節點寫成 `Kind:`（`Kind: {}` 等價）。移動 = 取節點原文字、刪除、插到新位置；不能移到自己裡面，root 不能移動。刪除時若同時選了祖先與子孫，只刪祖先
  - 值的寫法：使用者輸入的文字若 YAML 讀回來是同一個純量就照寫（`3`、`500ms`、`true`），否則加引號（`{goal}` → `"{goal}"`）；空白表示移除該鍵
  - 拖放：拖動卡片或從 palette 拖入時才顯示插入位置（子節點之間、可收子節點的節點下方），放開時取 160 px 內最近的位置；放在卡片上 = 插在它前面。原地不動的位置不算
  - 屬性面板：名稱（寫入 `name:`）、內建節點的參數（依 `bt_builtins`，選填的標出預設值）、leaf / SubTree 的埠（唯讀，接線在資料視圖）
  - 畫布上的問題：依診斷的 `nodes`（取最後一段名稱）標到卡片；解析錯誤沒有 `nodes`，標到該行或之前最後一個節點
  - Problems 面板：沒有開著的圖用到這個樹檔時，由樹分頁自己的 `--tree` 結果寫入；有的話以該圖的結果為準（含載入時檢查）
  - 從 palette 新增 SubTree 時以 QuickPick 選 `graphs/` 下的其他樹檔，寫成 `SubTree: { name: SubTree, tree: <路徑> }`
  - 大圖：雙擊 tree block 以 `fw.tree` 開啟樹檔（從圖檔文字讀 `tree:`，不改 `parseGraph`：其 impact 為 CRITICAL，K10 在 S6e 再改）；大圖 palette 不列 BT algorithm（`readManifest`，impact HIGH，只多了欄位與這項過濾）
  - 測試：core 的 sample package 加 BT condition `positive`（`check_manifest.py` 的清單跟著改）；`test/unit_tree.ts`（改檔、模型、排版）、`test/suite/tree.test.ts`（7 例：開啟與命名、大圖雙擊、palette、拖入與刪除、拖動與參數、SubTree 與原始檔、問題標記）
  - 建置的發現同大圖：每秒比對 install 下的 `fw_manifest.json`，連續兩次相同才重讀 manifest 並重跑 check
- **資料視圖細節（S6c 定案 2026-11-10）**：
  - **畫什麼**（D1）：leaf / SubTree 卡片（輸入在左、輸出在右；inout 左右各一個接點、對應同一個 remap；resource 埠在下緣）；參考鍵的內建節點畫成小卡片（SkipUnlessUpdated / WaitValueUpdate 的 `entry`、SetBlackboard 的 `output_key` 寫與 `value` 讀、SwitchN 的 `variable`），其他 Control / Decorator 不畫；鍵節點取自文字的 `inputs` / `outputs` / `blackboard` 宣告加上所有 remap 用到的名稱，`inputs` / `outputs` 外觀不同，隱含鍵顯示 K5 `keys` 的型別並標「推得」；樹的 `resources:` 畫成資源節點，沒寫 remap 的 resource 埠以虛線接到同名資源；SubTree 沒接線的埠是該實例自己的鍵，不畫線
  - **接線的寫法**（D2）：輸出 → 鍵、鍵 → 輸入都寫 `port: "{key}"`；一個埠一條線，接新的取代舊的（含常值）；內建節點依 `bt_builtins` 的 `form`：`key` 寫裸名、`key_ref` / `value` 寫 `"{key}"`；resource 埠接資源寫 `"{map}"`。選線按 Delete 移除該埠的 remap；內建節點必填的鍵參數只能改接
  - **型別檢查**（D3）：鍵的型別取宣告的 `type`，否則取 K5 `keys`；不知道（空字串或 null）時放行；不同就拒並說明（同大圖接線提示）；SetBlackboard 的 `value` 與 `output_key` 須同型；其餘交給 `fw check`
  - **建立鍵**（D4）：從埠拖到空白處，鍵名為埠名；同名鍵已存在且型別相符則直接接上，型別不符或為 `status` 時取最小未用的 `<埠名>_2`、`_3`…；新鍵是隱含的（只寫 remap），位置寫進版面檔。resource 埠拖到空白處在 `resources:` 加 `<埠名>: { type: <埠型別> }`
  - **鍵的屬性面板**（D5）：名稱、型別、出處（inputs / outputs / blackboard / 推得）、讀寫它的埠；blackboard 鍵可改 `type` / `init`；隱含鍵有「宣告到 blackboard」（型別預填推得的）；`inputs` / `outputs` 的鍵只能改名，`type` / `mode` / `queue` 在文字中改
  - **鍵改名**（D6）：本檔內改宣告的鍵名、所有恰為 `"{舊名}"` 的值、`entry` / `variable` / `output_key` 的裸名，以及版面檔的 `key:舊名`；不合法名稱、`status`、與其他鍵同名（會合併兩個鍵）即時擋；改 `inputs` / `outputs` 的鍵先跳確認框，說明其他檔（父樹的 SubTree remap、大圖的邊）不會跟著改，之後由 `fw check` 報出
  - **刪除**（D7）：選鍵按 Delete 刪宣告與所有 leaf / SubTree 對它的 remap；內建節點的必填參數用到它時拒絕並列出節點；資源節點同理；刪卡片同控制視圖（連子樹）
  - **常值**（D8）：選取 leaf / SubTree 時面板每個輸入埠一欄（兩個視圖都可編輯）：常值寫 `port: value`（S6b 的 `valueText` 規則），`{key}` 等於接線，空白移除；輸出、inout、resource 埠唯讀並說明；卡片上未接線的輸入顯示常值
  - **版面**（D9）：`foo.tree.layout.json`，格式同大圖；ID 為實例名稱（leaf、SubTree、內建節點）、`key:<名稱>`、`resource:<名稱>`。自動排版依「寫入 → 鍵 → 讀取」的最長路徑分欄，欄內照檔案順序（節點前序、鍵依宣告再依第一次出現），版面檔有的照存；另寫 `tree_data_layout.ts`，不做減少交叉的排序（大圖的那段在 `placeNodes`，其呼叫者 `parseGraph` impact 為 CRITICAL；需要時另行重構）。沒被 `fw check` 命名的節點不存位置；節點改名時版面條目跟著搬
  - **選取與切換**（D10）：兩個視圖共用選取（節點路徑或鍵 ID）；資料視圖沒畫的節點切過去即無選取；兩個視圖都能 Delete
  - **問題標記**（D11）：診斷的 `nodes` 標卡片，`keys` 標鍵節點
  - **測試**（D12）：unit（收集鍵、接線寫法含內建 form、新鍵命名、改名、拒絕刪除、排版分欄）；整合（拖到空白處建鍵、接既有鍵與型別不符被拒、改名、常值、版面寫入、視圖切換選取同步、刪鍵）
- **實作時補定（S6c，2026-11-10）**：
  - 檔案：`src/tree_data.ts`（讀樹檔開頭的段落、卡片 / 鍵 / 資源 / 接線、排版、接線與鍵名的檢查，網頁與擴充端共用）；改檔函式加在 `src/tree_edits.ts`（`connectPort`、`renameKey`、`removeKey`、`removeResource`、`addEntry`、`setEntryField`；`setNodeKey` 改寫 map 的部分抽成 `setInBody` 共用）；`TreeView.data` 由 `parseTree` 一起算（impact HIGH，呼叫者都在 `TreeSession`，原有輸出不變）
  - 畫面 ID：卡片沿用節點路徑（與控制視圖共用選取），鍵 `key:<名稱>`、資源 `resource:<名稱>`；把手：卡片 `in:<埠>` / `out:<埠>` / `res:<埠>`，鍵 `w`（寫入）/ `r`（讀取），資源 `u`
  - 內建節點的鍵參數只有 `output_key` 算寫入，`entry` / `variable` / `value` 算讀取；`value` 寫常值時不畫線
  - 「恰為 `"{名稱}"`」以 YAML 讀回的字串判斷（引號種類不拘）；鍵改名與刪鍵時，寫成 `"{map}"` 的 resource 埠不算鍵（資源與鍵分開命名）
  - 刪掉段落的最後一筆時寫成 `{}`（`blackboard:` 留空 YAML 讀成 null，`fw check` 會報不是 map）；新段落放在 `root:` 之前；flow 寫法或空的段落加入一筆時改寫成多行
  - 版面同大圖：畫布上的第一次改動（兩個視圖都算）先把資料視圖目前的位置全部固定再寫檔，避免接線時自動排版的節點移動；改名時舊條目保留到存檔（給 undo），存檔時清掉不存在的條目；檔案被外部改動時重讀
  - 宣告到 blackboard 時型別推不出來，以輸入框詢問
  - 測試：`unit_tree.ts` 加 7 例（共 89 例）；`tree.test.ts` 加 4 例（共 11 例：資料視圖與選取同步、拖到空白處建鍵與型別不符被拒及版面檔、鍵改名含介面確認與刪鍵、常值）
- **執行中的顯示細節（S6d 定案 2026-11-10）**：
  - **綁定選單**（L1）：工具列下拉選單列出開著的圖中用到本檔的實例，寫成「圖檔 · 實例路徑」（兩張圖可能都有 `nav`）；根實例取自大圖文字的 `tree:`，SubTree 展開路徑沿 K5 `trees` 中 SubTree 節點的 `tree` 往下找。大圖雙擊 tree block 綁該實例；樹圖雙擊 SubTree 綁「目前的綁定 + `/SubTree 名稱`」（目前沒綁定則新分頁也不綁定）；從檔案總管開啟不綁定。分頁標題 `nav.tree.yaml — nav/approach`。綁定的實例不見了（圖關了、block 或 SubTree 改名）不自動改綁，選單標「（已不在圖中）」、不顯示執行資料，等使用者重選。綁定時畫布上的問題標記改用該圖 check 結果中本檔的部分（含載入時檢查），沒綁定照舊用自己的 `--tree`；Problems 面板照 S6b
  - **執行資料**（L2）：圖 session 收到 `LiveSample` 時轉給綁在該圖的樹分頁；在該圖的框中找 `trees[].block` 為根實例者，節點取 `path` 前綴為 SubTree 路徑者（如 `approach/`），去掉前綴後依實例名稱對應。子樹介面上接到父樹鍵的名稱在執行期沒有自己的 slot（`approach.target: "{goal}"` 只有 `goal`），C++ 的 `BtPlanSlot` / `TreeKeyStats` 加 `aliases`（指向同一 slot 的其他實例名稱），`stats_json` 輸出；編輯器不自己解析 remap。`TreeStats` 加 `files: [{path, sha256}]`（root 與所有 SubTree 檔），與本檔目前文字的 sha256 不同時顯示橫幅「執行中的是另一版樹檔」（含未存的改動），仍依名稱對應顯示。`key_slot` 也認得別名（圖檔 `taps: - { key: nav/approach/target }` 與 agent 的鍵 tap 可用子樹的寫法）
  - **顏色**（L3）：外框色依 `status`（值同 `fw::bt::Status`）：RUNNING 橘、SUCCESS 綠、FAILURE 紅、IDLE 灰、SKIPPED 淡藍虛線框；右上角小點為 `last_result` 的顏色（`last_tick == 0` 不畫）；`last_tick == snapshot_tick` 實色、其餘淡色；兩個視圖的卡片都套用；沒有執行資料時照原樣
  - **remap 行**（L4，靜態）：控制視圖 leaf / SubTree 卡片在參數之下每個埠一行：讀 `goal ← {goal}`、寫 `cmd → {cmd}`、常值 `speed = 0.5`；沒接的埠不列
  - **鍵表**（L5）：只在綁定且有執行資料時；控制視圖右側可收合，欄位為名稱、值（截短、游標移上去看全文）、寫入次數；列本檔的鍵（宣告 + 隱含），名稱為本檔的寫法；收合狀態存在 webview state
  - **資料視圖與面板的數字**（L6）：鍵節點多一行值（截短、`title` 全文）、寫入次數、stamp 距今多久；`has_value` 為 false 顯示「（無值）」，行程內型別無文字顯示「（行程內型別）」。兩個視圖的屬性面板選取節點時另列 tick 次數與速率（前後兩筆樣本）、success / failure / running / skipped、`missing_input` / `bad_status` / exceptions，leaf 另有平均與最大執行時間（`formatRate` / `formatNs`）；選取鍵時列值全文、型別、寫入次數、stamp
  - **收掉**（L7）：agent 斷線、框結束（`liveGone`）、綁定改變時顏色、鍵表、數字、橫幅全部收掉，不保留最後一筆
  - **tap**（L8）：大圖選取 tree block 時詳情面板有 trace 的 `record` / `publish`（`tap {pid, trace: <block>}`）；資料視圖選取鍵時面板有鍵的 `record` / `publish`（`tap {pid, key: "<block>/<slot 名稱>"}`，用 L2 對到的 slot 正式名稱）；狀態取自 `TapStats`（`nav` + `_trace`、`nav` + `_key/<名稱>`）；沿用 M6 S6b：先顯示要求的狀態直到統計相同、被拒的開關到框下次啟動前維持關閉並顯示原因、只改執行中的狀態不改檔。樹分頁經由該圖的 session 送出並共用其 `refused` 表（`GraphSession.tap` 的 `kind` 加 `trace` / `key`）；行程內型別交給 agent 拒絕並顯示原因，不先擋
  - **測試**（L9）：C++ `test_behavior.cpp`（`aliases`、`files`、別名的鍵 tap）；unit（實例列舉含 SubTree、依前綴與 aliases 對應、sha256 橫幅、remap 行）；整合（假 agent 推 `trees`：顏色、淡色、小點、鍵表與資料視圖的值、雙擊 SubTree 綁定、斷線收掉、大圖 trace 開關與鍵 tap 的指令）；`test_editor.sh` 真實執行放在 S6e 驗收
- **實作時補定（S6d，2026-11-10）**：
  - 檔案：`src/tree_live.ts`（圖文字的 tree block、實例列舉、統計 → 某實例的節點與鍵、tap 請求的對應、stamp 文字；不依賴 vscode，網頁與測試共用）；`GraphSession` 加 `treeInstances`、`treeProblems`、`tapsRefused`，`tap` 改為回傳結果、供樹分頁共用（impact：`GraphSession` HIGH，只加方法、`tap` 對外行為不變；`runCheck` HIGH 未改，另加 `runGraphCheckFiles`）；`TreeSession` 加綁定與執行資料，`TreeEditor` 轉發圖 session 的事件
  - C++：`BtPlanSlot::aliases`（`finish_plan` 依各 SubTree scope 的 `keys` 收集，去重）、`TreePlan::files`（root 檔，再依前序每個 SubTree 檔一次）；`TreeKeyStats::aliases`、`TreeStats::files`（`TreeFileStats`）由此而來；`Core::key_slot` 與載入時的 `key_tap_problem` 先比正式名稱再比別名
  - tap 的對象一律用統計中 `taps` 的寫法（`nav._trace`、`nav._key/<slot>`），兩個網頁的「已要求」與被拒清單都以它為鍵；送給 agent 的請求由 `tapRequest` 轉成 `{trace: nav}` / `{key: "nav/<slot>"}`
  - 綁定選單是工具列的 `<select>`，第一項為「Not bound to an instance」（沒有開著的圖用到本檔時為「No open graph runs this tree」）；選單、問題標記與執行資料在圖 session 檢查完、圖文字改變、圖關閉時重算；圖關閉時丟掉已收到的樣本
  - **與 L6 不同處（已確認 2026-11-11：維持框的時鐘讀數）**：鍵的 stamp 顯示為框的時鐘讀數（秒，三位小數），不是「距今多久」：框的時鐘可能是模擬時間，編輯器無從得知它的「現在」
  - 鍵的值寫在鍵節點下方的列距內（鍵節點高度固定，排版不變）；鍵表的收合狀態存在 webview 的 `getState` / `setState`
  - **K4 未做的部分在此補上**：圖 session 的 check 改用 `--stdin-files`，帶入本專案 `graphs/` 下所有開著的樹檔文字（存了沒存都帶）；任何樹檔文件改變時，同專案開著的圖重跑 check；check 期間樹檔又改了則丟棄這次結果（改變本身會再觸發一次）
  - 測試：C++ `test_bt_exec.cpp`（plan 的 `aliases`、`files`）、`test_behavior.cpp` 加 `subtree_keys_have_aliases`（統計的 `aliases` / `files`、以子樹寫法開鍵的 tap 與載入時檢查；macOS 沒有 ROS，`fw/int32` 無法 tap，只驗證找得到鍵）；`unit_tree.ts` 加 4 例（共 93 例）；`tree.test.ts` 加 2 例（共 13 例：從大圖綁定、顏色 / 淡色 / 小點、鍵表、面板數字、橫幅、分頁標題、雙擊 SubTree 綁定子實例、框結束收掉；大圖 trace 開關、資料視圖鍵的 tap 與被拒原因）。整合測試直接呼叫 `GraphSession.liveSample` / `keepLive` 並替換 `agent.request`，沒有經過真的 agent；真實執行在 S6e 以 `test_editor.sh` 驗收
- **大圖、palette、XML（S6e 定案 2026-11-10）**：
  - **大圖 palette 的 tree 組**（E1）：palette 多一組「tree」，列專案 `graphs/` 下所有 `*.tree.yaml`（子樹檔也列：任何樹檔都能當根，框架不猜），以 FileSystemWatcher 跟著新增與刪除，不等 manifest。拖入寫 `<名稱>: { tree: <相對 graphs/ 的路徑> }`，名稱預設為檔名去掉 `.tree.yaml`，重名時用 `freshName`
  - **tree block 的埠**（E2，K10）：`parseGraph`（impact CRITICAL）只加不改：選用參數 `trees: TreeInfo[] = []`，`kind` 多 `"tree"`，`type` 為樹檔路徑。輸入取自 `inputs`（`mode` 對應 trigger，`GraphPort.trigger` 加 `"wake"`）、資源取自 `resources`、輸出取自 `outputs` 再加內建 `status`（`fw/BtStatus`）；推不出的型別（空字串）為 `null`。樹檔不在 check 結果裡時照舊畫成沒有埠的 block，tree block 不標「manifest 沒有」。**Replace**：tree block 可以被換，樹檔也是候選（樹換樹、樹與 algorithm 互換），候選樹檔的埠以 `fw check --json --tree <檔>` 取得，比對規則同 §4.9；改檔只改那一行（`algorithm: X` ↔ `tree: Y`）
  - **tree block 的標題**（E3）：名稱旁有樹的圖示；執行中外框色為根的狀態（同樹分頁 L3 的顏色），RUNNING 時顯示 `RUNNING 3.2 s`（`root_running_ns`：框時鐘上的一段長度，不是距今多久）
  - **匯入 XML**（E4，K13）：命令 `fw: Import BehaviorTree.CPP XML...`：選 XML 檔 → QuickPick 選 `graphs/` 或其下的資料夾 → `fw bt import --json`。目標已存在時 C++ 的 `report_json` 加結構化欄位 `exist: [...]`（不比對錯誤文字），編輯器詢問「覆寫這 N 個檔？」再加 `--force` 重跑。成功時通知「匯入 N 個樹檔」附「開啟」按鈕；errors、warnings、dropped、需要 scaffold 的 leaf 寫到 Output 頻道「fw」
  - **匯出 XML**（E5，K13）：命令 `fw: Export as BehaviorTree.CPP XML`，在樹分頁標題列「…」與命令面板；存檔對話框預設同資料夾的 `<名稱>.xml`；文件有未存改動時比照匯出 launch 檔先要求存檔（`fw bt export` 讀磁碟）；成功時通知路徑，失敗時通知並把錯誤寫到 Output
  - **真實執行**（E6）：`test_editor.sh` 的 e2e 加一張含 tree block 的圖，真的 `fw launch`，樹分頁綁到實例，等到節點上色、鍵出現值，並經真的 agent 開 trace tap 與鍵 tap（S6d 只以替換的 `agent.request` 驗證）；BT leaf 用 `fw_sample_ros` 中可 tap 型別的鍵
  - **測試**（E7）：unit（`parseGraph` 的 tree 埠與 `status`、沒有結果時沒有埠、palette 的樹檔清單、含樹檔的 Replace 候選）；整合（palette 拖入 tree、tree block 的埠可接線、標題的狀態與 RUNNING 秒數、Replace 成樹、匯入含已存在時詢問覆寫、匯出；對話框以測試用的 hook 替換）；C++ `fw bt import --json` 的 `exist`
  - **實作時補定（S6e）**：
    - e2e 的樹用 `fw_sample_ros` 既有的 `pose_ok`（輸入 `PoseStamped`），不新增 BT leaf；資料來自 `pose_burst`（20 筆後 EOS）
    - 候選樹檔的埠型別推不出（`null`）時比照泛型埠略過不比，由 `fw check` 報告；讀不到的樹檔列為不相容並附 `fw check` 的原因。Replace 仍需要 manifest（沒有時照舊提示）
    - `addBlock` 寫入的 `type` 一律以 YAML 純量規則加引號（樹檔路徑含 `/`、`.`）
    - 匯入的專案：前景是 fw 分頁時用它的專案；否則取含 `package.xml` 的工作區資料夾（多個時讓使用者選），沒有時通知並結束。目標資料夾不存在時建立
    - 根的 `root` 是「目前」的狀態，一輪跑完就回到 IDLE；因此大圖 tree block 比照樹分頁 L3，名稱右側多一個小點標根的 `last_result`（尚未 tick 過不畫）
    - e2e 發現 T2 的缺口：停止 tick 的樹拿不到新快照。改為閒置時排只產生快照的工作項（見 T2），C++ 測試 `snapshots_of_idle_and_busy_trees`（EOS 後仍看到 3 輪；tick 中被要求時仍由該 tick 結束時產生），既有兩例改為「要求 → 等閒置 → 讀」
- **M8 收尾（2026-11-11）**：
  - 自行審查 container 的 behavior block 排程（`BehaviorRt`、`ask_snapshot`、`halt_running_trees`、restart），修兩處並行問題：(1) EOS：`eval_block` 確認 `running == 0` 後放開鎖才由 `begin_finish` 取得 block，空窗內 T2 的快照工作項（或一般 block 的 claim）可能拿走 block，與 EOS 的 halt 同時碰同一棵樹；改為放開鎖前就設 `finishing`，`ask_snapshot` 不在 `finishing` 且未 `ended` 時排工作項。(2) `restart_instance` 不持 `b.mu` 換掉 `bt->exec`，計時器執行緒、`claim` 的 `has_handlers`、`ask_snapshot` 持鎖或不持 block 讀它；改為只經 `set_exec` 在 `b.mu` 下替換（舊的在鎖外銷毀），`halt_running_trees` 與 `ask_snapshot` 在鎖內、確認沒人持有 block 後才讀 `exec`。執行器本身（`bt_exec`）只在持有 block 時被碰，統計只走 atomic，沒有發現問題
  - Z2 的 BT.CPP 實測（`tests/bt_cpp_load.cpp` + `tests/check_bt_cpp_interop.py`，測試 `bt_cpp_interop`，有 `behaviortree_cpp` 時才建；`docker/Dockerfile` 加 `ros-humble-behaviortree-cpp`，4.10.0）：fw 匯出的樹（含每種內建節點、SubTree remap、manifest 的 leaf 與 TreeNodesModel）BT.CPP 能建樹並 tick 到 SUCCESS；BT.CPP 4.10.0 `examples/` 的 XML（`tests/bt_cpp_examples/`，附 MIT LICENSE）14 份能匯入、再匯出、再被 BT.CPP 建樹，主樹結果與原檔相同；另 9 份依 Y1 拒絕，各驗證訊息。葉節點以替代實作（回 SUCCESS、埠不限型別）代替
  - **實測發現、待決**（已寫進 usage.md §12 與 api_guide 13.8）：(a) **已修（2026-11-11）**：BT.CPP 4.10 不接受 `<BehaviorTree>` / `<SubTree>` 的 ID 含 `/`（亦禁 `.`、`:` 等），W2 對子資料夾樹檔的 ID（`common/approach`）匯出後 BT.CPP 讀不進 → W2 改為 `/` 寫成 `__`（`common__approach`）。(b) **已修（2026-11-11）**：BT.CPP 在只有一棵樹時允許 `<BehaviorTree>` 不寫 ID，fw 匯入要求 ID，官方範例 4 份因此被拒 → W5
  - 文件：`api_guide.md` 新增第 13 章（行為樹，範例在 `fw-humble:0.1.0` 實際建置執行），原 13–16 章改為 14–17；usage.md §12 刪除「樹分頁尚未實作」、加 Groot2 註解未驗證與 (a)(b)；`editor/test/manual/README.md` 加「M8 S6：樹分頁」與 `23_tree` 圖
  - 驗證（審查修正之後）：macOS ctest 107/107、TSan 107/107、Linux fwdev 130/130（含 `bt_cpp_interop`）、`test_editor.sh` e2e 7/7、editor unit 100/100；基底映像與 `.vsix` 重建，`accept_base.sh` ACCEPTED；`fw-dev:humble` 以新的 Dockerfile 重建
  - 結案後（2026-11-11）：(1) 實際 devcontainer 中樹分頁全黑：`editor/.vscodeignore` 是允許清單，漏了 `dist/tree.js` / `dist/tree.css`（VS Code 測試從原始碼跑，所以沒抓到）；已補，`docker/build_base.sh` 另檢查每個 `dist/*.js|css` 都在 `.vsix` 內。(2) 樹分頁工具列的 error / warning 數改為按鈕，展開逐條清單（同大圖，不列 info、不顯示行號）；點一列選取並聚焦它指到的卡片（歸屬與卡片上的標記相同），資料視圖另選取它指到的鍵。(3) 實機偶發的點擊延遲與拖曳黑屏列入 §8「可能的 bug」P1、P2
  - 收尾時發現、不屬 M8 的既有問題（待決）：(c) **已修（2026-11-11）**：用舊標頭建置的 plugin（ABI 7）被載入時 segfault，不是被 ABI 檢查拒絕：`Registry::add(BlockDescriptor)` 的符號名稱不隨 ABI 變，跨版面的結構以值傳入，比對 tag 前就已是未定義行為。修法：ABI 錨點符號（§5 ABI）。原提案為把 fw 型別放進 `inline namespace abi_v<N>`，實作時改用錨點：效果相同（版本不符的庫在 dlopen 即失敗，其程式碼一行都不執行），但只動 `descriptor.hpp` / `registry.cpp` / `loader.cpp`，不必改 99 個檔的命名空間，也不影響使用者自行前向宣告 fw 型別。限制：已建好的 ABI 8 以前的 plugin 沒有錨點引用，仍會在這次升級時當一次；之後每次升 ABI 都受保護。回歸測試：`test_loader` `older_abi_library_rejected_at_load`（引用 `fw_abi_v7` 的 plugin：載入失敗、未註冊、訊息含「built against fw ABI 7」）；(d) **已修（2026-11-11）**：`fw_container` 內層行程在 SIGINT 停止時偶發 SIGABRT / SIGSEGV（`check_fw_container.py` 在負載下約 1/10，舊程式碼亦同；core：`malloc_consolidate` 於 `~DomainParticipantFactory`，rmw listener thread 仍在 `__rmw_wait`）。根因是 `BoxNode::close_remote` 清掉 `ins_` / `ros_ins_` 前沒先放掉 subscription：callback 抓著自己的 In、In 握著 subscription，兩者互相留住，連帶 rmw node 與 DDS participant 活到行程結束，exit 時才由 Fast DDS 的靜態解構刪除，與仍在跑的 listener thread 相撞；被留下的 subscription 也仍在收訊息（cleanup 後再 configure 會多一份）。修法：`close_remote` 先 `in->sub.reset()`（正在跑的 callback 由 executor 持有 subscription，跑完才放）。另查到 rclcpp Humble 的 `GraphListener`（Context 的 sub-context）以 `GuardCondition` 反握 Context，Context 本身永不 fini，故「自建 Context」無效、未採用；participant 跟著最後一個 rmw node 刪除，不需 Context fini。回歸測試：`test_ros_boxes` `receiver_lifecycle`（cleanup 後 topic 無訂閱者）、`test_ros_boundary` `external_topics_end_to_end`（shutdown 後外部 publisher 無訂閱者），舊程式兩者皆失敗；負載下 `fw_container` 200/200。另：驗證時 `fw_launch` 偶發只列出一個框（未查明根因），測試改為自己的 `XDG_RUNTIME_DIR` + `FW_AGENT_BIN`（同 `fw_supervise` 的教訓），並在 15 s 內重新 subscribe 到兩個框都出現；`fw_job` 偶發卡住為 main 上既有的 EOS 競態，修法見 §4.3 job 的跨框起跑
- **步驟**：S6a C++（K4、K5、K9 的 manifest）→ S6b 樹分頁與控制視圖（K1、K7）→ S6c 資料視圖（K8）→ S6d 執行中的顯示與 tap（K2、K3、K11、K12）→ S6e 大圖、palette、XML（K9、K10、K13）
- **新增節點寫明名稱**（K6）：從 palette 新增的節點寫 `name: <種類>`，已被占用時取最小的未用編號（`MoveTo_2`、`MoveTo_3`…），之後不重新編號（同大圖寫入 `not_1`）；可雙擊改名。名稱若隱含，在前面插入同種類節點會讓後面的節點靜默改名，使 `taps:`、版面檔、統計對應與 XML 的 `name` 指錯節點。不用 UUID：名稱用在統計、log、tap topic 與 XML，須可讀；寫明的名稱已唯一（載入時檢查）且不隨位置改變。手寫樹檔省略 `name:` 時照舊依前序自動編號

## 範例：ORB-SLAM3 的 Tracking

前提：Atlas 是 COW 型別（`FW_COW_TYPE`）、資源設為 `versioned`。改寫 Atlas 的評估與步驟見附錄 E。

原版 `Tracking::Track()`（`src/Tracking.cc:1794` 起）以 `mState` 在 NOT_INITIALIZED / OK / RECENTLY_LOST / LOST 之間切換，整段持有 `mMutexMapUpdate`。stereo-inertial 模式下，RECENTLY_LOST 不做重新定位，只用 `PredictStateIMU()` 推估再試 `TrackLocalMap()`，最多 5 秒；LOST 時地圖少於 10 個 keyframe 就重置目前的地圖，否則在 Atlas 開新地圖。

```text
Sequence (root)                                      ← tick once per matched frame + preint pair
├─ Fallback
│  ├─ Inverter ─ Condition NeedsMapRestart           ← imu_bad, stamp going backwards, gap > 1 s
│  └─ Action    RestartMap                           ← writes atlas: reset the active map or create a new one
└─ Switch4 (variable: {track_state}; 5th child = default)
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
   ├─ LOST → Action RestartMap
   └─ default → AlwaysFailure                       ← unreachable: all four states listed
```

- **對外介面**：sync 組 `frame` + `preint`；latest 的 `vocab`、`cam`、`lm_done`、`imu_bad`；資源 `atlas`（versioned）。輸出 `pose`、`state`、`new_kf`。和教學的 `Tracking` block 埠相同，大圖上可直接替換
- **內部鍵**：`track_state`（`FW_ENUM`，初值 NOT_INITIALIZED）、`last_frame`、`velocity`、`lost_since`、`ref_kf`；`current`（這一幀的位姿與配對）以 `fw::InOut` 在 `TrackWithMotionModel` → `TrackLocalMap` → `FinishFrame` 之間傳遞，不複製
- **用到的規則**：每個 tick 固定一個 Atlas 版本，`TrackWithMotionModel` 找到的 map point 到 `TrackLocalMap` 時一定還在；`StereoInitialization`、`RestartMap` 直接寫 Atlas，同一個 tick 後面的 leaf 看得到；`LostFor` 比較 `frame` 的 stamp 與 `lost_since`
- **效果**：「先試 motion model，不行再試 reference keyframe，再不行就判定遺失」成為看得見的 Fallback；每個 leaf 有自己的統計與 tap；之後加 localization-only 模式只要多一個 latest 輸入和一個 `IfThenElse` 分支
- **限制**：`Track()` 本質上是跨幀的狀態機，BT 擅長的是同一幀內依序嘗試、失敗就退回。狀態轉移仍由 leaf 寫 `track_state`（如 `MarkLost`），`Switch` 只讓分派看得見
- 同樣適合改成行為樹的還有 LocalMapping 的 IMU 初始化階段（約 2 s、5 s、15 s 的三次 visual-inertial BA）與 LoopClosing 的分支（同一張地圖的迴路 / 不同地圖的合併）。ORB 抽取、雙目匹配、預積分、local BA、`map_export` 是連續的資料流，留在大圖
