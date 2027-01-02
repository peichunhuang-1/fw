[fw 教學](../README.md) › 概念

# 行程框與 ROS 邊界

## 分框

`ekf_nav` 的現場圖把 19 個 block 分在四個框中：

```yaml
boxes:
  sense:
    workers: 1
    tap_record: true
    blocks: { ... }            # the four sensor drivers
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks: { ... }            # ekf, scan, map, pose graph
    resources: { ... }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
    blocks: { ... }            # battery, the mission tree
  io:
    workers: 1
    priority: { nice: 10 }
    blocks: { ... }            # the ROS topics and TF
```

分框受兩條規則約束，皆由載入時的檢查確認：

- 使用同一個資源的 block 必須位於同一個框。`grid` 與 `graph` 的使用者因此都在 `est`。
- 跨框連線的型別必須有 `.msg` 形式。因此以 `ekf_nav::Scan`、`ekf_nav::KeyPose` 等行程內型別連接的 block 必須位於同一個框。

除此之外，如何分框是設計上的選擇。分框帶來崩潰隔離與獨立的優先權，代價是邊界上的序列化。`ekf_nav` 的考量是：感測器與估測分開，之後才能以錄製檔取代整個 `sense` 框；任務邏輯獨立一框並設定自動重啟，它出錯時不影響定位；對外的 ROS 通訊放在低優先權的 `io` 框，外部節點的狀況不會影響核心運算。

需要注意的是，高頻且每筆都不能遺失的資料跨框時，仍要承擔序列化的成本，接收框處理不及也可能遺失資料。離線評估時應把資料來源與處理它的 block 放在同一個框（[離線評估與 job 模式](recording.md#離線評估與-job-模式)）。

## 跨框連線

跨框的連線在圖上與框內的連線寫法相同，不需要任何程式。框架為每個跨框的輸出建立一個 topic，名稱為 `/_fw/<框>/<block>/<埠>`，內容是框架的信封型別，其中保有原訊息與信封上的時間戳記。這些 topic 屬於框架內部；要以原本的型別觀察資料，應使用 tap，或接到 ROS 輸出。

QoS 由連線兩端的宣告推導：

| 連線 | QoS |
|---|---|
| 接到 `latest` 埠 | reliable、transient_local、深度 1。較晚啟動或重啟的框仍能取得上游的最後一筆 |
| 上游宣告 `STREAM(n)` | reliable、深度 `n` |
| 其他 | best_effort，深度同接收端的佇列 |
| `mode: job` 的圖 | 一律 reliable |

需要時可以逐條連線覆寫。加強（改為 reliable、加大深度）一律允許；削弱 `STREAM(n)` 的保證則是載入錯誤，要削弱必須修改程式中的宣告：

```yaml
edges:
  - { from: ekf.pose, to: ros.pose, qos: { reliability: reliable, depth: 10 } }
```

在 fw editor 中選取一個 block，它的 details 會在 **To other boxes** 下列出它到其他框的每條連線，以及該連線實際使用的 QoS，來自它的埠或圖中的 `qos:`。`reliability` 選單與 `depth` 欄位會在該連線寫入 `qos:`，**Default** 則將它移除。埠不容許的選項無法選擇：`STREAM(n)` 輸出之後或 `mode: job` 的圖中的 `best_effort`、小於 `n` 的深度，以及接到 `latest` 輸入時 1 以外的深度。與其他目標寫在一起的目標（`a.out -> [b.in, c.in]`）會移到一條自己的 edge，因為寫在那裡的 `qos:` 也會套用到其他目標。`fw check` 讀過圖之後才會顯示 QoS。

影像、點雲這類大訊息經 DDS 傳送時，會拆成許多 UDP 片段。在 best_effort 下，只要遺失一個片段，整則訊息就遺失，也不會重送。接收端的 socket 緩衝區滿了（例如接收的行程正忙）就會丟片段，這時大部分甚至全部的訊息都可能不見。接收的框會把它們計為 `lost`：收到的兩則之間缺的，以及最後收到的那則之後缺的，一則都沒收到時也一樣；傳送的框每秒回報一次送了幾則。某段時間內傳送端送出的大部分都沒收到時，接收的框會在 log 中警告一次。Linux 會把這類丟棄記在 `/proc/net/snmp` 中 `Udp:` 那一行的 `RcvbufErrors`。自行設定 `MALLOC_*` 變數（見 [fw_container](../reference/commands.md)）會讓每則大訊息在接收端的成本變高，更容易發生這種情況。傳送大訊息時，擇一處理：

- 在同一台機器上，使用 `link: shm`（在 fw editor 中是連線的 `link` 選單，在 QoS 上方）。
- 讓連線改為 reliable：照上面的方式覆寫，或在上游輸出宣告 `STREAM(n)`。遺失的片段會再送一次。
- 加大接收端 socket 的緩衝區。使用預設的 RMW Cyclone DDS 時，把 `CYCLONEDDS_URI` 設為 `<CycloneDDS><Domain><Internal><SocketReceiveBufferSize min="4MB"/></Internal></Domain></CycloneDDS>`。核心的 `net.core.rmem_max` 必須容許這個大小。

把行程內型別接到另一個框是載入錯誤，訊息會建議把兩個 block 放進同一個框，或讓上游輸出一個 `.msg` 版本。

### 同機快速連線

同一台機器上的框之間，跨框連線可以不經 DDS，改走框架自己的共享記憶體 ring。兩個框仍是兩個行程，崩潰、優先權、生命週期與重啟都和原本一樣各自獨立；省去的是 DDS 的傳輸及其執行緒交接。`ekf_nav` 的感測器資料（每秒 265 筆）一筆的傳輸成本約為 DDS 的四分之一，延遲約為一半。

使用哪一種傳輸由執行時的 **profile** 決定，不寫在圖檔中：

| profile | 沒有寫 `link` 的跨框連線 |
|---|---|
| `dev`（預設） | 經 DDS，與原本相同 |
| `prod` | 經共享記憶體 |

```bash
fw launch graphs/nav_live.graph.yaml --profile prod
fw launch graphs/nav_live.graph.yaml --no-run --profile prod   # 部署用的 launch 檔，預設為 prod
ros2 launch nav_live.launch.py profile:=dev                     # 臨時改回 dev
```

一條連線需要固定使用某一種傳輸時，在圖上寫 `link`，它不隨 profile 改變：

```yaml
edges:
  - { from: ekf.pose, to: mission.pose, link: ros }
```

兩種方式的行為相同：ring 裡存放的是與 DDS 傳輸相同的信封，接收端的序號、遺失統計、EOS、型別核對與 QoS 的深度都一樣。寫滿時覆蓋最舊的一筆（等同 DDS 的 keep_last），被覆蓋而沒讀到的計入傳輸遺失；送出端從不等待接收端，停滯或崩潰的接收端不會阻塞送出端。不同的地方：

- 只限同一台機器。框架不會自動改用 DDS：接收端找不到送出端的 ring 時，該輸入收不到資料並記錄原因。
- 使用 `prod` 時 `/_fw/<框>/...` 上沒有資料，無法以 `ros2 topic echo` 觀察；觀察資料一律使用 tap。
- 訊息直接寫進共享記憶體（`/dev/shm`），接收端也直接在那裡讀取，中間沒有複製。ring 用到多少才占用多少：接收端都跟得上時是兩、三筆訊息的大小；有接收端落後時，每個接收端最多約為深度的兩倍。沒有大小上限。`fw new` 產生的開發容器以 `--ipc=host` 執行，使用主機的 `/dev/shm`（通常為記憶體的一半）；自行以 `docker run` 啟動、沒有 `--ipc=host` 的容器只有 64 MB，傳影像等大訊息時要加上 `--ipc=host` 或 `--shm-size`，或把該連線寫成 `link: ros`。
- 同一次執行的所有框必須使用同一個 profile。不一致時，收到這條連線的 block 健康狀態為 error，訊息指出兩邊的 profile 不同。

## ROS topic

與圖外的 ROS 節點交換資料要經過 ROS 邊界 block。邊界 block 只宣告埠與型別，不需要處理函式；topic 的名稱寫在圖上：

**`algorithms/io/nav_ros.cpp`**（節錄）

```cpp
FW_REGISTER_ROS_OUTPUT(nav_ros_out,
    INPUTS(("pose", geometry_msgs::msg::PoseWithCovarianceStamped, trigger),
           ("status", ekf_nav::msg::EkfStatus, trigger),
           ("map", nav_msgs::msg::OccupancyGrid, trigger),
           ("cmd", geometry_msgs::msg::Twist, trigger)));
```

```yaml
ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
```

訂閱外部 topic 則使用 `FW_REGISTER_ROS_INPUT(name, OUTPUTS((埠, 型別)))`。圖上的種類鍵是 `ros:`。`topics:` 中每個埠可以只寫 topic 名稱，或寫成帶有選項的 map：

```yaml
sub: { ros: scan_in, topics: { scan: { topic: /scan, qos: { reliability: best_effort, depth: 5 }, stamp: header_or_receive } } }
```

`stamp` 決定信封上的時間戳記與 `header.stamp` 之間如何轉換：

| 方向 | 值 | 行為 |
|---|---|---|
| 輸入 | `header` | 取 `header.stamp`；為 0 時丟棄該筆並回報 degraded。含 header 的型別的預設值 |
| 輸入 | `header_or_receive` | 取 `header.stamp`；為 0 時改用接收時間 |
| 輸入 | `receive` | 取接收時間。不含 header 的型別只能使用它 |
| 輸出 | `envelope` | 把信封的時間戳記寫入 `header.stamp`。含 header 的型別的預設值 |
| 輸出 | `message` | 保留處理函式寫入的 `header.stamp` |

輸入的 `header.stamp` 為 0 時，框架不會自行改用接收時間，因為這等同於替使用者決定混用兩種時鐘。遇到這種來源時，明確設定 `stamp: header_or_receive`。

`qos` 沒有寫時是 reliable、volatile、深度 10。在 fw editor 中選取這個 block，詳情面板的每個 topic 下面就是這些選項：`stamp`、`reliability`、`depth`、`durability`。選了就寫進圖檔，選回預設值則拿掉。

資料只在 activate 與 deactivate 之間流動，在這之外送達的 ROS 輸入會被拒收。`qos` 為 `durability: transient_local` 的輸入（例如 `tf_in` 的 `/tf_static`），發布者保留的最後幾筆只會在與該發布者初次配對時收到一次。因此它與跨框的 `latest` 輸入一樣，在框 activate 時才訂閱、deactivate 時取消。這樣每次 activate 都會收到這幾筆，即使框 configure 之後過了一段時間才 activate 也一樣。

### 接收的執行緒

每個框有兩條 ROS 的執行緒：一條處理生命週期與參數服務，另一條接收跨框輸入、ROS 輸入與 service。接收的執行緒只取出訊息的位元組，反序列化與投遞在框的 worker 上進行：同一個輸入的訊息依到達順序處理，不同輸入可以同時在不同的 worker 上處理，所以一張大影像不會延誤其他 topic。反序列化因此占用 `workers`；接有大型輸入的框，設定 `workers` 時須計入此負載。例外是 16 KB 以下、型別沒有 `TypeAdapter` 的訊息：反序列化比叫醒一個 worker 還快，由接收的執行緒直接投遞，順序不變。等待 worker 的訊息最多保留該輸入的 QoS 深度，超過時捨棄最舊的一筆，計入統計的 `dropped`，輸入結束時也列在遺失的警示中。`stamp: receive` 的接收時間是訊息到達時的時間，不含等待 worker 的時間。

### RMW

fw 使用 Cyclone DDS（`rmw_cyclonedds_cpp`），而不是 ROS 2 Humble 自己預設的 Fast DDS。Humble 的 Fast DDS（2.6）在多個行程同一刻結束時（例如 job 結束時的各個 box）可能讓行程崩潰；這個 bug 在新版的 Fast DDS 已經修正，2.6 不會修（[eProsima/Fast-DDS#3303](https://github.com/eProsima/Fast-DDS/issues/3303)）。`.deb` 會一起安裝 Cyclone DDS；shell 還沒選定 RMW 時，`/opt/fw/setup.bash` 會設定 `RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`；fw 的基底映像則對容器裡的每個行程都設定它。

- 與 fw 交換資料的外部 ROS 節點要用同一個 RMW：`apt install ros-humble-rmw-cyclonedds-cpp`，並 `export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`。不同 RMW 的節點多半也找得到彼此，但 ROS 不保證。
- 要繼續用 Fast DDS，在 `setup.bash` 之前設定 `RMW_IMPLEMENTATION=rmw_fastrtps_cpp`（開發容器裡寫在 `devcontainer.json` 的 `containerEnv`）。fw 會保留它，`fw doctor` 會提醒這個崩潰。
- `ROS_DOMAIN_ID` 請用 0 到 101。超過 101 時，該網域的 port 落在 Linux 的暫用 port 範圍，可能先被別的 socket 拿走，節點偶爾會啟動失敗（`failed to create domain`）。`fw doctor` 與 `fw launch` 會警告。
- fw sim 的世界用同一個 RMW：它的設定 `fwSim.rmw` 預設是 `rmw_cyclonedds_cpp`。

## ROS service 與 TF

| 巨集 | 方向 | 圖上的連線 |
|---|---|---|
| `FW_REGISTER_ROS_SERVICE_IN(name, Srv [, &on_error])` | 外部的請求進入圖內，交給某個 `SERVES` | `reset.call -> ekf.reset` |
| `FW_REGISTER_ROS_SERVICE_OUT(name, Srv)` | 圖內的 `CALLS` 轉給外部的 service | `caller.x -> out.serve` |

```cpp
#include "fw/ros/service.hpp"

void reset_failed(fw::CallStatus, const std::string& error, std_srvs::srv::Trigger::Response& r) {
    r.success = false;
    r.message = error;
}
FW_REGISTER_ROS_SERVICE_IN(nav_reset_in, std_srvs::srv::Trigger, &reset_failed);
```

```yaml
reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
```

ROS service 沒有回報錯誤的通道，所以 `ROS_SERVICE_IN` 可以附帶一個函式，在圖內的呼叫未以 `ok` 結束時填寫回應；沒有這個函式時外部的呼叫者收不到回應，`fw check` 會警告。`service:` 的 `timeout` 對 `ROS_SERVICE_IN` 是必填的；`max_inflight` 是同時等待回應的外部呼叫的上限，預設 1，超過的以 `busy` 結束。`ROS_SERVICE_OUT` 的這兩項屬於呼叫者的 `CALLS`，不寫在這裡。

TF 的發布使用 `FW_REGISTER_TF_OUTPUT`，輸入為 `geometry_msgs::msg::TransformStamped`、`tf2_msgs::msg::TFMessage`，或以它們為 `.msg` 形式的型別，例如 `fw::TransformStamped`。圖上寫 `topics: { 埠: { static: true } }` 時發布到 `/tf_static`；在 fw editor 的詳情面板選 `/tf` 或 `/tf_static`。

```cpp
#include "fw/ros/tf.hpp"
FW_REGISTER_TF_OUTPUT(nav_tf, INPUTS(("base", geometry_msgs::msg::TransformStamped, trigger)));
```

讀取 TF 則使用內建的 `tf_in`（ROS 邊界，輸出 `tf` 與 `tf_static`）與 `tf_buffer`（algorithm，輸出型別為 `fw::TfBuffer` 的 `buffer`）。需要查詢座標轉換的 block 以 `latest` 埠接收 buffer，再呼叫 `tf.lookup("map", "base_link", time)`；回傳值在失敗時帶有 `error`。該檔案要 `#include "fw/ros/tf.hpp"`，套件要連結 `fw::tf`：`fw_add_blocks(LIBRARIES fw::tf)`。埠的型別選 `fw/TfBuffer` 時，編輯器與 `fw scaffold` 會自動加上這兩項。

## topic 與 service 的名稱

`ros2 topic list` 與 `ros2 service list` 只列出你要的：ROS 邊界與勾了 **publish** 的 tap，再加上 ROS 自己的。fw 自己的名稱都有一段以 `_` 開頭，ROS 2 把這種名稱當作隱藏的：

| 名稱 | 是什麼 | 預設列出 |
|---|---|---|
| ROS 邊界的 topic 與 service、`/fw/tap/...` | 你在圖上寫的 | 是 |
| `/diagnostics`、`/clock`、`/tf`、`/tf_static` | ROS 慣用的名稱，其他工具會找它們 | 是 |
| `/rosout`、`/parameter_events` | 每個 ROS 2 節點都有 | 是 |
| `/<框>/change_state`、`get_state`、`get_available_transitions` | `ros2 lifecycle` 需要它們 | 是 |
| `/_fw/<框>/<block>/<埠>`、`/_fw/<框>/flow` | 跨框的連線 | 否 |
| `/<框>/_fw/...` | 其餘的 lifecycle 介面 | 否 |

除錯時要看全部，加上 `--include-hidden-topics` 或 `--include-hidden-services`：

```bash
ros2 topic list --include-hidden-topics
```

框沒有 ROS 參數的 service：fw 的參數在 `config://`，以 `fw params` 修改（[參數](params.md)）。

## 優先權與崩潰處理

框的 `priority` 設定其行程的排程優先權，`nice`（-20 至 19）與 `realtime`（1 至 99）擇一：

```yaml
priority: { nice: 10 }
priority: { realtime: 50, cpus: [2, 3], lock_memory: true }
```

`realtime` 是軟即時，不提供硬即時的保證。權限不足時為載入錯誤；容器需要 `--cap-add=SYS_NICE --ulimit rtprio=99`，`fw new` 產生的開發容器已經包含。

`on_crash` 決定框崩潰之後的處置：

| 鍵 | 意義 |
|---|---|
| `on_crash: report` | 預設。只回報，不重啟 |
| `on_crash: restart` | 重啟該框，其他框不受影響 |
| `restart_backoff` | 重啟前等待的時間；`restart` 時必填 |
| `max_restarts`、`restart_window` | 時間視窗內重啟次數的上限，超過即放棄。預設不設上限 |

在 fw editor 中點框的外框：詳情面板有 `on_crash` 與這些鍵，**Priority** 下有 `nice`、`realtime`、`cpus` 與 `lock_memory`。

`ekf_nav` 的 `mission` 框設定為自動重啟。專案附有一個故障注入用的 block `Chaos`，把 `config/chaos.yaml` 的 `crash_after_s` 設為正值（例如 20），`mission` 框即會在啟動若干秒後呼叫 `abort()`。此時 `fw launch` 印出框崩潰與重啟的訊息，兩秒後 `mission` 回到執行狀態，其他三個框持續運作。有框崩潰過的那次執行，`fw launch` 最後的結束碼為 5。

崩潰的紀錄（最近 50 筆）存於 `/tmp/fw-$(id -u)/crashes.jsonl`；設有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`。
