[fw 教學](../README.md) › [範例教學](README.md) › B5. 控制器的插槽

# B5. 控制器的插槽

這一章完成後，機器人會走到 `/goal_pose` 指定的位置。給出速度命令的控制器做成一個**子圖**：它的介面是「位置與目標進、速度命令出」，裡面現在是最簡單的比例控制器；之後換成路徑規劃與追蹤（nav2 那樣的功能，以 fw 的 block 寫成），只要介面相同，放置它的圖一行都不用改。

這一章用到這些前面沒有用過的東西：

- **子圖**：一組 block 存成 `*.subgraph.yaml`，以介面（`ports:`）與外界相接，可以放置多次
- **Extract to Subgraph**：把畫布上選取的 block 抽成子圖
- **健康狀態的回報**：`ctx.report`

## B5.1 GoToGoal

每收到一次位置，`GoToGoal` 朝目標轉向並前進：轉向速度與方向誤差成正比，前進速度與距離成正比，再乘上方向誤差的餘弦，目標在後方時就原地轉向。進入 `tolerance` 之內即停止。

```bash
fw scaffold GoToGoalParams --kind params --field k_distance:double=0.8 --field k_heading:double=2.5 \
    --field max_speed:double=0.5 --field max_turn:double=2 --field tolerance:double=0.05
fw scaffold GoToGoal --kind algorithm --class --input pose=fw/PoseStamped:trigger \
    --input goal=fw/PoseStamped:latest --input params=diffbot_fw::GoToGoalParams:latest --output cmd=fw/Twist
```

`config/go_to_goal.yaml` 要自己寫：`fw scaffold` 不寫設定檔。骨架給觸發輸入 `pose` 一個自己的處理函式，`ON(...)` 裡的 `on_pose`。只有一個觸發輸入時，類別也可以整個被呼叫，寫成 `operator()`，所有輸入都放在 `INPUTS`（[演算法：類別形式](../concepts/algorithm-class.md#單一處理函式)）：把骨架換成下面的程式。

**`config/go_to_goal.yaml`**

```yaml
k_distance: 0.8
k_heading: 2.5
max_speed: 0.5
max_turn: 2.0
tolerance: 0.05
```

**`algorithms/GoToGoal/GoToGoal.cpp`**

```cpp
// GoToGoal: the simple controller of graphs/subgraphs/controller.subgraph.yaml. At every pose it turns toward the
// goal and drives at it: the turn rate in proportion to the heading error, the forward speed in proportion to the
// distance and reduced by cos(heading error), so that it turns in place when the goal is behind it. Within
// `tolerance` it stops. Without a goal yet it stands still.
//
// The pose and the goal must be in the same frame (odom with wheel odometry, the map with ORB-SLAM3's pose): a goal
// in another frame is refused (it stands still, and its health says why) rather than steered to by mistake.
#include <algorithm>
#include <cmath>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "params/go_to_goal_params.hpp"

namespace {
double yaw_of(const fw::Quaternion& q) {
    return std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
}

class GoToGoal {
  public:
    void operator()(fw::Context& ctx, const fw::PoseStamped& pose, fw::Optional<const fw::PoseStamped&> goal,
                    const diffbot_fw::GoToGoalParams& p, fw::Twist& cmd) {
        cmd = {};
        if (!goal) return;
        const bool same_frame = goal->frame_id.empty() || goal->frame_id == pose.frame_id;
        if (same_frame != frames_ok_) {  // health says so once, when it changes
            frames_ok_ = same_frame;
            if (same_frame) ctx.report(fw::Health::ok, "");
            else ctx.report(fw::Health::degraded, "goal in frame '" + goal->frame_id + "', pose in '" + pose.frame_id +
                                                      "': standing still");
        }
        if (!same_frame) return;
        const double dx = goal->pose.position.x - pose.pose.position.x;
        const double dy = goal->pose.position.y - pose.pose.position.y;
        const double distance = std::hypot(dx, dy);
        if (distance < p.tolerance) return;
        const double err = std::remainder(std::atan2(dy, dx) - yaw_of(pose.pose.orientation), 2 * M_PI);
        cmd.linear.x = std::clamp(p.k_distance * distance * std::max(0.0, std::cos(err)), 0.0, p.max_speed);
        cmd.angular.z = std::clamp(p.k_heading * err, -p.max_turn, p.max_turn);
    }

  private:
    bool frames_ok_ = true;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(GoToGoal,
    INPUTS(("pose", fw::PoseStamped, trigger), ("goal", fw::PoseStamped, latest),
           ("params", diffbot_fw::GoToGoalParams, latest)),
    OUTPUTS(("cmd", fw::Twist)));
```

- `goal` 是 `latest`：控制器隨位置的節奏執行，目標只是最新的一筆。還沒有目標時是空的，命令為停止。
- 位置與目標的座標系不同時，它不猜測如何換算，而是停住，並以 `ctx.report` 把健康狀態設為 `degraded`，附上原因。畫布上 block 右上角的圓點與 `/diagnostics` 都會顯示（[健康狀態與錯誤處置](../concepts/health.md)）。
- `fw::Context&` 可以放在任何處理函式參數的最前面。

開啟一張圖（`graphs/drive.graph.yaml`），按畫布工具列上的 **Build**（命令選擇區的 `fw: Build` 也需要圖在最前面）；之後 `GoToGoal` 出現在 palette 裡。

## B5.2 新的圖

把 `graphs/drive.graph.yaml` 複製成 `graphs/diffbot.graph.yaml`，以畫布開啟：

1. 刪除 `cmd`（`/cmd_vel` 的輸入）：命令改由控制器給出。
2. 按 **New box**，名稱 `control`（新的框放在其他框的下方：按 **Fit View** 就看得到）。把 `GoToGoal` 拖進去，命名為 `go`。把 `goal_in` 也拖進去：它先問 topic（把欄位裡的 `/goal` 改成 `/goal_pose`），最後為 block 命名 `goal`。
3. 拉線：`odom.pose` → `go.pose`、`goal.goal` → `go.goal`、`go.cmd` → `kinematics.cmd`；`go.params` 接 `config://go_to_goal.yaml`（在埠上按右鍵 → **Connect a URI...**，如 B2）。
4. 以文字開啟圖檔，在 `control` 框加上 `workers: 1`。

`/goal_pose` 的時間戳記：RViz 的 **2D Goal Pose** 送出的訊息有 `header.stamp`，但以 `ros2 topic pub` 手動送出時是 0。在圖檔把 `goal` 的 topic 改寫成下面的形式，`header_or_receive` 在 stamp 為 0 時改用收到的時間：

```yaml
      goal: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }
```

## B5.3 抽成子圖

選取 `go`，按右鍵 → **Extract to Subgraph…**。名稱回答 `controller`（欄位裡填好的是 `go`），說明回答 `go to a goal pose; pose and goal in, a velocity command out`（灰字只是範例）。編輯器寫出 `graphs/subgraphs/controller.subgraph.yaml`，並在圖上以一個實例 `controller` 取代 `go`。

![在 go 上按右鍵：Extract to Subgraph…](../img/b5-extract-subgraph.png)

接著開啟控制器命令的錄製：點選 `controller`，在它詳情的 **Startup taps (saved in graph file)** 下勾選 `cmd` 的 **record**。這會寫入 tap `controller.cmd`，並在 `control` 框寫上錄製所需的 `tap_record: true`。要在抽成子圖之後做：Extract to Subgraph 會丟掉被搬走的 block 的 tap，之前在 `go.cmd` 勾的 tap 會無聲無息地消失。圖現在是：

```yaml
  control:
    workers: 1
    tap_record: true
    blocks:
      goal: { ros: goal_in, topics: { goal: { topic: /goal_pose, stamp: header_or_receive } } }
      controller: { subgraph: subgraphs/controller.subgraph.yaml }
edges:
  - config://go_to_goal.yaml -> controller.params
  - odom.pose -> controller.pose
  - goal.goal -> controller.goal
  - controller.cmd -> kinematics.cmd
taps:
  # ... the taps of drive.graph.yaml, as they were
  - { output: controller.cmd, record: true }
```

跨過選取範圍的每一條連線都成為子圖的一個接腳，包括參數檔。但參數是這個實作自己的事：換成另一個控制器時，它的參數完全不同，不應該出現在插槽的介面上。所以把參數檔的連線搬進子圖：刪除圖上的 `config://go_to_goal.yaml -> controller.params`，子圖檔改為：

**`graphs/subgraphs/controller.subgraph.yaml`**

```yaml
# The controller's slot: from where the robot is (pose) and where it should go (goal) to a velocity command (cmd).
# The interface is the contract; what is inside can be replaced by another sub-graph with the same ports (a planner
# with a costmap, a path follower: fw blocks, not ROS topics), and the graphs that place it do not change.
#   inputs:  pose  fw/PoseStamped, at the feedback's rate (wheel odometry, or ORB-SLAM3's pose)
#            goal  fw/PoseStamped, in the pose's frame
#   outputs: cmd   fw/Twist: linear.x in m/s, angular.z in rad/s
# This one is the simplest: GoToGoal (algorithms/GoToGoal), a proportional controller.
version: 1
description: go to a goal pose; pose and goal in, a velocity command out
blocks:
  go: { algorithm: GoToGoal }
edges:
  - config://go_to_goal.yaml -> go.params
ports:
  inputs:
    pose: { to: go.pose }
    goal: { to: go.goal }
  outputs:
    cmd: { from: go.cmd }
```

- `ports:` 是插槽的契約：`inputs` 的每個接腳接到內部的一個或多個輸入，`outputs` 的每個接腳來自內部的一個輸出。型別由內部的埠決定。
- 子圖裡的 `config://` 在**放置它的專案**的 `config/` 中解析。子圖不寫 `boxes`、`robots`、`sim`、`taps`：它在實例所在的框內執行。
- 載入時子圖展開成一般的圖：實例 `controller` 的內部 block `go` 成為 `control` 框裡的 `controller__go`。所有檢查、排程與執行都與手寫的同一張圖相同。tap 寫成 `controller.cmd`（實例的接腳），或 `controller/go.cmd`（內部的 block）。

畫布上的實例節點列出三個接腳，前面還有每個實例都有的 `config` 接腳（接覆寫子圖參數的檔案，這裡不用）；雙擊它開啟子圖。子圖檔的完整規則見[圖檔](../reference/graph-file.md)的子圖一節。除了註解，完成後的圖與範例的 [`graphs/diffbot.graph.yaml`](../../examples/diffbot_fw/graphs/diffbot.graph.yaml) 相同，只有範例的 `io` 多了一個世界端 block `lidar`：留給之後的工作，本教學不使用。

## B5.4 執行

在畫布工具列選 **Sim**，測試世界開著時（[B1.3](b1-robot-sim.md#b13-啟動測試世界)；沒有世界時，每個框都以 `no simulated world within 10 s` 停下）按 **Run · sim**。再送一個目標：

```bash
ros2 topic pub --once /goal_pose geometry_msgs/msg/PoseStamped \
    "{header: {frame_id: odom}, pose: {position: {x: 1.0, y: 0.5}, orientation: {w: 1.0}}}"
ros2 topic echo /fw/tap/drive/truth/pose --field pose.pose.position
```

機器人先原地轉向目標，再前進，在約 4 秒（模擬時間）後停在距目標約 5 cm 處。把目標的 `frame_id` 改成 `map` 再送一次：畫布上 `controller` 節點右上角的圓點轉為 `degraded`（滑鼠移上去可看到訊息 `goal in frame 'map', pose in 'odom': standing still`），機器人不動。`/diagnostics` 用的是內部 block 的名稱：`fw/control/controller__go`。

**替換實作。** 插槽的意義在於：另寫一個 `graphs/subgraphs/planner.subgraph.yaml`，例如 costmap、全域路徑規劃與路徑追蹤三個 block，只要接腳同樣是 `pose`、`goal` 進、`cmd` 出，把實例的 `subgraph:` 改指它，圖的其他部分都不用改。

## 確認

- `fw check graphs/diffbot.graph.yaml --target sim` 印出 `ok (3 box(es), 12 block(s))`（實例展開成內部的 block）。
- 送出 `(1.0, 0.5)` 的目標後，`truth` 停在距目標 0.12 m 以內。
- `fw check --json graphs/diffbot.graph.yaml` 的 `subgraphs` 列出實例 `controller` 與它的三個接腳。

## 延伸閱讀

- [圖檔](../reference/graph-file.md)：子圖實例、`ports:`、`pkg://`
- [健康狀態與錯誤處置](../concepts/health.md)

---

上一步：[B4. 里程計與 ROS](b4-odom-ros.md)　下一步：[B6. 系統組合](b6-system.md)
