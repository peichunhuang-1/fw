[fw 教學](../README.md) › [範例教學](README.md) › 4. 定位

# 4. 定位：輪速、GPS 與 EKF

這一步完成後，圖上有三個假感測器與一個融合它們的 EKF，可以觀察到估計的位置隨機器人繞圈。

各項工作依「被依賴者優先」的順序排列：兩個 driver → EKF 的狀態型別 → EKF 的參數 → EKF 的狀態訊息 → EKF 本身 → 放上圖。

## 4.1 輪速與 GPS

兩個 driver 與 `imu_fake` 的做法相同，參數結構也共用 `ekf_nav::FakeParams`。**New block…** 的回答：

| | `wheel_fake` | `gps_fake` |
|---|---|---|
| 種類 | `driver` | `driver` |
| Add parameters | `ekf_nav::FakeParams` | `ekf_nav::FakeParams` |
| Add an output | `odom`，`nav_msgs/msg/Odometry` | `fix`，`sensor_msgs/msg/NavSatFix` |
| 週期 | `20ms` | `200ms` |

`ekf_nav::FakeParams` 現在已經被建置過的 `imu_fake` 使用，所以它列在清單的「ekf_nav」一組，不再標示 `(not built)`。

```bash
fw scaffold wheel_fake --kind driver --input params=ekf_nav::FakeParams --output odom=nav_msgs/msg/Odometry --period 20ms
fw scaffold gps_fake --kind driver --input params=ekf_nav::FakeParams --output fix=sensor_msgs/msg/NavSatFix --period 200ms
```

`wheel_fake` 用到 `nav_msgs`，`fw scaffold` 會替 `CMakeLists.txt` 與 `package.xml` 補上它。本體的寫法與 `imu_fake` 相同，只是送出的訊息不同；將兩個檔案的內容替換為範例專案的版本：

- [`drivers/wheel_fake/wheel_fake.cpp`](../../examples/ekf_nav/drivers/wheel_fake/wheel_fake.cpp)：每筆送出線速度與角速度，輸出 `STREAM(200)`。
- [`drivers/gps_fake/gps_fake.cpp`](../../examples/ekf_nav/drivers/gps_fake/gps_fake.cpp)：送出真正接收器會給的 fix，即假機器人圓周在站點 `site_lat` / `site_lon` 附近的 WGS84 度數，狀態為 `STATUS_FIX`、服務為 `SERVICE_GPS`（公式與模擬世界的 gps 相同：[模擬](../concepts/sim.md)）。它把 `ctx.params<...>()` 移進迴圈，每次取樣都重新讀取，所以參數檔存檔後立即生效（[熱更新](../concepts/params.md#熱更新)）；`dropout_every` 大於 0 時定期中斷 3 秒。

再建立兩個參數檔（之後在畫布上接到 `params` 埠時，也可以用 **Create** 產生再修改）：

**`config/sensors/wheel.yaml`**

```yaml
rate: 50
```

**`config/sensors/gps.yaml`**

```yaml
rate: 5
dropout_every: 120   # a 3 s outage every 2 minutes
```

### 把 GPS 換成本地公尺：GpsLocal

EKF 以公尺計算，fix 卻是度數。`GpsLocal` 把每筆 fix 換成相對於本地原點往東（放在 `latitude`）、往北（放在 `longitude`）的公尺數。原點不在任何參數檔裡設定：它是最初幾筆 fix 的平均。找到時它從輸出 `origin` 送出，寫進 `state://gps_origin`（跨執行保留一筆資料的檔案，見[檔案與 URI](../concepts/files.md)）；下一次啟動時，在 GPS 重新找到原點之前，它從輸入 `saved` 讀回這一個來用，所以前後兩次執行的本地座標一致。兩者都沒有時，它不送任何東西。

| 問題 | 回答 |
|---|---|
| What kind of block | `parameters`，名稱 `GpsLocalParams`：`fixes`（`int`，`5`）、`min_status`（`int`，`0`） |
| What kind of block | `algorithm`、class，名稱 `GpsLocal`：輸入 `fix`（`sensor_msgs/msg/NavSatFix`，trigger）與 `saved`（同型別，latest）、輸出 `local` 與 `origin`（都是 `sensor_msgs/msg/NavSatFix`）、參數 `ekf_nav::GpsLocalParams` |

```bash
fw scaffold GpsLocalParams --kind params --field fixes:int=5 --field min_status:int=0
fw scaffold GpsLocal --kind algorithm --class --input fix=sensor_msgs/msg/NavSatFix:trigger \
    --input params=ekf_nav::GpsLocalParams:latest --input saved=sensor_msgs/msg/NavSatFix:latest \
    --output local=sensor_msgs/msg/NavSatFix --output origin=sensor_msgs/msg/NavSatFix
```

在 `params/gps_local_params.hpp` 補上範圍與說明：`min_status` 是 `NavSatStatus` 的狀態（-1 無定位、0 一般定位、1 SBAS、2 GBAS）。

```cpp
FW_PARAMS(ekf_nav::GpsLocalParams,
          FIELD(fixes, DEFAULT(5), RANGE(1, 1000), DESC("fixes averaged into the origin")),
          FIELD(min_status, DEFAULT(0), RANGE(-1, 2), DESC("the lowest NavSatStatus status a fix may have")))
```

把內容換成 [`algorithms/GpsLocal/GpsLocal.cpp`](../../examples/ekf_nav/algorithms/GpsLocal/GpsLocal.cpp)：`ON_ACTIVATE` 清掉這次要找的原點，最初 `fixes` 筆狀態不低於 `min_status` 的 fix 平均成原點並從 `origin` 送出一次，之後的每筆 fix 都換成相對於它的公尺數；找到之前用 `saved` 讀到的原點。`saved` 寫成 `fw::Optional`，所以沒有接上時照樣執行（只是每次啟動都重新找）。`status.service` 為 0 的 fix（`gps_fake` 改送度數之前就是這樣）會被拒絕，並以錯誤說明原因。它的參數檔：

**`config/gps_local.yaml`**

```yaml
fixes: 5
min_status: 0
```

## 4.2 狀態型別 EkfState

EKF 需要將其狀態送給其他 block，因此需要一個資料型別。**New block…**：

| 問題 | 回答 |
|---|---|
| What kind of block | `type` |
| The new type's C++ name | `EkfState` |
| Add a field ×4 | `x`、`y`、`yaw`、`v`，都是 `double`，預設值 `0` |

```bash
fw scaffold EkfState --kind type --field x:double=0 --field y:double=0 --field yaw:double=0 --field v:double=0
```

介面寫出 `types/ekf_state.hpp`，型別 ID 是 `ekf_nav/EkfState`（`<package>/<名稱>`）。狀態還需要共變異數與更新次數，介面無法產生這兩個欄位，須在檔案中補上：

**`types/ekf_state.hpp`**

```cpp
#pragma once
// EkfState: written by fw scaffold. It is a port's or a resource's type as ekf_nav/EkfState.

#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

struct EkfState {
    double x = 0.0;
    double y = 0.0;
    double yaw = 0.0;
    double v = 0.0;
    double cov[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // of x, y, yaw
    std::uint64_t updates = 0;
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::EkfState, "ekf_nav/EkfState")
```

這是**行程內型別**：任何 C++ 型別都可以，框內以指標傳遞，但沒有序列化的形式，因此不能跨行程框。型別的種類與選擇見[資料型別](../concepts/types.md)。

## 4.3 EKF 的參數

**New block…**，種類 `parameters`，名稱 `EkfParams`，欄位 `q_pos`、`q_yaw`、`r_odom`、`r_gps`（`double`，皆不指定預設值）與 `corr_gain`（`double`，`0.2`）：

```bash
fw scaffold EkfParams --kind params --field q_pos:double --field q_yaw:double --field r_odom:double \
    --field r_gps:double --field corr_gain:double=0.2
```

在 `params/ekf_params.hpp` 補上範圍：

```cpp
FW_PARAMS(ekf_nav::EkfParams,
          FIELD(q_pos, RANGE(0, 10)), FIELD(q_yaw, RANGE(0, 10)),
          FIELD(r_odom, RANGE(0.0001, 100)), FIELD(r_gps, RANGE(0.0001, 1000)),
          FIELD(corr_gain, DEFAULT(0.2), RANGE(0, 1)))
```

並建立它的參數檔：

**`config/ekf.yaml`**

```yaml
# EKF noise
q_pos: 0.01
q_yaw: 0.001
r_odom: 0.05
r_gps: 1.0
corr_gain: 0.2
```

## 4.4 狀態訊息 EkfStatus

EKF 還需要送出一份摘要供 ROS 上的工具檢視。跨行程框或經由 ROS 傳遞的資料必須是 `.msg` 型別，因此這份摘要定義為專案自己的訊息。介面沒有對應的操作，此部分全部手寫。

**`msg/EkfStatus.msg`**

```text
float64 x
float64 y
float64 yaw
float64 cov_trace
uint64 updates
uint64 gps_updates
uint64 corrections
```

在 `CMakeLists.txt` 加入訊息的產生，並把它的函式庫交給 `fw_add_blocks`。新增的是標示 `# new` 的幾行：

```cmake
find_package(ament_cmake REQUIRED)
find_package(fw REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rosidl_default_generators REQUIRED)                                        # new

rosidl_generate_interfaces(${PROJECT_NAME}                                              # new
  msg/EkfStatus.msg)                                                                    # new
rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)   # new

fw_add_blocks(LIBRARIES fw::ros ${own_msgs_target} ${sensor_msgs_TARGETS} ${nav_msgs_TARGETS})   # ${own_msgs_target} is new

ament_package()
```

`package.xml` 在 `<buildtool_depend>ament_cmake</buildtool_depend>` 之後加入：

```xml
  <buildtool_depend>rosidl_default_generators</buildtool_depend>
  <exec_depend>rosidl_default_runtime</exec_depend>
  <member_of_group>rosidl_interface_packages</member_of_group>
```

建置一次（**Build** 或 `colcon build`），訊息的標頭 `<ekf_nav/msg/ekf_status.hpp>` 才會產生。自訂訊息的規則見[自訂訊息](../concepts/types.md#自訂訊息)。

> **注意** 之後從 `rosidl_generate_interfaces` 移除一個 `.msg` 時，先刪除 `build/` 與 `install/` 再建置；否則舊的產生檔會殘留，`ros2 topic echo` 之類的 Python 工具載入這個 package 的訊息時會失敗。

## 4.5 以問答建立 Ekf

**New block…**：

| 問題 | 回答 |
|---|---|
| What kind of block | `algorithm` |
| The new algorithm's name | `Ekf` |
| Add parameters | `ekf_nav::EkfParams` |
| Add an input ×3 | `imu`：`sensor_msgs/msg/Imu`；`odom`：`nav_msgs/msg/Odometry`；`gps`：`sensor_msgs/msg/NavSatFix` |
| Add an output | `state`：`ekf_nav/EkfState` |
| Add an output | `pose`：`geometry_msgs/msg/PoseWithCovarianceStamped` |
| Add an output | `status`：`ekf_nav/msg/EkfStatus` |
| Done | |
| 每個輸入的角色 | 三個都選 `trigger` |

`ekf_nav/msg/EkfStatus` 在上一節建置之後即列於清單的 ROS 訊息中，與其他 package 的訊息相同；建置之前清單中沒有它。清單最後一列的「Other…」永遠顯示，用來輸入清單沒有的型別 ID（不能有空白；`:` 只能是 C++ 名稱裡的 `::`）；`<package>/msg/<名稱>` 形式的 ID `fw scaffold` 都認得，會寫出正確的 C++ 名稱與標頭。

有兩個以上的輸入時，問答逐一詢問每個輸入的角色：`trigger`（資料到達時執行處理函式）、`latest`（其他輸入觸發時讀取最新值）或 `sync`（與其他 sync 輸入依時間戳記配對）。三個感測器的資料各自到達、各自處理，因此皆為 `trigger`。有多個觸發來源時，block 一律寫成 class，每個來源各有一個處理函式。

![所有的埠加入之後：Done 的右側列出它們](../img/ui-wizard-ekf-ports.png)

![按下 Done 之後，逐一詢問每個輸入的角色](../img/ui-wizard-role.png)

```bash
fw scaffold Ekf --kind algorithm --class --input params=ekf_nav::EkfParams:latest \
    --input imu=sensor_msgs/msg/Imu:trigger --input odom=nav_msgs/msg/Odometry:trigger \
    --input gps=sensor_msgs/msg/NavSatFix:trigger --output state=ekf_nav/EkfState \
    --output pose=geometry_msgs/msg/PoseWithCovarianceStamped --output status=ekf_nav/msg/EkfStatus
```

介面寫出 `algorithms/Ekf/Ekf.cpp`（並替 CMake 補上 `geometry_msgs`）。骨架的後半是：

```cpp
namespace {
class Ekf {
  public:
    // One handler of a block runs at a time, so members need no lock. Parameters: its trigger, then USES, then EMITS.
    // An Optional output sends nothing while it stays empty; a handler that never sends one drops it here and from EMITS.
    void on_imu(const sensor_msgs::msg::Imu& imu, const ekf_nav::EkfParams& params, fw::Optional<ekf_nav::EkfState>& state, fw::Optional<geometry_msgs::msg::PoseWithCovarianceStamped>& pose, fw::Optional<ekf_nav::msg::EkfStatus>& status) {
        // TODO: the handler's work
    }
    // on_odom, on_gps: the same
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", geometry_msgs::msg::PoseWithCovarianceStamped), ("status", ekf_nav::msg::EkfStatus)),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), EMITS("state", "pose", "status")),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params"), EMITS("state", "pose", "status")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger), &Ekf::on_gps, USES("params"), EMITS("state", "pose", "status")));
```

每個 `ON(...)` 把一個觸發埠綁到一個處理函式；`USES` 列出它要讀的 `latest` 埠，`EMITS` 列出它可能送出的輸出。處理函式的參數依序是：觸發的輸入、`USES`、`EMITS`。

## 4.6 寫入本體

骨架中每個處理函式都能送出三個輸出，但這個 EKF 的設計不同：三個感測器的處理函式只更新內部狀態，另外由一個每 20 ms 執行一次的處理函式統一送出。這些修改直接在註冊巨集與 class 中進行。將檔案改為：

**`algorithms/Ekf/Ekf.cpp`**

```cpp
#include <algorithm>
#include <cmath>

#include <ekf_nav/msg/ekf_status.hpp>
#include <geometry_msgs/msg/pose_with_covariance_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>

#include "fw/fw.hpp"
#include "params/ekf_params.hpp"
#include "types/ekf_state.hpp"

namespace {
using ekf_nav::msg::EkfStatus;
using geometry_msgs::msg::PoseWithCovarianceStamped;

class Ekf {
  public:
    void on_activate() {  // every start: the local origin, heading as the first IMU message says
        s_ = ekf_nav::EkfState{};
        last_t_ = 0;
        have_yaw_ = false;
        gps_ = 0;
    }
    void on_imu(fw::Msg<sensor_msgs::msg::Imu> m, const ekf_nav::EkfParams& p) {
        if (!have_yaw_) {
            const auto& q = m->orientation;
            s_.yaw = std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
            have_yaw_ = true;
        }
        const double t = static_cast<double>(m.stamp().ns) * 1e-9;
        if (last_t_ > 0 && t > last_t_) {
            const double dt = std::min(t - last_t_, 0.1);
            s_.yaw += m->angular_velocity.z * dt;
            s_.x += s_.v * std::cos(s_.yaw) * dt;
            s_.y += s_.v * std::sin(s_.yaw) * dt;
            s_.cov[0] += p.q_pos * dt;
            s_.cov[4] += p.q_pos * dt;
            s_.cov[8] += p.q_yaw * dt;
        }
        last_t_ = t;
    }
    void on_odom(const nav_msgs::msg::Odometry& o, const ekf_nav::EkfParams& p) {
        const double k = s_.cov[0] / (s_.cov[0] + p.r_odom);
        s_.v += k * (o.twist.twist.linear.x - s_.v);
        ++s_.updates;
    }
    void on_gps(const sensor_msgs::msg::NavSatFix& f, const ekf_nav::EkfParams& p) {
        for (int i : {0, 1}) {
            const double z = i == 0 ? f.latitude : f.longitude;
            double& xi = i == 0 ? s_.x : s_.y;
            double& c = s_.cov[i * 4];
            const double k = c / (c + p.r_gps);
            xi += k * (z - xi);
            c *= (1 - k);
        }
        ++gps_;
        ++s_.updates;
    }
    void on_period(ekf_nav::EkfState& state, PoseWithCovarianceStamped& pose, EkfStatus& status) {
        state = s_;
        pose.header.frame_id = "map";
        pose.pose.pose.position.x = s_.x;
        pose.pose.pose.position.y = s_.y;
        pose.pose.pose.orientation.z = std::sin(s_.yaw / 2);
        pose.pose.pose.orientation.w = std::cos(s_.yaw / 2);
        pose.pose.covariance[0] = s_.cov[0];
        pose.pose.covariance[7] = s_.cov[4];
        pose.pose.covariance[35] = s_.cov[8];
        status.x = s_.x;
        status.y = s_.y;
        status.yaw = s_.yaw;
        status.cov_trace = s_.cov[0] + s_.cov[4] + s_.cov[8];
        status.updates = s_.updates;
        status.gps_updates = gps_;
    }

  private:
    ekf_nav::EkfState s_;
    double last_t_ = 0;
    bool have_yaw_ = false;
    std::uint64_t gps_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(Ekf,
    INPUTS(("params", ekf_nav::EkfParams, latest)),
    OUTPUTS(("state", ekf_nav::EkfState), ("pose", PoseWithCovarianceStamped), ("status", EkfStatus)),
    ON_ACTIVATE(&Ekf::on_activate),
    ON(("imu", sensor_msgs::msg::Imu, trigger), &Ekf::on_imu, USES("params"), MAX_WAIT(fw::unbounded)),
    ON(("odom", nav_msgs::msg::Odometry, trigger), &Ekf::on_odom, USES("params")),
    ON(("gps", sensor_msgs::msg::NavSatFix, trigger, QUEUE(16, drop_oldest)), &Ekf::on_gps, USES("params")),
    ON_PERIOD(20ms, &Ekf::on_period, EMITS("state", "pose", "status")));
```

與骨架相比，手寫加入的部分與說明它們的章節如下：

| 修改 | 說明 |
|---|---|
| 三個 `ON` 去掉 `EMITS`，處理函式也去掉輸出的參數 | [多個處理函式](../concepts/algorithm-class.md#多個處理函式) |
| `ON_PERIOD(20ms, ...)`：定時送出三個輸出 | [ON_PERIOD](../concepts/algorithm-class.md#on_period) |
| `ON_ACTIVATE`：每次啟動（在模擬世界裡也包括世界重來時）設定初始狀態，即本地原點 | [生命週期回呼與資料結束](../concepts/algorithm-class.md#生命週期回呼與資料結束) |
| `on_imu` 的參數改為 `fw::Msg<T>`，以讀取時間戳記 | [參數的順序與形式](../concepts/algorithm-function.md#參數的順序與形式) |
| `gps` 的 `QUEUE(16, drop_oldest)` | [佇列](../concepts/algorithm-function.md#佇列) |
| `imu` 的 `MAX_WAIT(fw::unbounded)` | [等待時間的偵測](../concepts/algorithm-class.md#等待時間的偵測) |

同一個 block 的處理函式不會同時執行，因此成員 `s_` 不需要加鎖（[執行緒與重入](../concepts/basics.md#執行緒與重入)）。

> **限制** 問答目前不能表達下列項目，需要在產生的檔案中自行加入：已有 trigger 輸入的 block 再加定時處理函式（`ON_PERIOD`）、`SERVES` 與 `CALLS`、`ON_CONFIGURE` 與 `ON_EOS`、輸入的 `QUEUE` 與 `MAX_WAIT`、輸出的 `STREAM`。block 建立之後，介面也不能再為它加埠；修改埠就是修改註冊巨集，修改後重新建置，畫布即隨之更新。

存檔後按 **Build**。

## 4.7 放上圖

開啟 `graphs/nav.graph.yaml`：

1. 把 `wheel_fake` 與 `gps_fake` 拖進 `sense`，命名為 `wheel` 與 `gps`；`GpsLocal` 也拖進去，命名為 `gps_local`。
2. 把 `Ekf` 拖到框外的空白處。介面列出既有的框與「New box…」；選「New box…」並輸入 `est`，block 命名為 `ekf`。畫面放大而找不到框外的空白處時，先以滾輪縮小。
3. 在 `wheel.params`、`gps.params`、`gps_local.params`、`ekf.params` 上按右鍵 → **Connect a URI...**，分別接上 `config://sensors/wheel.yaml`、`config://sensors/gps.yaml`、`config://gps_local.yaml`、`config://ekf.yaml`。介面先列出圖上已有的 URI（用於將同一個 URI 接到第二個埠；已被讀取的排前面，只被寫入的 `state://` 也在，`out://` 不列給輸入），再列出專案裡已經存在、但圖上還沒有的檔案：`config/` 的 yaml 與 `state/` 的狀態檔（標示 `a file of the project, not on the graph yet`；例如前面手寫的參數檔，或刪掉一個 block 後隨它一起從圖上消失的 URI），最後一列是「New URI…」，輸入框預先填好 `config://`。這四個檔案前面都已建立，直接從清單選；還沒建立的選「New URI…」再輸入。
4. 拉四條線：`imu.imu` → `ekf.imu`、`wheel.odom` → `ekf.odom`、`gps.fix` → `gps_local.fix`、`gps_local.local` → `ekf.gps`。兩端的型別不同時，埠變成紅色並顯示兩邊的型別，放開後不會建立連線。
5. 把原點接到 `state://`：在 `gps_local.saved` 上 **Connect a URI...** → 「New URI…」，輸入 `state://gps_origin`；在輸出 `gps_local.origin` 上 **Connect a URI...**，從清單選同一個 `state://gps_origin`。
6. 按 **Auto layout**。

從 `sense` 到 `est` 的連線跨越行程框，畫成虛線：資料在此處序列化後經由 ROS 2 傳遞。三個感測器的輸出都是 `.msg` 型別，因此可以跨框。

![這一步完成後的畫布：左上是四個參數檔的 URI 節點，虛線是跨框的連線](../img/ui-canvas-stage4.png)

圖檔現在是：

**`graphs/nav.graph.yaml`**

```yaml
version: 1
ros_distro: "humble"
boxes:
  sense:
    blocks:
      imu: { driver: imu_fake }
      wheel: { driver: wheel_fake }
      gps: { driver: gps_fake }
      gps_local: { algorithm: GpsLocal }
  est:
    blocks:
      ekf: { algorithm: Ekf }
edges:
  - config://sensors/imu.yaml -> imu.params
  - config://sensors/wheel.yaml -> wheel.params
  - config://sensors/gps.yaml -> gps.params
  - config://gps_local.yaml -> gps_local.params
  - state://gps_origin -> gps_local.saved
  - gps_local.origin -> state://gps_origin
  - config://ekf.yaml -> ekf.params
  - imu.imu -> ekf.imu
  - wheel.odom -> ekf.odom
  - gps.fix -> gps_local.fix
  - gps_local.local -> ekf.gps
```

## 確認

按 **Run**。兩個框都顯示 `active`。點選 `ekf`，詳情面板列出三個輸入的頻率（約 200、50、5 Hz）、每個處理函式的執行時間，以及三個輸出各 50 Hz。

要檢視輸出的內容，在詳情面板把輸出 `status` 下方的 **publish** 打勾。這是一個 **tap**：將圖內的一個輸出另外發布為 ROS topic，不需要修改圖檔，也不需要重新啟動。然後在終端機：

```text
$ ros2 topic echo --once /fw/tap/est/ekf/status
x: 7.7897743645764885
y: 6.18571137756813
yaw: 2.256484427548233
cov_trace: 1.1271287895380568
updates: 339
gps_updates: 20
corrections: 0
---
```

`x`、`y` 落在半徑 10 的圓上，並隨時間前進。本地座標從機器人最初幾筆 fix 的位置（圓的最東點）開始，所以圓心大約在 $(-10, 0)$。不使用畫布時，在圖檔末尾加上下列兩行後再 `fw launch`，效果相同：

```yaml
taps:
  - { output: ekf.status, publish: true }
```

框內的連線不是 ROS topic，`ros2 topic list` 中看不到它們；跨框的三條連線則會出現在 `/fw/sense/...` 之下。tap 的說明見 [tap](../concepts/recording.md#tap)。

## 延伸閱讀

- [觸發](../concepts/basics.md#觸發)、[資料的所有權與零複製](../concepts/basics.md#資料的所有權與零複製)
- [Algorithm：class 形式](../concepts/algorithm-class.md)
- [資料型別](../concepts/types.md)

---

上一步：[3. 第一個 driver](03-first-driver.md)　下一步：[5. 接上 ROS](05-ros.md)
