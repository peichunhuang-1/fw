[fw 教學](../README.md) › 參考

# 模擬器協定

fw 與模擬器之間的契約。模擬器那一端（下稱**世界**）負責建立世界、放入機器人、推進物理；fw 的圖以 `--target sim` 啟動，連進這個世界。兩邊不互相連結函式庫，只依本文件交換 ROS 2 訊息，各自的版本可以獨立更新。

> 狀態：協定版本 `proto: 1`。fw 端已實作機器人描述、world、hello / bye、realtime、reset 與 lockstep（[模擬](../concepts/sim.md)）。`fw_sim_mock`（`tools/fw_sim_mock.py`）是依本文件寫成的測試用世界。

兩份契約各自帶版本號：

| 契約 | 版本 | 不相符時 |
|---|---|---|
| 機器人描述 `robot.yaml` | `fw_robot: 2`（也讀 `fw_robot: 1`） | 讀取的一方拒絕這份檔案，訊息列出兩邊的版本 |
| 控制訊息（本文件） | `proto: 1` | fw 的框啟動失敗，訊息列出兩邊的版本 |

版本只在不相容時遞增；加入新的選填欄位不改版本，讀取的一方忽略不認得的欄位。

ROS 版本固定為 Humble：fw 只有 Humble 的建置。世界端必須使用 Humble 的訊息定義（Isaac Sim 選用內建的 Humble 函式庫）。

- [world](#world) 訊息裡的 `ros_distro`，是世界端實際載入、用來和 fw 通訊的那份 ROS（rclpy 與訊息類別）的版本，不是它的 shell 設定的值。框的 [hello](#hello) 裡則是 fw 建置時的版本。
- fw_sim 與 `fw_sim_mock` 判斷版本的做法如下，其他世界端可以比照（不屬於契約）：
  - 從 rclpy 的原生模組（`rclpy._rclpy_pybind11`）所在的資料夾往上找，採用第一個名稱是 ROS 版本（`humble`、`iron`、`jazzy`、`kilted`、`rolling`）的資料夾，例如 `/opt/ros/humble/…`，或 Isaac Sim 內建的 `…/humble/rclpy/…`。找不到時採用 `ROS_DISTRO`。
  - 資料夾和 `ROS_DISTRO` 指出不同的版本、兩者都沒有指出版本，或者執行的版本不在它們測試過的版本之內時，拒絕啟動。
  - Isaac Sim 的 `python.sh` 在 `ROS_DISTRO` 沒有設定時會設成 `jazzy`，但它為 fw 載入的是 Humble 的函式庫：在那裡手動啟動 fw_sim 時，要先設定 `ROS_DISTRO=humble`，否則它會拒絕啟動。fw_sim 自己的啟動程式會設定它。
- 世界端是其他版本（例如 Jazzy）、fw 是 Humble 時：框啟動失敗，訊息是 `the world runs on ROS jazzy and this fw is built for ROS humble: start the world with ROS humble's libraries`。兩個版本彼此完全收不到訊息時，框在 `connect_timeout` 後以 `no simulated world within 10 s` 結束，訊息裡也列出這個可能。兩種情況都要改用 Humble 啟動世界：fw_sim 在它的 shell 裡 `source /opt/ros/humble/setup.bash`，Isaac Sim 選用內建的 Humble 函式庫。

## 機器人描述

機器人放在自己的 repo，與任何 fw 專案無關。repo 的根目錄有一份 `robot.yaml`：

```yaml
fw_robot: 1
name: rover                        # 機器人的種類名稱
model: urdf/rover.urdf             # 相對於本檔；.urdf 或 .usd
sensors:
  imu:    { kind: imu,         frame: imu_link,   rate: 200 }
  front:  { kind: camera,      frame: cam_link,   rate: 30, width: 640, height: 480 }
  depth:  { kind: depth,       frame: cam_link,   rate: 30, width: 640, height: 480 }
  lidar:  { kind: lidar,       frame: lidar_link, rate: 10 }
  joints: { kind: joint_state, joints: [fl, fr, rl, rr], rate: 500 }
  odom:   { kind: odometry,    frame: base_link,  rate: 50 }
actuators:
  wheels: { kind: joint_velocity, joints: [fl, fr, rl, rr] }
  base:   { kind: base_twist }
truth: [base_link]                 # 提供 ground truth 的 link
```

- `name` 是機器人的種類，只能用 `[a-z0-9_]`，和 instance 的名字同一條規則；它也是機器人在 robot 根目錄下的資料夾名稱。
- `sensors` 與 `actuators` 的名稱是 fw 的圖上綁定時用的名字，在同一份檔案內必須唯一，且只能用 `[a-z0-9_]`。
- `frame` 是訊息 `header.frame_id` 的值，也是模擬器內對應的 link。世界端如何把它對應到模擬器內的物件（例如 USD prim），由世界端自行決定，可以在項目裡加上自己的欄位（例如 `prim:`）；fw 忽略這些欄位。
- `rate` 單位為 Hz。`joint_state` 的 `rate` 省略時為每個 physics step 一次。
- 其他鍵（`model` 以外的資產、mesh）都是世界端的事，fw 不讀。

### 版本與不認得的種類

- 讀取的一方遇到不認得的感測器或致動器 `kind` 時，略過那一項並發出一則警告，檔案的其餘部分照常使用。圖上綁定到被略過的項目時，照常報錯（機器人沒有這個項目）。因此之後新增種類不再遞增 `fw_robot`。
- `fw_robot: 2` 的格式和 `1` 相同，意思是檔案可能有舊版不認得的種類。只讀 `1` 的舊版（fw 0.2、fw_sim 0.1）遇到不認得的種類會拒絕整份檔案；寫 `2`，它會說明是版本不符。只用下表種類的檔案可以留在 `1`，新舊版都能讀。
- `/fw_sim/world` 的 `instances` 裡，`fw_robot` 是該機器人的檔案所寫的版本。

### 種類與訊息型別

| `kind` | topic | 型別 |
|---|---|---|
| `imu` | `/<ns>/<名稱>` | `sensor_msgs/msg/Imu` |
| `camera` | `/<ns>/<名稱>`、`/<ns>/<名稱>/camera_info` | `sensor_msgs/msg/Image`（`rgb8`）、`sensor_msgs/msg/CameraInfo` |
| `depth` | `/<ns>/<名稱>`、`/<ns>/<名稱>/camera_info` | `sensor_msgs/msg/Image`（`32FC1`，公尺）、`sensor_msgs/msg/CameraInfo` |
| `lidar` | `/<ns>/<名稱>` | `sensor_msgs/msg/PointCloud2`；項目寫 `scan: true` 時為 `sensor_msgs/msg/LaserScan` |
| `joint_state` | `/<ns>/<名稱>` | `sensor_msgs/msg/JointState` |
| `odometry` | `/<ns>/<名稱>` | `nav_msgs/msg/Odometry` |
| `gps` | `/<ns>/<名稱>` | `sensor_msgs/msg/NavSatFix`（見 [GPS](#gps)） |
| `custom` | `/<ns>/<名稱>` | 項目的 `type:`，例如 `std_msgs/msg/Float64` |

| 致動器 `kind` | topic | 型別 |
|---|---|---|
| `joint_position` | `/<ns>/<名稱>/cmd` | `sensor_msgs/msg/JointState`，只用 `name` 與 `position` |
| `joint_velocity` | `/<ns>/<名稱>/cmd` | `sensor_msgs/msg/JointState`，只用 `name` 與 `velocity` |
| `joint_effort` | `/<ns>/<名稱>/cmd` | `sensor_msgs/msg/JointState`，只用 `name` 與 `effort` |
| `base_twist` | `/<ns>/<名稱>/cmd` | `geometry_msgs/msg/Twist` |
| `custom` | `/<ns>/<名稱>/cmd` | 項目的 `type:` |

`truth` 的每個 link 發布在 `/<ns>/truth/<link>`，型別 `nav_msgs/msg/Odometry`：`header.frame_id` 是 `world`，`child_frame_id` 是該 link，位姿與速度為真值，共變異數為 0。發布頻率為每個 physics step 一次。

### 硬體參數

機器人的硬體參數，名字由機器人作者決定（plan isaac-sim D10）。fw 的 block 透過 `robot://<robot>/hardware` 接收（[模擬](../concepts/sim.md#機器人的硬體參數)）；fw 不會寫入。

```yaml
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m }
  max_wheel:    { value: 30,   unit: rad/s }
  offsets:      { value: [0, 90], unit: deg }
  mirrored:     { value: true }
```

- 名字符合 `[A-Za-z_][A-Za-z0-9_]*`。每項有 `value`、`unit`，以及可選的 `doc`（文字）；其他鍵都是錯誤。
- 值是數字、數字的 list（整串一個單位；不能是空的或混合的）、`true` / `false`，或字串。
- 數字一定要有單位：`m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz`，沒有單位寫 `1`。bool 與字串不能有單位。
- 世界與 `fw check` 都拒絕違反規則的項目。沒有 `hardware:` 與 `hardware: {}` 相同。

### GPS

`gps: { kind: gps, frame: gps_link, rate: 5, noise: { horizontal: 0.5, vertical: 1.0 } }`：`rate` 必填；`noise`（高斯分布的標準差，單位公尺，水平各軸與垂直）預設 0。每則訊息：

- `header.frame_id` 是 `frame`；`status.status` 是 `STATUS_FIX`（0），`status.service` 是 `SERVICE_GPS`（1）。
- 位置是 frame 在世界的位置（x 東、y 北、z 上）加上雜訊，以世界的 `geo_origin`（[world](#world)）為原點，R = 6378137：`lat = lat0 + deg(y / R)`、`lon = lon0 + deg(x / (R cos lat0))`、`alt = alt0 + z`。
- `position_covariance` 是 diag(h², h², v²)，`position_covariance_type` 是 `COVARIANCE_TYPE_DIAGONAL_KNOWN`（2）。
- 雜訊依（instance、感測器）決定種子，每次 reset 重新開始，所以每個 epoch 同一步的雜訊相同（lockstep 仍是決定性的）。

### robot 的根目錄

fw 與 `fw_sim` 共用的機器人與世界放在主機固定的根目錄 `~/.local/share/fw/assets/` 下（機器人在 `~/.local/share/fw/assets/robots/<name>`，世界在 `~/.local/share/fw/assets/worlds/<name>`），由 `fw_sim` 負責取得、版控與管理。機器人的資料夾名稱等於 `robot.yaml` 的 `name:`（`~/.local/share/fw/assets/robots/rover/robot.yaml` 的 `name: rover`）。世界與 fw 的 dev container 都把機器人目錄掛在 `/robots`（世界唯讀；fw 只在 `fw robots sync` 時寫入），所以兩邊的 `/robots/<name>` 是同一台機器人；新專案由 `fw new` 自動寫入這個掛載，舊專案可用 `fw robots migrate` 更新。

### 訊息的約定

- 所有感測器訊息的 `header.stamp` 是產生時的模擬時間，與 `/clock` 同一個時鐘。
- 世界端收到的命令在下一個 physics step 生效；之後沒有新命令時維持最後一筆。命令逾時的停止由 fw 的致動者負責（`WATCHDOG` 與 `SAFE_STOP`），世界端不另外處理。
- JointState 命令中 `name` 不在該致動器 `joints` 裡的關節，世界端忽略並警示一次。

## 實例與 namespace

同一份 `robot.yaml` 可以在一個世界裡放多台。每一台是一個**實例**，由世界端在放入時取名，例如 `r1`、`r2`；名稱只能用 `[a-z0-9_]`，在世界內唯一。實例名稱就是它所有 topic 的 namespace `<ns>`。

一次 `fw launch` 只連一個實例。fw 的框在 sim target 下以 `/<ns>` 為 ROS namespace，所以同一張圖可以對不同實例各啟動一次，彼此不衝突。

## 控制訊息

控制訊息一律是 `std_msgs/msg/String`，內容為一個 JSON 物件，必有 `"proto": 1` 與 `"op"`。它以嚴格的 JSON（RFC 8259）讀取：帶註解、結尾多一個逗號或有 `NaN` 的訊息不會被讀，而 `/fw_sim/world` 不是 JSON 時，box 不會在這個世界裡啟動，並說明原因。使用 String 是為了讓世界端不必另外建置 fw 的訊息套件。

| topic | 方向 | QoS | `op` |
|---|---|---|---|
| `/fw_sim/world` | 世界 → fw | reliable、transient_local、深度 1 | `world` |
| `/fw_sim/hello` | fw → 世界 | reliable、transient_local、深度 100 | `hello`、`bye` |
| `/fw_sim/control` | 世界 → fw | reliable、volatile、深度 10 | `reset`、`start` |
| `/fw_sim/status` | fw → 世界 | reliable、volatile、深度 100 | `ready` |
| `/fw_sim/step` | 世界 → fw | reliable、transient_local、深度 1 | `step`（僅 lockstep） |
| `/fw_sim/done` | fw → 世界 | reliable、volatile、深度 100 | `done`（僅 lockstep） |
| `/clock` | 世界 → fw | `rosgraph_msgs/msg/Clock`，reliable、深度 1 | — |

### world

世界啟動後發布一次，內容變化時（放入或移除實例、改變模式）再發布：

```json
{
  "proto": 1, "op": "world",
  "ros_distro": "humble",
  "name": "warehouse",
  "mode": "realtime",
  "physics_dt": 0.002,
  "epoch": 0,
  "proto_minor": 3,
  "geo_origin": { "lat": 47.3977, "lon": 8.5456, "alt": 488.0 },
  "instances": [
    {
      "ns": "r1", "robot": "rover", "fw_robot": 1,
      "sensors":   { "imu": { "kind": "imu", "topic": "/r1/imu", "type": "sensor_msgs/msg/Imu", "rate": 200 } },
      "actuators": { "wheels": { "kind": "joint_velocity", "topic": "/r1/wheels/cmd", "type": "sensor_msgs/msg/JointState" } },
      "truth":     { "base_link": "/r1/truth/base_link" },
      "hardware":  { "wheel_radius": { "value": 60, "unit": "mm", "doc": "wheel radius, to the tread" } },
      "robot_dir": "/robots/rover",
      "robot_text": "fw_robot: 1\nname: rover\n...",
      "model_sha256": "9f86d081884c7d65..."
    }
  ]
}
```

- `mode`：`realtime` 或 `lockstep`，見[時間](#時間)。世界照連進來的 launch 的 mode 跑（見 [hello](#hello)）。
- `epoch`：從 0 起，每次 reset 加 1；世界切到 lockstep 時也加 1。
- `instances[].sensors` 等欄位是世界端依 `robot.yaml` 實際建立的項目，fw 以這裡為準。
- `proto_minor`（沒有時為 0）是 `proto` 1 之內的新增；minor 1 加上 `geo_origin`、`hardware` 與 `robot_dir`；minor 2 為 lockstep 加上 reset 的 `sent` 與 ready 的 `links`（見 [reset 與 start](#reset-與-start)）；minor 3 加上 `robot_text` 與 `model_sha256`。
- `geo_origin`：世界座標原點的 WGS84 位置，gps 感測器以它為準（fw_sim 的世界檔 `world.yaml` 的 `geo_origin`）。
- `instances[].hardware`：機器人 `robot.yaml` 的 `hardware:` 原樣，不換算；沒有時欄位不存在。sim target 下 fw 從這裡取得機器人的硬體參數。
- `instances[].robot_dir`：世界讀取這台機器人的資料夾 `/robots/<name>`；從 robot 根目錄外複製進世界的機器人沒有這個欄位。
- `instances[].robot_text` 與 `model_sha256`：世界載入這台機器人時 `robot.yaml` 的原文，以及 `model:` 指到的檔案的 SHA-256（十六進位；沒有這個檔案時欄位不存在）。圖指名機器人自己的檔案時，fw 用它判斷兩邊是不是[同一台機器人](../concepts/sim.md#兩邊是同一台機器人)。世界沒有送（`proto_minor` 2 以下）時，改比 `robot_dir` 裡現在的檔案；兩者都沒有，就只比 `hardware`。

### hello

fw 的每個框在 activate 前發布：

```json
{ "proto": 1, "op": "hello", "launch": "7f3a9c", "box": "sense", "boxes": ["sense", "est", "ctl"],
  "node": "/r1/sense", "ns": "r1", "mode": "realtime", "fw_version": "0.1.0", "ros_distro": "humble" }
```

- `launch` 是這次 `fw launch` 的識別碼，同一次啟動的框相同；`boxes` 列出這次啟動的所有框，世界端據此知道還要等哪些框的 hello。
- `node` 是這個框的 ROS node 全名。
- 框正常結束時發 `{"op": "bye", ...}`（欄位同上）。框當掉時不會有 bye；世界端以 `node` 是否還在 ROS graph 上判斷，消失超過 3 s 就不再等它。hello 是 transient_local，世界端重新開啟時也會收到已經結束的框留下的 hello，同樣以 `node` 排除。
- 世界端以 hello 得知有哪些框參與，用於 reset 與 lockstep 的等待；它也應該檢查 `proto`、`ros_distro` 與 `ns`，不符時在自己的介面上顯示原因。
- **世界照連進來的 launch 的 mode 跑**：hello 的 `mode` 和世界的不同，而且沒有別的 launch 參與時，世界切到這個 mode，再發布 `/fw_sim/world`。
  - 切到 lockstep 時開一個新的 epoch，從第 0 步開始：場景回到放的位置，計數從零開始，如同 reset。這時還沒有框 activate，所以不發 reset 與 start，框從 `/fw_sim/world` 取得新的 epoch。
  - 切到 realtime 時從目前的狀態繼續。
  - 沒有任何 launch 參與之後，世界可以回到它開啟時的 mode，才不會停在 lockstep 沒有人推進；最後一個參與的框離開時就立刻回去，不要先等一段時間：這樣下一次 lockstep 的 launch 一定會切換 mode，不管隔多久都從第 0 步開始。fw_sim 是這樣做的。
  - 框沒有發 bye 就結束、launch 又馬上重新啟動時，新的 hello 會帶著同一個 `node`、不同的 `launch`：原來那個框已經不在了，世界不再等它。在 lockstep 裡，fw_sim 會等新 launch 的框都到齊後 reset，所以這一次同樣從第 0 步開始。
  - 已經有別種 mode 的 launch 參與時，世界拒絕這個 hello，並在自己的介面上顯示原因。
  - 只算 `node` 還在 ROS graph 上的 hello（舊的 hello 不會改變 mode）。node 可能比 hello 晚一點出現在 graph 上，世界最多等 3 s。
- 框送出 hello 之後，等 `/fw_sim/world` 的 `mode` 變成圖的 mode，再從那則訊息的 `epoch` 開始計數。

fw 的框在 activate 前檢查：

| 狀況 | 結果 |
|---|---|
| 等待 `connect_timeout`（預設 10 s）仍沒有 `/fw_sim/world` | 啟動失敗：世界沒有開啟，或 `ROS_DOMAIN_ID`、RMW 不同，或世界端是另一個 ROS 版本 |
| `proto` 或 `ros_distro` 不同 | 啟動失敗，列出兩邊的值；`ros_distro` 不同時，也說明世界端該用哪個版本啟動 |
| 圖指定的實例不存在 | 啟動失敗，列出現有的實例 |
| 圖沒有指定實例，而世界內這種機器人不只一台 | 啟動失敗，列出可選的實例 |
| 圖的 `robot.yaml` 和世界載入的不是[同一台機器人](../concepts/sim.md#兩邊是同一台機器人) | 啟動失敗，列出每一處不同與兩邊的值 |
| 圖上綁定的感測器或致動器不在該實例裡，或種類不同 | 啟動失敗 |
| 送出 hello 後 5 s 內，`/fw_sim/world` 的 `mode` 沒有變成圖的 mode | 啟動失敗：有另一個 mode 的 launch 連在世界上 |
| realtime：activate 後 5 s 內 `/clock` 沒有前進 | 啟動失敗：世界暫停中，或沒有發布 `/clock` |
| lockstep：activate 後 5 s 內沒有收到 step | 啟動失敗：世界沒有以 lockstep 執行 |

### reset 與 start

世界要重新開始（重設場景、時間回到起點）時：

1. 世界暫停物理，發布 `{"proto": 1, "op": "reset", "epoch": e}`，`e` 為新的 epoch。lockstep 時 reset 另帶 `"sent": {"/r1/imu": 600, ...}`：世界在結束的 epoch 裡，每個 topic 發布的筆數，和 step 的 `sent` 同樣計數。
2. 每個參與的框停止（deactivate）：處理完已收到的資料，致動者照常 `SAFE_STOP(deactivate)`，把停止值寫進 device。之後發布 `{"proto": 1, "op": "ready", "launch": ..., "box": ..., "epoch": e}`。lockstep 時，框先等 reset 的 `sent` 全部到達（最多等它的 step timeout），ready 並另帶：
   - `"cmds": {"/r1/wheels/cmd": 61}`：這個框在結束的 epoch 裡送往世界的命令數，和 done 的 `cmds` 同樣起算，包含停止值；
   - `"links"`，和 done 的相同：這個框在每條跨框連線上送出與接收的筆數。之後又有資料到達時，框會再發布一次 ready，和 done 一樣。
3. 世界等到所有參與的框都 ready（逾時由世界端決定，建議 10 s；逾時時列出沒有回應的框）。lockstep 時，世界也要等到結束的 epoch 沒有任何東西還在路上（同一個逾時）：ready 的 `cmds` 全部到達，停止值才會在它所屬的 epoch 裡套用，而不是被算進、套用在下一個 epoch；每條跨框連線的接收筆數也不少於送出筆數，框才不會把舊 epoch 的訊息當成新的。接著重設場景與時鐘，更新 `/fw_sim/world` 的 `epoch`，再發布 `{"proto": 1, "op": "start", "epoch": e}`。
4. 每個框收到 start 後重新 activate，所有狀態依一般的 activate 規則重設（[生命週期](../concepts/basics.md#生命週期)）。lockstep 時，世界接著發布新 epoch 的第 0 步。

- 在 reset 與 start 之間，世界不發布感測器資料，`/clock` 可以倒退。
- fw 收到 epoch 小於目前值的 start、step 一律忽略。
- 世界沒有經過 reset 就讓 `/clock` 倒退時，fw 照一般的時間倒退處理並警示，但不保證狀態一致。
- reset 不帶 `sent` 的世界（`proto_minor` 1 以下），以及 realtime 下的世界，遲到的資料由框依時間戳丟掉（[模擬](../concepts/sim.md#世界重新開始時)）。ready 不帶 `links` 的框（fw 0.2），世界不等它的跨框連線。

## 時間

世界端是唯一的時鐘來源。fw 在 sim target 下一律 `use_sim_time: true`。

### realtime

世界依自己的速度推進，**每個 physics step 發布一次 `/clock`**，不等 fw。fw 的 `PERIOD`、group 與 watchdog 都依 `/clock` 前進，所以 `/clock` 的間隔必須不大於圖上最短的週期；只在 render frame 發布 `/clock`（例如 60 Hz）時，2 ms 的 group 實際上只會以 60 Hz 執行。

世界暫停時 `/clock` 不動，fw 的計時（`PERIOD`、group、`WATCHDOG`、`input_timeout`）也都不動，不會因暫停而觸發。

### lockstep

世界每推進一步前，等 fw 處理完上一步。每一步的流程：

世界開啟時，以及每次 reset 後新 epoch 開始時，先發布 `/clock` = 起始時間與第 0 步的 step，然後等待。**第 0 步不帶感測器資料**（`sent` 為空）：讓各框先 activate、訂閱好，資料才開始流動，因此一筆都不會丟。感測器資料從第 1 步開始。發布第 1 步之前，世界等到它每個資料 topic 的發布者，都已和它知道的每個訂閱完成 DDS 配對：第 0 步的 done 在 `ins` 列出這個 topic 的框數，以及 ROS graph 上看得到的訂閱數（發布者的 matched subscription 數不少於兩者中較大的；最多 `step_timeout`，之後照樣前進並說明）：graph 可能比 DDS 配對更早知道框的訂閱，配對前送出的資料會遺失。每個 launch 的 `boxes` 都送來 hello 之後，世界才會收齊 done。step 是 transient_local，較晚 activate 的框也能拿到目前這一步。

lockstep 時，世界以 **reliable** 發布感測器 topic、訂閱命令 topic，保留的筆數不少於一個 topic 在一步內的筆數（建議深度 10）。否則一筆遺失就會讓那一步一直等到逾時。

realtime 時，世界也以 **reliable** 發布感測器與 truth topic：fw 的 bridge 以 reliable（深度 10）訂閱，reliable 的訂閱者收不到 best_effort 發布者的資料。命令由 fw 以 reliable 發布。

1. 世界推進物理到時間 `t`，發布這一步的感測器資料，再發布 `/clock` = `t`，最後發布：

   ```json
   { "proto": 1, "op": "step", "epoch": 0, "k": 1500, "t_ns": 3000000000,
     "sent": { "/r1/imu": 600, "/r1/joints": 1500 } }
   ```

   `sent` 是從這個 epoch 開始，每個 topic 累計發布的筆數；沒列出的 topic 表示一筆都沒發。

2. fw 的每個 active 的框在下列條件都成立後，發布 done：
   - 自己訂閱的每個 sim topic，`sent` 裡的資料都已到達。框從它在一個 epoch 裡看到的第一個 step 起算：epoch 中途才 activate 的框，收不到之前的資料，也不會等它們；
   - 接著把自己的時間推進到 `t`：時間 ≤ `t` 的 `PERIOD` 與 group 週期都已執行完，所有工作與 tap 佇列都已清空。reset 之後框在舊 epoch 的時間上重新 activate；在那之前看過的時間不算，`PERIOD` 從新 epoch 的第一個 step 起算；
   - 第一次 done 之前，框對世界每個感測器 topic 的訂閱已和世界的發布者完成 DDS 配對（不只是在 ROS graph 上看得到），世界對 `/fw_sim/done` 與它的命令 topic 的訂閱、以及它送往其他框的連線，都已配對（合計最多 `step_timeout`）。這些都是 volatile：DDS 配對前送出的訊息會遺失，第一則跨框訊息或命令遺失會讓這一步等到逾時，done 遺失則讓世界永遠停在這一步。框知道世界的發布者時，不一定已知道它的訂閱（DDS 分開宣告兩者）。

   ```json
   { "proto": 1, "op": "done", "launch": "7f3a9c", "box": "ctl", "epoch": 0, "k": 1500,
     "links": { "/_fw/sense/imu/out>ctl": [600, 600] },
     "cmds": { "/r1/wheels/cmd": 750 },
     "next_ns": 3002000000 }
   ```

   - `links`：這個框參與的每條跨框連線的 `[送出累計, 接收累計]`，名稱是 `<topic>><接收的框>`。送出端對每個接收的框各回報一筆送出累計，接收端回報接收累計，另一半為 `null`。
   - `cmds`：從這個 epoch 開始（也就是從它的 ready 起），這個框送往世界的每個命令 topic 的累計筆數；看到這個 epoch 的第一步之前送出的也算。
   - `next_ns`：這個框下一個到期的時間（`PERIOD`、group 週期、watchdog、`input_timeout` 中最早者）；沒有時為 `null`。
   - `ins`（只在框於一個 epoch 看到的第一步的 done 出現）：框訂閱的世界 topic，`["/r1/imu", "/r1/joints"]`；這些訂閱已和世界的發布者完成 DDS 配對。
   - `lost`（只在有遺失時出現）：`{ topic: n }`，過了框的 step 逾時（圖的 `sim: step_timeout`，預設 2 秒）仍未到達的 `sent` 筆數。框等了這麼久之後就不再等、發出警告，並從此把它們當成已到達。這次執行已不是決定性的，世界應該加以標示。

3. 世界在下列條件都成立後才推進下一步：
   - 所有參與的框都回報了第 `k` 步的 done；
   - 每條跨框連線，接收端回報的接收累計不少於送出端回報的送出累計（較少時表示資料還在路上，世界再等下一則 done；框在收到新資料並處理完後會再發一次 done）；
   - 世界收到的每個命令 topic 的筆數不少於 `cmds`。

   連線或命令 topic 過了世界自己的逾時（建議 2 秒）仍然不足時，世界照樣推進、回報遺失了什麼，並從此把不足的筆數當成已到達，之後的步不會再為它們等待。

世界可以跳過不必等待的步：只要從 `t` 到下一個 `t'` 之間沒有任何感測器資料要發布，且 `t'` 早於所有框的 `next_ns`，世界可以連續推進物理到 `t'` 再發布 step，中間不發布 `/clock`。

lockstep 保證每一步的資料都處理完才前進，結果與計算速度無關。group 內的執行順序是確定的；group 外由多個 worker 平行處理、且讀取 `latest` 輸入的連線，同一步內處理的先後仍可能不同。需要逐位元重現的部分應放進 group，或讓該框 `workers: 1`。

## 連線

- 兩端不必在同一台機器，只需在同一個 DDS 網域：相同的 `ROS_DOMAIN_ID` 與 RMW。
- 兩端都在容器內、同一台機器時，容器以 `--network host` 與 `--ipc=host` 執行。
- 跨網段、multicast 無法通過時，在兩端把對方的位址設為 Cyclone DDS 的 unicast peer（`CYCLONEDDS_URI` 的 `Discovery/Peers`，見 Cyclone DDS 的文件）。使用 Fast DDS 時，改用它的 Discovery Server，兩端設定同一個 `ROS_DISCOVERY_SERVER`。
- 影像、點雲經 DDS 傳輸，頻寬成本與一般 ROS 節點相同。
