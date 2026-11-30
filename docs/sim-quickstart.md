# fw 模擬：指令速查

這份只列 fw 這邊的寫法與指令。其他內容在：
- 一步一步把圖接到世界，包括編輯器的操作：[教學第 12 步](../fw/docs/example/12-sim.md)。
- 規則：[模擬](../fw/docs/concepts/sim.md)；世界要遵守的協定：[模擬器協定](../fw/docs/reference/sim-protocol.md)。
- 世界端（Isaac）怎麼開：fw_sim repo 的 `docs/quickstart.md`。

## 圖裡寫什麼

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
- 舊寫法 `sim: { robot, instance }` 已移除；`fw check` 會說要改寫成什麼。
- 每個鍵的意思見[圖檔](../fw/docs/reference/graph-file.md)。

## 指令

| 做什麼 | 指令 |
|---|---|
| 設定 robot 根目錄（Rebuild Container 後生效） | `fw robots root <主機資料夾>` |
| 檢查 real 與 sim 兩個 target | `fw check <graph>` |
| 只檢查 sim target | `fw check --target sim <graph>` |
| 看執行中的世界，以及這張圖能不能在裡面跑 | `fw sim world [<graph>]` |
| 在世界裡執行 | `fw launch <graph> --target sim`；世界裡有好幾台同種機器人時加 `--instance r1` |

- 兩邊的 `ROS_DOMAIN_ID` 與 RMW 必須相同。`fw sim world` 找不到世界時，會說它用哪一個找的。
- 世界 reset 時，框會自己停下再重新開始，不用重啟。
- 每個指令的完整選項見[指令](../fw/docs/reference/commands.md)。

## 用真的 Isaac 做 smoke 測試

先把世界開起來，然後在 `fw/` 底下執行：

```bash
docker run --rm --network host -e ROS_DOMAIN_ID=77 -v fw-sim-cache:/cache -v $PWD:/src:ro fw-dev:humble \
    bash /src/docker/isaac_smoke.sh s1
```

- 階段：`s1` 連線與時鐘；`s2` 加感測器；`s3` 加輪子命令；`s5` 閉迴路；`s6` 世界 reset；`s7` lockstep。`s6`、`s7` 經世界的控制通道要求 reset（`--world-ctl`，見 `tests/check_fw_isaac.py` 開頭的說明）。
- 最後一行印出 `s1: ok` 就是通過。
- 加上 `--mock` 會改用假世界，不需要 Isaac。
