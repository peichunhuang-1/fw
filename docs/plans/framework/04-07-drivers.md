# 4.7 drivers

> fw 框架計畫 · [目錄](README.md)

- 放置於 `$project_root/drivers/<name>/`，資料夾名稱即 driver 名稱
- 以 `FW_REGISTER_DRIVER` 宣告輸出埠與參數；driver 只有輸出埠，不接其他 block 的輸入
- **參數**：只能綁定 filesystem plugin 的資料來源（`config://`、`calib://` 等），於 configure 時交給 `run(ctx, params)`；需熱更新時以 `ctx.params()` 取最新值
- **主動式**：框架為每個 driver 配置獨立執行緒，driver 自行跑迴圈並呼叫 `emit()`：

  ```cpp
  void run(fw::DriverContext& ctx, const CamParams& p) {
      while (ctx.ok()) {          // deactivate / shutdown 時轉為 false
          auto frame = cam.read();
          ctx.emit("image", std::move(frame), stamp);
      }
  }
  ```

  阻塞式讀取需能於 deactivate 時返回（設定逾時或由 `ctx` 提供的停止通知中斷）
- **結束**：資料有限的 driver（如讀檔）呼叫 `ctx.eos()` 後返回 `run()`，視為正常結束；未呼叫 `ctx.eos()` 即返回或拋出例外，視為錯誤，依 `on_error` 處理（§5）
- **時間戳記來源**：
  - fw tap 錄製的 channel（channel metadata 標示）：`publish_time` 即信封時間戳記，直接使用；`header` 為原內容，可能刻意與信封不同，不採用
  - 其他 bag：有 `header.stamp` 時使用之；否則使用訊息的 `publish_time`（`ros2 bag record` 錄的 bag 其值等於記錄時間），`publish_time` 為 0 時使用 bag 記錄時間
  - fw 信封型別的 channel（以 `ros2 bag record` 錄下的 `/fw/...` topic）：自動解開，以內容型別送出，信封時間戳記取自信封
  - ROS 輸入：見 §4.3「時間戳記」的 ROS 邊界
- **既有 ROS 2 節點的資料**：比照 mcap driver 提供固定埠模板，各埠對應的 topic 名稱在圖描述檔綁定（block 實例的 `topics`；§4.8「接到哪裡」的分界）：

  ```cpp
  FW_REGISTER_ROS_INPUT(velodyne_in, OUTPUTS(("points", PointCloud2)));
  ```
  - **邊界 block**：ROS 輸入 / 輸出、`tf_in` / `tf_out`、`ros_service_in` / `out` 在圖上與一般 block 相同（有埠、屬於某個行程框），但沒有處理函式；核心只把它們的埠列為端點，由 ROS 層建立 subscription / publisher / service，核心仍不依賴 ROS
  - 埠型別須有 `.msg` 形式（含 TypeAdapter 型別），編譯期檢查；接收時 executor callback 只取出序列化的位元組，反序列化在框的 worker 上依序進行後送入（同跨框接收，§8「ROS 邊界的執行緒」），信封時間戳記依埠的 `stamp` 設定（§4.3「時間戳記」）
  - 逐埠設定：topic、`stamp`、QoS（預設 reliable / volatile / depth 10，即 rclcpp 預設，可覆寫 reliability、depth、durability）
  - 與外部 publisher 的 QoS 不相容時（如對方是 best_effort 的感測器 driver），以 rclcpp 的 incompatible QoS 事件警示、計入統計並回報 degraded，否則「收不到資料」看不出原因
  - 統計：received、zero_stamp、malformed、not_active、qos_incompatible
- **TF 輸入**：拆成兩個 block，重播時以 mcap driver 的 TFMessage 埠取代 `tf_in`（埠一致可互相替換）
  - `tf_in`：ROS 輸入，輸出 `tf`、`tf_static`（`tf2_msgs/TFMessage`），QoS 同 tf2_ros 的 listener
  - `tf_buffer`：一般演算法 block，輸入 `tf`、`tf_static`，輸出行程內型別 `fw::TfBuffer`，演算法以 `latest` 讀取；行程內型別不可跨框，因此每個用到它的行程框各一份
  - `fw::TfBuffer` 為不可變的值：每條 parent→child 邊的歷史切成小塊，更新時只複製最後一塊（快照做法），讀取的 block 拿到該時刻一致的 TF 樹。不使用 `tf2::BufferCore`（可變、無法便宜複製）；`fw::TiledMap` 完成後維持現有實作（M4 S5 決定，改寫沒有好處）
  - 查詢 `lookup(target, source, time)` 語意比照 tf2：`time = 0` 為兩者共同的最新時間，線性內插與 slerp；失敗回傳原因（未知 frame、不相連、超出時間範圍）。參數 `cache` 預設 10 s（tf2 預設）
  - 每筆 TFMessage 更新一次，信封時間戳記取該筆中最新的 transform 時間；只有 static 時取接收當下的 ROS 時鐘
  - 用於接入只以 TF 發布的資料（如只發 odom→base_link TF 的底盤）；框架內的感測器外參仍以 `calib://` 為準
- **ROS service**：外部 service 經內建 block 接入呼叫連線（§4.3），圖內外使用同一套 API：
  - `ros_service_in`：提供 ROS service 伺服端，收到外部請求後**代為呼叫**圖內 `SERVES` 的 block，回應送回外部呼叫者（rclcpp 延遲回應，不卡住 executor）。永不送出 EOS（同 ROS 輸入）
    - 有一個 `CALLS` 埠 `call`；圖上的 `timeout` **必須設定**（ROS 端沒有可沿用的預設，不替使用者猜），`max_inflight` 預設同一般 `CALLS`；沿呼叫鏈的逾時檢查涵蓋它
    - 請求的信封時間戳記為接收當下的 ROS 時鐘
    - 外部 ROS service 沒有錯誤通道，非 ok 的結果（failed / timeout / unavailable / busy / abandoned，含行程框未啟用、deactivate 中）：註冊時有提供 `on_error(CallStatus, const std::string&, Srv::Response&)` 則由它填好回應後送出（如 `std_srvs/Trigger`、`ResponseStatus` 的 `success` 欄位）；未提供則**不回應**，計入 `unanswered`，載入時警示一次。不回預設建構的 Response（對呼叫者看似成功）
    - deactivate 開始後新到的請求依上一條處理；已在處理中的請求隨排空完成並正常回應
  - `ros_service_out`：本身是 `SERVES` 的 block（埠 `serve`），以 `async_send_request` 把呼叫轉為非同步的外部 ROS 呼叫
    - 外部 service 未就緒時立即回 `unavailable` 並回報 degraded，連上後恢復 ok
    - 不經 `Responder`：呼叫送到 `ros_service_out` 時由核心直接交給 ROS 層，外部回應或逾時時直接結束該呼叫；外部 service 持有呼叫期間與提供者取走請求相同，計入靜止判定
    - 呼叫者先逾時：晚到的回應依既有規則計入 late，並以 `remove_pending_request` 清除 client 端的待處理項
  - 比照 ROS 輸入模板：service 型別在註冊時固定（埠型別須在編譯期確定才能做型別檢查），service 名稱在圖描述檔綁定（block 實例的 `service`）：

    ```cpp
    FW_REGISTER_ROS_SERVICE_IN(initialize_in, autoware_adapi_v1_msgs::srv::InitializeLocalization, &fill_error);
    FW_REGISTER_ROS_SERVICE_OUT(global_loc_out, hdl_global_localization::srv::QueryGlobalLocalization);
    ```
  - 兩者的埠與圖內 block 一致，可互相替換（例如重播時以自寫的模擬 block 取代 `ros_service_out`）；`ros_service_in` 也可直接接 `ros_service_out`（代理外部 service）
  - service 型別相關的操作（建立 server / client、送出、`on_error`）在 block 的 `.so` 中產生，經描述子以不透明指標提供，核心不依賴 ROS
  - 統計：`requests`、`unanswered`（`ros_service_in`）、`unavailable`（`ros_service_out`）；呼叫本身照常計入 `CALLS` 統計
  - 行程框的啟用 / 停用仍走 Lifecycle 標準 service（§4.11），不經此機制
- mcap 讀取器視為一種 driver，底層直接使用 mcap 函式庫（`mcap_vendor`，與 tap 錄製相同；Humble 的 rosbag2 讀取介面不提供 `publish_time` 與 channel metadata，重播 fw tap 需要兩者），只支援 `.mcap`（`.db3` 以 `ros2 bag convert` 轉換）。框架提供**固定埠模板**，使用者只宣告埠，埠本身在編譯期固定，不支援動態埠；讀哪個檔案（URI）與各埠對應的 topic 在圖描述檔綁定，播放行為（`rate`、`lossless`）是參數：

  ```cpp
  FW_REGISTER_MCAP_DRIVER(slam_bag,
      OUTPUTS(("left", fw::Image), ("right", fw::Image), ("imu", ImuSample)));
  ```
  ```yaml
  bag: { driver: slam_bag, file: bags://corridor.mcap,
         topics: { left: /cam/left, right: /cam/right, imu: /imu } }
  # 播放參數（rate、lossless）與其他 driver 一樣以連線接到參數埠（M4）：
  #   edges: [ config://drivers/slam_bag.yaml -> bag.params ]
  ```

  - **播放模式**：預設依 bag 記錄時間即時播放（`rate` 可調）。`lossless: true` 時，driver 等行程框內沒有待處理工作才送出下一筆，可在不丟資料的前提下以最快速度跑完（離線評估、job 模式）。保證範圍是可執行的資料；受阻的資料依佇列策略處理並計入統計（§4.3「資料的狀態」）。流量控制放在資料源頭而非佇列，driver 不在任何環上，不違反 R5
    - 「沒有待處理工作」即 §4.3 的閒置（靜止且 tap 佇列已清空，錄製因此不會在 `lossless` 下丟資料；重播速度受錄製速度限制）：受阻資料不計入（它等的可能正是下一筆輸入，計入的話 driver 會永遠等下去）；進行中的呼叫計入（含經 `ros_service_out` 的外部呼叫）
    - 實作約束：上游送出 latest 時，排程器先更新下游處理函式是否可執行，再把上游的工作標記為完成，避免 driver 在兩者之間誤判靜止
    - `lossless` 只保證該 driver 所在行程框不丟資料；下游若在其他行程框仍可能丟棄，job 圖建議使用單一行程框
      - 2026-11-13 補定：driver 開啟 `lossless` 時，若它有輸出跨框，執行期印一則警告（列出哪些輸出、哪個 topic，並建議放進同一框）。跨框背壓（接收框處理完才放行）是另一個案子。2026-11-13 決定：暫時只警告。跨框背壓（需要接收框回報進度的通道與在途上限，還要決定接收框沒起來時等多久）不做，修正成本太高；要不丟就把 driver 和它餵的 block 放在同一框
      - 2026-11-13 補：接收框在跨框輸入結束（EOS）時報告丟了幾筆，一條輸入只報一次，沒丟就不報。分三類列出：路上遺失（信封序號的缺口，以及 `eos_timeout` 內沒到的）、被拒收（框未啟用、型別不符、格式錯誤）、輸入佇列滿而丟棄（列出各 block.port 的筆數）。數字是最終值：輸入結束後不會再有資料，且輸入沒有 fan-in。`latest` 輸入只留最新一筆，不算丟失。發送端的啟動警告改為指向這則報告
    - `lossless` 強制使用模擬時間：真實時間下 `PERIOD` 會持續產生工作，行程框永遠不會靜止
    - 文件說明：`lossless` 重播時各 block 都跑完才送下一筆，執行時序與現場不同（現場會丟資料、會有處理延遲），適合驗證演算法結果，不適合評估即時效能
  - **送出順序**：多個 topic 依 **bag 記錄時間**（接收時間）排序送出，重現現場的到達順序與延遲（如 GNSS 晚到的量測）；送出的 `Msg<T>` 信封時間戳記仍依上方「時間戳記來源」規則
  - **每張圖只用一個 mcap driver**：資料分在多個檔案（如 LiDAR 與相機分開錄製）時，以 `file: [a.mcap, b.mcap]` 交給同一個 driver，依 bag 記錄時間合併送出
  - **必須使用模擬時間**：圖上有 mcap driver 卻未設 `use_sim_time: true` 為載入錯誤（時間戳記來自 bag，時鐘卻是系統時間時，資料年齡與依時間戳記的判斷都不成立，沒有非這樣用不可的情況）。mcap driver 依記錄時間發布 `/clock`，並直接設定本框的時鐘（本框不必繞經 DDS；其他框照常經 `/clock` 更新）
  - **M3 的實作規則**：
    - 圖上綁定：`file`（一個或多個；`bags://` 對應專案的 `bags/`，§5）、`topics`（埠 → topic，每個埠必須綁定）、`params`（`config://`）。只有 mcap driver 可寫 `file` / `topics`；其他 driver 的 `params` 隨 M4
    - 播放參數：M4 的參數系統之前，由 mcap driver 自己的最小讀取器讀 `params` 指向的 YAML（`rate`，大於 0，預設 1.0；`lossless`，預設 false；不認得的鍵為錯誤），M4 改由參數系統提供時 YAML 檔不變
    - configure 時檢查：topic 不在檔案中（列出檔案中的 topic）、型別與埠不符、tap 錄的是 `VIEW`（檢視型別無法還原為原型別）、參數檔錯誤 → configure 失敗；檔案中未綁定的 topic 忽略
    - `lossless` 期間不計資料年齡；`ON_EOS` 的時間戳記為最後一筆送出資料的時間
    - 有 header 的型別若 `header.stamp` 為 0，視為沒有時間，依序改用 `publish_time`、記錄時間（tap channel 不受影響，用 `publish_time`）

## effector（致動器，2026-11-25）

> 設計與分期：[2026-11-25-plan-effector-and-group.md](../2026-11-25-plan-effector-and-group.md)。本節為第一期實作後的規則。

effector 是只有輸入、會動到實體的 block（馬達、手臂、雲台）。處理函式和 algorithm 一樣在框的 worker 上執行；與 algorithm 的差別是框架**保證**的幾件事：一定有安全停止、命令中斷時自動停止、有緊急停止的輸入、重播與 job 時預設不碰硬體，manifest 與編輯器看得出哪些 block 會動到實體。

```cpp
class Wheels {
public:
    void on_cmd(const geometry_msgs::msg::Twist& cmd, fw::Write<SerialBus> bus);  // 送給馬達
    bool on_estop(const std_msgs::msg::Bool& e);                                  // true：緊急停止
    void safe_stop(fw::StopReason why, fw::Write<SerialBus> bus);                 // 送零速度、煞車
};
FW_REGISTER_EFFECTOR_CLASS(Wheels,
    RESOURCES(("bus", SerialBus, write)),
    ON(("cmd", geometry_msgs::msg::Twist, trigger), &Wheels::on_cmd, USES("bus")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &Wheels::on_estop),
    SAFE_STOP(&Wheels::safe_stop, USES("bus")),
    WATCHDOG("cmd", 200ms));
```

- **註冊**：只有類別形式。命令處理函式用 `ON`，只有一個時也可用 `INPUTS` 加 `operator()`；`ON_EMERGENCY` 要搭配 `ON`。可用 `INPUTS`（trigger / latest；參數照 algorithm，以 FW_PARAMS 型別的 latest 輸入加 `USES`）、`RESOURCES`、`OPTIONS(THREADS(n))`、`ON_CONFIGURE` / `ON_ACTIVATE` / `ON_DEACTIVATE` / `ON_CLEANUP`
- **編譯期錯誤**：`OUTPUTS`（有埠時）、`PERIOD` / `ON_PERIOD`、`ON_SYNC` / `SYNC_TIMEOUT`、`ON_EOS`、`CALLS`、`SERVES`、sync 輸入、`FW_REENTRANT`；沒有或有兩個 `SAFE_STOP`；`SAFE_STOP` / `ON_EMERGENCY` / `WATCHDOG` 用在 effector 以外
- **`SAFE_STOP(fn, USES(...))`**：`void fn([fw::Context&,] fw::StopReason why, <USES 的參數>)`。它可能在第一筆命令之前就被呼叫，所以 USES 的 latest 輸入必須是 `fw::Optional`（編譯期檢查）。不能 `EMITS`、不能 USES 呼叫埠。與命令處理函式互斥（同一實例依序），不會同時寫硬體
- **呼叫時點**：每次從「驅動中」轉為「停止」只呼叫一次；緊急停止例外，沒鎖住時一定呼叫並鎖住：

  | `StopReason` | 時點 | 之後 |
  |---|---|---|
  | `deactivate` | 排空後、`ON_DEACTIVATE` 前；沒收過命令也呼叫 | 照常 deactivate |
  | `error` | 命令處理函式拋例外之後（下一個執行的就是它）；`on_error: restart` 重建實例之前，以舊實例呼叫 | 下一筆命令照常處理 |
  | `watchdog` | `WATCHDOG` 的埠超過時間沒有命令 | actuator 來源 degraded；下一筆命令時恢復 ok、照常處理，watchdog 重新計時 |
  | `emergency` | `ON_EMERGENCY` 回傳 `true` | actuator 來源 error、**鎖住**：之後的命令不交給處理函式（計入 `suppressed`），直到下一次 activate；`on_error: restart` 不解除 |
  | `eos` | 輸入都結束時，取代 `ON_EOS`（effector 沒有 `ON_EOS`） | block 結束 |

  已經停止時，等待中的停止以它自己的原因執行，不再另外呼叫（例如 watchdog 停止後 deactivate 不再呼叫）
- **`SAFE_STOP` 拋例外**：actuator 來源 error（訊息說明硬體可能沒停），計入例外；不靜默
- **待執行的 `SAFE_STOP`** 排在該 block 所有工作之前，也不等 `on_error: restart` 的 backoff；緊急停止埠的資料排在命令之前。執行中的處理函式不中斷（無法安全中斷），做完即處理
- **`WATCHDOG("port", d)`**：只能放在命令埠（trigger 輸入，不含 `ON_EMERGENCY` 的埠）。自 activate 後第一筆命令起算，用 ROS 時鐘（同 `input_timeout`）。圖上 `watchdog: { cmd: 100ms }` 可改時間或加在其他命令埠，`0` 關閉
- **重播與 job 不驅動**：圖上有 mcap driver（任何框），或 `mode: job` 時，effector 的命令與緊急停止都不交給處理函式（命令計入 `suppressed`），`SAFE_STOP` 也不呼叫；載入時 `fw check` 給 note，configure 時記錄一則。圖上 `actuate: true` 照常驅動。不以 `use_sim_time` 判斷（Gazebo 下要驅動模擬的硬體）
- **行程當掉**時框架無法呼叫 `SAFE_STOP`：硬體端仍要有自己的逾時（馬達驅動器的 watchdog）
- **共用硬體連線**：回授的 driver 與 effector 共用一條 serial / CAN 時，連線是資源（§4.4），各以 `USES` 取用
- **圖描述檔**：`effector: <type>`；`watchdog`、`actuate` 只用在 effector（其他 block 為載入錯誤）；`on_error: restart` 可用
- **EOS**：與 algorithm 相同（trigger 輸入都結束）；effector 沒有輸出，不在環上
- **統計**（`effectors`）：`drives`、`latched`、`safe_stops`（依原因）、`suppressed`、`watchdog_trips`；健康來源 `actuator`
- **manifest**：kind `effector`；輸入埠的 `watchdog_ns`；處理函式 kind `safe_stop`、`emergency`。編輯器的 kind 色條為青色
- ABI 11
