[fw 教學](../README.md) › [範例教學](README.md) › 10. 錄製與重播

# 10. 錄製、回放與重播

這一步完成後，將以 fw viewer 檢視過一次執行的錄製檔與即時資料，並以錄製的感測器資料取代模擬感測器，重新執行同一套演算法：一次依原速重播，一次作為離線評估以最快速度執行完畢。

三個名詞的區別：**回放**是以 viewer 檢視錄製檔；**重播**是將錄製檔作為感測器，重新執行圖；**離線評估**是不等待時鐘、不遺失資料、執行完畢即結束的重播。

> `gps_sim` 改送 WGS84 度數之前錄製的檔案（fix 是本地公尺，`status.service` 為 0）無法重播到這些圖：`GpsLocal` 會拒絕這種 fix，並以錯誤說明原因。請重新錄製。

## 10.1 回放錄製檔

上一步的圖設定了 `tap_record: true` 與 `taps:`，因此每次執行都會在 `out/runs/` 留下一個 **session**。檔案總管下方的 **fw recordings** 是 fw viewer 的入口，列出每個 session，以及 **Live** 底下目前執行中的圖。

點選一個 session，viewer 把它所有的錄製檔放進同一條時間軸：每個錄下的 tap 一條軌道，上方的按鈕以 tick 或 root 為單位步進，下半部是行為樹在游標所在時刻的狀態：

![以 viewer 開啟一個 session；各軌道是錄下的 tap](../img/ui-viewer-replay.png)

**Panels** 列用於檢視資料的內容。在下拉選單選一個 topic，按 `message` 加入訊息面板，它顯示游標所在時刻的那一筆訊息；`PointCloud2` 的 topic 另有 `3D`，影像的 topic 另有影像面板。訊息面板中每個數值欄位旁有 `plot`，按下後將該欄位在整段錄製中的值繪製為曲線：

![訊息面板與曲線面板：ekf 狀態的 x 與 y，紅線是游標的位置](../img/ui-viewer-plot.png)

游標在錄製的起點時，這個 topic 可能還沒有任何訊息，面板顯示 `nothing recorded by the cursor` 與一個 **go to its first message** 按鈕。點選時間軸左側每條 channel 軌道的名稱，也會開啟該 topic 的面板。**Save layout** 將面板的配置存入專案。

行為樹狀態列上的 **Open tree** 以樹分頁開啟同一棵樹，並綁定到這次回放。樹分頁上方多一列回放的控制，與 viewer 的游標同步；此時分頁是唯讀的：

![綁定到回放的樹分頁：節點的顏色是該時刻的狀態](../img/ui-tree-replay.png)

圖在執行時，展開 **Live** 並點選它，或直接按畫布工具列的 **Live**，開啟即時面板。操作與回放相同，資料直接來自執行中的框；預設串流所有行為樹的 trace，其餘的項目在「N of M streamed」展開後勾選，不需要事先寫入 `taps:`：

![即時面板：mission 樹每個節點的狀態](../img/ui-viewer-live.png)

在終端機管理 session：

```bash
fw rec list                    # 所有 session：時間、圖、框、長度、大小、狀態
fw rec show <session>          # 其中的檔案與 channel
```

錄製檔的格式與 `fw rec` 的其他指令見[錄製檔](../concepts/recording.md#錄製檔)。

## 10.2 讀取錄製檔的 driver

mcap 檔由一種特別的 driver 讀取，只需宣告埠與型別。此檔案以手寫完成；它的四個輸出與四個模擬感測器的輸出相同：

**`drivers/sense_bag/sense_bag.cpp`**

```cpp
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/nav_sat_fix.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include "fw/ros/mcap_driver.hpp"

// The same ports, types and STREAM as the four simulated sensors
FW_REGISTER_MCAP_DRIVER(sense_bag,
    OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800)),
            ("odom", nav_msgs::msg::Odometry, STREAM(200)),
            ("fix", sensor_msgs::msg::NavSatFix, STREAM(16)),
            ("cloud", sensor_msgs::msg::PointCloud2)));
```

播放的行為由它的參數控制。建立兩個參數檔，再建置一次：

**`config/play.yaml`**

```yaml
rate: 2.0
lossless: false
```

**`config/play_eval.yaml`**

```yaml
rate: 1.0
lossless: true
```

## 10.3 重播的圖

block 不需要任何修改；重播只需更換一張圖。將 `graphs/nav.graph.yaml` 複製為 `graphs/nav_replay.graph.yaml`，再修改：

1. 最上層加上 `use_sim_time: true`：時鐘跟隨錄製檔中的時間。
2. 把 `gps_local` 從 `sense` 框移到 `est`（錄製檔裡是接收器的 WGS84 fix，仍由 `GpsLocal` 換成公尺）。然後刪除整個 `sense` 框，以及它的四條 `config://sensors/...` 連線。
3. 在 `est` 框加入讀取錄製檔的 driver，並指定每個埠對應檔案中的哪個 channel：

   ```yaml
         bag: { driver: sense_bag, file: bags://drive.mcap,
                topics: { imu: /fw/tap/sense/imu/imu, odom: /fw/tap/sense/wheel/odom, fix: /fw/tap/sense/gps/fix, cloud: /fw/tap/sense/lidar/cloud } }
   ```

4. 將四條感測器的連線改為從 `bag` 出發，並接上它的參數：

   ```yaml
     - config://play.yaml -> bag.params
     - bag.imu   -> ekf.imu
     - bag.odom  -> ekf.odom
     - bag.fix   -> gps_local.fix
     - bag.cloud -> deskew.cloud
   ```

5. 重播不應改動現場的狀態：刪除 `reset`、`chaos` 兩個 block 與它們的連線、到 `state://last_pose` 的連線、`ekf` 的 `input_timeout`、`mission` 的 `on_crash`；將 `graph` 的 `store` 改為 `data://graph/replay.txt`，`out://` 的檔名改為 `traj/replay-{start}.mcap`；`taps:` 只留 `ekf.status` 與 `mission` 的 trace。

完成的檔案是 [`graphs/nav_replay.graph.yaml`](../../examples/ekf_nav/graphs/nav_replay.graph.yaml)。這些修改也可以在畫布上進行：刪除 block、從面板拖入 `sense_bag`、重新拉線。

錄製檔中的 channel 名稱就是 tap 的 topic 名稱（`/fw/tap/<框>/<block>/<埠>`），因為上一步在 `taps:` 錄製了四個感測器的輸出，此處才有資料可以重播。

執行現場的圖錄製一段資料，將 `sense` 框的錄製檔複製到 `bags/`，再進行重播：

```bash
fw launch graphs/nav.graph.yaml               # 執行一段時間後 Ctrl-C
fw rec list                                   # 找出剛才的 session
cp out/runs/<session>/sense-*.mcap bags/drive.mcap
fw launch graphs/nav_replay.graph.yaml
```

重播以 2 倍速進行（`rate: 2.0`），`/nav/status` 等 topic 與現場執行時一樣可以觀察。

## 10.4 離線評估

將 `nav_replay.graph.yaml` 複製為 `nav_eval.graph.yaml`，修改四處：

```yaml
mode: job                                             # 最上層：資料處理完就自行結束
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/eval.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  - config://play_eval.yaml -> bag.params             # lossless: true
  - ekf.pose -> [ros.pose, mission.pose, out://traj/eval-{start}.mcap]
```

`lossless: true` 時，driver 每送出一筆就等到框內把它處理完才送下一筆，不等待時鐘，也不會遺失資料。`mode: job` 的圖在所有資料處理完之後自行結束；此時 EKF 的 `ON_EOS`（第 7 步加入的）被呼叫，印出最終的統計：

```text
$ fw launch graphs/nav_eval.graph.yaml
[fw_container_est-1] ekf: end of data, 1022 update(s), 84 gps, 192 correction(s), at -3.966373363 9.066579770 3.547186590
[INFO] [fw_container_est-1]: process has finished cleanly [pid 5387]
```

`fw launch` 回傳所有框之中最嚴重的結束碼，可以直接用於自動化的流程。同一份錄製檔連續評估兩次會得到相同的數字，這是調整演算法時比較前後結果的基礎。

這張圖沒有 `reset` 的 ROS service 入口。這是刻意的設計：ROS 的輸入與 service 入口永遠不會結束，接到它們的 block 因而無法得到「資料結束」。

## 確認

- `fw check` 對三張圖都回報 `ok`。
- `nav_eval` 自行結束，並印出 `ekf: end of data, ...`；更新次數等於錄製檔中輪速與 GPS 的筆數之和。

## 接下來

[下一步](11-control-loop.md)讓任務的速度命令真的轉成輪子的轉速：固定頻率的控制迴圈，以及會動到實體的 block。

---

上一步：[9. 選項與觀察](09-options.md)　下一步：[11. 控制迴圈](11-control-loop.md)
