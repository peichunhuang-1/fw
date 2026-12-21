[fw 教學](../README.md) › 操作指南

# 在測試世界裡執行圖

把一張圖放進模擬的世界執行：開世界、在圖裡綁定、檢查、執行。規則與每個選項的意思見[模擬](../concepts/sim.md)；一步一步做一次見 [B1](../example/b1-robot-sim.md)。

## 開一個世界

世界是另一個程式，例如 Isaac Sim；沒有模擬器時用 fw 附帶的 `fw_sim_mock`。在專案的終端機另開一個分頁：

```bash
fw_sim_mock --robot robots/rover/robot.yaml:r1
```

`--robot` 放入專案 `robots/` 下的一台機器人（實例 `r1`）；馬達、編碼器與差速底盤的選項見[模擬](../concepts/sim.md)。測試世界採用連上它的那張圖的模式（`sim: { mode: … }`，沒寫時是 realtime），除非已有另一個 launch 在裡面執行。`fw sim world` 確認世界已經開啟。沒有世界時，`--target sim` 的執行會在 10 秒後以 `no simulated world within 10 s` 結束。

## 在圖裡寫什麼

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # kind：robot.yaml 的 name；path 可以不寫，這時資源由世界告訴 fw
sim: { mode: lockstep }                         # 只寫世界的設定（mode、step_timeout）；不寫 mode 時是 realtime
boxes:
  drive:
    blocks:
      imu:   { driver: imu_serial, sim: { imu: imu } }                 # 埠綁到機器人的資源
      truth: { sim: { pose: truth/base_link }, targets: [sim] }      # 只存在於模擬
```

- 圖有 `sim:`，或有 block 綁定到世界時，才有 sim target。
- 每個鍵的意思見[圖檔](../reference/graph-file.md)。

## 檢查與執行

| 做什麼 | 指令 |
|---|---|
| 查看共用的 `/robots`（主機 `~/.local/share/fw/assets/robots`，由 `fw_sim` 管理）與可用的機器人；舊專案升級 devcontainer | `fw robots list`、`fw robots migrate` |
| 檢查 real 與 sim 兩個 target | `fw check <graph>` |
| 只檢查 sim target | `fw check --target sim <graph>` |
| 看執行中的世界，以及這張圖能不能在裡面跑 | `fw sim world [<graph>]` |
| 在世界裡執行 | `fw launch <graph> --target sim`；世界裡有好幾台同種機器人時加 `--instance r1`。編輯器裡先選 **Sim**，再按 **Run · sim** |

- 兩邊的 `ROS_DOMAIN_ID` 與 RMW 必須相同（fw 與 fw sim 預設都是 Cyclone DDS，[RMW](../concepts/boxes-ros.md#rmw)）。`fw sim world` 找不到世界時，會說它用哪一個找的。
- 世界 reset 時，框會自己停下再重新開始，不用重啟。
- 每個指令的完整選項見[指令](../reference/commands.md)。
