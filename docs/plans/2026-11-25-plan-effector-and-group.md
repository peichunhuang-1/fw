# 設計草稿：effector 與控制迴圈 group

> 狀態：2026-11-25，branch `feat/effector`。第一期（effector 核心）、第二期（group、sampler 核心）已實作，規則寫回 [§4.7](framework/04-07-drivers.md#effector致動器2026-11-25)、[§4.3](framework/04-03-execution.md#控制迴圈-group-與-sampler2026-11-25)；第三期（介面）已實作，只剩 `fw/docs/tours/` 的截圖未重做。
> **2026-11-26：effector 與 sampler 由 device 與致動者取代**，見 [2026-11-26-plan-device.md](2026-11-26-plan-device.md)；本文的 effector / sampler 部分僅供參考，group 的規則見 §4.3。
> 緣由：§6 末的 TODO「effector（致動器）」。討論後的方向：effector 只有輸入、偏向 algorithm；回授由 driver 送出；共用硬體連線用資源；回授 → 計算 → 控制 → 致動依序執行、固定頻率，以 group 表達。

## 0. 分期

| 期 | 內容 | 依賴 |
|---|---|---|
| 一 | effector 型別：只有輸入、`SAFE_STOP`、watchdog、緊急停止、重播 / job 不驅動、編輯器與 manifest 的 kind（**已實作**） | 無 |
| 二 | group 與 sampler：同框的一串 block 依序、固定頻率執行，抖動警示（**已實作**） | 一（effector 是 group 的終點，但 group 不限於 effector） |
| 三 | 介面：編輯器可新增 effector、sampler、group（比照 New block 的問答），畫面與 details 面板（**已實作**；tours 截圖未重做） | 一、二的核心驗證完 |

2026-11-25 決定：兩期一起設計完再動工，確定 effector 不必為 group 改介面。

## 1. effector（第一期）

### 1.1 與一般 algorithm 的差別

只有輸入、加 `ON_DEACTIVATE` 的 algorithm 已經是 sink。effector 另立型別，是為了讓框架**保證**以下幾件事，而不是靠使用者記得寫：

1. 一定有安全停止（`SAFE_STOP` 必填），框架在所有「不再有正常命令」的時點呼叫它
2. 命令中斷時自動停止（watchdog）
3. 緊急停止的輸入
4. 重播與 job 時預設不碰硬體
5. 編輯器、manifest、`fw check` 看得出哪些 block 會動到實體

### 1.2 註冊

```cpp
class Wheels {
public:
    void on_cmd(const geometry_msgs::msg::Twist& cmd, fw::Write<SerialBus> bus);  // 送給馬達
    bool on_estop(const std_msgs::msg::Bool& e);                                  // true：緊急停止
    void safe_stop(fw::StopReason why, fw::Write<SerialBus> bus);                 // 送零速度、煞車
};
FW_REGISTER_EFFECTOR_CLASS(Wheels,
    RESOURCES(("bus", SerialBus, write)),
    ON(("cmd", geometry_msgs::msg::Twist, trigger), &Wheels::on_cmd, USES("bus")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &Wheels::on_estop),
    SAFE_STOP(&Wheels::safe_stop, USES("bus")),
    WATCHDOG("cmd", 200ms));
```

- 只有類別形式（硬體 handle 是狀態）；沒有函式形式的 `FW_REGISTER_EFFECTOR`
- 實作時修正（2026-11-25）：`ON` 在子句裡宣告自己的埠，`INPUTS` 只放 latest（與 algorithm 的多處理函式形式相同）；參數照 algorithm，以 FW_PARAMS 型別的 latest 輸入加 `USES`，不用 driver 的 `PARAMS`；只有一個命令處理函式時也可用 `INPUTS` 加 `operator()`
- **編譯期錯誤**：`OUTPUTS`、`EMITS`、`CALLS`、`SERVES`、`PERIOD` / `ON_PERIOD`、`ON_SYNC`；沒有 `SAFE_STOP`
- 可用：`INPUTS`、`ON`、`RESOURCES`（共用硬體連線，見 1.6）、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP`、`OPTIONS(THREADS(n))`
- `BlockKind::effector`；處理函式在框的 worker 上執行，排程、佇列、統計與 algorithm 相同。ABI 升到 11

### 1.3 `SAFE_STOP`

`void safe_stop(fw::StopReason why, ...)`，`StopReason` 為 `deactivate`、`error`、`watchdog`、`emergency`、`eos`。框架在以下時點呼叫，每次「從正常轉為停止」只呼叫一次：

| 時點 | 之後 |
|---|---|
| deactivate（排空後、`ON_DEACTIVATE` 前） | 照常 deactivate |
| 處理函式拋出例外（`on_error` 處理之前） | 依 `on_error`；`restart` 後恢復正常 |
| watchdog 逾時 | degraded；下一筆命令到時恢復 ok 並照常呼叫 |
| 緊急停止 | error，**鎖住**：之後的命令不呼叫，直到重新 activate（2026-11-25 定案） |
| 輸入全部 EOS | 結束（effector 沒有 `ON_EOS`） |

- `SAFE_STOP` 本身拋例外：記錄 error、block 的健康來源 `actuator` 轉入 error（安全停止失敗不能靜默；之後依 `on_error`）
- 實作時補定（2026-11-25）：
  - `SAFE_STOP` 可能在第一筆命令前被呼叫，USES 的 latest 輸入必須是 `fw::Optional`（編譯期檢查，同 `ON_HALTED`）
  - `on_error: restart` 重建實例前，以舊實例呼叫 `SAFE_STOP(error)`；restart 不解除緊急停止的鎖
  - 待執行的 `SAFE_STOP` 不等 restart 的 backoff
  - `ON_EMERGENCY` 本身拋例外視同命令處理函式拋例外：`SAFE_STOP(error)`，不鎖住
  - 緊急停止時即使已因 watchdog 停止，仍呼叫一次 `SAFE_STOP(emergency)`（可能要上煞車）；已鎖住時不再呼叫
- 與命令處理函式互斥（同一實例的處理函式本來就依序），所以 `SAFE_STOP` 不會與 `on_cmd` 同時寫硬體
- 行程當掉時框架無法呼叫：文件寫明硬體端仍要有自己的逾時（馬達驅動器的 watchdog）

### 1.4 watchdog

- `WATCHDOG(port, d)`：該埠超過 `d` 沒有新資料即 `SAFE_STOP(watchdog)`；圖上可覆寫 `watchdog: { cmd: 100ms }`，`0` 關閉
- 從 activate 起算；第一筆命令到之前不算逾時（不然啟動就 degraded）
- 時間用 ROS 時鐘，與 `input_timeout` 同（§4.3 時鐘原則：與資料語意有關）。真實硬體配 Gazebo 的模擬時間時也成立

### 1.5 緊急停止

- `ON_EMERGENCY(port, fn)`：`fn` 回傳 `true` 即 `SAFE_STOP(emergency)` 並鎖住（1.3）
- 優先：緊急停止的工作排在該 block 其他待處理的命令之前；已在執行中的命令處理函式不中斷（無法安全中斷），做完即處理
- 緊急停止的埠不受 watchdog 管

### 1.6 共用硬體連線

回授的 driver 與 effector 共用一條 serial / CAN 時，連線是資源（§4.4 `fw::Shared<T>`），兩者各以 `USES` 取用；不另立機制。第二期的 group 讓這種「讀回授 → 算 → 寫命令」好寫。

### 1.7 重播與 job 時不驅動

- （2026-11-25 定案）圖上有 mcap driver，或 `mode: job` 時，effector 的命令處理函式不呼叫，只計數（統計 `suppressed`），載入時提示一次；`SAFE_STOP` 也不呼叫
- 圖上 `actuate: true` 明確打開（例如重播時想讓實體跟著動）
- 不以 `use_sim_time` 判斷：Gazebo 下要驅動模擬的硬體

### 1.8 其他

- manifest 的 kind `effector`；編輯器的 kind 顏色（`fb84486` 的色條）；details 面板列出 watchdog、緊急停止埠
- `fw check`：effector 在環上不可能（沒有輸出）；同一個 effector 不可有兩個實例綁同一個硬體 → 不檢查（框架不知道硬體），文件說明
- 統計：`safe_stops`（依 reason）、`suppressed`、`watchdog_trips`

## 2. group（第二期）

### 2.1 想解決的問題

控制迴圈：讀回授 → 計算 → 控制 → 致動，要求每個週期依序跑完、週期固定。現在各 block 的工作分派到 worker pool、經佇列，順序與延遲不保證，抖動也看不到。

### 2.2 圖描述檔

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [encoder, pid, motor]
    jitter_warn: 10%     # 選填，預設 10%：起始延遲超過週期的這個比例即警示
    rt_priority: 80      # 選填：SCHED_FIFO 優先權
    cpu: 3               # 選填：綁定的 CPU
```

### 2.3 時鐘：group 擁有計時器（2026-11-25 定案）

- 每個 group 一條執行緒（計入框的執行緒預算），每週期依拓撲順序在這條執行緒上跑完成員，不經 worker pool 與佇列
- 週期的起點是 **sampler**：新的 block 種類，每次被呼叫取一筆、`emit` 後返回，不自己跑迴圈：

  ```cpp
  void encoder(fw::SampleContext& ctx) {        // 每週期一次
      ctx.emit("joints", bus->read_joints(), ctx.now());
  }
  FW_REGISTER_SAMPLER(encoder, RESOURCES(("bus", SerialBus)), OUTPUTS(("joints", JointState)), PERIOD(2ms));
  ```
  - 也可以是類別（`FW_REGISTER_SAMPLER_CLASS`，`ON_SAMPLE`），可有 `PARAMS`、`RESOURCES`、生命週期回呼
  - **group 內外都是正式用法**（2026-11-25 定案）。同一個註冊、同一個名稱，放在哪裡決定怎麼跑：
    - group 內：由 group 每週期呼叫，下游在同一週期內依序直接執行；`PERIOD` 與圖上的 `period` 不用
    - group 外：框架給它一條執行緒，依週期呼叫，下游照一般方式經 worker pool 分派，行為等同週期性的 driver。週期取圖上的 `period`，沒寫時取註冊的 `PERIOD`；兩者都沒有即載入錯誤
    - 從單獨測試搬進 group 不必改程式

    ```yaml
    blocks:
      enc:  { sampler: encoder }               # group 外，每 2ms（註冊的 PERIOD）
      enc2: { sampler: encoder, period: 5ms }  # group 外，圖上改週期
    groups:
      arm_loop: { period: 1ms, blocks: [enc3, pid, motor] }
    ```
  - group 外的週期用 ROS 時鐘，落後超過一個週期時跳過，與 group 內相同；抖動量測與警示只在 group 內做
  - 實作時補定（2026-11-25）：group 外的執行緒，實作上是只有它一個成員的 group（同一套迴圈，不量測抖動）；sampler 的輸入只有 latest，參數同 algorithm 以 FW_PARAMS 型別的 latest 輸入加 `USES`；group 內任一 sampler `eos()` 時整個 group 停止、其他 sampler 一起結束；deactivate 時成員還沒處理的 trigger 資料丟棄
  - **既有的 driver 不變**（2026-11-25 定案）：API、行為、`DriverContext` 都不動，也不與 `SampleContext` 抽共同基底。driver 不能放進 group（它自己跑迴圈，group 無法每週期呼叫一次）。讀取本身會阻塞等事件、沒有固定週期的來源（相機、LiDAR、讀檔）維持用 driver
  - 資料有限的 sampler（模擬、讀檔）呼叫 `ctx.eos()`：group 停止，成員依一般 EOS 規則結束
- 週期用 ROS 時鐘（同 `PERIOD`）；落後超過一個週期時跳過錯過的週期（同 `PERIOD` 不加 `catchup`），計入 `overruns`

### 2.4 成員與連線

- 成員在同一框，各屬一個 group；跨框載入錯誤（DDS 無法保證固定頻率）
- 成員之間的 `trigger` 連線**直接呼叫**：上游 `emit` 時下游在同一週期內、依拓撲順序執行；某成員這週期沒有收到任何 trigger 輸入就不呼叫
- 成員的 `trigger` 輸入只能來自同 group 的成員；`latest` 輸入可來自任何地方（如目標點、參數）
  - 2026-11-25 補定（寫範例時發現）：effector 的緊急停止埠除外。緊急停止多半來自 group 外（ROS topic、別的框），而且要立即處理：它的資料不等下一個週期，在送達的執行緒上就認領執行（與該 effector 其他處理函式仍互斥）
- 成員的輸出可接到 group 外（tap、記錄、ROS 輸出），照一般方式分派，不影響週期
- 成員不可有 `CALLS` / `SERVES`、`ON_SYNC`、`PERIOD` / `ON_PERIOD`（載入錯誤；它們各有自己的時序）
- 成員是 effector 時，watchdog 仍有效（sampler 停了或成員拋例外而命令斷掉時仍會停）

### 2.5 資源鎖（2026-11-25 定案）

成員照常取鎖，取不到就在 group 執行緒上**等**，等待時間算進這週期的執行時間，由抖動警示呈現。資源只有同 group 成員使用時不會競爭（同一條執行緒依序）。

### 2.6 例外（2026-11-25 定案）

成員拋例外：這週期之後的成員不跑，group 內的 effector 立即 `SAFE_STOP(error)`；該成員之後依自己的 `on_error`（`restart` 後下個週期恢復；`stop_box` 整框停止）。effector 自己拋例外同 1.3。

### 2.7 抖動與超時警示

每週期量測：

- 起始延遲：實際開始與排定時間之差。超過 `jitter_warn × period` 即警示
- 執行時間：整串跑完的時間。超過 `period` 即警示（`overruns`）

警示記錄於日誌、計入統計、編輯器標示在 group 上；同一種警示每秒最多一則。不改變健康狀態（比照阻塞偵測，§4.3）。模擬時間下不做抖動量測（`lossless` 時時鐘會凍結，延遲沒有意義）。

### 2.8 即時排程（2026-11-25 定案：可選）

`rt_priority`（SCHED_FIFO）、`cpu`（綁定）只套用到 group 的執行緒。沒有權限（`CAP_SYS_NICE` / rtprio limit）時警示一次，以一般排程繼續。

### 2.9 生命週期

- activate：成員都 activate 後才開始計時
- deactivate：先停 group 的計時器、等進行中的週期跑完，再呼叫 effector 的 `SAFE_STOP(deactivate)`，然後照一般排空與 `ON_DEACTIVATE`
- 編輯器把 group 畫成一個框住成員的外框，標出週期與最近的抖動

### 2.10 不做

- group 之間的同步（兩個 group 同相位）
- 硬體中斷驅動的週期（EtherCAT 同步信號）：之後可讓 sampler 自己阻塞等硬體信號，group 改成「不睡、直接呼叫下一次」，不在本期

## 3. 介面（第三期，核心驗證完之後）

原則：新東西都能在編輯器裡新增，不必手寫 C++ 或 YAML，比照既有的 New block 問答（`fw/editor/src/new_block.ts` 的 `askNewBlock`：問答 → `fw scaffold` 參數 → 產生檔案，同一組答案得到同一個檔案）。

### 3.1 `fw scaffold`

- `--kind effector`：`--input <port>=<type>:<role>`（只有 trigger / latest）、`--emergency <port>=<type>`、`--watchdog <port>=<duration>`、`--resource`、PARAMS；產生 `FW_REGISTER_EFFECTOR_CLASS` 的骨架，含空的 `safe_stop` 與註解（「送零速度、煞車」）。不接受 `--output`、`--period`
- `--kind sampler`：`--output`、`--resource`、PARAMS、`--period`（產生 `PERIOD`）、`--class`；產生 `FW_REGISTER_SAMPLER(_CLASS)` 的骨架
- 放在 `effectors/`（2026-11-25 第一期定：`fw_add_blocks()` 收集 `effectors/`，比照每種 block 一個資料夾）；sampler 在第二期同樣加 `samplers/`

### 3.2 New block 的問答

- `GraphKind` 加 `effector`、`sampler`
- effector：Add an input（只問 trigger / latest）、Add an emergency input、Add a resource、Add parameters；有 trigger 輸入時問「多久沒有命令就停（empty: 不設 watchdog）」，用 `periodProblem` 同一套規則。沒有 Add an output
- sampler：Add an output、Add a resource、Add parameters；問預設週期（`PERIOD`，group 外使用；empty: 不設，圖上要寫 `period` 或放進 group）
- 與既有的 `askNewBlock` 同一套 `Asker`，單元測試比照 `new_block` 的測試，以同樣的答案檢查 `fw scaffold` 參數

### 3.3 group

- 新增：在畫布上選取幾個 node → 右鍵「New group…」→ 問名稱、週期（`periodProblem`）、`jitter_warn`（empty: 10%）、選填的 `rt_priority`、`cpu` → 寫入圖描述檔的 `groups:`（經 `graph_edits`，與其他圖的修改一樣進未儲存變更）
- 載入時的錯誤（跨框、成員有 `CALLS` / `PERIOD`、trigger 來自 group 外）在選取時就檢查並說明，不讓使用者寫進去才由 `fw check` 擋
- 編輯：把 node 拖進 / 拖出外框即加入 / 移出；details 面板可改週期等設定；刪除 group 不刪成員
- 畫面：外框框住成員（ELK 的 auto layout 把成員放在一起，`f91edb6`），標出週期；執行中標出最近的抖動、`overruns`，有警示時外框變色

### 3.4 其他

- kind 顏色：effector、sampler 各一色（`fb84486` 的色條）
- details 面板：effector 列出 watchdog、緊急停止埠、`actuate`、是否鎖住；執行中顯示 `safe_stops`（依原因）、`suppressed`
- 教學：`fw/docs/` 的概念頁與 example 加一節（中英文版都要），截圖由 `fw/docs/tours/` 重做
  - 2026-11-25 實作：概念頁 `concepts/effector.md`、`concepts/control-loop.md`（中英文），參考頁的圖檔鍵、巨集、`fw scaffold` 與編輯器操作；example 未加一節，tours 截圖未重做
  - group 的建立在工具列也有 `New group` 按鈕（選取 block 後才可按），右鍵選單同；畫布上的外框畫在 box 框內、block 之下，只有標題接收滑鼠
- 驗證：editor 單元測試、VS Code suite、`test_editor.sh --all`；手動項目補進 `fw/editor/test/manual/README.md`
