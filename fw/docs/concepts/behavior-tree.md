[fw 教學](../README.md) › 概念

# 行為樹

任務層級的流程，例如先檢查條件、失敗時改做另一件事、執行到一半可以中止、逾時與重試，若以一般的 block 與連線表達，將迅速變得難以維護。fw 以**行為樹**處理這類流程：流程寫在一個樹檔中，樹的葉節點是一小段 C++，整棵樹在圖上是一個 block，稱為 behavior block。節點的語意比照 BehaviorTree.CPP 4.11（以下稱 BT.CPP），熟悉它的讀者可以直接沿用既有的知識。

## 任務的樹

`ekf_nav` 的任務是：電量足夠時沿四個路徑點巡邏，電量不足時返回充電。樹分成三個檔案，根樹引用另外兩棵子樹：

**`graphs/trees/mission.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
  battery: { type: fw/float64, mode: latest, init: 100 }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
  charging: { type: fw/bool }
root:
  Fallback:
    children:
      - ReactiveSequence:
          children:
            - battery_ok: { level: "{battery}", min: 20 }
            - SubTree: { tree: trees/patrol.tree.yaml, name: patrol, pose: "{pose}", cmd: "{cmd}" }
      - SubTree: { tree: trees/dock.tree.yaml, name: dock, level: "{battery}", charging: "{charging}" }
```

**`graphs/trees/patrol.tree.yaml`**

```yaml
version: 1
inputs:
  pose: { type: geometry_msgs/msg/PoseWithCovarianceStamped }
outputs:
  cmd: { type: geometry_msgs/msg/Twist }
blackboard:
  wp: { type: fw/int32, init: 0 }
root:
  Sequence:
    children:
      - next_goal: { index: "{wp}", goal: "{goal}" }
      - RetryUntilSuccessful:
          num_attempts: 3
          child:
            Timeout:
              duration: 40s
              child: { GoTo: { pose: "{pose}", goal: "{goal}", cmd: "{cmd}" } }
```

**`graphs/trees/dock.tree.yaml`**

```yaml
version: 1
inputs:
  level: { type: fw/float64 }
outputs:
  charging: { type: fw/bool }
root:
  Sequence:
    children:
      - Sleep: { duration: 1s }
      - Charge: { level: "{level}", charging: "{charging}" }
```

樹檔的 `inputs` 與 `outputs` 是這棵樹的對外介面，在圖上成為 behavior block 的埠：

```yaml
boxes:
  mission:
    blocks:
      bat:     { algorithm: Battery }
      mission: { tree: trees/mission.tree.yaml }     # relative to graphs/
edges:
  - ekf.pose         -> mission.pose
  - bat.level        -> mission.battery
  - mission.charging -> bat.charging
  - mission.cmd      -> ros.cmd
```

樹的執行以 **tick** 為單位。`pose` 是 `trigger` 輸入，每收到一筆位姿就從根節點 tick 一次；`battery` 是 `latest`，只更新數值而不引發 tick。根節點的 `Fallback` 先嘗試巡邏：`ReactiveSequence` 在每個 tick 重新檢查 `battery_ok`，電量低於 20 時它失敗，進行中的巡邏被中止（`GoTo` 收到 halted，送出零速度），`Fallback` 轉而執行充電的子樹，直到電量回到 95 以上。

## BT algorithm

樹的葉節點稱為 BT algorithm。它與一般的 algorithm 是不同的兩種 block：以另一組巨集註冊，只能放在樹檔中，由樹的 tick 而非資料觸發，並回傳 `fw::bt::Status`。將其中一種用於另一種的位置是載入錯誤。

BT algorithm 有三種，對應 BT.CPP 的三種節點：

| BT.CPP | 註冊巨集 | 呼叫時機 | 可回傳 |
|---|---|---|---|
| `ConditionNode` | `FW_REGISTER_BT_CONDITION(fn, ...)` | 每次被 tick | SUCCESS、FAILURE |
| `SyncActionNode` | `FW_REGISTER_BT_ACTION(fn, ...)` | 每次被 tick | SUCCESS、FAILURE |
| `StatefulActionNode` | `FW_REGISTER_BT_ACTION_CLASS(Cls, ..., ON_START, ON_RUNNING, ON_HALTED)` | 見下 | SUCCESS、FAILURE、RUNNING |

前兩種另有 `_CLASS` 的版本，以 `ON_TICK(&Cls::fn)` 指定處理函式。`ekf_nav` 的葉節點涵蓋了這三種：

**`algorithms/battery_ok/`、`next_goal/`、`GoTo/` 下的同名 `.cpp`**（節錄）

```cpp
fw::bt::Status battery_ok(const double& level, const double& min) {
    return level >= min ? fw::bt::Status::SUCCESS : fw::bt::Status::FAILURE;
}

// The next waypoint of a square patrol
fw::bt::Status next_goal(fw::InOut<int>& index, ekf_nav::Goal& goal) {
    if (!index.has_value()) index.emplace(0);
    static const double wp[4][2] = {{10, 0}, {0, 10}, {-10, 0}, {0, -10}};
    *index = (*index + 1) % 4;
    goal = ekf_nav::Goal{wp[*index][0], wp[*index][1]};
    return fw::bt::Status::SUCCESS;
}

struct GoTo {
    fw::bt::Status start(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, Twist& cmd);
    fw::bt::Status running(const PoseWithCovarianceStamped& pose, const ekf_nav::Goal& goal, fw::Optional<Twist>& cmd);
    void halted(fw::Optional<Twist>& cmd) { cmd = Twist{}; }
};

FW_REGISTER_BT_CONDITION(battery_ok, INPUTS(("level", double, latest), ("min", double, latest)));
FW_REGISTER_BT_ACTION(next_goal, INPUTS(("index", int, inout)), OUTPUTS(("goal", ekf_nav::Goal)));
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", PoseWithCovarianceStamped, latest), ("goal", ekf_nav::Goal, latest)),
    OUTPUTS(("cmd", Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, EMITS("cmd")));
```

`StatefulAction` 的三個處理函式分別在不同的時機呼叫：節點由 IDLE 被 tick 時呼叫 `ON_START`；處於 RUNNING 而再次被 tick 時呼叫 `ON_RUNNING`；處於 RUNNING 而被中止時呼叫 `ON_HALTED`。三者都必須宣告。

BT algorithm 的規定如下：

- 輸入一律為 `latest` 或 `inout`。它不由資料觸發，所以不能宣告 `trigger` 或 `sync`，也不能使用 `ON`、`ON_SYNC`、`PERIOD`、`ON_EOS`、`CALLS`、`SERVES` 等子句。可以使用 `RESOURCES`、`OPTIONS(THREADS(n))` 與四個生命週期回呼。
- Condition 沒有輸出，不能寫入資源，也不能有 `inout` 埠；需要寫入時註冊為 Action。
- `ON_HALTED` 回傳 `void`。不論輸入有沒有值它都會被呼叫，所以它 `USES` 的輸入要宣告為 `fw::Optional`。
- 埠的名稱不可為 `name`、`child`、`children`，這是樹檔的保留字。
- 回傳不被允許的狀態（例如 Condition 回傳 RUNNING）視為 FAILURE，並計入 `bad_status`。
- 樹中每個葉節點是一個獨立的物件；同一個 class 出現兩次即為兩個物件。

## 鍵與埠

樹內的資料存放在**鍵**上，鍵相當於 BT.CPP 的 blackboard 項目，只保存最新的值。樹檔中葉節點的每個埠接到一個鍵，或填入一個常值：字串恰為 `"{名稱}"` 時表示接到鍵，其餘都是常值，載入時依埠的型別轉換。上例的 `min: 20` 是常值，`level: "{battery}"` 接到鍵 `battery`。

鍵的來源有三種：樹的 `inputs` 與 `outputs`（名稱即鍵名）、`blackboard:` 中宣告的內部鍵，以及第一個寫入它的埠隱含建立的鍵（如 `patrol` 中的 `goal`）。使用同一個鍵的埠必須是同一個型別。樹的 `inputs` 在樹內是唯讀的。

葉節點的參數形式決定鍵沒有值時的行為：

| 參數 | 鍵沒有值時 |
|---|---|
| `const T&`、`Msg<T>` | 不呼叫該節點，直接判定 FAILURE，計入 `missing_input` |
| `fw::Optional<const T&>`、`fw::Optional<Msg<T>>` | 照常呼叫，由節點判斷 |
| `T&`（輸出） | 返回時必定寫入鍵，不論回傳的狀態 |
| `fw::Optional<T>&`（輸出） | 未賦值時不寫入，也不送出 |
| `fw::InOut<T>&` | 照常呼叫，`has_value()` 為 `false` |

`fw::InOut<T>` 對應 BT.CPP 的雙向埠，讀取並改寫同一個鍵。在 `INPUTS` 中以 `inout` 宣告，提供 `has_value()`、`*`、`->`、`emplace()` 與 `reset()`；返回時有值就寫回鍵，被 `reset()` 過則清除鍵。只有 BT algorithm 可以使用它。

葉節點拋出例外時判定為 FAILURE，不寫入任何鍵，block 轉為 degraded。

能直接寫成常值的型別有 `fw/bool`、整數與浮點數、`fw/string`、`FW_PARAMS` 結構（寫成 YAML 的 map），以及以 `FW_ENUM` 宣告的列舉（寫名稱）：

```cpp
namespace learn { enum class Mode { AUTO, MANUAL }; }
FW_ENUM(learn::Mode, "learn/Mode", AUTO, MANUAL)
```

`FW_ENUM` 同時註冊型別 ID，必須寫在全域範圍，只接受 `enum class`。列舉常與 `Switch2`–`Switch6` 搭配，依鍵的值選擇分支。

## 樹檔

樹檔放在 `graphs/` 之下，檔名以 `.tree.yaml` 結尾，慣例放在 `graphs/trees/`。

| 鍵 | 意義 |
|---|---|
| `version` | 固定為 `1` |
| `inputs.<名稱>` | 對外的輸入。`type`、`mode`（預設 `latest`）、`queue`（`trigger` 與 `wake` 必填）、`init`（限 `latest`） |
| `outputs.<名稱>` | 對外的輸出。`type`。節點寫入這個鍵時送出 |
| `resources.<名稱>` | 資源埠。`type`。圖上依[共享資源](resources.md)的方式接線 |
| `blackboard.<名稱>` | 內部鍵。`type`、`init` |
| `tick` | `{ period: 100ms }`，定時 tick |
| `sync` | 有 `sync` 輸入時必填：`{ slop: 20ms }` 或 `{ exact: true }` |
| `root` | 根節點 |

輸入的 `mode` 決定資料到達時是否 tick：

| mode | 資料到達時 |
|---|---|
| `latest` | 只更新鍵 |
| `trigger` | 更新鍵並 tick 一次；每筆一次，不合併 |
| `sync` | 配對成功時更新整組的鍵並 tick 一次 |
| `wake` | 同 `trigger`，但不計入環的規則與資料結束的判定。用於接收回饋，例如動作的結果 |

根樹至少要有一個 tick 的來源：`trigger`、`sync` 或 `wake` 輸入，或 `tick: period`。高頻的 `trigger` 會使樹以同樣的頻率 tick；`ekf_nav` 的樹每秒 tick 50 次，由於葉節點的運算量都很小，並不構成問題。fw 沒有 BT.CPP 的 `tickWhileRunning` 輪詢：根節點停在 RUNNING 而沒有新的資料進來時，樹不會前進。判斷動作是否完成所需的資料應接成 `trigger` 或 `wake`；需要逾時則以 `Timeout` 包覆。

節點寫成 `{ 種類: { ... } }`。Control 節點的子節點放在 `children:`，Decorator 的子節點放在 `child:`，葉節點的埠與內建節點的參數直接寫在同一層。每個節點可以用 `name:` 指定樹內唯一的名稱；未指定時依前序自動命名（`GoTo`、`GoTo_2`），統計與 tap 都使用這個名稱。

內建的節點如下，語意與 BT.CPP 4.11 相同：

| 類別 | 節點 |
|---|---|
| Control | `Sequence`、`SequenceWithMemory`、`ReactiveSequence`、`AsyncSequence`、`Fallback`、`ReactiveFallback`、`AsyncFallback`、`Parallel`（`success_count`、`failure_count`）、`ParallelAll`（`max_failures`）、`IfThenElse`、`WhileDoElse`、`Switch2`–`Switch6`（`variable`、`case_1`…） |
| Decorator | `Inverter`、`ForceSuccess`、`ForceFailure`、`Repeat`（`num_cycles`）、`RetryUntilSuccessful`（`num_attempts`）、`KeepRunningUntilFailure`、`Timeout`（`duration`）、`Delay`（`delay`）、`RunOnce`（`then_skip`）、`SkipUnlessUpdated`、`WaitValueUpdate`（`entry`）、`SubTree` |
| 葉節點 | `AlwaysSuccess`、`AlwaysFailure`、`Sleep`（`duration`）、`SetBlackboard`（`value`、`output_key`） |

內建節點的參數只接受常值。時間類的節點使用 ROS 時鐘，到期時框架自行補上一次 tick，因此 `Delay` 之後的節點不必等待下一筆資料。`Script`、`Precondition` 等腳本類節點，以及節點上的前置與後置條件（`_skipIf` 等）不受支援；條件應以 Condition 搭配 `IfThenElse` 或 `Sequence` 表達。

`SubTree` 引用另一個樹檔，該樹檔的 `inputs` 與 `outputs` 即子樹的介面。`tree` 與 `name` 以外的鍵是子樹的埠：`"{key}"` 表示與父樹的鍵共用同一格，輸入也可以填常值。子樹的內部鍵每個實例各有一份。作為子樹使用時，樹檔中的 `mode`、`queue`、`tick`、`sync` 不起作用，tick 來自父樹。

## behavior block 的行為

- **埠**：來自樹檔的 `inputs`、`outputs` 與 `resources`。另有一個內建的輸出 `status`（型別 `fw/BtStatus`，含 `result`、`tick_seq`、`root_ticks`），根節點每完成一輪（SUCCESS 或 FAILURE）送出一筆，RUNNING 時不送。
- **輸出的時機**：葉節點返回時立即送出它寫入的輸出，不等整個 tick 結束。時間戳記是觸發該次 tick 的資料的時間；由計時器引發的 tick 取當下的時鐘。
- **佇列**：寫在樹檔中。圖上的 behavior block 不可再寫 `queue:`。
- **一次一個 tick**：所有來源的 tick 排入同一個佇列依序執行。
- **啟動與停止**：activate 時整棵樹回到 IDLE，blackboard 清空後套用 `init`。deactivate 時先中止整棵樹（RUNNING 的節點收到 `ON_HALTED`，其輸出照常送出），再清空 blackboard。
- **資料結束**：所有 `trigger` 與 `sync` 輸入都結束、且沒有 `tick: period` 時，樹依[EOS 之後](#eos-之後)的順序結束。
- **資源**：每個 tick 取一次鎖，持有到 tick 結束。寫入 `writer_pref` 的資源時，整個 tick 期間讀取者與其他寫入者都要等待；讀取者不能等待時，建議改用 `versioned`。
- **`versioned` 的發布**：每個宣告 write 的葉節點各取得一份副本，並在處理函式返回時發布，不等整個 tick 結束。同一個 tick 中，後面的葉節點在前一個葉節點的結果上繼續寫入，有幾個寫入的葉節點就產生幾個版本與版本事件。葉節點拋出例外時，它的副本作廢；返回 FAILURE 仍會發布。只讀的葉節點應宣告 read，以免產生沒有變更的版本。寫入鎖仍持有整個 tick：讀取者不受影響，但其他寫入者須等待 tick 結束。讀取者在一個 tick 內看到的都是 tick 開始時的同一個版本。

新的葉節點可以用 `fw scaffold <名稱> --kind bt_action|bt_stateful|bt_condition` 產生骨架。

## EOS 之後

沒有 `tick: period` 的樹在資料結束後依序經過下列階段：

1. **Draining**：所有 `trigger` 與 `sync` 輸入都結束、佇列中的 tick 都執行完之後，不再接受新的 tick。正在執行的 tick 照常執行完，包括 wake 輸入與計時器引發的 tick。接著取消尚未到期的計時器，丟棄 wake 輸入上還沒處理的資料。
2. **Halting**：根節點不是 RUNNING 時，所有輸出（包括 `status`）立即結束，直接進入 Closed。根節點是 RUNNING 時，`ON_HALTED` 不會送出的輸出（包括 `status`）先結束，再中止整棵樹。
3. **Closed**：中止完成後，`ON_HALTED` 可能送出的輸出才結束。這些輸出是 stateful 葉節點的 `ON_HALTED` 以 `EMITS` 列出的輸出，以及它 `USES` 的 `InOut` 埠，經由鍵對應到的樹輸出。
4. **Ended**：樹讀取的資源都結束之後（資源隨最後一個寫入者結束），block 才結束。

中止不等樹讀取的資源結束，所以 `ON_HALTED` 看到的不一定是資源的最終內容；等待資源的只有 block 的結束。因此，讀取資源 R 的樹即使經由 `trigger` 連線送資料給 R 的寫入者，在 `mode: job` 下也能正常結束，葉節點不必為此把 R 宣告為 write。

`fw check` 的 R6 檢查使用同一份規則：等待鏈中以 `<block> (halts)` 表示這次中止。

## 與 BehaviorTree.CPP、Groot 互通

```bash
fw bt export graphs/trees/mission.tree.yaml -o mission.xml    # 樹檔與其子樹 → 一份 XML
fw bt import nav.xml graphs/trees                             # 每個 <BehaviorTree> → 一個樹檔
```

匯出的是 `BTCPP_format="4"` 的 XML，並附上 `TreeNodesModel`，Groot 依此顯示各節點的埠。樹的 ID 是樹檔在 `graphs/trees/` 之下的路徑，其中的 `/` 寫成 `__`。fw 特有的段落（`inputs`、`outputs`、`resources`、`blackboard`、`tick`、`sync`）以 `<!-- fw: ... -->` 註解的形式放在各個 `<BehaviorTree>` 中，重新匯入時原樣還原。

匯入時有幾點需要留意：

- BT.CPP 的樹沒有對外介面，匯入的根樹沒有 `inputs:`，`fw check` 會回報「沒有 tick 的來源」。匯入的報告列出有節點讀取而沒有節點寫入的鍵，可作為補上 `inputs:` 的依據。
- 專案中找不到的葉節點照原樣寫入樹檔，報告中附有產生其骨架的 `fw scaffold` 指令。
- 目標檔案已存在時一個都不寫入，加上 `--force` 才覆寫。
- `Script` 留為佔位節點。遇到其他不支援的內容（腳本類節點、前置與後置條件、`@key`、內建節點的參數接到鍵、fw 不接受的樹 ID、埠名或鍵名、`BTCPP_format="3"`）時整份都不寫入，並一次列出所有問題與行號。第 3 版的 XML 請先以 Groot2 轉為第 4 版。

Groot2 存檔時是否保留 `<!-- fw: ... -->` 註解尚未驗證。若未保留，經 Groot2 編輯後再匯入的樹檔需要重新補上那些段落。
