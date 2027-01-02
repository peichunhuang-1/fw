[fw 教學](../README.md) › [範例教學](README.md) › B4. 里程計與 ROS

# B4. 里程計與 ROS

這一章完成後，機器人以兩輪的編碼器推算自己的位置（輪速里程計），發布 ROS 的 `/odom` 與 `/tf`，並提供 `/reset_odom` 服務讓位置歸零。對外的通訊放在另一個行程框，優先權調低，不與控制迴圈爭用 CPU。

這一章用到這些前面沒有用過的東西：

- **class 形式的多個處理函式**：`ON` 與 `SERVES`
- **ROS 邊界的輸出、TF 與 service**
- **分框**：跨框的連線與它的代價

## B4.1 WheelOdom

每讀到一次編碼器，兩輪各滾過的距離 `dl`、`dr` 讓車身前進 `(dl + dr) / 2`、轉動 `(dr - dl) / track`。以角度而不是轉速積分：角度的差相加不會有估測濾波的損失。

```bash
fw scaffold OdomParams --kind params --field rate:double=50
fw scaffold WheelOdom --kind algorithm --class --input angles=diffbot_fw/WheelAngles:trigger \
    --input hw=diffbot_fw::DriveHardware:latest --input params=diffbot_fw::OdomParams:latest \
    --output pose=fw/PoseStamped --output odom=fw/Odometry --output tf=fw/TransformStamped
```

**`config/odom.yaml`**

```yaml
rate: 50.0   # Hz
```

`config/odom.yaml` 要自己寫：`fw scaffold` 不寫設定檔。加了 `--class`，骨架裡觸發輸入 `angles` 已經有自己的處理函式 `ON(...)`。重設的服務以 `SERVES` 加上：block 有多個處理函式時，每一個都要寫明它用到的輸入（`USES`）與可能送出的輸出（`EMITS`）：

**`algorithms/WheelOdom/WheelOdom.cpp`**

```cpp
// WheelOdom: the robot's pose from its wheels (dead reckoning). Every encoder reading moves the pose by the distance
// each wheel rolled since the last one: forward (dl + dr) / 2 along the mean heading, turning (dr - dl) / track.
// Angles rather than speeds: summing angle differences loses nothing to the speed estimate's filter.
//
// It sends, at most `rate` times a second: the pose in the odom frame (`pose`, the controller's feedback by default),
// the same with the speeds as nav_msgs/Odometry (`odom`, for ROS's /odom) and the odom -> base_link transform (`tf`).
// The pose drifts: wheels slip, and the track is never exactly the robot's. Feedback that does not drift (ORB-SLAM3's
// pose, systems/diffbot_slam.graph.yaml) takes its place in the controller.
//
// It serves `reset` (std_srvs/Trigger; /reset_odom through the ROS boundary): the pose starts over at the origin,
// where the robot is now.
#include <cmath>
#include <cstdint>

#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/nav.hpp"
#include "params/drive_hardware.hpp"
#include "params/odom_params.hpp"
#include "types/wheels.hpp"

namespace {
fw::Quaternion yaw_to_quaternion(double yaw) { return {0, 0, std::sin(yaw / 2), std::cos(yaw / 2)}; }

// The angle a wheel turned between two readings: a jump of a whole number of turns is the encoder's angle wrapping
// (the world's joint_state gives it within [-2*pi, 2*pi)), not motion.
double turned(double now, double before) { return std::remainder(now - before, 2 * M_PI); }

class WheelOdom {
  public:
    void on_angles(const fw::Msg<diffbot_fw::WheelAngles>& angles, const diffbot_fw::DriveHardware& hw,
                    const diffbot_fw::OdomParams& p, fw::Optional<fw::PoseStamped>& pose,
                    fw::Optional<fw::Odometry>& odom, fw::Optional<fw::TransformStamped>& tf) {
        const std::int64_t now = angles.stamp().ns;
        if (!have_) {
            last_ = *angles, last_ns_ = sent_ns_ = now, have_ = true;
            return;
        }
        if (now <= last_ns_) return;
        const double dl = turned(angles->left, last_.left) * hw.wheel_radius;
        const double dr = turned(angles->right, last_.right) * hw.wheel_radius;
        const double dt = (now - last_ns_) * 1e-9;
        const double ds = (dl + dr) / 2, dyaw = (dr - dl) / hw.track;
        x_ += ds * std::cos(yaw_ + dyaw / 2);
        y_ += ds * std::sin(yaw_ + dyaw / 2);
        yaw_ = std::remainder(yaw_ + dyaw, 2 * M_PI);
        v_ += 0.2 * (ds / dt - v_), w_ += 0.2 * (dyaw / dt - w_);  // smoothed: the counts are coarse at 500 Hz
        last_ = *angles, last_ns_ = now;

        if ((now - sent_ns_) * 1e-9 < 1.0 / p.rate) return;
        sent_ns_ = now;
        fw::Pose here{{x_, y_, 0}, yaw_to_quaternion(yaw_)};
        pose = fw::PoseStamped{"odom", here};
        fw::Odometry o{"odom", "base_link", {here, {}}, {{{v_, 0, 0}, {0, 0, w_}}, {}}};
        odom = o;
        tf = fw::TransformStamped{"odom", "base_link", {{x_, y_, 0}, here.orientation}};
    }

    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r) {
        x_ = y_ = yaw_ = 0;  // the handlers never run at once: no lock
        std_srvs::srv::Trigger::Response res;
        res.success = true;
        res.message = "odometry reset";
        r.reply(std::move(res));
    }

    void on_activate() { have_ = false, x_ = y_ = yaw_ = v_ = w_ = 0; }  // every start, and a world that starts over

  private:
    bool have_ = false;
    diffbot_fw::WheelAngles last_;
    std::int64_t last_ns_ = 0, sent_ns_ = 0;
    double x_ = 0, y_ = 0, yaw_ = 0, v_ = 0, w_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelOdom,
    INPUTS(("hw", diffbot_fw::DriveHardware, latest), ("params", diffbot_fw::OdomParams, latest)),
    OUTPUTS(("pose", fw::PoseStamped), ("odom", fw::Odometry), ("tf", fw::TransformStamped)),
    ON(("angles", diffbot_fw::WheelAngles, trigger), &WheelOdom::on_angles, USES("hw", "params"),
       EMITS("pose", "odom", "tf")),
    SERVES(("reset", std_srvs::srv::Trigger), &WheelOdom::on_reset),
    ON_ACTIVATE(&WheelOdom::on_activate));
```

- 三個輸出都是 `fw::Optional`：每次都積分，但最多每秒送出 `rate` 次。沒有寫 `fw::Msg` 的輸出沿用觸發輸入的時間戳記。
- `on_reset` 與 `on_angles` 不會同時執行，可以直接修改成員。回覆以 `fw::Responder` 送出，也可以先保存、稍後再回覆。服務的規則見[呼叫連線](../concepts/calls.md)。

埠的型別所需的 ROS 套件，`fw scaffold` 已經加進 `CMakeLists.txt` 與 `package.xml`（`fw/Odometry` 的 `nav_msgs`）。這個檔案另外用到 `std_srvs`，手寫的部分不會自動補上相依套件：在 `CMakeLists.txt` 加上 `find_package(std_srvs REQUIRED)`，把 `${std_srvs_TARGETS}` 加進 `fw_add_blocks(LIBRARIES ...)`；在 `package.xml` 加上 `<depend>std_srvs</depend>`。

## B4.2 ROS 邊界：輸出、TF 與 service

在 `algorithms/io/diffbot_ros.cpp` 補上三個 block。完成後的檔案：

**`algorithms/io/diffbot_ros.cpp`**

```cpp
// The ROS boundary: what comes in from ROS nodes outside the graph, and what goes out to them. Only ports and types:
// the topics and the service's name are the graph's (topics:, service:).
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/nav.hpp"
#include "fw/ros/msgs/std.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros/tf.hpp"

namespace {
// a request the graph did not answer (the odometry's box is down, or too slow): the reply ROS's client gets
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ROS_INPUT(cmd_in, OUTPUTS(("cmd", fw::Twist)));             // teleop: /cmd_vel
FW_REGISTER_ROS_INPUT(goal_in, OUTPUTS(("goal", fw::PoseStamped)));     // RViz's 2D Goal Pose: /goal_pose
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", fw::Bool)));           // /estop: true stops the motors (latched)
FW_REGISTER_ROS_OUTPUT(odom_out, INPUTS(("odom", fw::Odometry, trigger)));  // /odom
FW_REGISTER_TF_OUTPUT(odom_tf, INPUTS(("base", fw::TransformStamped, trigger)));  // odom -> base_link on /tf
FW_REGISTER_ROS_SERVICE_IN(odom_reset_in, std_srvs::srv::Trigger, &reset_failed);   // /reset_odom
```

| block | 作用 |
|---|---|
| `odom_out` | 把 `odom` 發布成一個 topic |
| `odom_tf` | 把 `base` 送到 `/tf`；`frame_id` 與 `child_frame_id` 取自資料本身 |
| `odom_reset_in` | 接收外部對一個 `std_srvs/srv/Trigger` service 的請求，轉交給圖內提供這項服務的 block。請求在圖內失敗或逾時時，`reset_failed` 決定回覆的內容 |
| `goal_in` | B5 的目標，一併先加上 |

開啟 `graphs/drive.graph.yaml`，按畫布工具列的 **Build**（命令選擇區的 `fw: Build` 也要圖在前面）。建置成功時會有訊息說明（通知，或較舊的版本在狀態列顯示幾秒），新的 block 出現在 palette；輸出在 **Output** › **fw build**（`-- GLOB mismatch!` 之類的行是 CMake 發現了新檔案，不是錯誤）。

## B4.3 放上圖

1. 把 `WheelOdom` 拖進 `drive`，命名為 `odom`。`odom.params` 接 `config://odom.yaml`（與 B2 相同，在埠上按右鍵 → **Connect a URI...**）；robot 節點的 **hardware** 拉到 `odom.hw`。
2. 拉線 `motors.encoders` → `odom.angles`。`motors` 在 group `wheel_loop` 裡，group 節點只顯示已經接到 group 外的埠，所以上面還沒有 `motors.encoders`：雙擊 `wheel_loop` 開啟 group 的分頁，在那裡把 `motors.encoders` 拉到 group 外框右側的 `+`。回到圖的分頁，`wheel_loop` 節點多了 `motors.encoders`，把它拉到 `odom.angles`（[控制迴圈：在編輯器裡建立](../concepts/control-loop.md#在編輯器裡建立)）。

   ![左：圖的分頁，wheel_loop 顯示 motors.encoders，接到 odom.angles。右：group 的分頁，motors.encoders 接到外框右側](../img/b4-group-port.png)

3. 把 `odom_reset_in` 拖進 `drive`。它先問 service 名稱（回答 `/reset_odom`），再問 timeout（`1s`：灰字 `2s` 只是範例；外部的 ROS client 沒有可以依循的預設，所以這一題沒有預設值），最後在畫布上為 block 命名：`reset`。拉線 `reset.call` → `odom.reset`。
4. 把 `odom_out` 拖到框外，選 **New box…**。它先問框的名稱（`io`；灰字只是範例），再問 topic（`/odom`，欄位裡已經填好），最後為 block 命名 `ros`。再把 `odom_tf` 拖進 `io`，命名為 `tf`。拉線 `odom.odom` → `ros.odom`、`odom.tf` → `tf.base`。
5. 點選 `odom`，在它詳情的 **Startup taps (saved in graph file)** 下勾選 `pose` 的 **record**。
6. 點 `io` 框的外框。在詳情面板把 `workers` 設為 `1`，在 **Priority** 下把 `scheduling` 選為 `nice`，旁邊的值填 `10`：寫入 `workers: 1` 與 `priority: { nice: 10 }`。

圖檔新增的部分：

```yaml
boxes:
  drive:
    blocks:
      # ...
      odom:       { algorithm: WheelOdom }
      reset:      { ros: odom_reset_in, service: { name: /reset_odom, timeout: 1s } }
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros: { ros: odom_out, topics: { odom: /odom } }
      tf:  { ros: odom_tf }
edges:
  # ...
  - config://odom.yaml       -> odom.params
  - robot://diffbot/hardware -> [motors.hw, pid.hw, kinematics.hw, odom.hw]
  - motors.encoders    -> [estimator.angles, odom.angles]
  - reset.call         -> odom.reset
  - odom.odom          -> ros.odom
  - odom.tf            -> tf.base
taps:
  # ...
  - { output: odom.pose, record: true }
```

除了註解，完成後的圖檔與範例的 [`graphs/drive.graph.yaml`](../../examples/diffbot_fw/graphs/drive.graph.yaml) 相同。

**為何分出 `io` 框。** 所有 block 位於同一個框時效能最好：框內的連線傳遞的是指標，不複製也不序列化。這裡把對外通訊獨立出來，是為了調低它的優先權（`nice: 10`），避免 ROS 的發布與控制迴圈爭用 CPU；`io` 框當掉或卡住時，`drive` 照常執行。代價是 `odom.odom` 與 `odom.tf` 跨框時要序列化，所以它們的型別必須有 `.msg` 形式（`fw::Odometry`、`fw::TransformStamped` 都有）。分框的規則與代價見[行程框與 ROS 邊界](../concepts/boxes-ros.md)。

## B4.4 執行

按 **Run · real**，或在測試世界開著時按 **Run · sim**（[B1.3](b1-robot-sim.md#b13-啟動測試世界)；沒有世界時，兩個框都以 `no simulated world within 10 s` 停下）。開兩個終端機：

```bash
ros2 run teleop_twist_keyboard teleop_twist_keyboard     # 以鍵盤開動機器人
```

開發容器的映像檔沒有 `teleop_twist_keyboard`：以 `sudo apt-get update && sudo apt-get install -y ros-humble-teleop-twist-keyboard` 安裝（要保留就把這個套件加進 `.devcontainer/Dockerfile`），或像 B3 那樣送固定的命令：`ros2 topic pub -r 10 /cmd_vel geometry_msgs/msg/Twist "{linear: {x: 0.2}, angular: {z: 0.5}}"`。

```bash
ros2 topic echo /odom --field pose.pose.position
ros2 run tf2_ros tf2_echo odom base_link
ros2 service call /reset_odom std_srvs/srv/Trigger
```

開一段距離後呼叫 `/reset_odom`，回覆為 `success=True, message='odometry reset'`，`/odom` 的位置回到原點附近。在 sim target 下比較 `/odom` 與真實位姿 `ros2 topic echo /fw/tap/drive/truth/pose --field pose.pose.position`：直線行駛時兩者幾乎相同；原地轉圈多次後，里程計的方向逐漸偏離真值。輪速里程計會漂移，B6 以 ORB-SLAM3 的位姿取代它作為回饋。

## 確認

- `fw check graphs/drive.graph.yaml` 與 `--target sim` 都印出 `ok (2 box(es), 11 block(s))`。
- `ros2 service call /reset_odom std_srvs/srv/Trigger` 的回覆為 `success=True`。
- 機器人停著時，`ros2 run tf2_ros tf2_echo odom base_link` 印出與 `/odom` 相同的位置。

## 延伸閱讀

- [行程框與 ROS 邊界](../concepts/boxes-ros.md)：分框、ROS topic、service 與 TF、優先權
- [呼叫連線](../concepts/calls.md)：`SERVES` 與 `CALLS`
- [Algorithm：class 形式](../concepts/algorithm-class.md#多個處理函式)：多個處理函式

---

上一步：[B3. 輪速控制迴圈與緊急停止](b3-wheel-loop.md)　下一步：[B5. 控制器的插槽](b5-controller-slot.md)
