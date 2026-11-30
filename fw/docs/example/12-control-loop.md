[fw 教學](../README.md) › [範例教學](README.md) › 12. 控制迴圈

# 12. 控制迴圈：輪速控制

這一步完成後，任務送出的速度命令 `/nav/cmd_vel` 不只發布到 ROS，也真的轉成兩個輪子的轉速，送到馬達。讀回輪速、計算、送出命令三件事每 10 ms 依序跑一次，並量測抖動；命令中斷或收到 `/nav/estop` 時，馬達會自動停下。同一個控制迴圈在 real 下推動假的馬達控制器，在 sim 下推動世界裡 rover 的四個輪子（[第 11 步](11-sim.md)）。

這一步用到這些前面沒有用過的東西：

- **device**：代表實體連線的 block，唯一呼叫硬體的程式。這裡是馬達控制器 `WheelBus`：讀回輪速、寫入命令
- **致動者**：寫 device 的 algorithm，這裡是 `WheelMotors`：把命令限制在範圍內。框架保證它一定有安全停止
- **group**：讓幾個 block 在自己的執行緒上每個週期依序執行，這裡是 `drive_loop`
- **硬體參數**：輪半徑、輪距、最高轉速屬於機器人，不屬於演算法。它們只寫在 `robot.yaml`，block 用一個 `FW_HARDWARE` 型別的輸入，從 `robot://rover/hardware` 整包接收
- **TypeAdapter**：專案自己的型別（`WheelSpeeds`、`MotorCommand`）以世界的訊息（`JointState`）傳送的轉換

![行程框 drive 裡收合成一個節點的 group drive_loop、緊急停止的 ROS 輸入 estop，以及接到 speed 的 mission](../img/ui-canvas-stage11.png)

圖是編輯器的畫布。洋紅色虛線的節點是 group `drive_loop`，裡面是 `wheels`、`speed`、`motors` 三個 block；畫布把 group 收合成一個節點，標題寫著它的週期，節點上的 port 是連到 group 外的那些，寫成 `block.port`。`speed.target` 是 latest 輸入，可以來自 group 外的 `mission.cmd`；`motors.estop` 是緊急停止的輸入，也可以來自 group 外，而且一到就處理。

real 下的馬達控制器是模擬的：`WheelBus` 記住命令，並讓轉速以一階延遲跟上命令。換成真的馬達控制器時，只改 `WheelBus` 的 `read` 與 `write`，改成經由 serial / CAN 連線讀寫；`WheelMotors` 的限速與停止的邏輯、圖與 group 都不必改。

這一步依序做三件事：寫型別、參數與三個 block（12.1–12.4）；放上圖，先在 real 下跑起來（12.5–12.6）；最後讓 `wheels` 接到世界（12.7–12.8）。每一小節的程式都是那個時點的內容；範例專案的檔案是整步做完的樣子。

## 12.1 型別與參數

**控制器的參數。** **New block…**，種類 `parameters`，名稱 `DriveParams`，欄位全部是 `double`：`tau`（`0.08`，馬達跟上命令的時間常數）、`kp`（`0.6`）、`ki`（`4`）。

```bash
fw scaffold DriveParams --kind params --field tau:double=0.08 --field kp:double=0.6 --field ki:double=4
```

在 `params/drive_params.hpp` 的 `FW_PARAMS` 補上範圍：

```cpp
FW_PARAMS(ekf_nav::DriveParams,
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
```

再建立它的參數檔（之後在畫布上接到 `params` 埠時，也可以用 **Create** 產生再修改）：

**`config/drive.yaml`**

```yaml
tau: 0.08
kp: 0.6
ki: 4.0
```

**機器人的尺寸。** 輪半徑、輪距與最高轉速也是控制器要用的數字，但它們是機器人的數值：換一台機器人時，它們應該跟著機器人換，而不是去改控制器的參數檔。所以不放進 `DriveParams`，而是寫成一個 `FW_HARDWARE` 結構，值由 robot 節點的 **hardware** 埠送進來（第 11 步加入的 `rover`，它的 `robot.yaml` 有 `wheel_radius`、`track`、`max_wheel`）。

在 `params/` 新增 `drive_geometry.hpp`。`New block…` 還沒有這個種類，所以照下面手寫：

```cpp
#pragma once
#include "fw/fw.hpp"

namespace ekf_nav {

struct DriveGeometry {
    double wheel_radius = 0;  // m
    double track = 0;         // m between the wheels
    double max_speed = 0;     // rad/s at a wheel
};

}  // namespace ekf_nav

FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"), DESC("wheel radius")),
            FIELD(track, UNIT("m"), DESC("between the wheels' contact points")),
            FIELD(max_speed, UNIT("rad/s"), DESC("the motors' top speed at a wheel")))
```

它和 `FW_PARAMS` 很像，差別是：

- 欄位用**演算法自己的名字與單位**。`max_speed` 不必為了 rover 改成 `max_wheel`；名字不同的欄位在圖上對應（12.5）。
- 每個數字欄位都要有 `UNIT`。fw 依它換算：rover 的 `60 mm` 送進來是 `0.06`。
- 不能有 `DEFAULT` 或 `RANGE`（編譯錯誤）。值一定來自機器人，專案裡沒有「預設的輪半徑」。

存檔後，**New block…** 的型別清單就有 `ekf_nav::DriveGeometry`（還沒建置時列在 `ekf_nav (not built)` 之下），12.3、12.4 用得到。

**輪速與命令。** 輪速、送給馬達的命令與假的馬達控制器寫在同一個標頭裡。新增 `types/motors.hpp`：

```cpp
#pragma once
// Motors (step 12): what the wheels measure and are told, and the fake motor controller behind the device
// WheelBus.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"

namespace ekf_nav {

// Wheel speeds in rad/s, left and right: measured (what WheelBus reads) or wanted (the speed controller)
struct WheelSpeeds {
    double left = 0.0;
    double right = 0.0;
};

// What WheelMotors sends the device: the wheel speeds, and whether to brake
struct MotorCommand {
    WheelSpeeds speed;
    bool brake = false;
};

// The fake motor controller: each wheel follows its command as a first-order lag with time constant tau; braked
// holds both at 0 until a command comes. On the robot this is the controller at the end of the serial link.
struct Motors {
    WheelSpeeds command;
    WheelSpeeds speed;
    bool braked = false;
    std::int64_t last_ns = 0;  // ROS time of the last advance

    void advance(std::int64_t now_ns, double tau) {
        const double dt = last_ns == 0 ? 0.0 : std::clamp((now_ns - last_ns) * 1e-9, 0.0, 0.1);
        last_ns = now_ns;
        const double k = tau > 0 ? 1.0 - std::exp(-dt / tau) : 1.0;
        const WheelSpeeds want = braked ? WheelSpeeds{} : command;
        speed.left += (want.left - speed.left) * k;
        speed.right += (want.right - speed.right) * k;
    }
};

}  // namespace ekf_nav

FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds")
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand")
```

`WheelSpeeds` 是左右輪的轉速，`MotorCommand` 是轉速加上是否煞車，`Motors` 是假的控制器：`advance()` 讓轉速依時間常數 `tau` 跟上命令，`braked` 時停在 0。

兩個 `FW_REGISTER_TYPE` 現在都只有兩個引數：這兩個型別只在 `drive` 框裡傳，不跨框，也還不跟世界交換。12.7 替它們寫 TypeAdapter 時，fw 會在這裡補上 adapter 的 `#include` 與第三個引數；範例專案的 [`types/motors.hpp`](../../examples/ekf_nav/types/motors.hpp) 是補上之後的樣子，現在不要照它寫。

## 12.2 馬達控制器：device

**New block…**，種類 `device`，名稱 `WheelBus`：

| 問題 | 回答 |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add an output（它讀的東西） | `speeds`：`ekf_nav/WheelSpeeds` |
| Add an input（它寫的東西） | `cmd`：`ekf_nav/MotorCommand` |
| How often it reads outside a group | 留空（它會放進 group，由 group 決定週期） |

```bash
fw scaffold WheelBus --kind device --input params=ekf_nav::DriveParams:latest \
    --input cmd=ekf_nav/MotorCommand --output speeds=ekf_nav/WheelSpeeds
```

device 一律是 class，檔案寫在 `devices/WheelBus/`。骨架有 `open` / `close`（開關連線）、`read`（每個週期讀一次）與每個寫通道的函式。模擬的控制器不需要開關連線，所以範例把 `open` / `close` 拿掉，參數改由 `read` 使用：

```cpp
class WheelBus {
  public:
    void read(fw::ReadContext& ctx, const ekf_nav::DriveParams& p) {
        motors_.advance(ctx.now().ns, p.tau);  // the simulation: on the hardware this is the read over the serial link
        ctx.emit("speeds", motors_.speed, ctx.now());
    }
    void write(const ekf_nav::MotorCommand& c) {
        motors_.command = c.speed;
        motors_.braked = c.brake;
    }

  private:
    ekf_nav::Motors motors_;
};
```

`read` 每次被呼叫只讀一筆就返回，不自己跑迴圈；`ctx.now()` 是這個週期開始的 ROS 時間。`write` 在命令送到時當場呼叫。兩者不會同時執行，不必加鎖。把檔案換成範例的 [`devices/WheelBus/WheelBus.cpp`](../../examples/ekf_nav/devices/WheelBus/WheelBus.cpp)（這一步之後不再改）。

## 12.3 速度控制器

一般的 algorithm。**New block…**，種類 `algorithm`，名稱 `SpeedPid`：輸入 `speeds`：`ekf_nav/WheelSpeeds`（`trigger`）、`target`：`geometry_msgs/msg/Twist`（`latest`）、`hw`：`ekf_nav::DriveGeometry`（`latest`），參數 `ekf_nav::DriveParams`，輸出 `cmd`：`ekf_nav/WheelSpeeds`，寫成 class。

```bash
fw scaffold SpeedPid --kind algorithm --class --input speeds=ekf_nav/WheelSpeeds:trigger \
    --input target=geometry_msgs/msg/Twist:latest --input hw=ekf_nav::DriveGeometry:latest \
    --input params=ekf_nav::DriveParams:latest --output cmd=ekf_nav/WheelSpeeds
```

把 `target` 改成 `fw::Optional`：任務還沒送出命令時視為停止。輸出用 `fw::Msg`，沿用輪速的時間戳記。由差速驅動的 `v`、`w` 算出兩輪的目標轉速，再對量到的轉速做 PI 控制；尺寸讀 `hw`，增益讀 `p`：

```cpp
    void operator()(const fw::Msg<ekf_nav::WheelSpeeds>& speeds, fw::Optional<const geometry_msgs::msg::Twist&> target,
                    const ekf_nav::DriveGeometry& hw, const ekf_nav::DriveParams& p, fw::Msg<ekf_nav::WheelSpeeds>& cmd) {
        const double v = target ? target->linear.x : 0.0, w = target ? target->angular.z : 0.0;
        const double want_l = (v - w * hw.track / 2) / hw.wheel_radius, want_r = (v + w * hw.track / 2) / hw.wheel_radius;
        ...
    }
    void on_activate() { int_l_ = int_r_ = 0, last_ns_ = 0; }
```

`hw` 和參數一樣是 `latest` 輸入：在 configure 時送一次，之後不會變。內部的 `wheel()` 用 `hw.max_speed` 限制積分與輸出。`ON_ACTIVATE` 清掉積分：每次啟動，以及世界重新開始時（[11.9](11-sim.md#119-世界重新開始)）都從 0 開始。把檔案換成範例的 [`algorithms/SpeedPid/SpeedPid.cpp`](../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp)（這一步之後不再改）。

## 12.4 馬達：致動者

**New block…**，種類 `algorithm`，名稱 `WheelMotors`。它寫 device，所以送給 device 的值用「Add an output to a device」加入，之後選單才出現緊急停止的輸入。Done 之後，對兩個輸入各問一次怎麼用，再問 watchdog：

| 問題 | 回答 |
|---|---|
| Add an input | `cmd`：`ekf_nav/WheelSpeeds` |
| Add an input | `hw`：`ekf_nav::DriveGeometry` |
| Add an output to a device | `out`：`ekf_nav/MotorCommand` |
| Add an emergency input | `estop`：`std_msgs/msg/Bool` |
| How cmd is used | `trigger` |
| How hw is used | `latest` |
| How long without a command on cmd before it stops | `50ms` |

![Done 之後詢問 cmd 的 watchdog：多久沒有命令就停止；留空則不設](../img/ui-wizard-watchdog.png)

```bash
fw scaffold WheelMotors --kind algorithm --input hw=ekf_nav::DriveGeometry:latest \
    --input cmd=ekf_nav/WheelSpeeds --output out=ekf_nav/MotorCommand:device \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=50ms
```

致動者就是寫 device 的 algorithm，一律是 class，檔案寫在 `algorithms/WheelMotors/`。骨架有三個函式：命令的 `on_cmd`、緊急停止的 `on_estop`（回傳 `true` 即停止），以及**必填**的 `safe_stop`。`on_cmd` 與 `safe_stop` 都只是送出一個值，由連線送到 `WheelBus`：

```cpp
void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveGeometry& hw, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -hw.max_speed, hw.max_speed), std::clamp(cmd.right, -hw.max_speed, hw.max_speed)},
                                false};
}
bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{}, why == fw::StopReason::emergency};  // an emergency also brakes
}
```

`safe_stop` 不需要的 USES 可以從 `SAFE_STOP(...)` 拿掉（範例拿掉了 `hw`）。框架在框停止、處理函式拋出例外、超過 50 ms 沒有命令、緊急停止、資料結束時呼叫它，每次停止只呼叫一次，它送出的停止值當場寫進 `WheelBus`；緊急停止後會鎖住，直到下一次 activate（[SAFE_STOP](../concepts/device.md#safe_stop)）。把檔案換成範例的 [`algorithms/WheelMotors/WheelMotors.cpp`](../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp)（這一步之後不再改）。

限速寫在致動者而不是 device 裡：換成另一個馬達控制器（或模擬器）時只換 device，限速與停止的邏輯照樣執行。

緊急停止來自 ROS topic `/nav/estop`，需要一個 ROS 輸入（ROS 邊界的 block 寫在 C++ 裡，見[第 5 步](05-ros.md)）。在 [`algorithms/io/nav_ros.cpp`](../../examples/ekf_nav/algorithms/io/nav_ros.cpp) 加上訊息的標頭與註冊：

```cpp
#include <std_msgs/msg/bool.hpp>
...
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // /nav/estop
```

`CMakeLists.txt` 與 `package.xml` 要有 `std_msgs`：`fw scaffold` 替 `WheelMotors` 加上了，手寫的 `nav_ros.cpp` 也用同一個。

按 **Build**。

## 12.5 放上圖：group 與硬體參數

畫布切到 **Real**：

1. 按 **New box**，名稱 `drive`。把 `WheelBus`、`SpeedPid`、`WheelMotors` 拖進去，分別命名為 `wheels`、`speed`、`motors`；再加入 ROS 輸入 `estop_in`，命名為 `estop`，topic 綁到 `/nav/estop`。
2. 拉線：`wheels.speeds` → `speed.speeds`、`speed.cmd` → `motors.cmd`、`motors.out` → `wheels.cmd`、`mission.cmd` → `speed.target`、`estop.stop` → `motors.estop`；`wheels.params` 與 `speed.params` 接上 `config://drive.yaml`（右鍵 → **Connect a URI...**）。
3. 從 robot 節點的 **hardware** 埠拉到 `speed.hw`，再拉一條到 `motors.hw`。這個埠只接得上 `FW_HARDWARE` 型別的輸入；拉到別的輸入，或從 `config://` 檔案拉到 `hw`，都放不下去，滑鼠旁會說明原因。block 已經放進 group 時也一樣：`FW_HARDWARE` 的輸入一律露在 group 的節點上（例如 `drive_loop` 的 `speed.hw`），從 robot 節點拉到那裡。

這時 `fw check` 列出下面幾則（另有第 7 步起就有的 `ON_EOS` 警告），依序處理：

```text
warning: the boxes need 10 threads together, more than the 8 cores of the target machine
error: device 'wheels' (WheelBus) has no period: its source declares no PERIOD; write period: (e.g. period: 10ms) or put it in a group
error: speed.hw: ekf_nav::DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
error: motors.hw: ekf_nav::DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
error: sim target: device 'wheels' would open its hardware under the sim target; bind its ports to the world (sim: { <port>: <resource> }), or give it targets: [real]
```

**硬體參數的名稱對應。** fw 逐欄找機器人的同名項目：`wheel_radius` 與 `track` 找到了，`max_speed` 沒有，rover 叫它 `max_wheel`。fw 不猜，要你指明。按工具列下方的錯誤數（`… errors`）打開問題列表，`speed.hw` 那一則下面有按鈕 **Map max_speed to max_wheel**：`max_wheel` 是 rover 單位相容的項目裡名字最接近的。按下它，`motors.hw` 那一則也一樣按。兩個 block 多了 `hardware:`：

```yaml
      speed: { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
```

`hardware:` 的鍵是 block 的欄位，值是機器人的項目；和欄位同名的項目不必寫。兩則錯誤隨之消失。要看或改對應，選取 `speed`：詳情面板的 **Hardware from rover** 每個欄位一列，選單列出單位相容的項目，以及換算到欄位單位後的值（例如 `wheel_radius = 0.06 m (60 mm)`）；選回和欄位同名的項目，`hardware:` 就拿掉那一項。兩個 target 下，這些值都來自 `/robots/rover/robot.yaml`：`speed` 收到的 `hw` 是 `{wheel_radius: 0.06, track: 0.34, max_speed: 30}`，所以 real 下的假馬達控制器也用 rover 的尺寸。

**group。** 選取 `wheels`、`speed`、`motors`（按住 Shift 拖曳框選，或按住 Ctrl、macOS 為 Cmd 逐一點選），按工具列的 **New group**（或在其中一個上按右鍵 `New group…`）：名稱 `drive_loop`，週期 `10ms`，其他三項留空。三個 block 收合成一個洋紅色虛線的節點 `drive_loop`。`wheels` 沒有 period 的錯誤隨之消失：device 何時讀，由它的 group 決定。

雙擊這個節點，旁邊開啟 group 的分頁，只有它的三個 block 與它們之間的連線。外框左側列出節點對外的輸入，每一個以虛線接到成員的 port；連到 group 外的 port 一定列出（斜體）。其他 port 要露在節點上時，把它拉到外框左側（輸入）或右側（輸出）的 `+`。

![drive_loop 的分頁：wheels、speed、motors 與它們之間的連線；外框左側是節點對外的 speed.target、motors.estop](../img/ui-canvas-stage11-group.png)

選取的 block 不能組成 group 時，畫布會立即說明原因：例如只選 `speed` 與 `motors` 時，沒有每個週期都會執行的成員（沒有會讀的 device）；選了 `wheel` 時，driver 自己跑迴圈，不能放進 group。

**核心數。** group 有一條自己的執行緒，`drive` 框還有一個 worker（處理 `estop` 與送往其他框的資料），合計使執行緒超過第 9 步設定的 `cores: 8`，就是第一則警告。範例假設機器人的電腦有 10 個核心，在圖檔最上面把 `cores` 改為 `10`。

圖檔新增的部分：

```yaml
cores: 10
boxes:
  drive:
    workers: 1
    blocks:
      wheels: { device: WheelBus }
      speed: { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors: { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
      estop: { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - mission.cmd -> speed.target
  - wheels.speeds -> speed.speeds
  - speed.cmd -> motors.cmd
  - motors.out -> wheels.cmd
  - estop.stop -> motors.estop
  - config://drive.yaml -> wheels.params
  - config://drive.yaml -> speed.params
  - robot://rover/hardware -> speed.hw
  - robot://rover/hardware -> motors.hw
groups:
  drive_loop: { period: 10ms, blocks: [wheels, speed, motors] }
```

每個週期，`wheels` 先讀回輪速，`speed` 接著計算，`motors` 最後送出命令，命令當場寫進 `wheels`，全部在 `drive_loop` 自己的執行緒上依序完成，不經過框的 worker。`motors.out → wheels.cmd` 這條線不決定順序：寫入在送出的當下發生。

這時只剩最後一則，前面標著 `sim target:`。第 11 步起這張圖有 sim target，`fw check` 兩個 target 都檢查；這則只關於 sim，**Run · real** 只檢查 real，照常可以跑。先在 real 下確認控制迴圈（12.6），再處理它（12.7）。

## 12.6 在 real 下跑

`fw check --target real graphs/nav.graph.yaml` 回報 `ok (5 box(es), 24 block(s))`，只剩第 7 步起就有的 `ON_EOS` 警告。

切到 **Real**，按 **Run · real**。五個框都顯示 `active`。

- 點 `drive_loop` 節點，詳情面板列出週期數（每秒增加約 100）、錯過的週期數、起始延遲、執行時間，以及兩次週期開始之間的最長間隔；節點上也顯示 `late …`（p95 的起始延遲）與超時次數。這台機器很忙時起始延遲會變大，超過週期的 10%（`jitter_warn` 的預設）時，終端機會出現 `group 'drive_loop': a cycle started … late` 的警告，每秒最多一則，節點也變成警告色。
- 機器很忙（例如同時建置，或在 VM 裡執行）時，最長間隔可能超過 `motors` 的 watchdog（50ms），`motors` 就會 `SAFE_STOP(watchdog)` 一次，下一筆命令時恢復。這是 watchdog 的用途；實機上請給 `drive_loop` 設 `rt_priority`（[抖動與超時](../concepts/control-loop.md#抖動與超時)）。

  ![執行中的 drive_loop：詳情面板列出週期數、錯過的週期、起始延遲、執行時間與最長間隔](../img/ui-run-group.png)
- 雙擊 `drive_loop` 開啟它的分頁，點 `motors`：詳情面板列出 `watchdog cmd 50ms`、`emergency estop`，執行中顯示 `safe stops: none`；點 `wheels`：顯示 `opened`，以及寫入與讀取的次數。
- 在終端機執行 `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`：`motors` 轉為 error，訊息為 `emergency stop on 'estop': commands are not handled until the box is activated again`；詳情面板顯示 `latched by an emergency stop`，`safe stops` 多了 `emergency 1`，之後送來的命令計入 `not handled`，馬達保持停止。按 **Stop** 再按 **Run**，鎖住解除。

  ![緊急停止之後的 motors：latched by an emergency stop，safe stops 為 emergency 1，之後的命令計入 not handled](../img/ui-run-estop.png)

## 12.7 在世界裡的輪子：TypeAdapter

切到 **Sim**。`drive_loop` 節點多了兩個 pin：輸入 `wheels.cmd` 與輸出 `wheels.speeds`。device 在世界裡一定要綁定（它的每個輸出與每個寫入輸入都要，否則在世界裡它會悄悄地沒有資料），所以 Sim 下這些埠一律露在 group 的節點上，不能隱藏；綁定的線也從這裡畫到 robot 節點。group 的分頁裡沒有 robot 節點，綁定在主畫布上做。

從 `drive_loop` 的 `wheels.speeds` 拉到 robot 節點的 `joints`：線放不下去，提示是

```text
wheels.speeds is ekf_nav/WheelSpeeds, which has no .msg form, and joints is sensor_msgs/msg/JointState; to bind it, register ekf_nav::WheelSpeeds with sensor_msgs/msg/JointState and a TypeAdapter
```

旁邊還有一個按鈕 **Write a TypeAdapter…**。`WheelSpeeds` 是專案自己的結構（左右兩個 `double`），世界送的是 `JointState`（四個關節的名字與轉速）。fw 需要知道兩者怎麼互換，這就是 TypeAdapter（[TypeAdapter](../concepts/types.md#typeadapter)）。

### 12.7.1 WheelSpeeds 的 adapter

按 **Write a TypeAdapter…**。編輯器執行

```bash
fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState
```

它做了這些事：

- 寫出 `types/wheel_speeds_ros.hpp`：一個 `rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState>`，兩個轉換函式的本體是 `TODO`，旁邊以註解列出兩邊的欄位（`WheelSpeeds` 的 `left`、`right`，`JointState` 的 `header`、`name`、`position`、`velocity`、`effort`）。
- 在 `types/motors.hpp` 的 `FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, …)` 前一行加上 `#include "types/wheel_speeds_ros.hpp"`，並把 `sensor_msgs::msg::JointState` 加為它的第三個引數。12.1 的寫法（一行、從行首開始）就是 fw 認得的寫法；寫成別的樣子時，fw 不改標頭，改為開啟它並說明要手動改的兩處。
- 必要時在 `CMakeLists.txt` 與 `package.xml` 加上 `sensor_msgs`。
- 開啟新檔案。

`FW_REGISTER_TYPE` 的第三個引數是這個型別的 **`.msg` 形式**：它跨框傳送、錄製、以及和世界交換時都以這個訊息出現。一個型別只有一個 `.msg` 形式，實機與世界共用。

`WheelSpeeds` 是左右兩側，rover 有四個輪子，所以要決定怎麼對應：

- 關節的名稱是 rover 的 `fl`、`fr`、`rl`、`rr`（`robot.yaml` 的 `joints:`）。TypeAdapter 是靜態的，讀不到圖或機器人的設定，所以寫成 adapter 裡的常數。
- 送出時，左輪的轉速給 `fl` 與 `rl`，右輪給 `fr` 與 `rr`。
- 讀回時，每一側取兩輪的平均。
- 缺任何一個關節，或 `velocity` 的數量與 `name` 不同時，拋出 `std::invalid_argument`。這筆訊息不會送進來，並在統計裡計為 `malformed`。

把 `types/wheel_speeds_ros.hpp` 的內容換成：

```cpp
#pragma once
// The TypeAdapter of ekf_nav/WheelSpeeds: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::WheelSpeeds declared, and does not include its header.

#include <array>
#include <stdexcept>
#include <string>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

// ekf_nav/WheelSpeeds <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/WheelSpeeds crosses boxes and the sim bridges as this message.
// The four wheels' velocities (rad/s): left to fl and rl, right to fr and rr; back, the mean of each side. A message
// without one of the joints, or without their velocities, throws std::invalid_argument.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
namespace ekf_nav::wheel_joints {
// The wheels' joints, in the order a JointState of the robot names them: the left ones are fl and rl, the right ones
// fr and rr. A TypeAdapter is static (it cannot read the graph's parameters), so they are here: they must be the
// joints of the robot's wheels (robot.yaml's joints: and wheels:).
inline const std::array<std::string, 4> kNames = {"fl", "fr", "rl", "rr"};
inline constexpr std::array<bool, 4> kLeft = {true, false, true, false};

// A message of the four wheels' velocities (rad/s): left to fl and rl, right to fr and rr
inline void to_ros(double left, double right, sensor_msgs::msg::JointState& dst) {
    dst.name.assign(kNames.begin(), kNames.end());
    dst.velocity.resize(kNames.size());
    for (std::size_t i = 0; i < kNames.size(); ++i) dst.velocity[i] = kLeft[i] ? left : right;
    dst.position.clear();
    dst.effort.clear();
}

// The mean velocity of each side; throws std::invalid_argument when a joint is missing or has no velocity
inline void from_ros(const sensor_msgs::msg::JointState& src, double& left, double& right) {
    if (src.velocity.size() != src.name.size())
        throw std::invalid_argument("JointState: " + std::to_string(src.name.size()) + " names and " +
                                    std::to_string(src.velocity.size()) + " velocities");
    double sum[2] = {0, 0};
    for (std::size_t j = 0; j < kNames.size(); ++j) {
        std::size_t i = 0;
        while (i < src.name.size() && src.name[i] != kNames[j]) ++i;
        if (i == src.name.size()) throw std::invalid_argument("JointState: no joint " + kNames[j]);
        sum[kLeft[j] ? 0 : 1] += src.velocity[i];
    }
    left = sum[0] / 2;
    right = sum[1] / 2;
}
}  // namespace ekf_nav::wheel_joints

template <>
struct rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::WheelSpeeds;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        ekf_nav::wheel_joints::to_ros(src.left, src.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.left, dst.right);
    }
};
```

比起產生的骨架，多了 `<array>`、`<string>` 兩個標頭與 `ekf_nav::wheel_joints` 裡的兩個 helper，兩個 `TODO` 換成呼叫它們。helper 放在 namespace 裡，是因為 `MotorCommand` 的 adapter 也要用同一組關節。`header.stamp` 不用設：送出時 fw 會把訊息的時間戳寫進去，收到時也從它讀回。

### 12.7.2 MotorCommand 的 adapter

從 robot 節點的致動器 `wheels` 拉到 `drive_loop` 的 `wheels.cmd`：同樣被拒絕，同樣按 **Write a TypeAdapter…**。fw 寫出 `types/motor_command_ros.hpp`，並同樣改好 `types/motors.hpp` 裡 `MotorCommand` 的註冊。`MotorCommand` 是轉速加上是否煞車，`JointState` 沒有煞車，所以煞車時四輪都送 0，讀回時一律不是煞車。把它的內容換成：

```cpp
#pragma once
// The TypeAdapter of ekf_nav/MotorCommand: written by fw scaffold --kind adapter.
// types/motors.hpp includes it after the struct, before its FW_REGISTER_TYPE (which names sensor_msgs::msg::JointState):
// it needs ekf_nav::MotorCommand declared, and does not include its header.

#include <stdexcept>
#include <type_traits>

#include <sensor_msgs/msg/joint_state.hpp>
#include <rclcpp/type_adapter.hpp>

#include "types/wheel_speeds_ros.hpp"

// ekf_nav/MotorCommand <-> sensor_msgs/msg/JointState (REP 2007):
// ekf_nav/MotorCommand crosses boxes and the sim bridges as this message.
// To the world: the wheels' velocities, and 0 on all four when braked. From it (a JointState has no brake): the
// velocities, not braked. The joints are wheel_speeds_ros.hpp's.
// header.stamp is not set here: fw writes the envelope's stamp into it when sent (§4.3) and reads it back
// when received.
template <>
struct rclcpp::TypeAdapter<ekf_nav::MotorCommand, sensor_msgs::msg::JointState> {
    using is_specialized = std::true_type;
    using custom_type = ekf_nav::MotorCommand;
    using ros_message_type = sensor_msgs::msg::JointState;
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        if (src.brake) ekf_nav::wheel_joints::to_ros(0.0, 0.0, dst);
        else ekf_nav::wheel_joints::to_ros(src.speed.left, src.speed.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.speed.left, dst.speed.right);
        dst.brake = false;
    }
};
```

它 include `types/wheel_speeds_ros.hpp`，用那裡的 `to_ros` 與 `from_ros`。

### 12.7.3 建置並綁定

這時 `types/motors.hpp` 的結尾是 fw 改好的樣子：

```cpp
}  // namespace ekf_nav

#include "types/wheel_speeds_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState)
#include "types/motor_command_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand", sensor_msgs::msg::JointState)
```

`#include` 在結構定義之後：adapter 需要 `WheelSpeeds`、`MotorCommand` 已經宣告，它自己不 include 這個標頭。

按 **Build**。再拉一次 `wheels.speeds` → `joints` 與 `wheels` → `wheels.cmd`，這次就放得下，兩條綠色虛線從 `drive_loop` 的 pin 接到 robot 節點：

```yaml
      wheels: { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

`fw check graphs/nav.graph.yaml` 回報 `ok (5 box(es), 24 block(s))`，real 與 sim 兩個 target 都沒有錯誤，只剩第 7 步起就有的 `ON_EOS` 警告。

sim target 下，`wheels` 換成 device 的 bridge（`fw/sim/Device`）。它仍然是 device，留在 `drive_loop` 裡：每個週期一開始先讀它，送出上次讀取之後收到的最新一筆 `/r1/joints`；`motors` 寫給它的命令當場發到 `/r1/wheels/cmd`。`SpeedPid` 與 `WheelMotors` 照原樣執行，`SAFE_STOP` 的停止值也只是一筆寫給 device 的值，所以框停止、watchdog 或 `/nav/estop` 時，世界裡的 rover 一樣會停下。

## 12.8 在世界裡跑

世界開著（[11.1](11-sim.md#111-準備世界)），切到 **Sim**，robot 節點顯示 `drives r1`，`joints` 與 `wheels` 旁的圓點也是實心的。按 **Run · sim**。bridge 的 topic 相對於 rover 的 namespace（`/r1/joints`、`/r1/wheels/cmd`）；`/nav/estop` 照寫的名稱。五個框都顯示 `active` 之後：

- 任務開始巡邏，`mission.cmd` 經 `speed`、`motors`、`wheels` 推動世界裡的 rover。用 `ros2 topic echo /r1/truth/base_link --field pose.pose.position` 可以看到 rover 的真實位置在變，`/nav/pose` 也跟著動。
- 點 `drive_loop`：週期數照常增加。它跟著世界的 `/clock` 計時，世界暫停時它也停，watchdog 不會因為暫停而觸發。
- 在終端機執行 `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`：和 real 下一樣，`motors` 鎖住並送出煞車，世界裡的 rover 四輪轉速歸零並停下。

按 **Stop**：`motors` 執行 `SAFE_STOP(deactivate)`，停止值送到世界，rover 停下。在 fw_sim 按 ↺ **Reset** 時也一樣：每個框先 deactivate（`motors` 送出停止值），世界重新開始後再 activate，`SpeedPid` 在 `ON_ACTIVATE` 清掉積分，rover 從起點重新巡邏。

lockstep（[11.10](11-sim.md#1110-lockstep選用)）下，`drive_loop` 是 group，三個成員每一步依固定順序執行，不需要另外處理。

重播的圖 `nav_replay` 沒有 `drive` 框；即使把它放進去，圖上有 mcap driver 時 `wheels` 也不會開啟：`motors` 照常計算，它送出的命令只計數、不寫入，除非在 `wheels` 上寫 `actuate: true`（[重播與 job](../concepts/device.md#重播與-job)）。

## 常見問題

| 現象 | 原因與處理 |
|---|---|
| 建置時 `types/wheel_speeds_ros.hpp: No such file or directory`，或 `'sensor_msgs' was not declared in this scope`（在 `types/motors.hpp`） | `motors.hpp` 寫成了範例專案的版本：adapter 的 `#include` 與 `FW_REGISTER_TYPE` 的第三個引數是 12.7 才加的。照 12.1 的內容寫 |
| 建置時 `'Bool' is not a member of 'std_msgs::msg'`（在 `nav_ros.cpp`） | 少了 `#include <std_msgs/msg/bool.hpp>`（12.4） |
| scaffold 出來的程式有 `TODO_ekf_nav__DriveGeometry` | 較舊的 fw 在建置前看不到 `FW_HARDWARE` 的型別：把它改成 `ekf_nav::DriveGeometry`，並 `#include "params/drive_geometry.hpp"`；或先按 **Build**，再刪掉那個 block 的資料夾重新 **New block…** |
| **Write a TypeAdapter…** 之後，`types/motors.hpp` 被開啟，並要你手動加 `#include` 與第三個引數 | 較舊的 fw，或 `FW_REGISTER_TYPE` 不是 12.1 那樣一行寫完：照提示在它前一行（namespace 結束之後）加 `#include`，並補上第三個引數（12.7.3） |
| group 已經建好，要接硬體時，`speed.hw` 不在 group 的節點上；在 group 的分頁把 `hw` 拉到外框的 `+` 又被拒絕（`drag from the robot's hardware port`） | 編輯器比這一步舊（2026-11-30 之前建的基底映像）：重建基底映像後 **Rebuild Container**，`FW_HARDWARE` 的輸入就一律露在 group 的節點上，從 robot 節點拉到它。不重建也可以：在 group 的分頁選取 block，按詳情面板的 **Take out** 移出 group；在主畫布從 robot 節點拉線到它的 `hw`，再把它拖回 group 的節點上，重新加入 group |
| `… has no 'max_speed' (closest: max_wheel)` | 欄位名稱和機器人的不同：按問題列表那一則的 **Map max_speed to max_wheel**，或在 block 的詳情面板 **Hardware** 選 `max_wheel`（12.5） |
| 問題列表那一則沒有 **Map max_speed to max_wheel**，詳情面板也沒有 **Hardware** | 編輯器比這一步舊（2026-11-30 之前建的基底映像）：重建基底映像後 **Rebuild Container**。不重建也可以：用文字編輯器開啟圖檔（分頁右上角的 **Reopen Editor With… → Text Editor**），在 block 上加 `hardware: { max_speed: max_wheel }` |
| `sim target: device 'wheels' would open its hardware …` | `wheels` 還沒綁到世界（12.7）。只影響 **Run · sim** |
| 畫布上找不到 `wheels.speeds` 可以拉 | 要在 **Sim** 下的主畫布：`drive_loop` 節點上才有它的 pin；group 的分頁裡沒有 robot 節點 |
| 切到 **Sim** 之後，`drive_loop` 節點上沒有 `wheels.cmd`、`wheels.speeds` 的 pin | 編輯器比這一步舊（基底映像在 2026-11-29 之前建的）：重建基底映像後 **Rebuild Container**。不重建也可以：雙擊 `drive_loop` 開啟它的分頁，把 `wheels.speeds` 拉到外框右側的 `+`、`wheels.cmd` 拉到左側的 `+`，它們就露在節點上，回到主畫布照 12.7 拉線。這樣的 fw 也不會替你改 `types/motors.hpp`：照 **Write a TypeAdapter…** 的提示手動改成 12.7.3 的樣子 |
| `wheels.speeds` 拉不到 `joints`，Build 之後也一樣 | 型別還沒有 `.msg` 形式：看 `types/motors.hpp` 的 `FW_REGISTER_TYPE` 有沒有第三個引數 `sensor_msgs::msg::JointState`（12.7.3） |
| `wheels.speeds` 一拉就接上 `joints`，接著 `fw check` 報 `sim target: 'wheels.speeds' has the in-process type 'ekf_nav/WheelSpeeds' (no .msg form) …`（`wheels.cmd` 也一樣） | 綁定在型別有 `.msg` 形式之前就寫進了檔案：手寫的 `sim:`，或編輯器比這一步舊（2026-11-29 晚間之前建的基底映像），沒擋下從 group 節點的 pin 拉出的線。不必重拉：在專案根目錄執行訊息最後的 `fw scaffold … --kind adapter --to sensor_msgs/msg/JointState`（**Write a TypeAdapter…** 執行的就是它，兩個型別各一次），照 12.7.1–12.7.3 填好轉換，按 **Build**，錯誤就消失 |
| `wheels` 的統計有 `malformed` | 世界送來的 `JointState` 缺了 `fl`、`fr`、`rl`、`rr` 其中一個：adapter 的關節名稱要和 rover 的 `joints:` 相同 |
| `motors` 偶爾 `SAFE_STOP(watchdog)` | 機器太忙，`drive_loop` 兩次週期的間隔超過 50 ms：實機上給 `drive_loop` 設 `rt_priority` |

## 確認

- `fw check graphs/nav.graph.yaml` 回報 `ok (5 box(es), 24 block(s))`，real 與 sim 都沒有錯誤。
- **Run · real**：`drive_loop` 每秒約 100 個週期；`/nav/estop` 讓 `motors` 鎖住，Stop 再 Run 後解除。
- **Run · sim**：rover 在世界裡移動，`/nav/estop` 讓它停下；Reset 後從起點重新巡邏。

## 接下來

專案到此完成，與 [`fw/examples/ekf_nav/`](../../examples/ekf_nav/) 相同（範例專案的現場圖名為 `nav_live.graph.yaml`，另附第 5 步結束時的 `step1.graph.yaml`）。之後可依需要查閱：

- [概念](../README.md#概念)：每個機制的完整規則。
- [參考](../README.md#參考)：圖檔的所有鍵、註冊巨集、指令與錯誤訊息。
- [已知限制](../reference/limits.md)。

## 延伸閱讀

- [Device 與致動者](../concepts/device.md)：device 的讀寫、`SAFE_STOP` 的每個時點、watchdog、緊急停止的鎖
- [控制迴圈：group](../concepts/control-loop.md)：group 的規則、抖動與超時、即時排程（`rt_priority`、`cpu`）
- [參數：來自機器人的硬體參數](../concepts/params.md#來自機器人的硬體參數)：`FW_HARDWARE`
- [TypeAdapter](../concepts/types.md#typeadapter)

---

上一步：[11. 在模擬裡跑](11-sim.md)　[回到範例教學首頁](README.md)
