[fw 教學](../README.md) › [範例](README.md) › 12. 在模擬裡跑

# 12. 在模擬裡跑

同一張 `nav_live.graph.yaml` 不改邏輯，接到模擬世界裡的 rover（規則見[模擬](../concepts/sim.md)）。

## 圖上加了什麼

```yaml
sim: { robot: rover }   # 只寫名字：rover 有哪些感測器，由世界告訴框
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim, targets: [real] }   # rover 沒有 GPS：在世界裡 EKF 不用 GPS
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```

- 綁了 `sim:` 的 driver 在 sim target 下換成 bridge，資料改由世界送來；EKF、建圖、任務都不變。
- `gps` 只在機器人上執行（`targets: [real]`）。照原樣執行的話，它會餵給 EKF 一條和世界無關的軌跡。在世界裡 `ekf.gps` 沒有連線（`fw check` 會警告），所以 `input_timeout` 會把 `ekf` 回報為 degraded：「no data on 'gps' for more than 2000.0 ms」。EKF 照常用 imu、輪速里程計與 lidar 的修正估計。
- `WheelBus` 的埠是 `ekf_nav::WheelSpeeds` 與 `MotorCommand`。兩者都用 TypeAdapter 註冊成 `JointState`（[`types/wheel_speeds_ros.hpp`](../../examples/ekf_nav/types/wheel_speeds_ros.hpp)、[`types/motor_command_ros.hpp`](../../examples/ekf_nav/types/motor_command_ros.hpp)），所以能綁到 rover 的 `joints` 與 `wheels`。`SpeedPid` 與 `WheelMotors` 照原樣執行，世界裡的 rover 會動。這兩個 adapter 先用 `fw scaffold ekf_nav/WheelSpeeds --kind adapter --to sensor_msgs/msg/JointState` 產生（綁定被拒時，編輯器的 **Write a TypeAdapter…** 也做同樣的事），再補上內容：
  - 關節是 rover 的 `fl, fr, rl, rr`。TypeAdapter 讀不到圖的參數，所以寫成 adapter 裡的常數。
  - 左輪對應 `fl` 與 `rl`，右輪對應 `fr` 與 `rr`；讀回時，每一側取兩輪的平均。
  - 煞車就是四輪速度都為 0。
  - 缺任何一個關節的 `JointState` 會拋出例外：這筆訊息不會送進來，並計為 `malformed`。
- `config/drive.yaml` 給 `SpeedPid` 的輪半徑與輪距是 0.1 m、0.5 m，而 rover 是 0.06 m、0.34 m，所以在 sim target 下車速大約只有指令的 0.6。輪速的回授迴圈不受影響。想讓速度符合指令，改這兩個值即可。
- 只寫機器人名字時，`fw check` 只能檢查埠的名稱；資源和型別要等框連上世界時才檢查。想離線檢查，就把 `robot:` 改成 rover 的 `robot.yaml` 路徑。

## 執行

先依 fw_sim 的說明開啟世界，兩邊都用 `ROS_DOMAIN_ID=77`：

```bash
fw sim world graphs/nav_live.graph.yaml          # 世界、/clock，以及每個綁定的 topic 世界有沒有在發布
fw launch graphs/nav_live.graph.yaml --target sim
```

編輯器裡則是切到 **Sim**：world 節點列出世界建好的感測器，按 **Run** 就會以 sim target 執行。
