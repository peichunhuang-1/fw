# fw 模擬：快速上手

世界端（Isaac）怎麼開，見 fw_sim repo 的說明文件。這份只講 fw 這邊。詳細規則見 `fw/docs/concepts/sim.md`。

## 1. 讓圖連到世界

在圖檔最外層的 `robots:` 指名機器人。也可以在編輯器的 robot 節點按 **Add robot…**：世界開著時直接從世界現有的機器人裡挑，也可以選 robot 根目錄或任意位置的 `robot.yaml`。

```yaml
robots:
  rover: { kind: rover, path: /robots/rover }   # path：robot.yaml 所在的資料夾，沒開世界時也能檢查綁定
# rover: { kind: rover }                        # 或只寫種類：有哪些感測器由世界告訴 fw（不需要 robot.yaml）
```

`sim:` 只寫世界的設定（`mode`、`step_timeout`）；舊寫法 `sim: { robot, instance }` 已移除，`fw check` 會說要改寫成什麼。

接著把碰硬體的 block 綁到世界的資源：

```yaml
wheels: { device: WheelJs, sim: { speeds: joints, cmd: wheels } }   # 輸出綁感測器、寫入輸入綁致動器
imu:    { driver: imu_serial, sim: { imu: imu } }
truth:  { sim: { pose: truth/base_link }, targets: [sim] }          # 只存在於模擬
```

在編輯器裡，切到 **Sim** 後把埠拖到右邊的 world 節點，就會寫入這些綁定。

## 2. 檢查

```bash
fw check rover.graph.yaml                 # real 與 sim 兩個 target 都檢查
fw sim world rover.graph.yaml             # 世界開著時：世界、/clock、這張圖能不能跑、每個 topic 世界有沒有在服務
```

`fw sim world` 說找不到世界時，通常是兩邊的 `ROS_DOMAIN_ID` 不同。目前約定兩邊都用 **77**：`export ROS_DOMAIN_ID=77`。

## 3. 執行

- 編輯器：在畫布工具列（Run 旁邊）或圖分頁的標題列切到 **Sim**，按 **Run**。
- 指令：`fw launch rover.graph.yaml --target sim`；世界有好幾台同種機器人時，加上 `--instance r1`。

世界 reset 時，框會自己停下再重新開始，不用重啟。

## 4. 用真 Isaac 做 smoke 測試

先把世界開起來，然後在 `fw/` 底下執行：

```bash
docker run --rm --network host -e ROS_DOMAIN_ID=77 -v fw-sim-cache:/cache -v $PWD:/src:ro fw-dev:humble \
    bash /src/docker/isaac_smoke.sh s1      # s1 連線與時鐘；s2 加感測器；s3 加輪子命令
```

最後一行印出 `s1: ok` 就是通過。加上 `--mock` 會改用假世界，不需要 Isaac。

## 5. 模式

- `sim: { mode: realtime }`（預設）：世界照自己的速度跑。
- `mode: lockstep`：世界等每個框處理完才走下一步，同一場景每次結果都相同。世界端也必須用 lockstep 開。
