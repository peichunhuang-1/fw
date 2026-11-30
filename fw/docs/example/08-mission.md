[fw 教學](../README.md) › [範例教學](README.md) › 8. 任務

# 8. 任務：行為樹

這一步完成後，機器人有一個以行為樹描述的任務：電量足夠時巡邏四個點，電量不足時前往充電。任務在自己的行程框 `mission` 裡執行，速度命令發布在 `/nav/cmd_vel`。

行為樹在 fw 裡是一個 block（**behavior block**）：樹檔宣告的輸入與輸出即為它在大圖上的埠。樹的葉節點是以 C++ 寫的 **BT algorithm**，樹的結構寫在樹檔裡，語意比照 BehaviorTree.CPP 4。

![第 8 步新增的部分：行程框 mission 裡的行為樹 mission 與 bat，以及它們連到的 ekf 與 ros](../img/ui-canvas-stage8.png)

圖是編輯器的畫布，只畫這一步新增的 block 與它們連到的 `ekf`、`ros`。`ekf.pose` 是樹的輸入 `pose`；`bat` 與 `mission` 之間有兩條方向相反的連線（`bat.level` → `mission.battery`、`mission.charging` → `bat.charging`），即交叉的兩條線；`mission.cmd` 經 `ros` 發布為 `/nav/cmd_vel`。

## 8.1 電池

假電池是一個一般的 algorithm：每 500 ms 依是否在充電增減電量。先建立它的參數：**New block…**，種類 `parameters`，名稱 `MissionParams`，欄位 `drain_per_s` 與 `charge_per_s`（`double`，皆不指定預設值）。

```bash
fw scaffold MissionParams --kind params --field drain_per_s:double --field charge_per_s:double
```

補上範圍 `FIELD(drain_per_s, RANGE(0, 100)), FIELD(charge_per_s, RANGE(0, 100))`，並建立參數檔：

**`config/mission.yaml`**

```yaml
drain_per_s: 0.5
charge_per_s: 5.0
```

再建立 block：**New block…**，種類 `algorithm`，名稱 `Battery`，參數 `ekf_nav::MissionParams`，輸入 `charging`：`fw/bool`（角色 `latest`），輸出 `level`：`fw/float64`，週期 `500ms`，寫成 class。

```bash
fw scaffold Battery --kind algorithm --class --input params=ekf_nav::MissionParams:latest \
    --input charging=fw/bool:latest --output level=fw/float64 --period 500ms
```

將內容替換為 [`algorithms/Battery/Battery.cpp`](../../examples/ekf_nav/algorithms/Battery/Battery.cpp)。與骨架的差異只有本體，以及 `charging` 的 `INIT(false)`：尚未有 block 送出 `charging` 時視為未在充電。

## 8.2 葉節點

巡邏的目標點是一個簡單的型別：**New block…**，種類 `type`，名稱 `Goal`，欄位 `x`、`y`（`double`，`0`）。

```bash
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
```

葉節點有三種，對應 BehaviorTree.CPP 的三種節點：

| 種類 | 適用情況 | 本教學的葉節點 |
|---|---|---|
| condition | 立即回傳成功或失敗，不改變任何狀態 | `battery_ok` |
| action | 立即完成的動作 | `next_goal` |
| stateful action | 需要跨多次 tick 才完成的動作，可以被中止 | `GoTo`、`Charge` |

葉節點以樹分頁的 **New block…** 建立（下一節建立樹檔之後才有樹分頁；也可以先使用下列指令）。問答的形式與一般的 block 相同；condition 與 action 最後會詢問要寫成函式或 class（此處皆選函式），stateful action 一律為 class：

| | `battery_ok` | `next_goal` | `GoTo` | `Charge` |
|---|---|---|---|---|
| 種類 | condition | action | stateful action | stateful action |
| Add an input | `level`、`min`：`fw/float64` | | `pose`：`geometry_msgs/msg/PoseWithCovarianceStamped`；`goal`：`ekf_nav/Goal` | `level`：`fw/float64` |
| Add an inout | | `index`：`fw/int32` | | |
| Add an output | | `goal`：`ekf_nav/Goal` | `cmd`：`geometry_msgs/msg/Twist` | `charging`：`fw/bool` |

```bash
fw scaffold battery_ok --kind bt_condition --input level=fw/float64 --input min=fw/float64
fw scaffold next_goal --kind bt_action --inout index=fw/int32 --output goal=ekf_nav/Goal
fw scaffold GoTo --kind bt_stateful --input pose=geometry_msgs/msg/PoseWithCovarianceStamped \
    --input goal=ekf_nav/Goal --output cmd=geometry_msgs/msg/Twist
fw scaffold Charge --kind bt_stateful --input level=fw/float64 --output charging=fw/bool
```

stateful action 的骨架有三個處理函式：首次 tick 時的 `start`、之後每次 tick 的 `running`，以及父節點不再需要它時的 `halted`：

```cpp
FW_REGISTER_BT_ACTION_CLASS(GoTo,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, latest), ("goal", ekf_nav::Goal, latest)),
    OUTPUTS(("cmd", geometry_msgs::msg::Twist)),
    ON_START(&GoTo::start, USES("pose", "goal"), EMITS("cmd")),
    ON_RUNNING(&GoTo::running, USES("pose", "goal"), EMITS("cmd")),
    ON_HALTED(&GoTo::halted, USES("pose", "goal"), EMITS("cmd")));
```

將四個檔案的內容替換為範例專案的版本：[`battery_ok.cpp`](../../examples/ekf_nav/algorithms/battery_ok/battery_ok.cpp)、[`next_goal.cpp`](../../examples/ekf_nav/algorithms/next_goal/next_goal.cpp)、[`GoTo.cpp`](../../examples/ekf_nav/algorithms/GoTo/GoTo.cpp)、[`Charge.cpp`](../../examples/ekf_nav/algorithms/Charge/Charge.cpp)。`GoTo` 與 `Charge` 的 `halted` 不需要讀取輸入，因此範例移除了 `ON_HALTED` 的 `USES`。葉節點的寫法見 [BT algorithm](../concepts/behavior-tree.md#bt-algorithm)。

最後使速度命令能夠對外發布。在 `algorithms/io/nav_ros.cpp` 加上 `#include <geometry_msgs/msg/twist.hpp>`，並為 `nav_ros_out` 加上第四個輸入：

```cpp
           ("cmd", geometry_msgs::msg::Twist, trigger)));
```

`nav_ros.cpp` 到此與[範例專案的版本](../../examples/ekf_nav/algorithms/io/nav_ros.cpp)內容相同。按 **Build**。

## 8.3 三棵樹

任務分成三個樹檔，放在 `graphs/trees/`：巡邏、充電，以及把兩者組合起來的主樹。在圖的畫布按 **New block…**，種類選 `tree`，建立樹檔；`graphs/trees/` 下的檔案以**樹分頁**開啟。工具列切換兩個視圖：**Control** 顯示控制流程，由上而下是父節點與子節點；**Data** 顯示資料流，左側是樹的輸入，右側是樹的輸出，中間是讀寫這些鍵的葉節點。

![樹分頁的 Control 視圖](../img/ui-tree-control.png)

![樹分頁的 Data 視圖：左側的 pose、battery 是樹的輸入，右側的 cmd、charging 是輸出](../img/ui-tree-data.png)

樹的編輯皆在這兩個視圖上進行，每項操作直接寫入樹檔：

| 操作 | 做法 | 寫入樹檔的內容（例） |
|---|---|---|
| 加入節點 | 在 Control 視圖，從面板把控制節點、decorator 或葉節點拖到兩個子節點之間；拖動途中會標出插入的位置。空的樹拖入的第一個節點成為根，可放在畫布的任何位置 | `- battery_ok: { name: battery_ok }` |
| 調換順序 | 拖動既有的節點到另一個位置；`Cmd+Z` 復原 | 子節點的順序 |
| 增加樹的輸入 | 工具列的 **+ input**，依序詢問名稱、型別、`mode`（`trigger`、`latest`、`sync`、`wake`，或當作子樹用時的 `none: a SubTree's input`）；`trigger` 再問佇列深度，`latest` 再問初始值 | `battery: { type: fw/float64, mode: latest }` |
| 增加樹的輸出 | 工具列的 **+ output**，詢問名稱與型別 | `charging: { type: fw/bool }` |
| 增加樹自己的變數 | 工具列的 **+ blackboard**，詢問名稱、型別與初始值 | `wp: { type: fw/int32, init: 0 }` |
| 把鍵接到葉節點的埠 | 在 Data 視圖，從鍵的端點拉線到葉節點的埠 | `level: "{battery}"` |
| 把兩個葉節點接起來 | 在 Data 視圖，從一個葉節點的輸出拉到另一個葉節點的輸入：兩者接到輸出原本寫的鍵，沒有時接到一個以輸出命名的新鍵 | `goal: "{goal}"`（兩邊） |
| 以埠建立鍵 | 在 Data 視圖，把葉節點的埠拉到空白處放開：以埠的名稱建立鍵，並詢問它是樹的鍵、blackboard、輸入或輸出 | 依選擇 |
| 修改鍵 | 在 Data 視圖點選一個鍵，在右上的面板修改名稱、角色、型別、`mode` 與初始值 | `inputs:`、`outputs:` 或 `blackboard:` 中對應的項目 |

> **注意** 拖動節點到畫布邊緣時畫面會自動平移，樹可能完全移出視野；按左下角的 Fit view 回到全圖。

### 在樹分頁做出三棵樹

依被依賴的順序：先做兩棵子樹 `patrol` 與 `dock`，最後做把它們組起來的 `mission`。每棵樹都在圖的畫布按 **New block…** → `tree` 建立，輸入檔名（`patrol`、`dock`、`mission`），樹分頁隨即開啟。

**patrol**

1. Control 視圖：從面板把 `Sequence` 拖到畫布上（成為根），再把 `next_goal` 拖進它；把 `RetryUntilSuccessful` 拖到 `next_goal` 之後，`Timeout` 拖進 `RetryUntilSuccessful`，`GoTo` 拖進 `Timeout`。
2. 點選 `RetryUntilSuccessful`，面板的 `num_attempts` 填 `3`；點選 `Timeout`，`duration` 填 `40s`。
3. **+ input**：名稱 `pose`，型別 `geometry_msgs/msg/PoseWithCovarianceStamped`，mode 選最後一列 `none: a SubTree's input`。這棵樹會當作 `mission` 的子樹，它的 tick 來自父節點，寫 `mode` 沒有作用（`fw check` 會以 note 指出）。
4. **+ output**：`cmd`，`geometry_msgs/msg/Twist`。
5. **+ blackboard**：`wp`，`fw/int32`，init `0`。這是樹自己的變數（下一個目標點的編號），不是輸入也不是輸出。
6. 切到 Data 視圖，拉線：從鍵 `wp` 的右端點拉到 `next_goal.index`（`index` 是 inout：讀了再寫回同一個鍵，所以畫成一進一回兩條線）；`pose` → `GoTo.pose`；`GoTo.cmd` → `cmd`。
7. 從 `next_goal` 的輸出 `goal` 直接拉到 `GoTo` 的輸入 `goal`：兩者之間多出一個鍵 `goal`（只在這棵樹裡用的鍵，型別由埠推得，標示 `inferred`），檔案寫成兩邊都是 `"{goal}"`。把一個埠拉到空白處放開，也會以埠的名稱建立一個鍵，並詢問它是哪一種鍵。

![patrol 的 Control 視圖](../img/ui-tree-patrol-control.png)

![patrol 的 Data 視圖：wp 是 blackboard 的鍵，goal 是 next_goal 與 GoTo 之間的鍵](../img/ui-tree-patrol-data.png)

**dock**

1. Control：`Sequence` 為根，子節點依序為 `Sleep`（`duration` 填 `1s`）與 `Charge`。
2. **+ input**：`level`，`fw/float64`，mode 選 `none: a SubTree's input`。**+ output**：`charging`，`fw/bool`。
3. Data：`level` → `Charge.level`，`Charge.charging` → `charging`。

![dock 的 Control 視圖](../img/ui-tree-dock-control.png)

![dock 的 Data 視圖](../img/ui-tree-dock-data.png)

**mission**

1. Control：`Fallback` 為根；第一個子節點 `ReactiveSequence`，其下依序是 `battery_ok` 與 `SubTree`（放下時詢問它跑哪個樹檔：選 `trees/patrol.tree.yaml`，再在面板把 `name` 改為 `patrol`）；`Fallback` 的第二個子節點是另一個 `SubTree`，選 `trees/dock.tree.yaml`，`name` 改為 `dock`。點選 `battery_ok`，`min` 填 `20`。
2. **+ input**：`pose`，`geometry_msgs/msg/PoseWithCovarianceStamped`，mode `trigger`，佇列深度 `4`、`drop_oldest`；`battery`，`fw/float64`，mode `latest`，初始值 `100`。這棵樹在圖上是一個 block，它的輸入真的會觸發 tick，所以要寫 mode。
3. **+ output**：`cmd`（`geometry_msgs/msg/Twist`）與 `charging`（`fw/bool`）。
4. Data：`battery` → `battery_ok.level` 與 `dock.level`；`pose` → `patrol.pose`；`patrol.cmd` → `cmd`；`dock.charging` → `charging`。

![mission 的 Control 視圖](../img/ui-tree-mission-control.png)

![mission 的 Data 視圖](../img/ui-tree-mission-data.png)

完成後，三個樹檔應與下面的內容相同（`name:` 與欄位的順序可能不同）；不同時，以樹分頁上方的 problems 與這裡的圖對照。

三個樹檔完成後的內容如下。也可以直接建立這三個檔案，再以樹分頁檢視。在樹分頁上建立的檔案會多一種內容，效果相同：每個節點多一個 `name:`（預設與節點種類同名）。

**`graphs/trees/patrol.tree.yaml`**：取得下一個目標點並前往；最多重試 3 次，每次限時 40 秒。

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

**`graphs/trees/dock.tree.yaml`**：等待 1 秒，充電至滿。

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

**`graphs/trees/mission.tree.yaml`**：電量在 20 以上時巡邏，否則充電。`ReactiveSequence` 每次 tick 都重新檢查 `battery_ok`，因此電量一旦過低即會中止巡邏。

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

`"{battery}"` 這種寫法將葉節點的埠接到樹的一個**鍵**；鍵可以是樹的輸入、輸出、`blackboard:` 宣告的變數，或只在樹內使用的鍵（如 `{goal}`）。主樹的 `pose` 是 `trigger`：每收到一筆位姿就 tick 一次。鍵與樹檔的完整說明見[鍵與埠](../concepts/behavior-tree.md#鍵與埠)與[樹檔](../concepts/behavior-tree.md#樹檔)。

## 8.4 放上圖

1. 面板最下方的 `tree` 一組列出 `graphs/trees/` 下的樹檔。把 `trees/mission.tree.yaml` 拖到框外，選「New box…」，輸入 `mission`，命名為 `mission`。它成為一個 behavior block，埠是樹檔的 `pose`、`battery`、`cmd`、`charging`，另有一個內建的輸出 `status`。
2. 把 `Battery` 拖進 `mission`，命名為 `bat`，`params` 接上 `config://mission.yaml`（前面已建立這個檔案，**Connect a URI...** 的清單裡就有它）。
3. 拉線：`ekf.pose` → `mission.pose`、`bat.level` → `mission.battery`、`mission.charging` → `bat.charging`、`mission.cmd` → `ros.cmd`。
4. 上一節替 `nav_ros_out` 加了 `cmd` 埠，`ros.cmd` 的 topic 還沒有命名：雙擊 `ros`，輸入 `/nav/cmd_vel`（或在詳情面板 `cmd` 旁按 **Set…**）。

圖檔新增的部分：

```yaml
boxes:
  mission:
    blocks:
      bat: { algorithm: Battery }
      mission: { tree: trees/mission.tree.yaml }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
edges:
  - config://mission.yaml -> bat.params
  - ekf.pose -> [ros.pose, mission.pose, state://last_pose, out://traj/live-{start}.mcap]
  - bat.level -> mission.battery
  - mission.charging -> bat.charging
  - mission.cmd -> ros.cmd
```

## 8.5 一個會崩潰的 block

下一步將示範行程框崩潰後自動重啟，因此先在 `mission` 框放置一個可以設定為「若干秒後崩潰」的 block。**New block…**：參數 `ChaosParams`（欄位 `crash_after_s`：`double`，`0`），再建立 algorithm `Chaos`（參數 `ekf_nav::ChaosParams`，沒有輸入與輸出，週期 `1s`，class）。

```bash
fw scaffold ChaosParams --kind params --field crash_after_s:double=0
fw scaffold Chaos --kind algorithm --class --input params=ekf_nav::ChaosParams:latest --period 1s
```

在 `params/chaos_params.hpp` 補上範圍：

```cpp
FW_PARAMS(ekf_nav::ChaosParams, FIELD(crash_after_s, DEFAULT(0.0), RANGE(0, 1000000)))
```

將內容替換為 [`algorithms/Chaos/Chaos.cpp`](../../examples/ekf_nav/algorithms/Chaos/Chaos.cpp)，建立只有一行 `crash_after_s: 0` 的 `config/chaos.yaml`，建置後把 `Chaos` 拖進 `mission`，命名為 `chaos`，`params` 接上 `config://chaos.yaml`（從 **Connect a URI...** 的清單選）。`0` 表示永不崩潰。

## 確認

工具列此時有幾項 warning：除了上一步的 `ON_EOS`，還有 `the boxes need 9 threads together, more than the 8 cores of this machine`（核心數依機器而異）。四個框各使用預設的執行緒數，合計超過這台機器的核心數；[下一步](09-options.md)為每個框設定 `workers` 之後即會消失，目前不影響執行。

按 **Run**。四個框都顯示 `active`。

- `ros2 topic echo /nav/cmd_vel` 在巡邏時有 `linear.x: 1.0` 的命令。
- 在大圖上雙擊 `mission`，開啟的樹分頁會綁定到這個執行中的實例（分頁標題 `mission.tree.yaml — mission`）。節點依狀態著色，右側的 **Keys** 列出每個鍵目前的值與寫入次數；電量降到 20 以下時，可以觀察到執行從 `patrol` 切換至 `dock`：

![綁定到執行中實例的樹分頁；右側是各個鍵的即時內容](../img/ui-tree-live.png)

到這裡，專案的 block 全部完成。完整的圖如下：

![完整的 nav 圖：4 個框、20 個 block、2 個共享資源](../img/ui-canvas-full.png)

## 延伸閱讀

- [行為樹](../concepts/behavior-tree.md)：tick 的時機、控制節點、子樹
- [behavior block 的行為](../concepts/behavior-tree.md#behavior-block-的行為)
- [與 BehaviorTree.CPP、Groot 互通](../concepts/behavior-tree.md#與-behaviortreecppgroot-互通)

---

上一步：[7. 位姿圖](07-pose-graph.md)　下一步：[9. 選項與觀察](09-options.md)
