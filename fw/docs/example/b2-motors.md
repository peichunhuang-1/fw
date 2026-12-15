[fw 教學](../README.md) › [範例教學](README.md) › B2. 馬達與編碼器

# B2. 馬達與編碼器

這一章完成後，圖上有代表兩個馬達與編碼器的 device `Motors`，每 2 ms 讀一次兩輪的角度。real target 下它是桌上的馬達模型，sim target 下由測試世界的編碼器與馬達取代；兩者送出的資料型別相同。

這一章用到這些前面沒有用過的東西：

- **自訂型別**與 **TypeAdapter**：兩輪的角度、轉速、力矩是專案自己的型別，跨框或與世界交換時以 `sensor_msgs/msg/JointState` 傳送
- **device**：代表實體連線的 block，唯一呼叫硬體的程式：讀編碼器、寫馬達
- **`FW_HARDWARE` 與 `robot://`**：輪半徑、力矩上限等屬於機器人的數值，由 `robot.yaml` 整包送進 block
- **綁定**（`sim:`）：sim target 下 device 的哪個埠對應世界的哪個資源

## B2.1 兩輪的型別

左右輪的三種量各是一個型別。它們只有兩個欄位，但分開宣告，讓連線的型別檢查能分出角度、轉速與力矩，誤接時建置後的 `fw check` 就會指出。

**`types/wheels.hpp`**

```cpp
#pragma once
// The two wheels' quantities, left and right. WheelAngles is what the motors device reads (the encoders), WheelTorques
// what it is written (the motors), and WheelSpeeds what the wheel loop passes along: a measured speed or a setpoint.
// Each crosses boxes, taps and the simulated world as a sensor_msgs/msg/JointState (types/wheels_ros.hpp): angles
// as positions, speeds as velocities, torques as efforts, so the device binds to the robot's encoders and motors.

#include "fw/fw.hpp"

namespace diffbot_fw {

struct WheelAngles {
    double left = 0;   // rad, as the encoder counts it from where it started
    double right = 0;
};

struct WheelSpeeds {
    double left = 0;   // rad/s
    double right = 0;
};

struct WheelTorques {
    double left = 0;   // N*m at the wheel
    double right = 0;
};

}  // namespace diffbot_fw

#include "types/wheels_ros.hpp"
FW_REGISTER_TYPE(diffbot_fw::WheelAngles, "diffbot_fw/WheelAngles", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(diffbot_fw::WheelSpeeds, "diffbot_fw/WheelSpeeds", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(diffbot_fw::WheelTorques, "diffbot_fw/WheelTorques", sensor_msgs::msg::JointState)
```

`FW_REGISTER_TYPE` 的第三個引數是型別的 **`.msg` 形式**。只在同一個框內傳遞的型別不需要它；這三個型別要跨框、要能 tap，也要與世界交換（世界的編碼器送出 `JointState`，馬達接收 `JointState`），所以要有。轉換寫成 `rclcpp::TypeAdapter`，三個型別各對應 `JointState` 的一個欄位：

**`types/wheels_ros.hpp`**

```cpp
#pragma once
// The TypeAdapters of diffbot_fw/WheelAngles, WheelSpeeds and WheelTorques: each crosses to the world (and between
// boxes) as a sensor_msgs/msg/JointState of the joints left and right (robots/diffbot/robot.yaml).
// types/wheels.hpp includes this after the structs, before their FW_REGISTER_TYPE.
//
// WheelAngles <-> position: the encoders (joint_state). WheelSpeeds <-> velocity. WheelTorques <-> effort: the motors
// (joint_effort).
// header.stamp is not set here: fw writes the envelope's stamp into it when sent, and reads it back when received.

#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <rclcpp/type_adapter.hpp>
#include <sensor_msgs/msg/joint_state.hpp>

namespace diffbot_fw::joints {
// A TypeAdapter is static (it cannot read the graph), so the joints' names are here: they are robot.yaml's.
inline const char* const kLeft = "left";
inline const char* const kRight = "right";

inline void to_ros(double left, double right, std::vector<double> sensor_msgs::msg::JointState::*field,
                   sensor_msgs::msg::JointState& dst) {
    dst.name = {kLeft, kRight};
    dst.position.clear();
    dst.velocity.clear();
    dst.effort.clear();
    dst.*field = {left, right};
}

// The values of left and right in one of the message's fields; a message without either joint, or whose field
// does not have a value for each name, throws std::invalid_argument
inline void from_ros(const sensor_msgs::msg::JointState& src, std::vector<double> sensor_msgs::msg::JointState::*field,
                     const char* what, double& left, double& right) {
    const auto& v = src.*field;
    if (v.size() != src.name.size())
        throw std::invalid_argument("JointState: " + std::to_string(src.name.size()) + " names and " +
                                    std::to_string(v.size()) + " " + what);
    bool got_l = false, got_r = false;
    for (std::size_t i = 0; i < src.name.size(); ++i) {
        if (src.name[i] == kLeft) left = v[i], got_l = true;
        else if (src.name[i] == kRight) right = v[i], got_r = true;
    }
    if (!got_l || !got_r) throw std::invalid_argument(std::string("JointState: no joint ") + (got_l ? kRight : kLeft));
}
}  // namespace diffbot_fw::joints

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelAngles, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelAngles;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::position, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::position, "positions", dst.left, dst.right);
    }
};

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelSpeeds, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelSpeeds;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::velocity, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::velocity, "velocities", dst.left, dst.right);
    }
};

template <>
struct rclcpp::TypeAdapter<diffbot_fw::WheelTorques, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = diffbot_fw::WheelTorques;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        diffbot_fw::joints::to_ros(src.left, src.right, &ros_message_type::effort, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        diffbot_fw::joints::from_ros(src, &ros_message_type::effort, "efforts", dst.left, dst.right);
    }
};
```

- 轉換只處理內容；`header.stamp` 由 fw 依資料的時間戳記寫入與讀回。
- 世界送來的 `JointState` 缺了某個輪子時，`convert_to_custom` 拋出例外，fw 丟棄這筆並記錄原因，不會把 0 當成量測值。

只有一個型別時，`fw scaffold <Name> --kind type --field ... --to sensor_msgs/msg/JointState` 會一次寫出結構、adapter 的骨架與 `FW_REGISTER_TYPE`；三個型別共用轉換函式，所以這裡手寫。這兩個檔案用到 `sensor_msgs`：在 `CMakeLists.txt` 加上 `find_package(sensor_msgs REQUIRED)`，並把 `fw::ros ${sensor_msgs_TARGETS}` 加進 `fw_add_blocks(LIBRARIES ...)`；在 `package.xml` 加上 `<depend>sensor_msgs</depend>`。（下一節的 `fw scaffold` 用到 ROS 型別時也會自動補上。）TypeAdapter 的規則見[資料型別](../concepts/types.md#typeadapter)。

## B2.2 硬體參數與馬達模型的參數

**機器人的尺寸。** 輪半徑、輪距、最高轉速與力矩上限屬於機器人：換一台機器人時它們跟著換，所以不放在專案的參數檔，而是宣告成 `FW_HARDWARE` 結構，值由 robot 節點的 **hardware** 埠送進來。**New block…**，種類 `hardware`，名稱 `DriveHardware`，欄位都是 `double`，各附單位：

```bash
fw scaffold DriveHardware --kind hardware --field wheel_radius:double:m --field track:double:m \
    --field max_speed:double:rad/s --field max_torque:double:N*m
```

產生的 `params/drive_hardware.hpp` 可以直接使用；範例另外替每個欄位加上 `DESC`（參數結構也一樣，範例補上了 `RANGE` 與註解，這些不影響本教學的結果）：

```cpp
FW_HARDWARE(diffbot_fw::DriveHardware,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m"), DESC("between the wheels' contact points")),
            FIELD(max_speed, UNIT("rad/s"), DESC("the top speed a wheel is commanded")),
            FIELD(max_torque, UNIT("N*m"), DESC("the most torque a motor gives, at the wheel")))
```

`FW_HARDWARE` 的欄位沒有預設值。fw 依名稱在機器人的 `hardware:` 找同名項目，並換算單位：`robot.yaml` 的 `wheel_radius` 是 `50 mm`，block 收到的是 `0.05`（欄位的單位是 `m`）。找不到或單位不相容時是 `fw check` 的錯誤。

**馬達模型。** 這個範例沒有真的馬達，real target 下的 device 以一個模型代替馬達控制器，它的參數是一般的參數結構：

```bash
fw scaffold BenchParams --kind params --field inertia:double=0.01 --field damping:double=0.02 \
    --field friction:double=0.05 --field encoder_cpr:int=4096
```

**`config/bench.yaml`**

```yaml
# The bench's motor model (real target only: in the world, the world's motors). The test world's --motor 0.01,0.02,0.05
# and --encoder-cpr 4096 are the same motors.
inertia: 0.01
damping: 0.02
friction: 0.05
encoder_cpr: 4096
```

模型本身（`BenchMotors`：慣量、阻尼與摩擦的積分，以及以整數計數讀出角度）與 fw 無關，從範例複製，如 [B1.2](b1-robot-sim.md#b12-描述機器人) 在你本機的終端機執行（`<fw>` 是你 clone 的 fw）：

```bash
mkdir -p devices/Motors
cp <fw>/examples/diffbot_fw/devices/Motors/bench_motors.hpp devices/Motors/
```

它與測試世界的 `--motor` 是同一個模型，所以在 real target 下調好的增益，在測試世界裡也成立。

## B2.3 device：Motors

**New block…**，種類 `device`，名稱 `Motors`：

| 問題 | 回答 |
|---|---|
| Add parameters | `diffbot_fw::BenchParams`，再加一個 `hw`：`diffbot_fw::DriveHardware` |
| Add an output（它讀的東西） | `encoders`：`diffbot_fw/WheelAngles` |
| Add an input（它寫的東西） | `torque`：`diffbot_fw/WheelTorques` |
| How often it reads outside a group | 留空（B3 把它放進 group，由 group 決定週期） |

```bash
fw scaffold Motors --kind device --input params=diffbot_fw::BenchParams:latest \
    --input hw=diffbot_fw::DriveHardware:latest --input torque=diffbot_fw/WheelTorques \
    --output encoders=diffbot_fw/WheelAngles
```

要先寫好 B2.1 的型別與 B2.2 的兩個結構：fw 找不到的型別會以 `TODO_…`（`TODO_diffbot_fw_WheelAngles`）寫進骨架，無法建置，`fw scaffold` 也會發出警告（`warning: fw cannot name diffbot_fw/WheelAngles`）。骨架寫在 `devices/Motors/Motors.cpp`，有 `open` / `close`（開關連線）、`read`（讀一次）與寫力矩的函式。模型不需要開關連線，所以拿掉 `open` / `close`，參數改由 `read` 使用：

**`devices/Motors/Motors.cpp`**

```cpp
// Motors: the device of the two motors and their encoders, the only block that talks to them. In the group wheel_loop
// it is read first each cycle (the encoders' angles); what WheelPid sends it (the torques) is written at once.
//
// Under the sim target the framework swaps it for a bridge to the robot's encoders (joint_state) and motors
// (joint_effort): graphs bind it with sim: { encoders: encoders, torque: motors }. Under the real target this example
// has no hardware, so the controller is the bench's model (bench_motors.hpp); a real robot's device would open its
// serial link in ON_CONFIGURE, read the encoders in read() and send the torques in write().
#include "devices/Motors/bench_motors.hpp"
#include "fw/fw.hpp"
#include "params/bench_params.hpp"
#include "params/drive_hardware.hpp"
#include "types/wheels.hpp"

namespace {
class Motors {
  public:
    void read(fw::ReadContext& ctx, const diffbot_fw::BenchParams& p, const diffbot_fw::DriveHardware& hw) {
        bench_.advance(ctx.now().ns, p, hw.max_torque);
        ctx.emit("encoders", bench_.encoders(p.encoder_cpr), ctx.now());
    }
    void write(const diffbot_fw::WheelTorques& t) { bench_.command(t); }

  private:
    diffbot_fw::BenchMotors bench_;
};
}  // namespace

FW_REGISTER_DEVICE(Motors,
    INPUTS(("params", diffbot_fw::BenchParams, latest), ("hw", diffbot_fw::DriveHardware, latest)),
    OUTPUTS(("encoders", diffbot_fw::WheelAngles)),
    ON_READ(&Motors::read, USES("params", "hw")),
    ON(("torque", diffbot_fw::WheelTorques, trigger), &Motors::write));
```

- `read` 每次被呼叫只讀一筆就返回，不自己跑迴圈；`ctx.now()` 是這次讀取的 ROS 時間，也當作資料的時間戳記。
- `write` 在力矩送到時，於送出端的執行緒上當場呼叫，不經過佇列。`read` 與 `write` 不會同時執行，成員不需要加鎖。
- 換成真的馬達時只改這個檔案：`ON_CONFIGURE` 開啟 serial 或 CAN 連線，`read` 讀編碼器，`write` 送出力矩。圖與其他 block 都不必改。

專案現在有自己的 block，`fw new` 附的三個範例 block 可以刪除了：

```bash
rm -r drivers/example_count drivers/example_pulse algorithms/example
```

按畫布工具列上的 **Build**（先開任一張圖，例如 `graphs/drive.graph.yaml`），或在圖在前景時執行命令面板的 `fw: Build`，或在終端機執行 `colcon build`。device 的完整規則見 [Device 與致動者](../concepts/device.md#device)。

## B2.4 放上圖

開啟 `graphs/drive.graph.yaml`，切到 **Real**：

1. 把 `Motors` 拖進 `drive` 框，命名為 `motors`。
2. `motors.params` 接上 `config://bench.yaml`（在埠上按右鍵 → **Connect a URI...**）。
3. 從 robot 節點的 **hardware** 埠拉到 `motors.hw`。這個埠只接得上 `FW_HARDWARE` 型別的輸入；拉到其他輸入時放不下去，滑鼠旁會說明原因。
4. 點選 `motors`，在詳情面板的 **Startup taps (saved in graph file)** 勾選 `encoders` 的 **publish**。

`fw check` 這時回報 `device 'motors' (Motors) has no period`：device 不在 group 裡時，要由圖指定多久讀一次。畫布沒有這一項，按分頁標題列的 **Open the graph as text** 圖示（命令面板的 `fw: Open the graph as text`），在 `motors` 加上 `period: 2ms`。B3 把它放進 group 之後，這一項會拿掉。

此時 `fw check` 只剩一則錯誤，前面標著 `sim target:`：

```text
error: sim target: device 'motors' would open its hardware under the sim target; bind its ports to the world (sim: { <port>: <resource> }), or give it targets: [real]
```

device 代表硬體，在世界裡執行時不能去開啟真的硬體，所以 sim target 下它一定要綁到世界（driver 沒有綁定只是警告：它讀的可能是檔案）。切到 **Sim**，從 `motors.encoders` 拉到 robot 節點的感測器 `encoders`，再從 robot 節點的致動器 `motors` 拉到 `motors.torque`。圖檔的內容：

**`graphs/drive.graph.yaml`**

```yaml
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
boxes:
  drive:
    blocks:
      truth:  { sim: { pose: truth/base_link }, targets: [sim] }
      motors: { device: Motors, period: 2ms, sim: { encoders: encoders, torque: motors } }
edges:
  - config://bench.yaml      -> motors.params
  - robot://diffbot/hardware -> motors.hw
taps:
  - { output: truth.pose, publish: true }
  - { output: motors.encoders, publish: true }
```

sim target 下 `motors` 換成一個 bridge（`fw/sim/Device`）：它的 `encoders` 是世界的 `/r1/encoders`，送到 `torque` 的值發布到 `/r1/motors/cmd`，兩邊都經由 B2.1 的 TypeAdapter 轉換。`motors.params` 與 `motors.hw` 在 sim target 下不使用。點選 `motors`，詳情面板的 **Sim binding** 列出每個綁定。

## B2.5 執行

**Run · real**，再看編碼器：

```bash
ros2 topic echo --once /fw/tap/drive/motors/encoders --field position
```

```text
array('d', [0.0, 0.0])
---
```

還沒有 block 寫入力矩，輪子不動。測試世界還開著時（[B1.3](b1-robot-sim.md#b13-啟動測試世界)；若已經停掉，**Sim** 下的 robot 節點會顯示 `no world running`，照該節再啟動一次），按 **Stop**，切到 **Sim**，按 **Run · sim**，結果相同，只是資料來自世界。點選 `motors`，詳情面板計數寫入次數（0）與讀取次數，`encoders` 這一列顯示速率：real target 下約 500 /s；sim target 下 device 跟著世界的步調讀，是 500 /s 乘上 robot 節點顯示的 `/clock` 倍率（`0.50×` 時約 250 /s）。

## 確認

- `fw check graphs/drive.graph.yaml` 與 `fw check graphs/drive.graph.yaml --target sim` 都印出 `ok (1 box(es), 2 block(s))`，另有一則警告 `input 'motors.torque' is not connected`：還沒有 block 寫入力矩，B3 接上。
- 兩個 target 下 `/fw/tap/drive/motors/encoders` 都有資料，位置都是 0。

## 延伸閱讀

- [Device 與致動者](../concepts/device.md)
- [資料型別](../concepts/types.md#typeadapter)：TypeAdapter
- [模擬](../concepts/sim.md#把-block-綁到世界)：把 block 綁到世界、硬體參數

---

上一步：[B1. 機器人與測試世界](b1-robot-sim.md)　下一步：[B3. 輪速控制迴圈與緊急停止](b3-wheel-loop.md)
