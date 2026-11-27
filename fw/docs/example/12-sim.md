[fw 教學](../README.md) › [範例](README.md) › 12. 在模擬裡跑

# 12. 在模擬裡跑

同一張 `nav_live.graph.yaml` 不改邏輯，接到模擬世界裡的 rover（規則見[模擬](../concepts/sim.md)）。這張圖有兩個 target，在畫布工具列 Run 旁邊（或標題列）的 **Real | Sim** 切換（Run 按鈕會寫出是哪一個：**Run · real** 或 **Run · sim**），`fw launch` 則用 `--target`：

- **real**：在機器人上。這個範例沒有真的機器人，所以由前面幾步的假感測器（`imu_fake`、`wheel_fake`、`gps_fake`、`lidar_fake`）代替它的硬體。
- **sim**：在模擬世界裡，也就是 Isaac Sim 加上 fw_sim 的 rover。每個以 `sim:` 綁定的 block 換成 rover 自己的感測器或致動器。

## 在編輯器裡接上機器人

下面幾步都不用開世界：機器人有哪些感測器、致動器與硬體參數，全寫在它的 `robot.yaml` 裡，編輯器讀這個檔就能畫。

1. **robot 根目錄。** 每張圖的畫布上都有 robot 節點，還沒選機器人時寫 *no robot yet*。節點上的 **robots root: …** 是目前掛在 `/robots` 的主機資料夾；按下去填放 robot repo 的資料夾（與 fw_sim 掛的同一個），再 Rebuild Container。命令列是 `fw robots root <主機資料夾>`。
2. **加入機器人。** 按 robot 節點上的 **Add robot…**，選 `rover`。清單裡有 robot 根目錄下的機器人、世界開著時世界裡的機器人，以及任意位置的 `robot.yaml`。圖裡多了 `robots: rover: { kind: rover, path: /robots/rover }`，節點列出 rover 的硬體參數。之後要換一台，同一顆按鈕會變成 **Change robot…**；圖裡的名字 `rover` 不變，`robot://rover/` 的線都還在。
3. **硬體參數（Real 下）。** 從 robot 節點的 **hardware** 埠拉到 `speed.hw` 與 `motors.hw`，寫入 `robot://rover/hardware -> [speed.hw, motors.hw]`。只有 `FW_HARDWARE` 型別的輸入接得上。欄位名稱與 rover 不同的（`max_speed` 對 rover 的 `max_wheel`），目前要在 block 的文字裡寫 `hardware: { max_speed: max_wheel }`。
4. **綁定感測器與致動器（Sim 下）。** 切到 **Sim**，robot 節點列出 rover 的感測器與致動器。從 block 的輸出拉到感測器（`imu.imu` → `imu`、`wheels.speeds` → `joints`），或從致動器拉到 device 的輸入（`wheels` → `wheels.cmd`），就寫入那個 block 的 `sim:`。型別對不上的線不會畫上去，滑鼠旁會說原因；選取一個 block 時，details 裡也能選它的綁定。
5. **只在世界裡的 block。** 想用世界才有的資料（例如 ground truth），從 robot 節點的感測器拖到畫布空白處，或用 **New block… → from the world (sim only)**。它是 `targets: [sim]` 的 block，real 下不存在。
6. **世界裡有好幾台 rover 時。** 世界開著時，robot 節點的 **instance** 選單選這張圖要開的那一台，寫進 `robots: rover: { …, instance: … }`。

`imu`、`wheel`、`gps`、`lidar` 的 targets 鈕寫 **real+sim**：這些 block 兩個 target 下都在，下游的線不用改。差別只在 sim 下由綁定的感測器取代：`imu_fake` 不會執行，`imu.imu` 的資料來自 rover 的 `imu`。若改成 `targets: [real]`，sim 下這個 block 與它的線一起消失，EKF 就收不到 IMU。

## 圖上加了什麼

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # rover 的 repo，在 robot 根目錄下
...
      imu:   { driver: imu_fake, sim: { imu: imu } }
      wheel: { driver: wheel_fake, sim: { odom: odom } }
      gps:   { driver: gps_fake, sim: { fix: gps } }      # 兩個 target 下都是以度為單位的 NavSatFix（WGS84）
      gps_local: { algorithm: GpsLocal }                  # 換成 EKF 讀的格式
      lidar: { driver: lidar_fake, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
...
  - robot://rover/hardware -> [speed.hw, motors.hw]
  - gps.fix -> gps_local.fix
  - gps_local.local -> ekf.gps
  - config://gps_local.yaml -> gps_local.params
```

rover 的 repo 必須在 robot 根目錄下，和 fw_sim 的一樣：執行 `fw robots root <主機上放 robot repo 的資料夾>`，再 Rebuild Container，讓 `/robots/rover/robot.yaml` 存在。

- 綁了 `sim:` 的 driver 在 sim target 下換成 bridge，資料改由世界送來；EKF、建圖、任務都不變。每個感測器只有一個 block：real 下是假的，sim 下是 rover 的。
- `gps_fake` 與 rover 的 `gps` 都以相同公式給出 WGS84 fix，所以 `gps` 和其他感測器一樣直接綁定，由同一個 `GpsLocal` 換成 EKF 的公尺數。`GpsLocal` 的原點不在任何地方設定：它是前 `fixes` 筆狀態不低於 `min_status` 的 fix 的平均（`config/gps_local.yaml`），每次框啟動時重新找，所以 reset 後在新的 epoch 裡也會重新找。每次這樣找到的原點都寫進 `state://gps_origin`；GPS 還沒給出原點之前（或沒有 GPS 時），`GpsLocal` 用存下的那個（`gps_local.saved`）。EKF 這時也從那個原點重新開始，航向取第一筆 IMU 訊息（它的 `ON_ACTIVATE`；`SpeedPid`、`Keyframer`、`Battery` 也一樣）。所以 EKF 的座標從 rover 最初幾筆 fix 的位置開始，誤差是那幾筆的雜訊：它和世界座標之間差了 rover 的起始位置。
- 控制迴圈的幾何參數是 rover 的：`SpeedPid` 與 `WheelMotors` 從 `robot://rover/hardware` 取得 `DriveGeometry`（輪半徑、輪距、最高轉速；[`params/drive_geometry.hpp`](../../examples/ekf_nav/params/drive_geometry.hpp)），`config/drive.yaml` 只留下增益。rover 把最高轉速叫做 `max_wheel`，所以兩個 block 都對應 `max_speed: max_wheel`；另外兩個欄位與 rover 同名。rover 的輪半徑 60 mm 送進來是 0.06 m。sim target 下這些值是世界送的，並與 `/robots/rover/robot.yaml` 比對。
- `WheelBus` 的埠是 `ekf_nav::WheelSpeeds` 與 `MotorCommand`。兩者都用 TypeAdapter 註冊成 `JointState`（[`types/wheel_speeds_ros.hpp`](../../examples/ekf_nav/types/wheel_speeds_ros.hpp)、[`types/motor_command_ros.hpp`](../../examples/ekf_nav/types/motor_command_ros.hpp)），所以能綁到 rover 的 `joints` 與 `wheels`。`SpeedPid` 與 `WheelMotors` 照原樣執行，世界裡的 rover 會動。這兩個 adapter 先用 `fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState` 產生（綁定被拒時，編輯器的 **Write a TypeAdapter…** 也做同樣的事），再補上內容：
  - 關節是 rover 的 `fl, fr, rl, rr`。TypeAdapter 讀不到圖的參數，所以寫成 adapter 裡的常數。
  - 左輪對應 `fl` 與 `rl`，右輪對應 `fr` 與 `rr`；讀回時，每一側取兩輪的平均。
  - 煞車就是四輪速度都為 0。
  - 缺任何一個關節的 `JointState` 會拋出例外：這筆訊息不會送進來，並計為 `malformed`。
- 有機器人的 `path` 時，`fw check` 不需要世界就能檢查兩個 target 的綁定、硬體參數與單位。

## 執行

先依 fw_sim 的說明開啟世界，兩邊都用 `ROS_DOMAIN_ID=77`：

```bash
fw sim world graphs/nav_live.graph.yaml          # 世界、/clock，以及每個綁定的 topic 世界有沒有在發布
fw launch graphs/nav_live.graph.yaml --target sim
```

編輯器裡則是切到 **Sim**：robot 節點列出世界建好的感測器，按 **Run · sim** 就會以 sim target 執行。
