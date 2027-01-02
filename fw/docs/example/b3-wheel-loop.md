[fw 教學](../README.md) › [範例教學](README.md) › B3. 輪速控制迴圈與緊急停止

# B3. 輪速控制迴圈與緊急停止

這一章完成後，`/cmd_vel` 的速度命令會讓機器人動起來：命令轉成兩輪的目標轉速，每 2 ms 依序讀編碼器、估測轉速、以 PID 算出力矩並寫入馬達。命令中斷、收到 `/estop`，或控制迴圈停頓時，馬達的力矩歸零。

這一章用到這些前面沒有用過的東西：

- **致動者**：寫 device 的 algorithm，這裡是 `WheelPid`。框架保證它有安全停止（`SAFE_STOP`），並提供 watchdog 與緊急停止的輸入
- **group**：讓幾個 block 在自己的執行緒上每個週期依序執行，並量測抖動
- **ROS 邊界的輸入**：把 ROS topic 帶進圖內的 block
- **lockstep**：世界與圖輪流前進，同一個場景每次結果相同
- **執行中調整參數**

## B3.1 轉速估測

編碼器只給角度，而且是整數計數：在 2 ms 的週期、4096 計數時，相鄰兩次讀數的差換算成轉速，最小單位就有 0.77 rad/s。`SpeedEstimator` 先取差分，再以一階低通濾波平滑。

```bash
fw scaffold EstimatorParams --kind params --field cutoff:double=25
fw scaffold SpeedEstimator --kind algorithm --class --input angles=diffbot_fw/WheelAngles:trigger \
    --input params=diffbot_fw::EstimatorParams:latest --output speeds=diffbot_fw/WheelSpeeds
```

**`config/estimator.yaml`**

```yaml
cutoff: 25.0   # Hz
```

**`algorithms/SpeedEstimator/SpeedEstimator.cpp`**

```cpp
// SpeedEstimator: the wheels' speeds from their encoders. An encoder gives angles in whole counts, so the difference
// of two readings jumps by a count's worth (2*pi/cpr / period: 0.77 rad/s at 4096 counts and 500 Hz); a first-order
// low-pass filter with its corner at `cutoff` smooths it, at the cost of some lag. In the group wheel_loop it runs right
// after motors reads, in the same cycle.
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"
#include "params/estimator_params.hpp"
#include "types/wheels.hpp"

namespace {
// The angle a wheel turned between two readings. The encoders' angle may wrap (the world's joint_state gives it within
// [-2*pi, 2*pi)): a jump of a whole number of turns is a wrap, not motion. Exact while a wheel turns less than half a
// turn a cycle (1570 rad/s at 500 Hz).
double turned(double now, double before) { return std::remainder(now - before, 2 * M_PI); }

class SpeedEstimator {
  public:
    void operator()(const fw::Msg<diffbot_fw::WheelAngles>& angles, const diffbot_fw::EstimatorParams& p,
                    fw::Optional<fw::Msg<diffbot_fw::WheelSpeeds>>& speeds) {
        const std::int64_t now = angles.stamp().ns;
        if (have_ && now > last_ns_) {
            const double dt = (now - last_ns_) * 1e-9;
            const double a = 1.0 - std::exp(-2 * M_PI * p.cutoff * dt);  // the filter's step, for this dt
            speed_.left += a * (turned(angles->left, last_.left) / dt - speed_.left);
            speed_.right += a * (turned(angles->right, last_.right) / dt - speed_.right);
            speeds = fw::make_msg(speed_, angles.stamp());
        }
        if (!have_ || now > last_ns_) last_ = *angles, last_ns_ = now, have_ = true;
    }

    void on_activate() { have_ = false, speed_ = {}; }  // every start, and a world that starts over

  private:
    bool have_ = false;
    diffbot_fw::WheelAngles last_;
    std::int64_t last_ns_ = 0;
    diffbot_fw::WheelSpeeds speed_;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(SpeedEstimator,
    INPUTS(("angles", diffbot_fw::WheelAngles, trigger), ("params", diffbot_fw::EstimatorParams, latest)),
    OUTPUTS(("speeds", diffbot_fw::WheelSpeeds)), ON_ACTIVATE(&SpeedEstimator::on_activate));
```

- `fw::Msg<T>` 帶著資料的時間戳記。轉速以角度的時間差計算，並沿用角度的時間戳記送出：它是「這個時刻」的轉速，不是「算出來的時刻」。
- 輸出是 `fw::Optional`：第一筆角度沒有前一筆可以相減，不送出任何值。
- `turned` 把整圈的跳動當作沒有轉動：世界的 `joint_state` 給的輪子角度在 [-2π, 2π) 之內，會繞回；`std::remainder` 把差值限在半圈之內，只要輪子一個週期轉不到半圈就是精確的。
- `ON_ACTIVATE` 清掉狀態：每次啟動，以及世界重新開始時都會呼叫（[世界重新開始時](../concepts/sim.md#世界重新開始時)），因此不會拿重設前的角度與重設後的相減。

## B3.2 速度控制器：致動者 WheelPid

`WheelPid` 每個週期收到量測的轉速，對兩輪各做一次 PI 控制（另有量測值的 D 項與克服庫倫摩擦的前饋），送出力矩。它寫 device，所以是**致動者**。

```bash
fw scaffold PidParams --kind params --field kp:double=0.25 --field ki:double=2.5 --field kd:double=0 \
    --field friction:double=0.05 --field setpoint_timeout:double=0.3
fw scaffold WheelPid --kind algorithm --input speeds=diffbot_fw/WheelSpeeds:trigger \
    --input setpoint=diffbot_fw/WheelSpeeds:latest --input hw=diffbot_fw::DriveHardware:latest \
    --input gains=diffbot_fw::PidParams:latest --output torque=diffbot_fw/WheelTorques:device \
    --emergency estop=fw/Bool --watchdog speeds=50ms
```

介面上是 **New block…**，種類 `algorithm`：力矩以 **Add an output to a device** 加入，之後選單才出現 **Add an emergency input**；Done 之後依序詢問每個輸入怎麼用（`speeds` 為 `trigger`，其他為 `latest`），以及多久沒有 `speeds` 就停止（`50ms`）。

**`config/wheel_pid.yaml`**

```yaml
# The wheels' speed controller. Tune it while it runs: fw params set 'config://wheel_pid.yaml#/kp' 0.3
kp: 0.25
ki: 2.5
kd: 0.0
friction: 0.05
setpoint_timeout: 0.3
```

**`algorithms/WheelPid/WheelPid.cpp`**

```cpp
// WheelPid: the wheels' speed controller, and the actuator that writes the motors. Each cycle of the group wheel_loop
// it takes the measured speeds (SpeedEstimator) and the setpoint (kinematics, a latest input: it comes from outside
// the group), and sends each motor a torque: a PI controller on the speed error, a D term on the measured speed, and a
// feed-forward against Coulomb friction, limited to the motors' torque.
//
// - Anti-windup: the integral stops growing while the torque is at its limit in the same direction, and is itself
//   kept within the torque limit.
// - A setpoint older than setpoint_timeout counts as standing still: when its source stops (the controller crashed, the
//   link to it is cut), the wheels are braked to rest rather than left at the last speed.
// - SAFE_STOP sends zero torque: when the box stops, /estop says so (latched until the next activate), a handler
//   throws, or the loop's speeds stop coming for the watchdog's time.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "fw/fw.hpp"
#include "fw/ros/msgs/std.hpp"
#include "params/drive_hardware.hpp"
#include "params/pid_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelPid {
  public:
    void on_speeds(const fw::Msg<diffbot_fw::WheelSpeeds>& speeds,
                   fw::Optional<fw::Msg<diffbot_fw::WheelSpeeds>> setpoint, const diffbot_fw::DriveHardware& hw,
                   const diffbot_fw::PidParams& p, fw::Optional<diffbot_fw::WheelTorques>& torque) {
        const std::int64_t now = speeds.stamp().ns;
        const double dt = last_ns_ != 0 && now > last_ns_ ? (now - last_ns_) * 1e-9 : 0.0;
        last_ns_ = now;
        diffbot_fw::WheelSpeeds want;  // standing still, unless a fresh setpoint says otherwise
        if (setpoint && (now - setpoint->stamp().ns) * 1e-9 <= p.setpoint_timeout) want = **setpoint;
        torque = diffbot_fw::WheelTorques{left_.update(want.left, speeds->left, dt, hw, p),
                                          right_.update(want.right, speeds->right, dt, hw, p)};
    }

    bool on_estop(const fw::Bool& stop) { return stop.data; }

    void safe_stop(fw::StopReason, fw::Optional<diffbot_fw::WheelTorques>& torque) {
        torque = diffbot_fw::WheelTorques{};
        left_ = right_ = {};  // the next command starts from nothing
        last_ns_ = 0;
    }

  private:
    struct Loop {
        double integral = 0;  // N*m
        double last_speed = 0;
        bool have_last = false;

        double update(double want, double speed, double dt, const diffbot_fw::DriveHardware& hw,
                      const diffbot_fw::PidParams& p) {
            want = std::clamp(want, -hw.max_speed, hw.max_speed);
            const double err = want - speed;
            const double d = have_last && dt > 0 ? -p.kd * (speed - last_speed) / dt : 0.0;
            last_speed = speed, have_last = true;
            const double ff = want > 0 ? p.friction : want < 0 ? -p.friction : 0.0;
            const double u = p.kp * err + integral + d + ff;
            const bool saturated = (u >= hw.max_torque && err > 0) || (u <= -hw.max_torque && err < 0);
            if (!saturated) integral = std::clamp(integral + p.ki * err * dt, -hw.max_torque, hw.max_torque);
            return std::clamp(u, -hw.max_torque, hw.max_torque);
        }
    };
    Loop left_, right_;
    std::int64_t last_ns_ = 0;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelPid,
    INPUTS(("setpoint", diffbot_fw::WheelSpeeds, latest), ("hw", diffbot_fw::DriveHardware, latest),
           ("gains", diffbot_fw::PidParams, latest)),
    OUTPUTS(("torque", diffbot_fw::WheelTorques)),
    ON(("speeds", diffbot_fw::WheelSpeeds, trigger), &WheelPid::on_speeds, USES("setpoint", "hw", "gains"),
       EMITS("torque")),
    ON_EMERGENCY(("estop", fw::Bool, trigger), &WheelPid::on_estop),
    SAFE_STOP(&WheelPid::safe_stop, EMITS("torque")),
    WATCHDOG("speeds", std::chrono::milliseconds(50)));
```

和骨架相比改了這些地方：

- `setpoint` 改成 `fw::Optional<fw::Msg<...>>`：還沒有命令時是空的；有命令時連同時間戳記一起收到，超過 `setpoint_timeout` 的命令視為停止。命令的來源當掉或斷線時，輪子會煞停，而不是維持最後的轉速。
- `on_estop` 與 `safe_stop` 不需要的 `USES` 拿掉了。
- **`SAFE_STOP` 是必填的**。框架在框停止、處理函式拋出例外、`speeds` 超過 50 ms 沒來（watchdog）、緊急停止、資料結束時呼叫它，每次停止只呼叫一次；它送出的力矩當場寫進 device。
- **`ON_EMERGENCY`** 的輸入一到就處理，不排在其他資料之後；回傳 `true` 即停止，並鎖住直到下一次啟動，之後的 `speeds` 都不處理。

限幅、抗積分飽和與停止都寫在致動者，而不是 device 裡：換成另一個馬達控制器（或世界）時只換 device，這些邏輯照樣執行。完整的規則見[致動者](../concepts/device.md#致動者)與 [SAFE_STOP](../concepts/device.md#safe_stop)。

## B3.3 運動學與兩個 ROS 輸入

速度命令是車身的前進速度 `v` 與轉向角速度 `w`，`kinematics` 把它換成兩輪的目標轉速。它是一個沒有狀態的函式：

```bash
fw scaffold kinematics --kind algorithm --input cmd=fw/Twist:trigger \
    --input hw=diffbot_fw::DriveHardware:latest --output setpoint=diffbot_fw/WheelSpeeds
```

**`algorithms/kinematics/kinematics.cpp`**

```cpp
// kinematics: a velocity command (forward speed v in m/s, turn rate w in rad/s) to the two wheels' speed setpoints
// of a differential drive: left = (v - w*track/2) / r, right = (v + w*track/2) / r. When either would be faster
// than the motors' top speed, both are scaled down together, so the robot keeps its curve and only goes slower.
// The setpoint keeps the command's stamp: WheelPid takes an old one as standing still.
#include <algorithm>
#include <cmath>

#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "params/drive_hardware.hpp"
#include "types/wheels.hpp"

namespace {
void kinematics(const fw::Twist& cmd, const diffbot_fw::DriveHardware& hw, diffbot_fw::WheelSpeeds& setpoint) {
    const double v = cmd.linear.x, w = cmd.angular.z;
    double left = (v - w * hw.track / 2) / hw.wheel_radius;
    double right = (v + w * hw.track / 2) / hw.wheel_radius;
    const double fastest = std::max(std::abs(left), std::abs(right));
    if (fastest > hw.max_speed) left *= hw.max_speed / fastest, right *= hw.max_speed / fastest;
    setpoint = {left, right};
}
}  // namespace

FW_REGISTER_ALGORITHM(kinematics,
    INPUTS(("cmd", fw::Twist, trigger), ("hw", diffbot_fw::DriveHardware, latest)),
    OUTPUTS(("setpoint", diffbot_fw::WheelSpeeds)));
```

函式形式的 algorithm 沒有寫 `fw::Msg` 時，輸出自動沿用觸發輸入的時間戳記，所以 `setpoint` 帶著命令的時間。`fw::Twist` 是 fw 的型別，以 `geometry_msgs/msg/Twist` 為 `.msg` 形式（`fw/ros/msgs/geometry.hpp`）。

命令與緊急停止來自 ROS topic，需要 **ROS 邊界**的 block。`New block…` 沒有這個種類，以手寫完成，放在 `algorithms/` 下的任何子資料夾：

**`algorithms/io/diffbot_ros.cpp`**

```cpp
// The ROS boundary: what comes in from ROS nodes outside the graph, and what goes out to them. Only ports and types:
// the topics and the service's name are the graph's (topics:, service:).
#include "fw/fw.hpp"
#include "fw/ros/msgs/geometry.hpp"
#include "fw/ros/msgs/std.hpp"

FW_REGISTER_ROS_INPUT(cmd_in, OUTPUTS(("cmd", fw::Twist)));             // teleop: /cmd_vel
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", fw::Bool)));           // /estop: true stops the motors (latched)
```

檔案只宣告埠與型別，topic 的名稱寫在圖上。按 **Build**。

## B3.4 group 與圖

開啟 `graphs/drive.graph.yaml`：

1. 把 `SpeedEstimator`、`WheelPid`、`kinematics` 拖進 `drive`，分別命名為 `estimator`、`pid`、`kinematics`。把 `cmd_in` 與 `estop_in` 也拖進 `drive`，命名為 `cmd`、`estop`；放下時介面詢問 topic，分別回答 `/cmd_vel`、`/estop`。
2. 拉線：`motors.encoders` → `estimator.angles`、`estimator.speeds` → `pid.speeds`、`pid.torque` → `motors.torque`、`cmd.cmd` → `kinematics.cmd`、`kinematics.setpoint` → `pid.setpoint`、`estop.stop` → `pid.estop`。
3. 參數：`estimator.params` 接 `config://estimator.yaml`，`pid.gains` 接 `config://wheel_pid.yaml`；從 robot 節點的 **hardware** 再拉到 `pid.hw` 與 `kinematics.hw`。
4. 選取 `motors`、`estimator`、`pid`（按住 Shift 拖曳框選，或按住 Ctrl 逐一點選），按工具列的 **New group**。它依序問五件事，欄位裡的灰字只是範例，每一項都要自己輸入：名稱 `wheel_loop`；週期 `2ms`；週期開始晚多少才警告：留空（10%）；即時優先權 `80`（即 `rt_priority`）；綁定的 CPU：留空。三個 block 收合成一個虛線外框的節點 `wheel_loop`。做完第 5 步之前外框是紅的，帶一個錯誤：`block 'motors' runs in group 'wheel_loop', at its period; its own period does not apply`。

   ![剛按完 New group 的 wheel_loop：拿掉 motors 自己的 period 之前是紅的](../img/b3-new-group.png)

5. 雙擊 `wheel_loop` 節點開啟 group 自己的分頁，在那裡點選 `motors`，按詳情面板中 `period` 旁的 **Default**：拿掉 `period: 2ms`。在 group 裡，device 何時讀由 group 決定。
6. 在各 block 詳情的 **Startup taps (saved in graph file)** 下開啟 tap：勾選 `estimator.speeds`、`kinematics.setpoint`、`pid.torque` 的 **record**，並取消 `motors.encoders` 的 **publish**。`motors`、`estimator`、`pid` 這時在 group 裡：在 group 的分頁點選它們。在圖的分頁 `drive.graph.yaml` 存檔。

   ![group 的分頁：estimator 的詳情，speeds 勾了 record](../img/b3-startup-taps.png)

每個週期，`motors` 先讀編碼器，`estimator` 接著估測，`pid` 最後送出力矩，力矩當場寫進 `motors`，全部在 `wheel_loop` 自己的執行緒上依序完成，不經過框的 worker。`kinematics.setpoint` 來自 group 外，所以 `pid.setpoint` 必須是 `latest`：group 的成員只能由 group 內的資料觸發，group 外的資料以 `latest` 讀最新的一筆。`pid.estop` 是緊急停止的輸入，例外：它可以來自 group 外，而且一到就處理。

**lockstep。** 在 **Sim** 下，robot 節點的 **mode** 選 `lockstep`。世界與圖輪流前進：每個框處理完這一步，世界才推進下一步，同一個場景每次的結果都相同。`fw check` 這時給一則 note：`drive` 有兩個 worker，讀 `latest` 輸入的 block（`kinematics` 讀 `hw`）看到的先後可能不同。在 `drive` 加上 `workers: 1`。

圖檔的內容：

**`graphs/drive.graph.yaml`**

```yaml
# The drive: a velocity command (/cmd_vel) to the two motors, through the wheel loop.
#   fw launch graphs/drive.graph.yaml                 the real target: the bench's motor model (devices/Motors)
#   fw launch graphs/drive.graph.yaml --target sim    the robot's motors and encoders in the world
version: 1
ros_distro: humble
robots:
  diffbot: { kind: diffbot, path: ../robots/diffbot }
sim: { mode: lockstep }
boxes:
  drive:
    workers: 1   # the wheel loop has its own thread; one worker keeps a lockstep run repeatable
    tap_record: true
    blocks:
      truth:      { sim: { pose: truth/base_link }, targets: [sim] }
      motors:     { device: Motors, sim: { encoders: encoders, torque: motors } }
      estimator:  { algorithm: SpeedEstimator }
      pid:        { algorithm: WheelPid }
      kinematics: { algorithm: kinematics }
      cmd:        { ros: cmd_in, topics: { cmd: /cmd_vel } }
      estop:      { ros: estop_in, topics: { stop: /estop } }
edges:
  - config://bench.yaml      -> motors.params
  - config://estimator.yaml  -> estimator.params
  - config://wheel_pid.yaml  -> pid.gains
  - robot://diffbot/hardware -> [motors.hw, pid.hw, kinematics.hw]
  # the wheel loop: read the encoders, estimate the speeds, control, write the motors
  - motors.encoders    -> estimator.angles
  - estimator.speeds   -> pid.speeds
  - pid.torque         -> motors.torque
  # its setpoint, from outside the loop
  - cmd.cmd            -> kinematics.cmd
  - kinematics.setpoint -> pid.setpoint
  - estop.stop         -> pid.estop
groups:
  wheel_loop: { period: 2ms, blocks: [motors, estimator, pid], rt_priority: 80 }
taps:
  - { output: truth.pose, publish: true }
  - { output: estimator.speeds, record: true }
  - { output: kinematics.setpoint, record: true }
  - { output: pid.torque, record: true }
```

group 的規則見[控制迴圈：group](../concepts/control-loop.md)，lockstep 見[模擬](../concepts/sim.md#lockstep)。

## B3.5 執行

**Run · real**（桌上的馬達模型），在另一個終端機送一個 0.4 m/s 的命令，持續 2 秒：

```bash
ros2 topic pub -t 20 -r 10 /cmd_vel geometry_msgs/msg/Twist "{linear: {x: 0.4}}"
```

- 點 `wheel_loop` 節點：詳情面板列出週期數（每秒約 500）、錯過的週期、起始延遲、執行時間，以及兩次週期開始之間的最長間隔。機器很忙時（同時建置、在 VM 裡執行），起始延遲超過週期的 10% 會出現 `group 'wheel_loop': a cycle started … late` 的警告。

  ![執行中 wheel_loop 的詳情：週期數、錯過的週期、起始延遲、執行時間、最長間隔](../img/b3-group-details.png)

- 命令停止 0.3 s 後（`setpoint_timeout`），`pid` 把目標視為 0，輪子煞停。
- 停止後，`out/runs/` 下最新的資料夾有 `drive-*.mcap`：以 fw viewer 開啟，把 `estimator.speeds` 與 `kinematics.setpoint` 畫在同一張圖上，可以看到轉速跟上目標的過程（[錄製、回放與重播](../concepts/recording.md)）。

**緊急停止。** 執行中送出：

```bash
ros2 topic pub --once /estop std_msgs/msg/Bool "{data: true}"
```

`pid` 轉為 error，訊息為 `emergency stop on 'estop': commands are not handled until the box is activated again`；詳情面板的 `safe stops` 多了 `emergency 1`，之後的 `speeds` 計入 `not handled`，力矩維持 0。按 **Stop** 再按 **Run**，鎖住解除。

![/estop 之後 pid 的詳情：error、latched、safe stops: emergency 1、not handled 持續增加](../img/b3-estop.png)

**在世界裡。** 測試世界開著時切到 **Sim**，按 **Run · sim**，送同樣的命令。這次輪子推動車身：

```bash
ros2 topic echo --once /fw/tap/drive/truth/pose --field twist.twist.linear
```

`x` 約為 0.4。lockstep 下世界的時間由圖決定，`/clock` 可能比真實時間慢。

**調整增益。** 執行中修改 `config/wheel_pid.yaml` 並存檔，新值立即生效。只想試用而暫不寫回檔案時：

```bash
fw params set 'config://wheel_pid.yaml#/kp' 0.4
```

工具列出現 `● 1 unsaved params`，按下後以 **Commit** 寫回檔案，或 **Discard** 回到檔案的值（[執行中調整參數](../concepts/params.md#執行中調整參數)）。

## 確認

- `fw check graphs/drive.graph.yaml` 與 `--target sim` 都印出 `ok (1 box(es), 7 block(s))`。
- 0.4 m/s 的命令下，`estimator.speeds` 在約 0.1 s 內到達 8 rad/s（0.4 / 0.05），超越量在 20% 以內。
- `/estop` 之後 `pid.torque` 的值是 0，之後不再送出非零的力矩。

範例專案的 `tests/check_wheel_loop.py` 在測試世界中自動檢查這三項：上升時間、超越量與穩態誤差，緊急停止後的力矩，以及 B5 的走到目標。

## 延伸閱讀

- [Device 與致動者](../concepts/device.md)：SAFE_STOP、watchdog、緊急停止
- [控制迴圈：group](../concepts/control-loop.md)：週期、抖動與超時、`rt_priority`
- [行程框與 ROS 邊界](../concepts/boxes-ros.md#ros-topic)：ROS topic
- [參數](../concepts/params.md)：熱更新與執行中調整

---

上一步：[B2. 馬達與編碼器](b2-motors.md)　下一步：[B4. 里程計與 ROS](b4-odom-ros.md)
