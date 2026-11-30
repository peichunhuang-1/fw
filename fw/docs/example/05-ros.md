[fw 教學](../README.md) › [範例教學](README.md) › 5. 接上 ROS

# 5. 接上 ROS：topic 與 service

這一步完成後，EKF 的結果發布在 ROS topic `/nav/pose` 與 `/nav/status`，並可以用 ROS service `/nav/reset` 重設 EKF。對外的通訊放在自己的行程框 `io`。

圖內的埠不是 ROS topic。與圖外的 ROS 節點通訊時，在圖上放置 **ROS 邊界**的 block：它的一側是圖內的埠，另一側是 ROS 的 topic、service 或 TF。程式碼只宣告埠與型別，topic 與 service 的名稱寫在圖上。

## 5.1 ROS 邊界的 block

`New block…` 沒有 ROS 邊界這個種類，因此此檔案以手寫完成。它可以放在 `algorithms/` 下的任何子資料夾：

**`algorithms/io/nav_ros.cpp`**

```cpp
// The ROS boundary: ports and types only, names are in the graph
#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <std_srvs/srv/trigger.hpp>

#include "fw/fw.hpp"
#include "fw/ros/service.hpp"
#include "fw/ros_io.hpp"

namespace {
void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
}  // namespace

FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger)));
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
```

- `nav_ros_out` 把兩個輸入各發布成一個 topic。
- `nav_reset_in` 接收外部對一個 `std_srvs/srv/Trigger` service 的請求，轉交給圖內提供這項服務的 block。請求在圖內失敗或逾時時，`reset_failed` 決定回覆的內容。

這個檔案用到 `std_srvs`，手寫的檔案不會自動補上相依套件。在 `CMakeLists.txt` 加上 `find_package(std_srvs REQUIRED)`，並把 `${std_srvs_TARGETS}` 加進 `fw_add_blocks(LIBRARIES ...)`；在 `package.xml` 加上 `<depend>std_srvs</depend>`。

## 5.2 讓 Ekf 提供重設服務

block 以 `SERVES` 提供一項服務。在 `algorithms/Ekf/Ekf.cpp` 加入三處：

```cpp
#include <std_srvs/srv/trigger.hpp>          // with the other includes
```

```cpp
    // in class Ekf, after on_period
    void on_reset(const std_srvs::srv::Trigger::Request&, fw::Responder<std_srvs::srv::Trigger> r) {
        s_ = ekf_nav::EkfState{};  // back to the local origin; the heading from the next IMU message
        have_yaw_ = false;
        std_srvs::srv::Trigger::Response res;
        res.success = true;
        res.message = "ekf reset";
        r.reply(std::move(res));
    }
```

```cpp
    // the last two lines of the registration
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")),
    SERVES(("reset", std_srvs::srv::Trigger), &Ekf::on_reset));
```

`on_reset` 與其他處理函式一樣不會與它們同時執行，因此可以直接修改 `s_`。服務與呼叫的規則見[呼叫連線](../concepts/calls.md)。

按 **Build**。畫布上的 `ekf` 多了一個 `reset` 埠，面板的 `ros` 一組多了 `nav_ros_out` 與 `nav_reset_in`。

## 5.3 放上圖

放下 ROS 邊界的 block 時，介面會先詢問它對外的名稱，再把答案寫進圖檔。topic 類的 block 逐一詢問每個埠的 topic，輸入框預先填入 `/<埠名>`；service 類的 block 詢問 service 名稱，接收外部請求的一方還會詢問 `timeout`，這一題沒有預設值。在任何一題按 Esc，block 即不會加入。

1. 把 `nav_reset_in` 拖進 `est`，命名為 `reset`；service 名稱回答 `/nav/reset`，timeout 回答 `2s`。
2. 把 `nav_ros_out` 拖到框外，選「New box…」，輸入 `io`，命名為 `ros`；兩個埠的 topic 依序回答 `/nav/pose`、`/nav/status`。
3. 拉線：`ekf.pose` → `ros.pose`、`ekf.status` → `ros.status`、`reset.call` → `ekf.reset`。

圖檔多了這些內容：

```yaml
boxes:
  est:
    blocks:
      ekf: { algorithm: Ekf }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
  io:
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status } }
edges:
  # ...
  - ekf.pose -> ros.pose
  - ekf.status -> ros.status
  - reset.call -> ekf.reset
```

少了名稱時，`fw check` 會回報，例如：

```text
ROS output port 'ros.pose' is not bound to a topic (ros["pose"].topic)
ros_service_in 'reset' needs a timeout (service.timeout): external ROS clients have no default to follow, so the framework does not choose one (§4.7)
```

這些名稱之後都在介面上修改：點選 `ros` 或 `reset`，詳情面板的上方列出它的每個 topic（或 service 的 `name` 與 `timeout`），旁邊的 **Change…** 再問一次；在 block 上按右鍵 → **ROS topics...** 也一樣。程式碼之後替 ROS 邊界的 block 加了埠時（第 6、8 步），新埠的 topic 在面板上標成紅色的 `not set`，按它旁邊的 **Set…**，或直接雙擊這個 block，介面就詢問還沒命名的那幾個。

**為何分出 `io` 框。** 所有 block 位於同一個框時效能最佳。此處將對外通訊獨立出來，是為了之後能調低其優先權，避免與核心運算爭用 CPU（第 9 步）。`ekf.pose` 與 `ekf.status` 都是 `.msg` 型別，因此可以跨框；`ekf.state` 是行程內型別，只能留在 `est`。分框的規則與代價見[行程框與 ROS 邊界](../concepts/boxes-ros.md)。

## 確認

按 **Run**，三個框都顯示 `active`。在終端機：

```text
$ ros2 topic hz /nav/pose
average rate: 49.972
$ ros2 topic echo --once /nav/status
x: 3.0042123860397156
y: 9.489202982497014
yaw: 2.8170988282520337
cov_trace: 1.1034361007829685
updates: 633
gps_updates: 48
corrections: 0
---
$ ros2 service call /nav/reset std_srvs/srv/Trigger
response:
std_srvs.srv.Trigger_Response(success=True, message='ekf reset')
```

上一步用於觀察的 tap 已不再需要；若在圖檔中加入了 `taps:`，可以刪除。

到這裡的圖與範例專案的 [`graphs/step1.graph.yaml`](../../examples/ekf_nav/graphs/step1.graph.yaml) 相同（範例的 `nav_ros_out` 多了之後才加入的兩個埠）。

## 延伸閱讀

- [ROS topic](../concepts/boxes-ros.md#ros-topic)：QoS、訂閱外部 topic、時間戳記的轉換
- [ROS service 與 TF](../concepts/boxes-ros.md#ros-service-與-tf)
- [呼叫連線](../concepts/calls.md)

---

上一步：[4. 定位](04-ekf.md)　下一步：[6. 光達與地圖](06-mapping.md)
