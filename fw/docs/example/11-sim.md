[fw 教學](../README.md) › [範例教學](README.md) › 11. 在模擬裡跑

# 11. 在模擬裡跑

到第 10 步為止，範例沒有真的機器人：每個感測器都是假的 driver（`imu_fake`、`wheel_fake`、`gps_fake`、`lidar_fake`），在程式裡算出一台繞圈的機器人。這一步把**同一張** `graphs/nav.graph.yaml`（範例專案裡叫 `nav_live.graph.yaml`）接到 Isaac Sim 世界裡的 rover：感測器的資料改由世界送來。EKF、建圖與任務的程式一行都不改。

完成後，這張圖有兩個 **target**：

| target | 在哪裡跑 | 碰硬體的 block |
|---|---|---|
| **real** | 機器人上（這個範例沒有機器人，所以就是前 10 步的樣子） | 照原樣執行：假的 driver |
| **sim** | 模擬世界裡的 rover | 換成連到世界的 **bridge**：埠完全相同，資料來自 rover 的感測器 |

只有碰硬體的 block（這一步是 driver，下一步還有 device）會被換掉，其他 block 在兩個 target 下是同一份程式。所以在世界裡測過的程式，就是之後上機器人的那一份。規則的完整說明見[模擬](../concepts/sim.md)。

這一步用到這些前面沒有用過的東西：

- **robot**：圖跑在哪台機器人上（`robots:`）。機器人由它自己 repo 裡的 `robot.yaml` 描述：有哪些感測器、致動器，以及硬體參數。
- **綁定**：driver 的哪個埠對應世界裡的哪個資源（block 的 `sim:`）。

這一步 rover 還不會動：圖裡還沒有任何 block 推動它的輪子。[下一步](12-control-loop.md)的控制迴圈會在 real 與 sim 兩個 target 下同時建好，所以先在這一步把世界接上。

## 11.1 準備世界

1. 需要 NVIDIA GPU、docker 與 NVIDIA Container Toolkit。第一次使用要下載約 10 GB 的 Isaac Sim 映像（World 檢視的 **Pull the image**）。
2. **robot 根目錄。** 所有機器人的 repo 都放在主機上同一個資料夾裡，每個 repo 的資料夾名稱要等於它 `robot.yaml` 的 `name:`。範例的 rover 在 fw_sim repo 的 `examples/rover/`，所以最簡單的做法是把 `<fw_sim 的 checkout>/examples` 當作 robot 根目錄。在 fw_sim 的視窗執行 **fw sim: Set the robots root…** 選這個資料夾。世界把它唯讀掛在 `/robots`，fw 這邊（11.2）也要掛同一個資料夾。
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
| `wheels` | 致動器 | `sensor_msgs/msg/JointState` | 四個輪子的轉速命令（rad/s），維持到下一筆；第 12 步使用 |
| `base` | 致動器 | `geometry_msgs/msg/Twist` | 直接給車身速度，這個範例不用 |
| `truth/base_link` | ground truth | `nav_msgs/msg/Odometry` | 車身的真實位姿，只有世界有 |

`robot.yaml` 還有一段 `hardware:`，是 rover 作者寫的硬體參數，名稱與單位由他決定：

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m,     doc: "between the wheels' contact points" }
  max_wheel:    { value: 30,   unit: rad/s, doc: "the motors' top speed" }
```

這一步不用它們；第 12 步的控制迴圈從這裡取得輪半徑、輪距與最高轉速。

**兩邊要在同一個 ROS domain。** fw_sim 的 `fwSim.rosDomainId` 留空時用主機的 `ROS_DOMAIN_ID`（沒有就是 0）；專案的 dev container 預設也是 0，所以兩邊都不設就能連上。要用別的 domain（例如同一個網段還有別的 ROS 程式）時，fw_sim 設 `fwSim.rosDomainId`，專案則在 `.devcontainer/devcontainer.json` 加上 `"containerEnv": { "ROS_DOMAIN_ID": "77" }` 再 Rebuild Container。專案的 container 用 `--network=host`（`fw new` 已經寫好），所以和世界在同一台電腦時不用其他設定。

確認：在專案的終端機執行 `fw sim world`（不加圖檔），會列出世界、它的 rover 與 `/clock` 的速率：

```text
world 'fw_sim': proto 1, realtime, ROS humble, epoch 0 (…)
  r1 (rover): imu, joints, odom, gps, lidar, front, wheels, base, truth/base_link
/clock: … per second, 1.00 x real time
```

說找不到世界時，幾乎都是兩邊的 `ROS_DOMAIN_ID` 或 RMW 不同，或世界還沒到 *running*。

## 11.2 掛上 robot 根目錄

fw 要讀 rover 的 `robot.yaml` 才知道它有什麼，所以專案的 container 也要掛同一個 robot 根目錄。

每張圖的畫布上都有一個 **robot 節點**。還沒選機器人時，它寫 *no robot yet*，下方有 **Add robot…** 與 **robots root: not set**。

1. 按 **robots root: not set**（或命令面板的 **fw: Set robots root…**），輸入**主機上**的資料夾，也就是 11.1 的 `<fw_sim 的 checkout>/examples`。可以用 `~` 開頭。
2. 編輯器執行 `fw robots root <主機資料夾>`：它在 `.devcontainer/devcontainer.json` 寫入一個唯讀掛載（`source=<主機資料夾>,target=/robots`），並提議 Rebuild Container。按下去。
3. 重建之後，container 裡有 `/robots/rover/robot.yaml`，按鈕顯示 **robots root: <主機資料夾>**。

命令列的做法是 `fw robots root ~/code/fw_sim/examples`，然後 **Dev Containers: Rebuild Container**。

robot 根目錄沒有預設值：fw 不知道你的機器人 repo 放在哪裡。圖的機器人在 `/robots` 之下而 container 沒有掛它時，robot 節點顯示 **not mounted** 與 **Set robots root…**，編輯器跳出一次警告，`fw check` 是錯誤。

## 11.3 加入機器人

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

## 11.4 切到 Sim

畫布工具列 **Run** 旁邊有 **Real | Sim**（分頁標題列右上角也有同一個切換鈕），亮的是目前的 target。按 **Sim**：

- Run 按鈕變成 **Run · sim**，按下去是 `fw launch --target sim`。
- robot 節點除了 hardware，還列出 rover 的感測器（`imu`、`joints`、`odom`、`gps`、`lidar`、`front`、truth 的 `base_link`）與致動器（`wheels`、`base`）。
- 世界開著時，robot 節點的上方顯示世界的名字、模式、`/clock` 的速率，以及這張圖能不能在裡面跑（`drives r1`，或不能跑的原因）。它每 15 秒用 `fw sim world` 看一次，**Look again** 立即再看。
- 每個 block 的型別列上多了一個小切換鈕，寫 **real+sim**（11.6）。

現在什麼都還沒綁定，`fw check` 在 sim target 下會給警告，每則前面標 `sim target:`：`imu`、`wheel`、`gps`、`lidar` 是 driver，沒有 `sim:` 是**警告**：driver 讀的可能是檔案或網路，不一定是硬體，所以 fw 只提醒。但這裡它們是假的感測器，在世界裡跑就會餵 EKF 一條假的軌跡，和 rover 實際的動作無關，所以都要綁。（device 沒有 `sim:` 則是錯誤，第 12 步會遇到。）

## 11.5 綁定感測器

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

**GPS。** `gps_fake` 與 rover 的 `gps` 都送 WGS84 的 `NavSatFix`，所以 `gps` 和其他感測器一樣直接綁，再由第 4 步的 `GpsLocal` 換成 EKF 讀的公尺數。`GpsLocal` 的原點是最初幾筆 fix 的平均，每次框啟動時重新找，所以在世界裡 EKF 的座標原點就是 rover 一開始的位置，不必知道世界的 `geo_origin`。

## 11.6 哪些 block 在哪個 target

有 `sim:` 的圖裡，每個 block 的型別列上都有一個切換鈕：**real+sim**、**real** 或 **sim**，點一下換到下一個，寫入 block 的 `targets:`。

這個範例的 block 全部保持 **real+sim**：兩個 target 下都在，下游的線不用改，差別只在 sim 下由綁定的資源取代。如果把 `imu` 改成 **real**（`targets: [real]`），sim 下這個 block 和它的線一起消失，EKF 就收不到 IMU。不在目前 target 的 block 以淡色虛線框顯示。

**只在世界裡的 block。** 想用只有世界才有的資料，例如 rover 的真實位姿，可以從 robot 節點的 `base_link`（truth）拖到畫布的空白處，或用 **New block… → from the world (sim only)**。它是 `targets: [sim]` 的 block，沒有種類，埠就是它的綁定：

```yaml
      truth: { sim: { pose: truth/base_link }, targets: [sim] }
```

它的切換鈕固定顯示 **sim**，不能點：它沒有程式可以在機器人上跑。範例沒有放這個 block；想比較 EKF 與真值時，可以加上它，並在 `taps:` 錄下 `truth.pose`，之後在 fw viewer 裡和 `ekf.pose` 疊在一起看（[第 10 步](10-replay.md)）。

## 11.7 圖上加了什麼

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
```

世界裡只有一台 rover 時，fw 自己找到它，不必寫實例。世界裡有好幾台同種的機器人時，robot 節點的 **instance** 選單挑這張圖要開的那一台，寫成 `robots: rover: { …, instance: r1 }`；`fw launch --instance r2` 可以在啟動時覆寫。範例的圖檔在 `robots:` 那一項寫了 `instance: r1`。

這時兩個 target 都能檢查，不需要開世界：fw 從 `/robots/rover/robot.yaml` 就知道 rover 有什麼。

```bash
fw check graphs/nav.graph.yaml                  # real，以及 sim
fw check graphs/nav.graph.yaml --target sim     # 只有 sim
```

回報 `ok (4 box(es), 20 block(s))`，只剩第 7 步起就有的 `ON_EOS` 警告。

## 11.8 在世界裡跑

世界開著（11.1），編輯器在 **Sim** 下，robot 節點顯示 `drives r1`，每個綁定的資源旁的圓點是實心的（世界有在發布它的 topic）。也可以在終端機確認：

```bash
fw sim world graphs/nav.graph.yaml
```

它不啟動任何東西，只列出世界、`/clock`、這張圖能不能在裡面跑（`graphs/nav.graph.yaml can run in it, driving r1`），以及每個綁定的 topic 世界有沒有在服務。

按 **Run · sim**（命令列是 `fw launch graphs/nav.graph.yaml --target sim`）。每個框依序：

1. 最多等 10 秒，等世界出現；協定版本、ROS 版本或模式與圖不同時不啟動。
2. 決定它驅動哪一台 rover（這裡是唯一的 `r1`），檢查每個綁定的資源都在，並把世界送來的硬體參數與 `/robots/rover/robot.yaml` 逐項比對，不同就停止啟動。
3. 在 rover 的 namespace 裡執行，並使用世界的時鐘（`use_sim_time`）。bridge 的 topic 相對於這個 namespace（`/r1/imu`、`/r1/gps`）；圖上其他的 topic 照寫的名稱（`/nav/pose`、`/nav/cmd_vel`）。

四個框都顯示 `active` 之後：

- 點 `ekf`：IMU、輪速與 GPS 的更新次數都在增加。`/nav/pose` 從 rover 最初幾筆 GPS fix 的平均位置起算，所以它和世界座標差了 rover 的起始位置，誤差是那幾筆的雜訊。
- rover 停在原地：任務照常送出 `/nav/cmd_vel`，但還沒有 block 把它轉成輪子的轉速，所以 `/nav/pose` 只在起點附近隨 GPS 的雜訊小幅移動。用 `ros2 topic echo /r1/truth/base_link --field pose.pose.position` 可以確認 rover 的真實位置不變。
- 光達的點雲照常進到 `deskew`、`match`、`paint`。fw_sim 的預設場景是空的，所以地圖上幾乎沒有東西；要放障礙物，見 fw_sim 說明的 `add_box`。

按 **Stop**：每個框向世界說 bye。

## 11.9 世界重新開始

在 fw_sim 按 World 標題列的 ↺ **Reset**：rover 回到起點、靜止，世界的時間從 0 重新開始。圖不用重新啟動，每個框依序：

1. 停下，和 deactivate 一樣，已經收到的資料處理完。
2. 告訴世界它準備好了。世界等所有框都準備好，才重設場景與時鐘。
3. 世界說 start 時重新 activate。

終端機會看到：

```text
[fw:sense] the simulated world starts over (epoch 1): stopping
[fw:sense] the simulated world started again (epoch 1)
```

block 在 reset 前後是同一個物件（它被 deactivate 再 activate，不是重建），所以成員變數會留著。範例中有狀態的 block 都在 `ON_ACTIVATE` 裡重設：`GpsLocal` 重新找原點，`Ekf` 從新的原點、以第一筆 IMU 的航向重新開始，`Keyframer`、`Battery` 也一樣。自己寫的 block 若有應該隨世界重來的狀態，也要放在 `ON_ACTIVATE` 重設，否則 reset 後它會接著舊的狀態算。reset 之前的世界資料若在這之後才到，會被丟掉（統計記為 `old_epoch`）。

## 11.10 lockstep（選用）

到目前為止是 realtime：世界照自己的速度跑，圖在一步之內能做完多少取決於電腦有多快，所以每次結果略有不同。lockstep 時世界與圖輪流進行：每個框都處理完這一步，世界才推進下一步，同一個場景每次結果都相同。

1. 編輯器切到 **Sim**，在 robot 節點的 **mode** 選 `lockstep`。圖檔在 `robots:` 那一項的下一行多了：

   ```yaml
   sim: { mode: lockstep }
   ```

   世界照連進來的圖的 mode 跑：框連上時，世界切到 lockstep，從第 0 步重新開始（如同 reset）。世界開著、正以 realtime 執行時，robot 節點的 mode 下方會先寫出這件事。另一個 realtime 的 launch 還連在世界上時，框不會啟動。
2. mode 旁邊多了 **step timeout: 2s**：世界掉了一筆資料時，框每一步最多等這麼久，之後不再等並發出警告，這次執行就不是決定性的。按它可以改，例如 `500ms`；留空是預設的 2s。圖檔那一行變成 `sim: { mode: lockstep, step_timeout: 500ms }`。
3. `fw check` 這時會為某些框給一則 note：有多個 worker 平行處理同一步的資料時，讀 `latest` 輸入的 block 看到它們的先後可能不同。需要逐位元重現的部分，讓那個框 `workers: 1`（第 12 步的 group 也是一種做法）。`sense` 框已經是 `workers: 1`。

要回到 realtime，mode 選 `realtime`：`mode` 從圖檔拿掉。寫了 `step_timeout` 的話它留著，下次選 lockstep 時沿用；沒寫的話整行 `sim:` 都拿掉。

lockstep 的框都結束後，世界留在 lockstep、停在那一步，所以 `fw sim world` 看到 `/clock` 不動是正常的；下一個 realtime 的圖連上時，世界再切回 realtime。

## 常見問題

| 現象 | 原因與處理 |
|---|---|
| `fw sim world` 說找不到世界 | 兩邊的 `ROS_DOMAIN_ID` 或 RMW 不同；或世界還沒到 *running* |
| robot 節點寫 **not mounted** | container 沒有掛 robot 根目錄：**Set robots root…**，再 Rebuild Container（11.2） |
| `Add robot…` 的清單裡沒有 `rover` | robot 根目錄選錯層：它下面要直接有 `rover/robot.yaml`，而且資料夾名稱等於 `name:` |
| 綁定的線放不下去 | 型別不同。提示會說兩邊各是什麼 |
| `the world has several rover: r1, r2` | 世界裡有好幾台：用 robot 節點的 **instance** 選一台，或 `fw launch --instance` |
| 框啟動時說硬體參數不同 | 世界送來的 `hardware` 與 `/robots/rover/robot.yaml` 不同：兩邊掛的不是同一個 rover，或 robot.yaml 改了而世界還沒 Reload |
| 啟動後 5 秒就停止，說 `/clock` 沒有動 | 世界暫停了：在 fw_sim 繼續執行 |

## 確認

- `fw check graphs/nav.graph.yaml` 回報 `ok`，real 與 sim 兩個 target 都沒有錯誤。
- 編輯器切 Real 與 Sim：Real 下 robot 節點只有 hardware；Sim 下列出 rover 的感測器與致動器，四個 driver 以綠色虛線接到它們。
- 世界開著時按 **Run · sim**：四個框 `active`，`ekf` 的更新次數增加，`/nav/pose` 有輸出。
- 在 fw_sim 按 Reset：框自己停下再重新開始。
- 切回 **Real** 按 **Run · real**：和第 10 步一樣由假的感測器執行。

## 接下來

感測器已經從世界來了，但 rover 還不會動。[下一步](12-control-loop.md)把任務送出的速度命令轉成輪子的轉速：固定頻率的控制迴圈、會動到實體的 block，而輪半徑這些數值直接取自 rover 的 `robot.yaml`。

## 延伸閱讀

- [模擬](../concepts/sim.md)：綁定、bridge、硬體參數、reset 與 lockstep 的完整規則
- [模擬器協定](../reference/sim-protocol.md)：`robot.yaml` 的格式，以及世界與 fw 之間交換的訊息

---

上一步：[10. 錄製與重播](10-replay.md)　下一步：[12. 控制迴圈](12-control-loop.md)
