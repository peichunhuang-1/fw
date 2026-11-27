[fw 教學](../README.md) › [範例](README.md) › 12. 在模擬裡跑

# 12. 在模擬裡跑

同一張 `nav_live.graph.yaml` 不改邏輯，接到模擬世界裡的 rover（規則見[模擬](../concepts/sim.md)）。

## 圖上加了什麼

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # rover 的 repo，在 robot 根目錄下
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim, targets: [real] }        # 機器人上：模擬的接收器
      gps_world: { sim: { fix: gps }, targets: [sim] }    # 世界裡：rover 的 gps
      gps_local: { algorithm: GpsLocal }                  # ……換成 EKF 讀的格式（兩個 target 都有）
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
      speed:   { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }
      motors:  { algorithm: WheelMotors, hardware: { max_speed: max_wheel } }
...
  - robot://rover/hardware -> [speed.hw, motors.hw]
  - gps.fix -> gps_local.fix         # 機器人上
  - gps_world.fix -> gps_local.fix   # 世界裡
  - gps_local.local -> ekf.gps
  - config://gps_local.yaml -> gps_local.params
```

rover 的 repo 必須在 robot 根目錄下，和 fw_sim 的一樣：執行 `fw robots root <主機上放 robot repo 的資料夾>`，再 Rebuild Container，讓 `/robots/rover/robot.yaml` 存在。

- 綁了 `sim:` 的 driver 在 sim target 下換成 bridge，資料改由世界送來；EKF、建圖、任務都不變。
- `gps_sim` 只在機器人上執行（`targets: [real]`）；在世界裡由 rover 自己的 `gps` 取代（`gps_world`）。兩者都以相同公式給出 WGS84 fix，由同一個 `GpsLocal` 換成 EKF 的公尺數。兩個 target 下，圖的差別只在世界取代了哪些 block。`GpsLocal` 的原點不在任何地方設定：它是前 `fixes` 筆狀態不低於 `min_status` 的 fix 的平均（`config/gps_local.yaml`），每次框啟動時重新找，所以 reset 後在新的 epoch 裡也會重新找。每次這樣找到的原點都寫進 `state://gps_origin`；GPS 還沒給出原點之前（或沒有 GPS 時），`GpsLocal` 用存下的那個（`gps_local.saved`）。EKF 這時也從那個原點重新開始，航向取第一筆 IMU 訊息（它的 `ON_ACTIVATE`；`SpeedPid`、`Keyframer`、`Battery` 也一樣）。所以 EKF 的座標從 rover 最初幾筆 fix 的位置開始，誤差是那幾筆的雜訊：它和世界座標之間差了 rover 的起始位置。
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

編輯器裡則是切到 **Sim**：world 節點列出世界建好的感測器，按 **Run** 就會以 sim target 執行。
