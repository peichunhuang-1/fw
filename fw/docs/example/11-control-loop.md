[fw 教學](../README.md) › [範例教學](README.md) › 11. 控制迴圈

# 11. 控制迴圈：輪速控制

這一步完成後，任務送出的速度命令 `/nav/cmd_vel` 不只發布到 ROS，也真的轉成兩個輪子的轉速，送到馬達。讀回輪速、計算、送出命令三件事每 10 ms 依序跑一次，並量測抖動；命令中斷或收到 `/nav/estop` 時，馬達會自動停下。

> 範例現在的版本裡，`wheel_radius`、`track`、`max_speed` 已經不在 `DriveParams`：第 12 步把它們移到機器人的硬體參數（[12. 在模擬裡跑](12-sim.md)）。這一步呈現迴圈最初的建法。

這一步用到三種前面沒有用過的東西：

- **device**：代表實體連線的 block，唯一呼叫硬體的程式。這裡是馬達控制器 `WheelBus`：讀回輪速、寫入命令
- **致動者**：寫 device 的 algorithm，這裡是 `WheelMotors`：把命令限制在範圍內。框架保證它一定有安全停止
- **group**：讓幾個 block 在自己的執行緒上每個週期依序執行，這裡是 `drive_loop`

![第 11 步新增的部分：行程框 drive 裡收合成一個節點的 group drive_loop、緊急停止的 ROS 輸入 estop，以及接到 speed 的 mission](../img/ui-canvas-stage11.png)

圖是編輯器的畫布。洋紅色虛線的節點是 group `drive_loop`，裡面是 `wheels`、`speed`、`motors` 三個 block；畫布把 group 收合成一個節點，標題寫著它的週期，節點上的 port 是連到 group 外的那些，寫成 `block.port`。`speed.target` 是 latest 輸入，可以來自 group 外的 `mission.cmd`；`motors.estop` 是緊急停止的輸入，也可以來自 group 外，而且一到就處理。

範例中的馬達控制器是模擬的：`WheelBus` 記住命令，並讓轉速以一階延遲跟上命令。換成真的馬達控制器時，只改 `WheelBus` 的 `read` 與 `write`，改成經由 serial / CAN 連線讀寫；`WheelMotors` 的限速與停止的邏輯、圖與 group 都不必改。

## 11.1 型別與參數

**New block…**，種類 `parameters`，名稱 `DriveParams`，欄位全部是 `double`：`wheel_radius`（`0.1`）、`track`（`0.5`）、`max_speed`（`30`）、`tau`（`0.08`）、`kp`（`0.6`）、`ki`（`4`）。

```bash
fw scaffold DriveParams --kind params --field wheel_radius:double=0.1 --field track:double=0.5 \
    --field max_speed:double=30 --field tau:double=0.08 --field kp:double=0.6 --field ki:double=4
```

補上範圍，內容見 [`params/drive_params.hpp`](../../examples/ekf_nav/params/drive_params.hpp)，並建立參數檔 [`config/drive.yaml`](../../examples/ekf_nav/config/drive.yaml)。

輪速、送給馬達的命令與假的馬達控制器寫在同一個標頭裡，內容見 [`types/motors.hpp`](../../examples/ekf_nav/types/motors.hpp)：`WheelSpeeds` 是左右輪的轉速，`MotorCommand` 是轉速加上是否煞車，`Motors` 是假的控制器，`advance()` 讓轉速依時間常數 `tau` 跟上命令，`braked` 時停在 0。

## 11.2 馬達控制器：device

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

`read` 每次被呼叫只讀一筆就返回，不自己跑迴圈；`ctx.now()` 是這個週期開始的 ROS 時間。`write` 在命令送到時當場呼叫。兩者不會同時執行，不必加鎖。完整內容見 [`devices/WheelBus/WheelBus.cpp`](../../examples/ekf_nav/devices/WheelBus/WheelBus.cpp)。

## 11.3 速度控制器

一般的 algorithm。**New block…**，種類 `algorithm`，名稱 `SpeedPid`：輸入 `speeds`：`ekf_nav/WheelSpeeds`（`trigger`）、`target`：`geometry_msgs/msg/Twist`（`latest`），參數 `ekf_nav::DriveParams`，輸出 `cmd`：`ekf_nav/WheelSpeeds`，寫成 class。

```bash
fw scaffold SpeedPid --kind algorithm --class --input speeds=ekf_nav/WheelSpeeds:trigger \
    --input target=geometry_msgs/msg/Twist:latest --input params=ekf_nav::DriveParams:latest \
    --output cmd=ekf_nav/WheelSpeeds
```

把 `target` 改成 `fw::Optional`：任務還沒送出命令時視為停止。輸出用 `fw::Msg`，沿用輪速的時間戳記。內容見 [`algorithms/SpeedPid/SpeedPid.cpp`](../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp)：由差速驅動的 `v`、`w` 算出兩輪的目標轉速，再對量到的轉速做 PI 控制。

## 11.4 馬達：致動者

**New block…**，種類 `algorithm`，名稱 `WheelMotors`。它寫 device，所以送給 device 的值用「Add an output to a device」加入，之後選單才出現緊急停止的輸入，Done 之後問 watchdog：

| 問題 | 回答 |
|---|---|
| Add parameters | `ekf_nav::DriveParams` |
| Add an input | `cmd`：`ekf_nav/WheelSpeeds` |
| Add an output to a device | `out`：`ekf_nav/MotorCommand` |
| Add an emergency input | `estop`：`std_msgs/msg/Bool` |
| How long without a command on cmd before it stops | `50ms` |

![Done 之後詢問 cmd 的 watchdog：多久沒有命令就停止；留空則不設](../img/ui-wizard-watchdog.png)

```bash
fw scaffold WheelMotors --kind algorithm --input params=ekf_nav::DriveParams:latest \
    --input cmd=ekf_nav/WheelSpeeds --output out=ekf_nav/MotorCommand:device \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=50ms
```

致動者就是寫 device 的 algorithm，一律是 class，檔案寫在 `algorithms/WheelMotors/`。骨架有三個函式：命令的 `on_cmd`、緊急停止的 `on_estop`（回傳 `true` 即停止），以及**必填**的 `safe_stop`。`on_cmd` 與 `safe_stop` 都只是送出一個值，由連線送到 `WheelBus`：

```cpp
void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveParams& p, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -p.max_speed, p.max_speed), std::clamp(cmd.right, -p.max_speed, p.max_speed)},
                                false};
}
bool on_estop(const std_msgs::msg::Bool& stop) { return stop.data; }
void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
    out = ekf_nav::MotorCommand{{}, why == fw::StopReason::emergency};  // an emergency also brakes
}
```

`safe_stop` 不需要的 USES 可以從 `SAFE_STOP(...)` 拿掉（範例拿掉了 `params`）。框架在框停止、處理函式拋出例外、超過 50 ms 沒有命令、緊急停止、資料結束時呼叫它，每次停止只呼叫一次，它送出的停止值當場寫進 `WheelBus`；緊急停止後會鎖住，直到下一次 activate（[SAFE_STOP](../concepts/device.md#safe_stop)）。完整內容見 [`algorithms/WheelMotors/WheelMotors.cpp`](../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp)。

限速寫在致動者而不是 device 裡：換成另一個馬達控制器（或模擬器）時只換 device，限速與停止的邏輯照樣執行。

緊急停止來自 ROS topic `/nav/estop`，需要一個 ROS 輸入（ROS 邊界的 block 寫在 C++ 裡，見[第 5 步](05-ros.md)），加在 [`algorithms/io/nav_ros.cpp`](../../examples/ekf_nav/algorithms/io/nav_ros.cpp)：

```cpp
FW_REGISTER_ROS_INPUT(estop_in, OUTPUTS(("stop", std_msgs::msg::Bool)));  // step 11: /nav/estop
```

`CMakeLists.txt` 與 `package.xml` 加上 `std_msgs`（`fw scaffold` 已經替 `WheelMotors` 加上；手寫的 `nav_ros.cpp` 也用同一個）。

## 11.5 放上圖：group

建置後：

1. 按 **New box**，名稱 `drive`。把 `WheelBus`、`SpeedPid`、`WheelMotors` 拖進去，分別命名為 `wheels`、`speed`、`motors`；再加入 ROS 輸入 `estop_in`，命名為 `estop`，topic 綁到 `/nav/estop`。
2. 拉線：`wheels.speeds` → `speed.speeds`、`speed.cmd` → `motors.cmd`、`motors.out` → `wheels.cmd`、`mission.cmd` → `speed.target`、`estop.stop` → `motors.estop`；三個 `params` 接上 `config://drive.yaml`。
3. 選取 `wheels`、`speed`、`motors`（按住 Shift 拖曳框選，或按住 Ctrl、macOS 為 Cmd 逐一點選），按工具列的 **New group**（或在其中一個上按右鍵 `New group…`）：名稱 `drive_loop`，週期 `10ms`，其他三項留空。三個 block 收合成一個洋紅色虛線的節點 `drive_loop`。

雙擊這個節點，旁邊開啟 group 的分頁，只有它的三個 block 與它們之間的連線。外框左側列出節點對外的輸入，每一個以虛線接到成員的 port；連到 group 外的 port 一定列出（斜體）。其他 port 要露在節點上時，把它拉到外框左側（輸入）或右側（輸出）的 `+`。

![drive_loop 的分頁：wheels、speed、motors 與它們之間的連線；外框左側是節點對外的 speed.target、motors.estop](../img/ui-canvas-stage11-group.png)

選取的 block 不能組成 group 時，畫布會立即說明原因：例如只選 `speed` 與 `motors` 時，沒有每個週期都會執行的成員（沒有會讀的 device）；選了 `wheel` 時，driver 自己跑迴圈，不能放進 group。

圖檔新增的部分：

```yaml
cores: 10
boxes:
  drive:
    workers: 1
    blocks:
      wheels:  { device: WheelBus }
      speed:   { algorithm: SpeedPid }
      motors:  { algorithm: WheelMotors }
      estop:   { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - config://drive.yaml -> [wheels.params, speed.params, motors.params]
  - mission.cmd   -> [ros.cmd, speed.target]
  - wheels.speeds -> speed.speeds
  - speed.cmd     -> motors.cmd
  - motors.out    -> wheels.cmd
  - estop.stop    -> motors.estop
groups:
  drive_loop: { period: 10ms, blocks: [wheels, speed, motors] }
```

每個週期，`wheels` 先讀回輪速，`speed` 接著計算，`motors` 最後送出命令，命令當場寫進 `wheels`，全部在 `drive_loop` 自己的執行緒上依序完成，不經過框的 worker。`motors.out → wheels.cmd` 這條線不決定順序：寫入在送出的當下發生。

group 有一條自己的執行緒，`drive` 框還有一個 worker（處理 `estop` 與送往其他框的資料），合計使執行緒超過第 9 步設定的 `cores: 8`；`fw check` 會警告。範例假設機器人的電腦有 10 個核心，把 `cores` 改為 `10`。

## 確認

`fw check graphs/nav_live.graph.yaml` 回報 `ok (5 box(es), 23 block(s))`，只剩第 7 步起就有的 `ON_EOS` 警告。

按 **Run**。五個框都顯示 `active`。

- 點 `drive_loop` 節點，詳情面板列出週期數（每秒增加約 100）、錯過的週期數、起始延遲、執行時間，以及兩次週期開始之間的最長間隔；節點上也顯示 `late …`（p95 的起始延遲）與超時次數。這台機器很忙時起始延遲會變大，超過週期的 10%（`jitter_warn` 的預設）時，終端機會出現 `group 'drive_loop': a cycle started … late` 的警告，每秒最多一則，節點也變成警告色。
- 機器很忙（例如同時建置，或在 VM 裡執行）時，最長間隔可能超過 `motors` 的 watchdog（50ms），`motors` 就會 `SAFE_STOP(watchdog)` 一次，下一筆命令時恢復。這是 watchdog 的用途；實機上請給 `drive_loop` 設 `rt_priority`（[抖動與超時](../concepts/control-loop.md#抖動與超時)）。

  ![執行中的 drive_loop：詳情面板列出週期數、錯過的週期、起始延遲、執行時間與最長間隔](../img/ui-run-group.png)
- 雙擊 `drive_loop` 開啟它的分頁，點 `motors`：詳情面板列出 `watchdog cmd 50ms`、`emergency estop`，執行中顯示 `safe stops: none`；點 `wheels`：顯示 `opened`，以及寫入與讀取的次數。
- 在終端機執行 `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`：`motors` 轉為 error，訊息為 `emergency stop on 'estop': commands are not handled until the box is activated again`；詳情面板顯示 `latched by an emergency stop`，`safe stops` 多了 `emergency 1`，之後送來的命令計入 `not handled`，馬達保持停止。按 **Stop** 再按 **Run**，鎖住解除。

  ![緊急停止之後的 motors：latched by an emergency stop，safe stops 為 emergency 1，之後的命令計入 not handled](../img/ui-run-estop.png)

重播的圖 `nav_replay` 沒有 `drive` 框；即使把它放進去，圖上有 mcap driver 時 `wheels` 也不會開啟：`motors` 照常計算，它送出的命令只計數、不寫入，除非在 `wheels` 上寫 `actuate: true`（[重播與 job](../concepts/device.md#重播與-job)）。

## 接下來

到這一步，機器人上要跑的部分都完成了：感測、定位、建圖、任務與控制迴圈。但範例沒有真的機器人，前面每一步都由假的 driver 與假的馬達控制器代替硬體，所以控制迴圈其實只是在控制一個公式。

[下一步](12-sim.md)把同一張圖接到 Isaac Sim 裡的 rover：感測器的資料改由世界送來，`motors` 的命令真的推動世界裡的輪子，而 EKF、建圖、任務與控制迴圈的程式都不用改。輪半徑、輪距這些屬於機器人的數值也會從 `config/drive.yaml` 移到機器人自己的描述裡。

之後可依需要查閱：

- [概念](../README.md#概念)：每個機制的完整規則。
- [參考](../README.md#參考)：圖檔的所有鍵、註冊巨集、指令與錯誤訊息。
- [已知限制](../reference/limits.md)。

## 延伸閱讀

- [Device 與致動者](../concepts/device.md)：device 的讀寫、`SAFE_STOP` 的每個時點、watchdog、緊急停止的鎖
- [控制迴圈：group](../concepts/control-loop.md)：group 的規則、抖動與超時、即時排程（`rt_priority`、`cpu`）

---

上一步：[10. 錄製與重播](10-replay.md)　下一步：[12. 在模擬裡跑](12-sim.md)
