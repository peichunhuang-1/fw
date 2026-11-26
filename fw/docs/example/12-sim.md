[fw 教學](../README.md) › [範例](README.md) › 12. 在模擬裡跑

# 12. 在模擬裡跑

同一張 `nav_live.graph.yaml` 不改邏輯，接到模擬世界裡的 rover（規則見[模擬](../concepts/sim.md)）。

## 圖上加了什麼

```yaml
sim: { robot: rover }   # 只寫名字：rover 有哪些感測器，由世界告訴框
...
      imu:   { driver: imu_sim, sim: { imu: imu } }
      wheel: { driver: wheel_sim, sim: { odom: odom } }
      gps:   { driver: gps_sim }                    # rover 沒有 GPS：照原樣執行
      lidar: { driver: lidar_sim, sim: { cloud: lidar } }
...
      wheels:  { device: WheelBus, targets: [real] }   # speed 與 motors 也是
```

- 綁了 `sim:` 的 driver 在 sim target 下換成 bridge，資料改由世界送來；EKF、建圖、任務都不變。
- `WheelBus` 的埠是 `ekf_nav::WheelSpeeds` 與 `MotorCommand`，要先註冊成 `JointState` 並寫好 TypeAdapter，才能綁到 rover 的 `joints` 與 `wheels`。在那之前，整個控制迴圈（`wheels`、`speed`、`motors`）只在 real 執行，所以模擬裡車子不會動。
- 只寫機器人名字時，`fw check` 只能檢查埠的名稱；資源和型別要等框連上世界時才檢查。想離線檢查，就把 `robot:` 改成 rover 的 `robot.yaml` 路徑。

## 執行

先依 fw_sim 的說明開啟世界，兩邊都用 `ROS_DOMAIN_ID=77`：

```bash
fw sim world graphs/nav_live.graph.yaml          # 世界、/clock，以及每個綁定的 topic 世界有沒有在發布
fw launch graphs/nav_live.graph.yaml --target sim
```

編輯器裡則是切到 **Sim**：world 節點列出世界建好的感測器，按 **Run** 就會以 sim target 執行。
