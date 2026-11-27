[fw 教學](../README.md) › [範例教學](README.md) › 12. 在模擬裡跑

# 12. 在模擬裡跑

到第 11 步為止，範例沒有真的機器人：每個感測器都是假的 driver（`imu_fake`、`wheel_fake`、`gps_fake`、`lidar_fake`），馬達控制器也只是 `WheelBus` 裡的一個公式。這一步把**同一張** `nav_live.graph.yaml` 接到 Isaac Sim 世界裡的 rover：感測器的資料改由世界送來，`motors` 的命令真的推動世界裡的四個輪子。EKF、建圖、任務與控制迴圈的程式一行都不改。

完成後，這張圖有兩個 **target**：

| target | 在哪裡跑 | 碰硬體的 block |
|---|---|---|
| **real** | 機器人上（這個範例沒有機器人，所以就是前 11 步的樣子） | 照原樣執行：假的 driver、`WheelBus` |
| **sim** | 模擬世界裡的 rover | 換成連到世界的 **bridge**：埠完全相同，資料來自 rover 的感測器，命令送到 rover 的致動器 |

只有 driver 與 device 會被換掉，其他 block（包括致動者 `motors` 與它的 `SAFE_STOP`、`WATCHDOG`）在兩個 target 下是同一份程式。所以 sim 下測過的控制迴圈，就是之後上機器人的那一個。規則的完整說明見[模擬](../concepts/sim.md)。

這一步用到這些前面沒有用過的東西：

- **robot**：圖跑在哪台機器人上（`robots:`）。機器人由它自己 repo 裡的 `robot.yaml` 描述：有哪些感測器、致動器，以及硬體參數。
- **硬體參數**：輪半徑、輪距、最高轉速屬於機器人，不屬於演算法。它們只寫在 `robot.yaml`，block 用一個 `FW_HARDWARE` 型別的輸入，從 `robot://rover/hardware` 整包接收。
- **綁定**：driver 或 device 的哪個埠對應世界裡的哪個資源（block 的 `sim:`）。
- **TypeAdapter**：專案自己的型別（`WheelSpeeds`、`MotorCommand`）以世界的訊息（`JointState`）傳送的轉換。

這一步比前面的都長，因為它同時碰到三個地方：世界（另一個程式）、專案的程式碼（硬體參數與 TypeAdapter），以及圖。建議依序做，每一小節結束時都有可以檢查的東西。

## 12.1 準備世界

世界是另一個程式：fw_sim，一個在 docker 裡跑 Isaac Sim 的 VS Code 擴充功能。它的安裝與設定見 fw_sim repo 的 `docs/quickstart.md`，這裡只列這一步需要的：

1. 需要 NVIDIA GPU、docker 與 NVIDIA Container Toolkit。第一次使用要下載約 10 GB 的 Isaac Sim 映像（World 檢視的 **Pull the image**）。
2. **robot 根目錄。** 所有機器人的 repo 都放在主機上同一個資料夾裡，每個 repo 的資料夾名稱要等於它 `robot.yaml` 的 `name:`。範例的 rover 在 fw_sim repo 的 `examples/rover/`，所以最簡單的做法是把 `<fw_sim 的 checkout>/examples` 當作 robot 根目錄。在 fw_sim 的視窗執行 **fw sim: Set the robots root…** 選這個資料夾。世界把它唯讀掛在 `/robots`，fw 這邊（12.2）也要掛同一個資料夾。
3. 按 World 標題列的 ▶ **Start**。第一次要編譯 shader，需要好幾分鐘；之後約 30 秒。看到 *running*、狀態列顯示 `sim 1.00×` 就好了。
4. 在 **Robots** 按 **+**，選 `examples/rover`，實例名稱用預設的 `r1`。實例名稱就是它的 ROS namespace：rover 的 topic 是 `/r1/imu`、`/r1/joints`、`/r1/wheels/cmd`……。每個資源旁會標示是否已建好；fw 只能綁已建好的資源。

rover 有這些資源（`examples/rover/robot.yaml`），後面的綁定就用這些名稱：

| 名稱 | 種類 | 訊息型別 | 說明 |
|---|---|---|---|
| `imu` | 感測器 | `sensor_msgs/msg/Imu` | 200 Hz，沒有雜訊 |
| `joints` | 感測器 | `sensor_msgs/msg/JointState` | 每個 physics step 一次，四個輪子 `fl`、`fr`、`rl`、`rr` |
| `odom` | 感測器 | `nav_msgs/msg/Odometry` | 50 Hz，原點是 rover 第一次出現的位置 |
| `gps` | 感測器 | `sensor_msgs/msg/NavSatFix` | 5 Hz，WGS84 經緯度，水平雜訊 0.5 m |
| `lidar` | 感測器 | `sensor_msgs/msg/PointCloud2` | 10 Hz，一圈 360 點 |
| `front` | 感測器 | `sensor_msgs/msg/Image` | 相機，這個範例不用 |
| `wheels` | 致動器 | `sensor_msgs/msg/JointState` | 四個輪子的轉速命令（rad/s），維持到下一筆 |
| `base` | 致動器 | `geometry_msgs/msg/Twist` | 直接給車身速度，這個範例不用 |
| `truth/base_link` | ground truth | `nav_msgs/msg/Odometry` | 車身的真實位姿，只有世界有 |

`robot.yaml` 還有一段 `hardware:`，是 rover 作者寫的硬體參數，名稱與單位由他決定：

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m,     doc: "between the wheels' contact points" }
  max_wheel:    { value: 30,   unit: rad/s, doc: "the motors' top speed" }
```

注意它和第 11 步 `config/drive.yaml` 的值不同（輪半徑 0.1 m、輪距 0.5 m）。如果照原樣跑，`SpeedPid` 會用錯的輪半徑把速度命令換成轉速，rover 只會以命令的 0.6 倍前進。12.3 會處理這件事。

**兩邊要在同一個 ROS domain。** fw_sim 的 `fwSim.rosDomainId` 留空時用主機的 `ROS_DOMAIN_ID`（沒有就是 0）；專案的 dev container 預設也是 0，所以兩邊都不設就能連上。要用別的 domain（例如同一個網段還有別的 ROS 程式）時，fw_sim 設 `fwSim.rosDomainId`，專案則在 `.devcontainer/devcontainer.json` 加上 `"containerEnv": { "ROS_DOMAIN_ID": "77" }` 再 Rebuild Container。專案的 container 用 `--network=host`（`fw new` 已經寫好），所以和世界在同一台電腦時不用其他設定。

確認：在專案的終端機執行 `fw sim world`（不加圖檔），會列出世界、它的 rover 與 `/clock` 的速率：

```text
world 'fw_sim': proto 1, realtime, ROS humble, epoch 0 (…)
  r1 (rover): imu, joints, odom, gps, lidar, front, wheels, base, truth/base_link
/clock: … per second, 1.00 x real time
```

說找不到世界時，幾乎都是兩邊的 `ROS_DOMAIN_ID` 或 RMW 不同，或世界還沒到 *running*。

## 12.2 掛上 robot 根目錄

fw 要讀 rover 的 `robot.yaml` 才知道它有什麼，所以專案的 container 也要掛同一個 robot 根目錄。

每張圖的畫布上都有一個 **robot 節點**。還沒選機器人時，它寫 *no robot yet*，下方有 **Add robot…** 與 **robots root: not set**。

1. 按 **robots root: not set**（或命令面板的 **fw: Set robots root…**），輸入**主機上**的資料夾，也就是 12.1 的 `<fw_sim 的 checkout>/examples`。可以用 `~` 開頭。
2. 編輯器執行 `fw robots root <主機資料夾>`：它在 `.devcontainer/devcontainer.json` 寫入一個唯讀掛載（`source=<主機資料夾>,target=/robots`），並提議 Rebuild Container。按下去。
3. 重建之後，container 裡有 `/robots/rover/robot.yaml`，按鈕顯示 **robots root: <主機資料夾>**。

命令列的做法是 `fw robots root ~/code/fw_sim/examples`，然後 **Dev Containers: Rebuild Container**。

robot 根目錄沒有預設值：fw 不知道你的機器人 repo 放在哪裡。圖的機器人在 `/robots` 之下而 container 沒有掛它時，robot 節點顯示 **not mounted** 與 **Set robots root…**，編輯器跳出一次警告，`fw check` 是錯誤。

## 12.3 加入機器人

按 robot 節點的 **Add robot…**。清單列出：

- robot 根目錄裡的機器人（這裡是 `rover`，旁邊寫 `/robots/rover`）；
- 世界開著時，世界裡的實例（`r1 (rover)`，旁邊寫它有幾個資源）。清單會先出現，世界的項目在 `fw sim world` 回答後才補上，需要一兩秒；
- **A robot.yaml…**：robot 根目錄外的機器人；
- **Set robots root…**。

選 `rover`。圖檔多了：

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }
```

`rover` 是圖給這台機器人取的名字（`robot://rover/...` 用它）；`kind` 是 `robot.yaml` 的 `name:`；`path` 是它的資料夾。robot 節點的標題變成 `rover`，下方列出 **hardware** 埠與它的三個項目：`wheel_radius 60 mm`、`track 0.34 m`、`max_wheel 30 rad/s`。

之後要換一台機器人時，同一個按鈕寫 **Change robot…**。換的時候圖裡的名字 `rover` 不變，只換 `kind`、`path` 與 `instance`，所以接到 `robot://rover/hardware` 的線都還在。

> 從世界的項目（`r1 (rover)`）選也可以：機器人的名字會取實例名稱 `r1`，有資料夾時也一併寫入，畫布並切到 Sim。這個範例從 robot 根目錄選，讓名字是 `rover`。

## 12.4 硬體參數交給機器人

第 11 步把輪半徑、輪距與最高轉速放在 `DriveParams`，值寫在專案的 `config/drive.yaml`。這些是機器人的數值：換一台機器人時，它們應該跟著機器人換，而不是去改控制器的參數檔。這一節把它們移到一個 `FW_HARDWARE` 結構，值由 robot 節點的 **hardware** 埠送進來。

### 12.4.1 硬體參數的結構

在 `params/` 新增 [`drive_geometry.hpp`](../../examples/ekf_nav/params/drive_geometry.hpp)。`New block…` 還沒有這個種類，所以照下面手寫：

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

- 欄位用**演算法自己的名字與單位**。`max_speed` 是 `SpeedPid` 原本的名字，不必為了 rover 改成 `max_wheel`；名字不同的欄位在圖上對應（12.4.4）。
- 每個數字欄位都要有 `UNIT`。fw 依它換算：rover 的 `60 mm` 送進來是 `0.06`。
- 不能有 `DEFAULT` 或 `RANGE`（編譯錯誤）。值一定來自機器人，專案裡沒有「預設的輪半徑」。

### 12.4.2 從 DriveParams 拿掉這三個欄位

[`params/drive_params.hpp`](../../examples/ekf_nav/params/drive_params.hpp) 只留下馬達的延遲與控制器的增益：

```cpp
struct DriveParams {
    double tau = 0.08;  // s: how fast a motor follows its command
    double kp = 0.6;
    double ki = 4.0;
};

FW_PARAMS(ekf_nav::DriveParams,
          FIELD(tau, DEFAULT(0.08), RANGE(0, 2)),
          FIELD(kp, DEFAULT(0.6), RANGE(0, 100)),
          FIELD(ki, DEFAULT(4.0), RANGE(0, 100)))
```

[`config/drive.yaml`](../../examples/ekf_nav/config/drive.yaml) 也刪掉 `wheel_radius`、`track`、`max_speed` 三行。

### 12.4.3 兩個 block 改讀 DriveGeometry

`SpeedPid` 多一個輸入 `hw`，處理函式多一個參數，原本讀 `p.track`、`p.wheel_radius`、`p.max_speed` 的地方改讀 `hw`：

```cpp
#include "params/drive_geometry.hpp"
...
    void operator()(const fw::Msg<ekf_nav::WheelSpeeds>& speeds, fw::Optional<const geometry_msgs::msg::Twist&> target,
                    const ekf_nav::DriveGeometry& hw, const ekf_nav::DriveParams& p, fw::Msg<ekf_nav::WheelSpeeds>& cmd) {
        const double v = target ? target->linear.x : 0.0, w = target ? target->angular.z : 0.0;
        const double want_l = (v - w * hw.track / 2) / hw.wheel_radius, want_r = (v + w * hw.track / 2) / hw.wheel_radius;
        ...
    }
...
FW_REGISTER_ALGORITHM_CLASS(SpeedPid,
    INPUTS(("speeds", ekf_nav::WheelSpeeds, trigger), ("target", geometry_msgs::msg::Twist, latest),
           ("hw", ekf_nav::DriveGeometry, latest), ("params", ekf_nav::DriveParams, latest)),
    OUTPUTS(("cmd", ekf_nav::WheelSpeeds)), ON_ACTIVATE(&SpeedPid::on_activate));
```

`hw` 和參數一樣是 `latest` 輸入：在 configure 時送一次，之後不會變。內部的 `wheel()` 也改成接收 `hw`，用 `hw.max_speed` 限制。完整內容見 [`algorithms/SpeedPid/SpeedPid.cpp`](../../examples/ekf_nav/algorithms/SpeedPid/SpeedPid.cpp)。

`WheelMotors` 只用到 `max_speed`，所以它的 `params` 整個換成 `hw`：

```cpp
#include "params/drive_geometry.hpp"
...
    void on_cmd(const ekf_nav::WheelSpeeds& cmd, const ekf_nav::DriveGeometry& hw, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{{std::clamp(cmd.left, -hw.max_speed, hw.max_speed), std::clamp(cmd.right, -hw.max_speed, hw.max_speed)},
                                    false};
    }
...
FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("hw", ekf_nav::DriveGeometry, latest)),
    OUTPUTS(("out", ekf_nav::MotorCommand)),
    ON(("cmd", ekf_nav::WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("hw"), EMITS("out")),
    ...
```

完整內容見 [`algorithms/WheelMotors/WheelMotors.cpp`](../../examples/ekf_nav/algorithms/WheelMotors/WheelMotors.cpp)。`WheelBus` 只用 `tau`，不用改。

按 **Build**。

### 12.4.4 接上 hardware 埠

建置後，畫布上 `motors` 沒有 `params` 埠了，`config://drive.yaml` 接到 `motors.params` 的那條線已經沒有對象，`fw check` 會報錯：選取它，按 Delete。

接著從 robot 節點的 **hardware** 埠拉到 `speed.hw`，再拉一條到 `motors.hw`。圖檔寫入：

```yaml
  - robot://rover/hardware -> [speed.hw, motors.hw]
```

這個埠只接得上 `FW_HARDWARE` 型別的輸入；拉到別的輸入，或從 `config://` 檔案拉到 `hw`，都放不下去，滑鼠旁會說明原因。

這時 `fw check` 會說：

```text
error: … DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: <block>: { hardware: { max_speed: <entry> } }
```

fw 逐欄找機器人的同名項目：`wheel_radius` 與 `track` 找到了，`max_speed` 沒有，rover 叫它 `max_wheel`。fw 不猜，要你指明。目前畫布還不能編輯這個對應，請用文字編輯器開啟圖檔（分頁右上角的 **Reopen Editor With… → Text Editor**，或在檔案總管右鍵 **Open With…**），在兩個 block 上加 `hardware:`：

```yaml
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
```

`hardware:` 的鍵是 block 的欄位，值是機器人的項目。存檔後回到畫布，`fw check` 不再報這個錯誤。

在 real target 下，這些值來自 `/robots/rover/robot.yaml`：`speed` 收到的 `hw` 是 `{wheel_radius: 0.06, track: 0.34, max_speed: 30}`。所以從這一步起，real 下的假機器人也用 rover 的尺寸。

## 12.5 切到 Sim

畫布工具列 **Run** 旁邊有 **Real | Sim**（分頁標題列右上角也有同一個切換鈕），亮的是目前的 target。按 **Sim**：

- Run 按鈕變成 **Run · sim**，按下去是 `fw launch --target sim`。
- robot 節點除了 hardware，還列出 rover 的感測器（`imu`、`joints`、`odom`、`gps`、`lidar`、`front`、truth 的 `base_link`）與致動器（`wheels`、`base`）。
- 世界開著時，robot 節點的上方顯示世界的名字、模式、`/clock` 的速率，以及這張圖能不能在裡面跑（`drives r1`，或不能跑的原因）。它每 15 秒用 `fw sim world` 看一次，**Look again** 立即再看。
- 每個 block 的型別列上多了一個小切換鈕，寫 **real+sim**（12.8）。

現在什麼都還沒綁定，`fw check` 在 sim target 下會報錯，每則前面標 `sim target:`：

- `wheels` 是 device，沒有 `sim:` 是**錯誤**：在世界裡跑它，就會去開一個不存在的馬達控制器。
- `imu`、`wheel`、`gps`、`lidar` 是 driver，沒有 `sim:` 是**警告**：driver 讀的可能是檔案或網路，不一定是硬體，所以 fw 只提醒。但這裡它們是假的感測器，在世界裡跑就會餵 EKF 一條假的軌跡，和 rover 實際的動作無關，所以都要綁。

## 12.6 綁定感測器

從 block 的輸出拉到 robot 節點上的感測器，就寫入那個 block 的 `sim:`：

| 從 | 拉到 | 寫入 |
|---|---|---|
| `imu.imu` | `imu` | `imu: { driver: imu_fake, sim: { imu: imu } }` |
| `wheel.odom` | `odom` | `wheel: { driver: wheel_fake, sim: { odom: odom } }` |
| `gps.fix` | `gps` | `gps: { driver: gps_fake, sim: { fix: gps } }` |
| `lidar.cloud` | `lidar` | `lidar: { driver: lidar_fake, sim: { cloud: lidar } }` |

`sim:` 的鍵是 block 的埠，值是機器人的資源。綁好的線畫成綠色虛線，block 標上 **sim**，表示它在 sim target 下會換成 bridge。

也可以不拉線：選取 block，詳情面板的 **Sim binding** 為每個可綁定的埠列出一個下拉選單，只列出型別合適的資源。刪掉綠色的線就拿掉綁定。

**型別要相同。** 綁定的埠傳的是世界的訊息，所以埠的型別必須就是那個資源的訊息型別。四個假 driver 當初就是照真的感測器的訊息寫的（第 3、4、6 步），所以都直接合得上。型別不合的線放不下去，滑鼠旁會說明，例如把 `imu.imu` 拉到 `joints`：

```text
imu.imu is sensor_msgs/msg/Imu, and joints is sensor_msgs/msg/JointState
```

**sim target 下發生什麼。** 綁了 `sim:` 的 driver 在 sim target 下換成 bridge（`fw/sim/Source`），世界的訊息一到就從同一個埠送出。原本的 driver 一個函式都不會被呼叫：`imu_fake` 不會執行，`config://sensors/imu.yaml -> imu.params` 這種參數的線在 sim 下也會拿掉。下游（`ekf.imu`）看到的是同一個埠，所以 EKF 不知道也不需要知道資料是從哪裡來的。

**GPS。** `gps_fake` 與 rover 的 `gps` 都送 WGS84 的 `NavSatFix`，所以 `gps` 和其他感測器一樣直接綁，再由第 4 步的 `GpsLocal` 換成 EKF 讀的公尺數。`GpsLocal` 的原點是最初幾筆 fix 的平均，每次框啟動時重新找，所以在世界裡 EKF 的座標原點就是 rover 一開始的位置，不必知道世界的 `fwSim.geoOrigin`。

## 12.7 綁定輪子：TypeAdapter

剩下 `wheels`（`WheelBus`）：它的讀取輸出 `speeds` 要綁 rover 的 `joints`，寫入輸入 `cmd` 要綁致動器 `wheels`。device 的每個輸出與每個寫入輸入都必須綁定，否則在世界裡它會悄悄地沒有資料。

試著從 `wheels.speeds` 拉到 `joints`：線放不下去，提示是

```text
wheels.speeds is ekf_nav/WheelSpeeds, and joints is sensor_msgs/msg/JointState
```

旁邊還有一個按鈕 **Write a TypeAdapter…**。`WheelSpeeds` 是專案自己的結構（左右兩個 `double`），世界送的是 `JointState`（四個關節的名字與轉速）。fw 需要知道兩者怎麼互換，這就是 TypeAdapter（[TypeAdapter](../concepts/types.md#typeadapter)）。

### 12.7.1 產生 adapter

按 **Write a TypeAdapter…**。編輯器執行

```bash
fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState
```

它做了這些事：

- 寫出 `types/wheel_speeds_ros.hpp`：一個 `rclcpp::TypeAdapter<ekf_nav::WheelSpeeds, sensor_msgs::msg::JointState>`，兩個轉換函式的本體是 `TODO`，旁邊以註解列出兩邊的欄位（`WheelSpeeds` 的 `left`、`right`，`JointState` 的 `header`、`name`、`position`、`velocity`、`effort`）。
- 必要時在 `CMakeLists.txt` 與 `package.xml` 加上 `sensor_msgs`。
- 開啟新檔案與型別的標頭 `types/motors.hpp`，並說明標頭裡要手動改的兩件事：

  ```text
  Fill in its two conversions; in types/motors.hpp, after the struct: #include "types/wheel_speeds_ros.hpp"  and  FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState). Build, and ekf_nav/WheelSpeeds binds to sensor_msgs/msg/JointState.
  ```

`FW_REGISTER_TYPE` 的第三個引數是這個型別的 **`.msg` 形式**：它跨框傳送、錄製、以及和世界交換時都以這個訊息出現。一個型別只有一個 `.msg` 形式，實機與世界共用。

### 12.7.2 填入轉換

`WheelSpeeds` 是左右兩側，rover 有四個輪子，所以要決定怎麼對應。範例的寫法（[`types/wheel_speeds_ros.hpp`](../../examples/ekf_nav/types/wheel_speeds_ros.hpp)）：

- 關節的名稱是 rover 的 `fl`、`fr`、`rl`、`rr`（`robot.yaml` 的 `joints:`）。TypeAdapter 是靜態的，讀不到圖或機器人的設定，所以寫成 adapter 裡的常數。
- 送出時，左輪的轉速給 `fl` 與 `rl`，右輪給 `fr` 與 `rr`。
- 讀回時，每一側取兩輪的平均。
- 缺任何一個關節，或 `velocity` 的數量與 `name` 不同時，拋出 `std::invalid_argument`。這筆訊息不會送進來，並在統計裡計為 `malformed`。

```cpp
namespace ekf_nav::wheel_joints {
inline const std::array<std::string, 4> kNames = {"fl", "fr", "rl", "rr"};
inline constexpr std::array<bool, 4> kLeft = {true, false, true, false};

inline void to_ros(double left, double right, sensor_msgs::msg::JointState& dst) {
    dst.name.assign(kNames.begin(), kNames.end());
    dst.velocity.resize(kNames.size());
    for (std::size_t i = 0; i < kNames.size(); ++i) dst.velocity[i] = kLeft[i] ? left : right;
    dst.position.clear();
    dst.effort.clear();
}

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
    ...
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        ekf_nav::wheel_joints::to_ros(src.left, src.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.left, dst.right);
    }
};
```

兩個 helper 放在 namespace 裡，是因為 `MotorCommand` 的 adapter 也要用同一組關節。`header.stamp` 不用設：送出時 fw 會把訊息的時間戳寫進去，收到時也從它讀回。

### 12.7.3 MotorCommand

接著從 robot 節點的致動器 `wheels` 拉到 `wheels.cmd`，同樣被拒絕，同樣按 **Write a TypeAdapter…**，產生 `types/motor_command_ros.hpp`。`MotorCommand` 是轉速加上是否煞車，`JointState` 沒有煞車，所以（[`types/motor_command_ros.hpp`](../../examples/ekf_nav/types/motor_command_ros.hpp)）：

```cpp
#include "types/wheel_speeds_ros.hpp"
...
    static void convert_to_ros_message(const custom_type& src, ros_message_type& dst) {
        if (src.brake) ekf_nav::wheel_joints::to_ros(0.0, 0.0, dst);  // a brake: 0 on all four
        else ekf_nav::wheel_joints::to_ros(src.speed.left, src.speed.right, dst);
    }
    static void convert_to_custom(const ros_message_type& src, custom_type& dst) {
        ekf_nav::wheel_joints::from_ros(src, dst.speed.left, dst.speed.right);
        dst.brake = false;
    }
```

### 12.7.4 註冊並建置

`types/motors.hpp` 的結尾改成：

```cpp
}  // namespace ekf_nav

// Across boxes and to the simulated world, both are the wheels' sensor_msgs/JointState (their TypeAdapters)
#include "types/wheel_speeds_ros.hpp"
#include "types/motor_command_ros.hpp"
FW_REGISTER_TYPE(ekf_nav::WheelSpeeds, "ekf_nav/WheelSpeeds", sensor_msgs::msg::JointState)
FW_REGISTER_TYPE(ekf_nav::MotorCommand, "ekf_nav/MotorCommand", sensor_msgs::msg::JointState)
```

`#include` 要放在結構定義之後：adapter 需要 `WheelSpeeds` 已經宣告，它自己不 include 這個標頭。

按 **Build**。再拉一次 `wheels.speeds` → `joints` 與 `wheels` → `wheels.cmd`，這次就放得下：

```yaml
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

sim target 下，`wheels` 換成 device 的 bridge（`fw/sim/Device`）。它仍然是 device，留在 `drive_loop` 裡：每個週期一開始先讀它，送出上次讀取之後收到的最新一筆 `/r1/joints`；`motors` 寫給它的命令當場發到 `/r1/wheels/cmd`。`SpeedPid` 與 `WheelMotors` 照原樣執行，`SAFE_STOP` 的停止值也只是一筆寫給 device 的值，所以框停止、watchdog 或 `/nav/estop` 時，世界裡的 rover 一樣會停下。

## 12.8 哪些 block 在哪個 target

有 `sim:` 的圖裡，每個 block 的型別列上都有一個切換鈕：**real+sim**、**real** 或 **sim**，點一下換到下一個，寫入 block 的 `targets:`。

這個範例的 block 全部保持 **real+sim**：兩個 target 下都在，下游的線不用改，差別只在 sim 下由綁定的資源取代。如果把 `imu` 改成 **real**（`targets: [real]`），sim 下這個 block 和它的線一起消失，EKF 就收不到 IMU。不在目前 target 的 block 以淡色虛線框顯示。

**只在世界裡的 block。** 想用只有世界才有的資料，例如 rover 的真實位姿，可以從 robot 節點的 `base_link`（truth）拖到畫布的空白處，或用 **New block… → from the world (sim only)**。它是 `targets: [sim]` 的 block，沒有種類，埠就是它的綁定：

```yaml
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
```

它的切換鈕固定顯示 **sim**，不能點：它沒有程式可以在機器人上跑。範例沒有放這個 block；想比較 EKF 與真值時，可以加上它，並在 `taps:` 錄下 `truth.pose`，之後在 fw viewer 裡和 `ekf.pose` 疊在一起看（[第 10 步](10-replay.md)）。

## 12.9 圖上加了什麼

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # the rover's repository, under the robots root (fw robots root)
boxes:
  sense:
    blocks:
      imu:   { driver: imu_fake, sim: { imu: imu } }
      wheel: { driver: wheel_fake, sim: { odom: odom } }
      gps:   { driver: gps_fake, sim: { fix: gps } }
      gps_local: { algorithm: GpsLocal }
      lidar: { driver: lidar_fake, sim: { cloud: lidar } }
  ...
  drive:
    blocks:
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
      estop:   { ros: estop_in, topics: { stop: /nav/estop } }
edges:
  - config://drive.yaml         -> [wheels.params, speed.params]   # motors.params is gone
  - robot://rover/hardware      -> [speed.hw, motors.hw]
  ...
```

世界裡只有一台 rover 時，fw 自己找到它，不必寫實例。世界裡有好幾台同種的機器人時，robot 節點的 **instance** 選單挑這張圖要開的那一台，寫成 `robots: rover: { …, instance: r1 }`；`fw launch --instance r2` 可以在啟動時覆寫。範例的圖檔把它寫在最外層的 `sim: { instance: r1 }`，意思相同。

這時兩個 target 都能檢查，不需要開世界：fw 從 `/robots/rover/robot.yaml` 就知道 rover 有什麼。

```bash
fw check graphs/nav_live.graph.yaml                  # real，以及 sim
fw check graphs/nav_live.graph.yaml --target sim     # 只有 sim
```

回報 `ok (5 box(es), 23 block(s))`，只剩第 7 步起就有的 `ON_EOS` 警告。

## 12.10 在世界裡跑

世界開著（12.1），編輯器在 **Sim** 下，robot 節點顯示 `drives r1`，每個綁定的資源旁的圓點是實心的（世界有在發布或訂閱它的 topic）。也可以在終端機確認：

```bash
fw sim world graphs/nav_live.graph.yaml
```

它不啟動任何東西，只列出世界、`/clock`、這張圖能不能在裡面跑（`graphs/nav_live.graph.yaml can run in it, driving r1`），以及每個綁定的 topic 世界有沒有在服務。

按 **Run · sim**（命令列是 `fw launch graphs/nav_live.graph.yaml --target sim`）。每個框依序：

1. 最多等 10 秒，等世界出現；協定版本、ROS 版本或模式與圖不同時不啟動。
2. 決定它驅動哪一台 rover（這裡是唯一的 `r1`），檢查每個綁定的資源都在，並把世界送來的硬體參數與 `/robots/rover/robot.yaml` 逐項比對，不同就停止啟動。
3. 在 rover 的 namespace 裡執行，並使用世界的時鐘（`use_sim_time`）。bridge 的 topic 相對於這個 namespace（`/r1/joints`、`/r1/wheels/cmd`）；圖上其他的 topic 照寫的名稱（`/nav/pose`、`/nav/estop`）。

五個框都顯示 `active` 之後：

- 任務開始巡邏，`mission.cmd` 經 `speed`、`motors`、`wheels` 推動世界裡的 rover。用 `ros2 topic echo /r1/truth/base_link --field pose.pose.position` 可以看到 rover 的真實位置在變。
- 點 `drive_loop`：週期數照常增加。它跟著世界的 `/clock` 計時，世界暫停時它也停，watchdog 不會因為暫停而觸發。
- 點 `ekf`：IMU、輪速與 GPS 的更新次數都在增加。`/nav/pose` 從 rover 最初幾筆 GPS fix 的平均位置起算，所以它和世界座標差了 rover 的起始位置，誤差是那幾筆的雜訊。
- 光達的點雲照常進到 `deskew`、`match`、`paint`。fw_sim 的預設場景是空的，所以地圖上幾乎沒有東西；要放障礙物，見 fw_sim 說明的 `add_box`。
- 在終端機執行 `ros2 topic pub --once /nav/estop std_msgs/msg/Bool "{data: true}"`：和第 11 步一樣，`motors` 鎖住並送出煞車，世界裡的 rover 四輪轉速歸零並停下。

按 **Stop**：`motors` 執行 `SAFE_STOP(deactivate)`，停止值送到世界，rover 停下；每個框向世界說 bye。

## 12.11 世界重新開始

在 fw_sim 按 World 標題列的 ↺ **Reset**：rover 回到起點、靜止，世界的時間從 0 重新開始。圖不用重新啟動，每個框依序：

1. 停下，和 deactivate 一樣：`motors` 執行 `SAFE_STOP(deactivate)`，已經收到的資料處理完。
2. 告訴世界它準備好了。世界等所有框都準備好，才重設場景與時鐘。
3. 世界說 start 時重新 activate。

終端機會看到：

```text
[fw:drive] the simulated world starts over (epoch 1): stopping
[fw:drive] the simulated world started again (epoch 1)
```

block 在 reset 前後是同一個物件（它被 deactivate 再 activate，不是重建），所以成員變數會留著。範例中有狀態的 block 都在 `ON_ACTIVATE` 裡重設：`SpeedPid` 清掉積分，`GpsLocal` 重新找原點，`Ekf` 從新的原點、以第一筆 IMU 的航向重新開始，`Keyframer`、`Battery` 也一樣。自己寫的 block 若有應該隨世界重來的狀態，也要放在 `ON_ACTIVATE` 重設，否則 reset 後它會接著舊的狀態算。reset 之前的世界資料若在這之後才到，會被丟掉（統計記為 `old_epoch`）。

## 12.12 lockstep（選用）

到目前為止是 realtime：世界照自己的速度跑，圖在一步之內能做完多少取決於電腦有多快，所以每次結果略有不同。lockstep 時世界與圖輪流進行：每個框都處理完這一步，世界才推進下一步，同一個場景每次結果都相同。

1. fw_sim 的設定 `fwSim.mode` 改成 `lockstep`，重新 Start 世界。
2. 圖的最外層加上 `sim: { mode: lockstep }`（範例已有 `sim: { instance: r1 }`，就寫成 `sim: { instance: r1, mode: lockstep }`）。兩邊的模式不同時，框不會啟動。
3. `fw check` 這時會為某些框給一則 note：group 外有多個 worker 平行處理同一步的資料時，讀 `latest` 輸入的 block 看到它們的先後可能不同。需要逐位元重現的部分，放進 group 或讓那個框 `workers: 1`。`drive_loop` 是 group，`sense` 框已經是 `workers: 1`。

lockstep 下世界在沒有任何框連上時停在第 0 步，所以 `fw sim world` 看到 `/clock` 不動是正常的。

## 常見問題

| 現象 | 原因與處理 |
|---|---|
| `fw sim world` 說找不到世界 | 兩邊的 `ROS_DOMAIN_ID` 或 RMW 不同；或世界還沒到 *running* |
| robot 節點寫 **not mounted** | container 沒有掛 robot 根目錄：**Set robots root…**，再 Rebuild Container（12.2） |
| `Add robot…` 的清單裡沒有 `rover` | robot 根目錄選錯層：它下面要直接有 `rover/robot.yaml`，而且資料夾名稱等於 `name:` |
| `… has no 'max_speed' (closest: max_wheel)` | 欄位名稱和機器人的不同：在 block 寫 `hardware: { max_speed: max_wheel }`（12.4.4） |
| 綁定的線放不下去 | 型別不同。提示會說兩邊各是什麼；專案自己的型別用 **Write a TypeAdapter…**（12.7） |
| `the world has several rover: r1, r2` | 世界裡有好幾台：用 robot 節點的 **instance** 選一台，或 `fw launch --instance` |
| 框啟動時說硬體參數不同 | 世界送來的 `hardware` 與 `/robots/rover/robot.yaml` 不同：兩邊掛的不是同一個 rover，或 robot.yaml 改了而世界還沒 Reload |
| 啟動後 5 秒就停止，說 `/clock` 沒有動 | 世界暫停了：在 fw_sim 繼續執行 |
| `wheels` 的統計有 `malformed` | 世界送來的 `JointState` 缺了 `fl`、`fr`、`rl`、`rr` 其中一個：adapter 的關節名稱要和 rover 的 `joints:` 相同 |
| rover 只以命令的六成速度前進 | `SpeedPid` 用的不是 rover 的輪半徑：還在讀 `config/drive.yaml` 的舊值（12.4） |

## 確認

- `fw check graphs/nav_live.graph.yaml` 回報 `ok`，real 與 sim 兩個 target 都沒有錯誤。
- 編輯器切 Real 與 Sim：Real 下 robot 節點只有 hardware；Sim 下列出 rover 的感測器與致動器，五個 driver / device 以綠色虛線接到它們。
- 世界開著時按 **Run · sim**：五個框 `active`，rover 在世界裡移動，`/nav/pose` 有輸出，`/nav/estop` 讓它停下。
- 在 fw_sim 按 Reset：框自己停下再重新開始，rover 從起點重新巡邏。
- 切回 **Real** 按 **Run · real**：和第 11 步一樣由假的感測器執行，只是控制迴圈的尺寸換成了 rover 的。

## 接下來

專案到此完成，與 [`fw/examples/ekf_nav/`](../../examples/ekf_nav/) 相同（範例專案的現場圖名為 `nav_live.graph.yaml`，另附第 5 步結束時的 `step1.graph.yaml`）。之後可依需要查閱：

- [概念](../README.md#概念)：每個機制的完整規則。
- [參考](../README.md#參考)：圖檔的所有鍵、註冊巨集、指令與錯誤訊息。
- [已知限制](../reference/limits.md)。

## 延伸閱讀

- [模擬](../concepts/sim.md)：綁定、bridge、硬體參數、reset 與 lockstep 的完整規則
- [模擬器協定](../reference/sim-protocol.md)：`robot.yaml` 的格式，以及世界與 fw 之間交換的訊息
- [參數：來自機器人的硬體參數](../concepts/params.md#來自機器人的硬體參數)：`FW_HARDWARE`
- [TypeAdapter](../concepts/types.md#typeadapter)

---

上一步：[11. 控制迴圈](11-control-loop.md)　[回到範例教學首頁](README.md)
