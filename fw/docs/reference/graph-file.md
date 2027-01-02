[fw 教學](../README.md) › 參考

# 圖檔

不認得的鍵一律是錯誤。時間必須帶有單位（`ns`、`us`、`ms`、`s`、`m`、`h`），只寫數字是錯誤。

在畫布上修改時，編輯器只改動那次修改涉及的行，其餘的文字、對齊與註解保持原樣。一個項目（block、資源、群組等）擁有它行上的註解，以及緊接在它上方的註解行（中間沒有空行、縮排不比它少）：移到別的框或抽成子圖時，這些註解跟著它走；刪除它時一起刪除。與它隔著空行的註解不屬於任何項目，留在原處。連線與 tap 只擁有自己行上的註解：上方的註解行常是好幾條的標題，所以留在原處。

**最外層**

| 鍵 | 必填 | 意義 |
|---|---|---|
| `version` | 是 | 固定為 `1` |
| `ros_distro` | 是 | `humble` |
| `boxes` | 是 | 至少一個框 |
| `edges` | | 連線 |
| `taps` | | [tap](../concepts/recording.md#tap) |
| `mode` | | `service`（預設，常駐）或 `job`（資料結束即結束） |
| `use_sim_time` | | 使用模擬時間；使用 mcap driver 時必須開啟 |
| `cores` | | 目標機器的核心數，用於執行緒預算的檢查；未設定時取本機 |
| `robots` | | 圖的機器人，兩個 target 共用：`{ 名稱: { kind, path, instance } }`。`kind`（機器人 `robot.yaml` 的 `name:`）必填；`path` 是它的資料夾或 `robot.yaml`，相對於圖檔；`instance` 是 sim target 下世界的實例。名稱、`kind` 與 `instance` 只能用 `a-z`、`0-9` 與 `_`。目前一張圖只有一台（[模擬](../concepts/sim.md#機器人與世界)） |
| `sim` | | 模擬世界的設定：`{ mode, step_timeout }`（[模擬](../concepts/sim.md#機器人與世界)）。圖有 `sim:`，或有 block 綁定到世界時，才有 sim target。舊的 `robot` 與 `instance` 鍵是錯誤：機器人寫在 `robots:` |
| `groups` | | 控制迴圈的 group：`{ 名稱: { period, blocks, jitter_warn, rt_priority, cpu } }`；`period`、`blocks` 必填，`jitter_warn` 預設 10%（[控制迴圈](../concepts/control-loop.md#group)） |

**框（`boxes.<名稱>`）**。名稱限英數字與底線、以字母開頭，不可為 `tap`。

| 鍵 | 預設 | 意義 |
|---|---|---|
| `blocks` | | block 實例與子圖實例；名稱在整張圖中唯一 |
| `resources` | | 共享資源 |
| `workers` | 2 | 執行處理函式的執行緒數；跨框與 ROS 輸入的反序列化也在這些執行緒上（[接收的執行緒](../concepts/boxes-ros.md#接收的執行緒)） |
| `stop_timeout` | 5s | 停止時等待的上限，超過時結束碼為 3（[停止](../concepts/health.md#停止)） |
| `eos_timeout` | 5s | 跨框的資料結束後，等待最後一筆的上限（[離線評估與 job 模式](../concepts/recording.md#離線評估與-job-模式)） |
| `connect_timeout` | 30s | job 模式下等待其他框連上的上限（同上） |
| `stats_window` | 1s | 統計視窗（[執行時的統計](../concepts/tools-agent.md#執行時的統計)） |
| `detection_min_samples` | 20 | 等待時間偵測所需的最少樣本數 |
| `tap_record` | `false` | 是否寫錄製檔 |
| `tap_queue` | 256 | tap 佇列的深度 |
| `on_crash`、`restart_backoff`、`max_restarts`、`restart_window` | `report` | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |
| `priority` | | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |

**block 實例（`blocks.<名稱>`）**。種類鍵 `algorithm`、`driver`、`device`、`ros`、`tree` 擇一，須與註冊的方式相符；有 `targets: [sim]` 與 `sim:` 的 block 可以不寫（[模擬](../concepts/sim.md#把-block-綁到世界)）。

| 鍵 | 適用 | 意義 |
|---|---|---|
| `threads` | algorithm | 覆寫 `THREADS` |
| `queue` | `trigger`、`sync` 埠 | `{ 埠: 深度 }` 或 `{ 埠: { depth: n, policy: drop_oldest } }`；只寫深度時策略不變（[佇列](../concepts/algorithm-function.md#佇列)） |
| `max_wait` | 輸入埠 | `{ 埠: 50ms }` 或 `{ 埠: unbounded }` |
| `input_timeout` | `trigger`、`sync` 埠 | `{ 埠: 2s }`；超過此時間沒有資料時轉為 degraded，資料恢復後回到 ok（[input_timeout](../concepts/health.md#input_timeout)） |
| `on_error` | | 見下與 [on_error](../concepts/health.md#on_error進入-error-之後) |
| `watchdog` | 致動者的命令埠 | `{ 埠: 100ms }`；取代註冊的 `WATCHDOG`，`0` 關閉（[Watchdog](../concepts/device.md#watchdog)） |
| `actuate` | device | `true`：重播（圖上有 mcap driver）或 `mode: job` 時仍開啟並驅動（[重播與 job](../concepts/device.md#重播與-job)） |
| `period` | group 外會讀的 device | 讀取的週期，取代註冊的 `PERIOD`（[Device](../concepts/device.md#device)） |
| `sim` | device、driver | `{ 埠: 資源 }`：sim target 下這個 block 換成 bridge，每個埠綁到機器人的一個資源；每個輸出與寫入輸入都必須綁定（[模擬](../concepts/sim.md#把-block-綁到世界)） |
| `targets` | | `[real]` 或 `[sim]`：block 只存在於該 target；另一個 target 下它和它的連線都會拿掉 |
| `hardware` | 有 `FW_HARDWARE` 輸入的 block | `{ 欄位: 項目 }`：結構的欄位取機器人 `robot.yaml` 的哪一個 `hardware:` 項目；沒寫的欄位取同名的項目（[機器人的硬體參數](../concepts/sim.md#機器人的硬體參數)） |
| `robot` | 有 `sim` 或 `hardware` 的 block | block 的 `sim:` 與 `hardware:` 屬於哪台機器人（`robots:` 的名稱），為之後的多台機器人預留；目前一張圖只有一台，不必寫。寫了的話必須是 `robots:` 裡的名稱，否則是錯誤 |
| `restart_backoff`、`max_restarts`、`restart_window` | `on_error: restart` | 意義同框的設定；`restart_backoff` 必填 |
| `topics` | ROS 邊界、mcap driver | [ROS topic](../concepts/boxes-ros.md#ros-topic)、[重播](../concepts/recording.md#重播) |
| `service` | ROS service | [ROS service 與 TF](../concepts/boxes-ros.md#ros-service-與-tf) |
| `file` | mcap driver | `bags://x.mcap` 或清單 |
| `init`、`op` | 內建 block | [內建 block](../concepts/builtin-blocks.md) |

behavior block（`tree:`）不可寫 `queue` 與 `max_wait`，佇列寫在樹檔中。

**子圖實例（`blocks.<實例名稱>: { subgraph: <檔案> }`）**。子圖（`*.subgraph.yaml`）是一個框內可重複使用的一組 block。鍵為實例名稱，在整張圖中唯一；`subgraph:` 為子圖的檔案，即其識別碼，因此同一個檔案可在同一個框或不同框中放置多次。檔案以相對於專案 `graphs/` 的路徑（亦可相對於放置它的子圖）或 `pkg://<套件>/<相對路徑>.subgraph.yaml`（已安裝套件的 `share/<套件>/subgraphs/`）指定。來自已安裝套件的子圖中，行為 block 以相對於 `graphs/` 寫的 `tree:` 是該套件自己的樹（`trees/nav.tree.yaml` 讀為 `pkg://<套件>/nav.tree.yaml`，位於 `share/<套件>/trees/`），因此子圖從任何專案放置都相同。

```yaml
boxes:
  drive:
    blocks:
      left_ctrl:  { subgraph: subgraphs/drive_loop.subgraph.yaml }
      right_ctrl: { subgraph: pkg://ekf_nav/drive_loop.subgraph.yaml }
edges:
  - mission.left_cmd -> left_ctrl.target     # 接到實例的輸入接腳
  - left_ctrl.speeds -> telemetry.left       # 由實例的輸出接腳接出
  - shared_map -> left_ctrl.grid             # 框的資源接到資源接腳
```

子圖檔的最外層可寫 `version`（必填，固定為 `1`）、`description`、`blocks`（必填）、`resources`、`groups`、`edges` 與 `ports`。子圖在其實例所在的框內執行，不驅動自己的機器人，因此 `boxes`、`robots`、`sim`、`mode`、`cores`、`use_sim_time`、`ros_distro` 與 `taps` 皆為錯誤；內部 block 與巢狀實例亦不可寫 `hardware`、`sim`、`robot`，這些由母圖寫在實例上。子圖也不可放 ROS 邊界 block（`ros:`），因為它的 topic 與 service 名稱屬於整張圖，每個實例都會用到同一組名稱；也不可寫 `robot://` 的連線。兩者都經由接腳交給母圖：母圖放置 ROS 邊界 block 並連到實例的接腳，並以 `robot://<機器人>/hardware -> <實例>.<接腳>` 接入硬體參數。`ports` 宣告母圖可連接的接腳，型別由內部的埠決定：

```yaml
ports:
  inputs:    { target: { to: speed.target }, cfg: { to: [wheels.params, speed.params] } }   # 可扇出至多個內部埠
  outputs:   { speeds: { from: wheels.speeds } }
  resources: { grid: { to: [match.grid, paint.grid] } }    # 接收母圖框內的共享資源
  calls:     { plan: { from: planner.plan } }              # 子圖發出的呼叫：<實例>.plan -> 提供者.svc
  serves:    { pose: { to: loc.pose } }                    # 子圖提供的 service：呼叫者.ask -> <實例>.pose
  sim:       { wheel_speeds: { bind: wheels.speeds } }     # 由母圖綁定到模擬世界的 device / driver 埠
```

母圖在實例上寫 `hardware` 與 `sim`：

```yaml
left_ctrl:
  subgraph: subgraphs/drive_loop.subgraph.yaml
  hardware: { max_speed: left_max_wheel }    # FW_HARDWARE 欄位 -> robot.yaml 的 hardware 項目
  sim: { wheel_speeds: left_joints }         # ports.sim 的名稱 -> 世界的資源
```

`hardware` 套用到經由此實例被 `robot://<機器人>/hardware` 連到的每個內部 block（與 block 的 `hardware` 意義相同），因此必須有一條 `robot://<機器人>/hardware -> <實例>.<接腳>` 的連線；`sim` 依 `ports.sim` 綁定內部的埠，規則與 block 的 `sim` 相同。

載入時子圖即展開為一般的圖：實例 `i` 的內部 block `b` 成為框內的 block `i__b`（巢狀時為 `i__j__b`），group 與私有資源同樣加上前綴；連到 `i.<接腳>` 的連線改為連到該接腳所指的內部埠。因此所有檢查、排程與執行皆與手寫的同一張圖相同。子圖內的名稱不可含 `__`；展開後的名稱若與圖中既有的名稱相同則為錯誤。母圖的 `groups` 不可列出實例（迴圈寫在子圖自己的 `groups`）；`taps` 可以 `output: <實例>.<輸出接腳>` 指定實例的輸出接腳，或以 `output: <實例>/<block>.<埠>`、`trace: <實例>/<block>`、`key: <實例>/<block>/<key>` 指定子圖內部的 block（巢狀時為 `<實例>/<實例>/<block>`）。`fw check --json` 的 `subgraphs` 列出每個實例與其接腳，並在 `trees` 列出它自己的行為樹 block 與各自執行的樹檔（`{"slam__tracking": "pkg://orb_slam3_fw/tracking/tracking.tree.yaml"}`），關於內部 block 的診斷附有 `instance_path`；錯誤碼見 [指令](commands.md)（`fw explain`）。子圖檔的內容也計入 `fw launch` 產生的 launch 檔所記錄的圖的 sha256。

**子圖的 probe**。子圖可以提供有名字的 tap 組合，讓放置它的人不必了解內部就能打開：`probes: { <名稱>: [<block>.<port>, <block>, ...] }`，每一項是內部的輸出，沒有點時是行為樹 block 的 trace，且都必須是子圖裡的 block。母圖在 `taps:` 以 `{ probe: <實例>/<名稱>, record: true, publish: false }` 打開（巢狀時為 `<實例>/<實例>/<名稱>`），以這些開關 tap 每一項；母圖另外寫了同一個輸出或 trace 的 tap 時，兩者的開關合併。已安裝套件的子圖檔是唯讀的，用法相同：tap 寫在放置它的圖裡。`fw check --json` 在 `subgraphs[].probes` 列出每個實例的 probe；不存在的 probe、或某一項指向子圖沒有的東西，都是錯誤（錯誤碼 `subgraph_probe`）。

**子圖裡的 URI**。子圖裡連線寫的 URI 依實例與子圖的來源解析：

- `out://`、`state://`、`data://` 是實例自己的：實例 `i` 的 `out://traj.mcap` 寫到 `out/i/traj.mcap`（巢狀時為 `out/i/j/traj.mcap`），`state://`、`data://` 同理，因此同一個子圖放兩個實例時不會寫到同一個檔案。讀取的 `data://` 先找實例自己的檔案，再找共用的 `data/<路徑>`；子圖私有資源的 `store:` 與 `plugin:`（`data://`）在第一次使用時由共用的檔案複製一份到實例的路徑。
- 以 `pkg://P/…` 放置、且 P 不是放置它的專案本身的子圖（已安裝的子圖）讀自己套件的檔案：`config://` 只讀 P 安裝的 `share/P/config/`（唯讀的預設，放置它的專案中同名的檔案不會被讀到；要改其中的值，見下方的 config 接腳）；其他前綴（例如 plugin 讀的 `orb_vocabulary://`）先找放置它的圖的執行期資料夾，再找 `share/P/`；寫入一律在放置它的圖的執行期資料夾。
- 這些 URI 各自是一個 plugin 實例，名稱為 `<實例>:<URI>`（例如 `slam:out://traj.mcap`，巢狀時實例以 `__` 相連），已安裝的子圖中不屬於實例的檔案為 `<套件>:<URI>`（例如 `orb_slam3_fw:orb_vocabulary://ORBvoc.bin`，同一個套件的實例共用）；統計、健康狀態與診斷都用這個名稱。專案內子圖的 `config://` 與其他檔案仍與母圖共用同一個 plugin 實例。

**實例的 config 接腳**。每個最外層的子圖實例都有一個內建的接腳 `config`（因此子圖的 `ports` 不可宣告名為 `config` 的接腳），接受一個 config 覆寫檔：`config://<檔案>[#/<路徑>] -> <實例>.config`。覆寫檔位於放置它的專案的 `config/`，與其他 `config://` 一樣在執行期資料夾中讀寫。它的最外層鍵是子圖讀取的 config 檔，寫法與子圖中相同（`cam.yaml`；巢狀實例 `d` 讀的 `drive.yaml` 寫作 `d/drive.yaml`），每個鍵下只寫與預設不同的值：

```yaml
# config/slam.yaml：連線 config://slam.yaml -> slam.config
orb_extractor.yaml:
  nfeatures: 1000     # 只改這個值；其餘沿用預設
```

覆寫依序合併於預設之上：mapping 逐鍵合併，list 與純量整個取代，未寫的鍵保留預設。預設是子圖讀到的檔案：已安裝的子圖為 `share/P/config/`，專案內的子圖為專案的 `config/`。以 `#/<路徑>` 指定檔案中的一部分，即可讓多個實例共用一個覆寫檔（例如 `config://robots.yaml#/left -> left.config`）。連接了覆寫檔的實例，其讀取的每個 config 檔都是實例自己的 plugin 實例 `<實例>:config://<檔案>`，各實例看到的值互不相同；執行中修改覆寫檔與修改 config 檔一樣會重新載入，`fw params set <實例>:'config://<檔案>#/<鍵>' <值>` 的修改寫入覆寫檔（見 [參數](../concepts/params.md#執行中調整參數)）。

下列情況為錯誤，參數的錯誤附有覆寫檔中的行號：巢狀實例的 `config` 接腳、來源不是 `config://`、同一個實例連接兩次、或連接已宣告的接腳（錯誤碼 `subgraph_port`）；同一個 URI 也連到其他地方、檔案不存在或缺少指定的路徑、覆寫不是 mapping、或最外層鍵不是子圖讀取的檔案（錯誤碼 `subgraph_config`）。未連接覆寫檔時，已安裝子圖的 config 為唯讀：其中的 block 提出的參數修改無法提交，`fw check` 會提出警告。`fw check --json` 的 `subgraphs[].config` 列出覆寫檔與實例讀取的每個 config 檔（見 [指令](commands.md)）。

`on_error` 指定 block 進入 **error** 狀態時的處置。處理函式拋出例外只算 degraded；下列情況才是 error：呼叫 `ctx.report(fw::Health::error, ...)`、driver 未呼叫 `ctx.eos()` 即返回或拋出例外、`ON_DEACTIVATE` 或 `ON_CLEANUP` 拋出例外。

| 值 | 行為 |
|---|---|
| `report` | 預設。只回報 |
| `stop_box` | 停止整個框；job 模式下以非零的結束碼結束 |
| `restart` | 重建該 block（driver 重新執行其函式）。佇列與 `latest` 的值保留，成員變數重新開始 |

ROS 邊界 block 與宣告了 `RESTART_PROCESS` 的 block 不可設定 `restart`。

`input_timeout` 用於監看應該持續到達的輸入。`ekf_nav` 的現場圖為 EKF 的 GPS 輸入設定了 2 秒；假的 GPS 每兩分鐘中斷 3 秒，中斷時與恢復後分別記錄：

```text
[WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[INFO] [est]: block 'ekf' reports ok (input)
```

**資源（`boxes.<名稱>.resources.<名稱>`）**

| 鍵 | 意義 |
|---|---|
| `type` | 型別 ID；一般資源必填 |
| `policy` | `writer_pref`（預設）或 `versioned` |
| `max_retained_tiles` | 限 `versioned`（[versioned 與 copy-on-write 型別](../concepts/resources.md#versioned-與-copy-on-write-型別)） |
| `store` | `data://` 路徑（[存檔與載入](../concepts/resources.md#存檔與載入)） |
| `plugin` | `data://` 路徑；有此鍵即為 `fw::File`（[fw::File](../concepts/resources.md#fwfile)） |
| `create_if_missing`、`backup_on_open`、`keep` | [存檔與載入](../concepts/resources.md#存檔與載入)、[fw::File](../concepts/resources.md#fwfile) |
| `after_crash`、`copy_on_open`、`validate` | 限 `fw::File` |

**連線（`edges`）**

```yaml
edges:
  - a.out -> b.in                       # 一般連線
  - a.out -> [b.in, c.in]               # 一個輸出接多個輸入
  - config://x.yaml -> b.params         # 參數
  - config://x.yaml#/part -> b.params   # 檔案的一部分
  - robot://rover/hardware -> b.hw      # 機器人的硬體參數：唯讀，只接 FW_HARDWARE 的埠
  - vocab://w.txt -> b.words            # plugin 的輸出
  - map://s.bin:snapshot -> b.map       # 多輸出的 plugin
  - a.out -> out://x.mcap               # 寫入檔案
  - a.proposal -> config://x.yaml       # 參數提案
  - grid -> [a.grid, b.grid]            # 資源
  - grid.version -> c.v                 # 資源的版本事件
  - ask.add -> add.add                  # 呼叫：呼叫者 -> 提供者
  - config://w.yaml -> maps://s/:params # plugin 的參數
  - { from: a.out, to: b.in, qos: { reliability: reliable, depth: 10 } }   # 跨框的 QoS
  - { from: a.out, to: b.in, link: shm }                                   # 跨框的傳輸：shm 或 ros
  - { from: a.out, to: out://x.mcap, queue: 4096 }                         # 寫入的佇列
```
