# 設計草稿：與 Isaac Sim 嫁接

> 狀態：2026-11-26，branch `feat/sim`。D4、D5、D9 已依 device 重寫（2026-11-26 使用者確認：固定的通用 bridge、型別用 TypeAdapter 轉換、圖上一個 world 節點加上 block 的綁定）。P0 已完成：協定 [`fw/docs/reference/sim-protocol.md`](../../fw/docs/reference/sim-protocol.md)（英文版在 `en/`）、mock A [`fw/tools/fw_sim_mock.py`](../../fw/tools/fw_sim_mock.py)、範例機器人 `fw/tests/fixtures/sim/rover/robot.yaml`。P1 起尚未實作。
>
> P1（realtime）已實作（2026-11-26）：496cc7b（圖檔 `sim:`/`targets:`、robot.yaml、兩個 bridge）、ecc30bf（`--target`/`--instance`、連上世界的檢查、namespace、hello/bye、`/clock` 檢查、端到端測試 `tests/check_fw_sim.py`）、9a07dcb（時間倒退時 group、input_timeout、WATCHDOG 照常）。文件：`fw/docs/concepts/sim.md`（中英）。P2 reset 已實作：fw_container 收到 `/fw_sim/control` 的 reset 就 deactivate（致動者的停止值送到世界）並回 ready，start 時重新 activate；只接受較新的 epoch；device bridge 在 activate 時清掉 reset 前收到的資料。P3 lockstep 已實作（2026-11-26 使用者同意的協定修訂：每個 epoch 的第 0 步不帶資料、lockstep 的 topic 一律 reliable、到達數用「不少於」比較、框與世界各有逾時並以 `lost` 回報後把不足當成已到達）：框的時間由 step 推進（`StepClock`，資料到齊後才移到 t），`Container::settled` / `next_due` / `flow_counts`，跨框連線在 lockstep 下改 reliable、深度至少 100；`tests/check_fw_sim_lockstep.py` 驗證兩次執行逐筆相同（含一次故意讓運算變慢）、reset、遺失。P4 編輯器已實作（2026-11-26）：`fw check --json` 的 `sim`（robot.yaml 的資源、device/driver 可綁定的埠與 .msg 形式），工具列的 Real | Sim 切換與 Sim…（選 robot.yaml），world 節點、綁定線、拖曳綁定（方向與型別不合時拒絕並說明）、詳情面板的 Sim binding、從感測器拖出只存在於世界的 block；Run 在 Sim 時加 `--target sim`。之後補上：`fw sim world [graph]`（不啟動框，看世界、`/clock` 與圖能不能跑、每個綁定的 topic 世界有沒有發／收），world 節點每 15 s 用它看一次執行中的世界並有 instance 選單。真 Isaac 的第一次端到端：`fw/docker/isaac_smoke.sh s1|s2|s3`（`tests/check_fw_isaac.py`，分階段對應世界端 S1–S3；`--mock` 可先用 mock 驗證）。另修正 lockstep reset 時停止值被算進下一個 epoch 的問題（rule 9：ready 帶 `cmds`）。2026-11-27 補齊三處與設計不符的地方：`fw/sim/Source` 改為 driver（D5，6b8e1fb）；lockstep 下 `fw check` 對 group 外、多 worker、讀 latest 輸入的 block 給 note（D7，50a9c7e）；Real | Sim 切換移到圖分頁的標題列（D9，2c39ff3）。**延後（使用者 2026-11-26 決定）**：同一張圖為兩台機器人各啟動一次（D3 的 `/fw/...` topic 與 shm 名稱加上 namespace），和 fleet 一起做；P1 一次只連一台。時間 0 的 PERIOD（`process_ticks` 的 `now_ros <= 0`）留到 P3 lockstep。

## Context

fw 要能接上 Isaac Sim。這件事的出發點是：
- **世界由另一個套件 A 負責。** A 是 VSCode extension，在 docker 裡跑 Isaac。
- **機器人放在獨立的 repo**，由 A 用 open folder 匯入。
- **fw 專案不新增資料夾**，只「連進」世界：在 sim target 下，框架把 device 與 driver 換成幾個固定的通用 bridge，其他 block 不動。
- **兩種運行模式**：realtime（非決定性）與 lockstep（決定性）。
- **同一張圖用 `--target sim` 切換**，不另寫一張模擬用的圖。

本文件是設計與分階段實作計畫，A 本身在另一個 repo，這裡只定義 A 必須遵守的協定，並提供一個 mock A 做測試。

## 現況（探查結果）

### 時鐘
- `use_sim_time` 由 `tools/fw_container.cpp:376` 設為 ROS 參數。
- 時鐘一動，jump callback（`src/ros/box_node.cpp:169`）就呼叫 `Container::clock_changed()`（`src/container.cpp:6887`），它會 `kick_timer()` 並喚醒所有 group。
- **PERIOD**（`process_ticks`，`container.cpp:4817`）：在模擬時間下靠 kick 推進。時間倒退時已有處理：PERIOD 重新起算、sync reset、BT 計時器清除（`:4820-4848`）。
- **group**（`group_loop`，`:5515`）：每 5 ms 輪詢一次時鐘，落後就跳過（`:5566`）。**時間倒退沒有處理**：`next` 還停在舊的時間，group 會卡住，直到模擬時間追回來。
- **WATCHDOG 與 input_timeout**：用 ROS 時鐘量測。暫停時不會觸發（`left` 不會變成負的），這正是我們要的。但時間倒退時也沒有處理，兩者等於失效，直到時間追回。
- driver 的 `sleep_for` / `sleep_period` 用的是 steady 時鐘（`:5182`）。

### lossless 重播
- 現有的 `wait_idle()`（`container.cpp:5204`）只等**自己這個框**的 `outstanding` 與 tap 佇列歸零。跨框的資料沒有背壓，也沒有確認（`set_lossless` 在 `:5216` 只會發出警告）。
- 它還有兩個漏洞：
  1. PERIOD 的 tick 在被 claim 之前，`outstanding` 就已經是 0（race）。
  2. group 的週期完全不計入 `outstanding`。

### 生命週期
- `Container::activate`（`:6283`）會重設 watchdog、致動者的鎖、sync、健康狀態、EOS，並重啟 timer、driver、group。
- 但**沒有一個 API 能同時重新 activate 所有框**，只能逐一呼叫每個框的 ROS lifecycle `change_state`。
- `fw_agent` 協定（`src/agent.cpp:408`）沒有生命週期相關的指令。

### profile 與內建 block
- `--profile` 是一個執行期開關，這條路徑可以照抄來做 `--target`：
  - `tools/fw.cpp:516`（`profile_arg`）
  - `src/launch_file.cpp:40,67`
  - `tools/fw_container.cpp:302,378`
  - `GraphSpec::profile`（`include/fw/container.hpp:237`）
- 內建 block 的寫法：
  - 手工組 descriptor，例如 `src/builtin_blocks.cpp:266`。
  - 用巨集註冊在框架的函式庫裡，例如 `fw_tf`（`src/ros/tf.cpp:305,325`，`CMakeLists.txt:158-175`），manifest 會以 package `fw` 匯出。
- ROS 邊界 block 的建構器是 `include/fw/ros_io.hpp:33-58`。
- 埠的比對目前只做到單一連線（`src/validate.cpp:776`），沒有整組埠的比較。
- 圖檔的鍵在 `src/graph_file.cpp:57`（頂層）與 `:216`（block）。

---

## 設計

### D1. 協定與版本
A 不 `find_package(fw)`。兩邊只靠兩份契約：

1. **機器人描述的 schema**：放在機器人 repo 的 `robot.yaml`，開頭寫 `fw_robot: 1`。
2. **控制面協定**：用 `std_msgs/String` 傳 JSON，每則訊息都帶 `"proto": N`。

選 String 加 JSON，是為了讓 A 不必在 Isaac 容器裡另外建 fw 的 msg 套件。

兩邊連上時先交換 `hello`，版本不合就給出明確的錯誤。這樣 fw、editor、A 各自怎麼發版都可以，只要 `proto` 與 `fw_robot` 的版本對得上。fw 與 editor 本身的版號，等到要發布時再整理。

協定文件放在 `fw/docs/reference/sim-protocol.md`，由這個 repo 持有。

- （2026-11-28 改，使用者決定）資料 topic 的 QoS：realtime 也一律 reliable（sim-protocol.md 的「時間」一節）。fw 的 bridge 以 reliable、深度 10 訂閱感測器；fw_sim 的 `fwSim.sensorQos = best_effort` 會讓 fw 收不到資料。日後世界與 fw 跨機器、遇到延遲時，再考慮讓 fw 在 realtime 以 best_effort 訂閱。

### D2. 機器人描述（`robot.yaml`）
```yaml
fw_robot: 1
name: rover
model: urdf/rover.urdf            # 或 .usd；mesh 也在這個 repo 裡
sensors:
  imu:   { kind: imu,    prim: base_link/imu, rate: 200 }
  front: { kind: camera, prim: base_link/cam, rate: 30, width: 640, height: 480 }
  lidar: { kind: lidar,  prim: base_link/lidar, rate: 10 }
  joints: { kind: joint_state, joints: [fl, fr, rl, rr] }
actuators:
  wheels: { kind: joint_velocity, joints: [fl, fr, rl, rr] }
  base:   { kind: base_twist }
truth: [base_link]                 # 可以取得 ground truth 的 link
```
- **A**：讀這份檔案，在 Isaac 裡放機器人並建好 OmniGraph。
- **fw 編輯器**：用 open file 讀這份檔案，列出可以綁定的感測器。
- **硬體參數 `hardware:`**（D10，使用者同意）：robot.yaml 加一段由機器人作者命名的硬體參數，每項有值、單位、說明（例子見 D10）。值可以是數字、bool、字串或數字的 list；數字一定要有單位（單位表見 D10），數字的 list 整串共用一個單位；bool 與字串不能有單位。數字照 YAML 的解析傳遞（`340` 是整數、`0.06` 是浮點數），fw 不依賴這個差別。沒有 `hardware:` 與 `hardware: {}` 相同。fw_sim 匯入時與 `fw check` 都驗證：缺單位、多了單位、不認得的單位、型別不對都是錯誤。
- **robot repo 的位置**（D10，使用者同意）：所有 robot repo 放在主機的同一個根目錄下（例如 `~/robots/rover`、`~/robots/franka`）。fw 的 dev container 與 fw_sim 都把這個根目錄唯讀掛在 `/robots`，兩邊看到同一個路徑（`/robots/rover/robot.yaml`）。fw 不會寫入 robot repo。

### D3. namespace 與多台機器人
- A 匯入機器人時替每個**實例**取一個 namespace（`r1`、`r2`），同一份 `robot.yaml` 可以有多個實例。A 會持續發布 `/fw_sim/world`（latched JSON），內容是每個實例的 namespace、它用的 robot.yaml、各感測器的 topic，以及 `proto` 版本。
- topic 的命名規則固定為 `/<ns>/<sensor>` 與 `/<ns>/<actuator>/cmd`。
- **一次 `fw launch` 對應一台機器人實例**：
  - 圖檔頂層的 `robots:` 寫 `rover: { kind: rover, instance: r1 }`，啟動時可以用 `fw launch g.graph.yaml --target sim --instance r2` 覆寫（2026-11-28 改：原本寫在 `sim: { robot, instance }`，已移除，見 D10）。
  - 如果 `/fw_sim/world` 裡同一種機器人有好幾台而圖上沒指定實例，就報錯並列出可選的實例。編輯器在這時給一個下拉選單。
- **必要的配套（延後，見最上方狀態）**：同一張圖同時啟動兩次時，兩次啟動的框 node 名稱與 `/fw/<框>/...` topic 會撞名。sim target 下，整次啟動的 ROS namespace 一律加上實例名（`/r1/...`）。shm ring 的名稱也要加上實例名。
- 一張圖同時控制多台機器人（fleet）不在這一版的範圍。

### D4. 一張圖用 tag 切換：`--target sim`
抽換的單位是**碰到硬體的 block**：device（[device 設計](2026-11-26-plan-device.md)）與 driver。algorithm，包括致動者和它的 `SAFE_STOP`、`WATCHDOG`，在兩個 target 下都是同一份程式。

**圖檔語法**
```yaml
robots:
  rover: { kind: rover, path: /robots/rover, instance: r1 }      # 頂層：這張圖跑在哪台機器人上（D10）
sim: { mode: realtime }                                          # 頂層：這張圖連進的世界的設定
boxes:
  sense:
    blocks:
      imu:   { driver: ImuSerial, sim: { out: imu } }               # 埠 -> 世界的資源
      cam:   { driver: UsbCam,    sim: { image: front, info: front/camera_info } }
      truth: { sim: { out: truth/base_link }, targets: [sim] }      # 只在 sim 存在
  ctl:
    blocks:
      wheels: { device: WheelBus, sim: { speeds: joints, cmd: wheels } }
```
- block 上的 `sim:` 是**埠到世界資源的對應**：鍵是這個 block 的埠，值是世界的感測器或致動器名稱（`/fw_sim/world` 或 robot.yaml 裡的名字；`truth/<link>`、`<name>/camera_info` 指附屬的 topic）。
- 有 `sim:` 的 block，在 sim target 下由 bridge 取代（D5）。bridge 照抄原本 block 的埠，所以連線、group、致動者的規則都不受影響，也不需要比對兩邊的埠。
- 被抽換的 block，它的每個輸出與每個 trigger 輸入（寫通道）都必須綁定，否則是錯誤並列出沒綁的埠（2026-11-26 改：原本只給 note，但模擬時悄悄沒有回授很容易出錯）。latest 輸入（參數）bridge 不使用，接到它們的連線在 sim 下拿掉。
- `targets: [sim]` 表示只在 sim 存在。這種 block 沒有原本的 block 可抄埠，所以它的埠就是 `sim:` 的鍵，型別取世界資源的 msg 型別（例如 `nav_msgs/msg/Odometry`）。target 不符時，block 和它的連線都不載入。
- 機器人的 `path`（`robots:`，D10）指到它的 robot.yaml，離線時（`fw check`、編輯器）用它檢查綁定；線上時以 `/fw_sim/world` 為準（2026-11-28 改：原本是頂層的 `sim.robot`）。
- **頂層 `robots:`**（D10，使用者同意）：圖跑在哪些機器人上，兩個 target 共用（例子與欄位見 D10）。`sim:` 只寫世界的設定（`mode`、`step_timeout`）。原本的 `sim: { robot, instance }` 已移除（2026-11-28 使用者決定，見 D10）。

**型別：用 TypeAdapter 轉換**
- bridge 在世界那一端用的是該埠型別的 `.msg` 形式（`TypeInfo::wire`）。埠型別本身就是 msg，或用 `FW_REGISTER_TYPE(T, id, Msg)` 加 `rclcpp::TypeAdapter<T, Msg>` 對應到 msg，都可以。
- 載入與 `fw check` 時檢查：埠的 wire 型別必須等於世界資源的型別，否則報錯，例如「`wheels.cmd` 的型別 `ekf_nav/MotorCommand`（wire `ekf_nav_msgs/msg/MotorCommand`）與世界的 `wheels`（`sensor_msgs/msg/JointState`）不符：替 `ekf_nav::MotorCommand` 寫一個 `TypeAdapter<…, sensor_msgs::msg::JointState>`」。
- 沒有 msg 形式的 in-process 型別不能綁定，報錯。
- 一個型別只能有一個 wire 形式。實機 device 和模擬共用同一個型別，所以要模擬的 device 的埠型別，它的 wire 形式就該是世界的 msg（例如 `MotorCommand` ↔ `JointState`）；文件要說明這個取捨。
- **adapter 的註冊**（2026-11-29，使用者要求讓第 12 步的流程順暢，見 [sim-usability 計畫](2026-11-27-plan-sim-usability.md) A5）：`fw scaffold <Type> --kind adapter --to <msg>` 寫完 adapter 檔後，型別標頭裡那個 `FW_REGISTER_TYPE(<型別>, "<ID>")` 一行寫完、從行首開始且只有一個時，直接在它前一行加 adapter 的 `#include`，並把 msg 加為第三個引數（保留行尾的 `;`、註解與換行字元）；其他寫法不改標頭，照舊印出要手改的兩行。

**實作**
- 照 `--profile` 的路徑加一個 `--target real|sim` 與 `--instance`：
  1. `tools/fw.cpp`：`check` 與 `launch` 解析參數。
  2. `src/launch_file.cpp`：寫入 launch 參數。
  3. `tools/fw_container.cpp`：傳給每個框。
  4. `GraphSpec::target`。
- 在 `graph_file.cpp` 解析 `sim:` 與 `targets:`，再由一個 `apply_target()` 在 `resolve()` 之前改寫 `GraphSpec`：拿掉 target 不符的 block 與連線；有 `sim:` 的 block 標記為要用 bridge 建立。bridge 的 descriptor 在 resolve 時由原本 block 的 descriptor 產生（D5）。
- 預設 target 是 `real`，不寫就和現在完全一樣；real 下 `sim:` 被忽略。

**`fw check` 對兩個 target 各跑一次 resolve**，sim target 下另外檢查：
- `sim:` 的鍵是這個 block 的埠，值存在於 robot.yaml，種類與方向相符（輸出接感測器，trigger 輸入接致動器）。
- 型別如上相符。
- `targets: [sim]` 的 block 被拿掉後，若有其他 block 的 trigger 輸入變成沒有連線，給出警告。
- sim target 下仍使用實體硬體的 device（沒有 `sim:`）是錯誤；driver 給警告（它可能讀檔或讀網路，不一定碰硬體）。

**sim target 自動帶入的設定**
- `use_sim_time: true`。
- 接收 reset（D6）。
- 啟動檢查（D8）。
- namespace（D3）。

### D5. 通用 bridge（框架內建，新的函式庫 `fw_sim`）
只有兩個 bridge，都不是使用者能直接寫在圖上的種類，而是 `apply_target()` 代換出來的：

| bridge | 取代 | 種類 | 讀 | 寫 |
|---|---|---|---|---|
| `fw/sim/Device` | device | device | 每次讀取送出每個輸出**最新收到**的世界資料（這次沒有新資料就不送） | trigger 輸入收到值就發到世界的命令 topic |
| `fw/sim/Source` | driver、`targets: [sim]` 的 block | driver | 世界資料一到就送出 | — |

- **descriptor 在執行期產生**：照抄原本 block 的埠（名稱、型別、wire、codec、trigger/latest、STREAM），處理函式換成 bridge 的。device 的 `PERIOD`、group 成員資格、`actuate` 都保留。參數輸入（latest，接 `config://`）照抄但不使用。
- **傳輸**：用 `create_generic_publisher` / `create_generic_subscription`，型別是 wire 的名稱，資料用埠的 `WireCodec`（`to_cdr` / `from_cdr`）轉換。所以框架不需要知道任何使用者型別，也不必替每種感測器寫 block。stamped 型別的 envelope 時間取訊息的 `header.stamp`；其他型別取收到時的 ROS 時間。
- **group 內的 device bridge**：讀取是 pull，取這個週期開始前最新的值，所以「讀、計算、寫」的順序和實機一樣。lockstep 下 D7 保證這一步的資料都到齊之後才讀。
- **寫**：命令照送，`SAFE_STOP` 的停止值也只是一筆普通的命令。框架不替模擬另外加任何保護。
- **重播與 job**：bridge 和 device 一樣不開啟（除非 `actuate: true`）。
- **頻寬**：傳輸封在 bridge 內部，使用者的圖只看得到原本的型別。之後影像或點雲改走共享記憶體、零拷貝，只改 `fw_sim` 與 A。
- **plugin**：`custom` 種類的資源本來就能綁定（型別取 robot.yaml 的 `type:`），Isaac 端怎麼產生資料是 A 的 plugin 自己的事，fw 這端不必再做什麼。

### D6. Reset（時間倒退）
- 只要是 sim target，每個框都會訂閱 `/fw_sim/control`，使用者不需要寫任何東西。
- 流程：
  1. A 暫停物理，發出 `{op: reset, epoch: e+1}`。
  2. 每個框執行 `deactivate()`。這時致動者的 `SAFE_STOP(deactivate)` 照常把停止值寫給 device（模擬時是 bridge）。
  3. 框回覆 `{op: ready, box, epoch}`。
  4. A 重設世界與時鐘，再發 `{op: start, epoch}`。
  5. 框收到後執行 `activate()`，原本就有的重設邏輯全部適用。
- 帶有舊 epoch 的 step 與資料一律丟棄。
- reset 期間若有框沒有回應，A 要逾時並報告是哪個框。
- 實作：在 `BoxNode` 加一個 sim 控制的訂閱者，用一般的 lifecycle 轉換來做，不用另外寫一套。
- **順帶修正 bug**（就算沒有 reset 也該修）：
  - `group_loop` 遇到時間倒退時，要把 `next` 重新起算。
  - WATCHDOG 與 input_timeout 遇到時間倒退時，要把 `last_seen_ns` / `wd_last_ns` 重設為現在的時間。

### D7. Lockstep（決定性模式）
做法是 A 控制時鐘，fw 回報 done，兩邊互相等。要補上的是 lossless 現在沒做到的三件事：

1. **group 和 PERIOD 也要算進 done。** 時鐘推進到 t 之後，框要先**同步地** claim 所有到期時間 ≤ t 的 PERIOD tick 與 group 週期，再判斷是否閒置。這同時修掉了 PERIOD 的 race 和 group 不計入的問題。實作上在 `clock_changed()` 加一個「step barrier」：直接處理 tick，再由 group 回報這個週期已經跑完。
2. **跨框的資料也要算進 done。** 一個框閒置了，它送出的資料可能還在路上。每個框的 done 要附上每條跨框連線的累計送出與接收序號（envelope 本來就有序號）。協調者要確認所有框都閒置，**而且**每條連線的送出等於接收，才算這一步完成。這是標準的分散式終止偵測，延用現有的計數就做得到。
3. **sim 的資料也要算進 done。** A 的 step 訊息 `{op: step, epoch, k, t, sent: {topic: seq}}` 要列出這一步發了哪些感測器資料。bridge 收到相同的序號之後，才算收齊。bridge 送給 A 的命令，則在 done 裡附上 `{cmd_topic: seq}`，A 收到之後才 step。

**協調者放在 A**：它收集 `hello` 時登記的所有框（由 `/fw_sim/world` 與 hello 得知誰參與），每個框發 `{op: done, box, epoch, k, idle, links, cmds, next_deadline}`。

**效能**：每一步都來回一次大約要 0.3–1 ms。done 附上 `next_deadline`（最近一個到期的 PERIOD、group 週期或 watchdog），A 在下一個到期時間之前，只要這段期間沒有感測器資料要發，就可以連跑好幾個 physics step 而不必等。

**realtime 模式**：A 每個 physics step 發一次 `/clock`，不等 fw。

**決定性的極限（要寫進文件）**
- lockstep 保證「每一步的資料都處理完才前進，結果和計算速度無關」。
- **group 內的執行是確定的**；但如果是 group 外、多個 worker 平行處理、又讀 `latest` 輸入的鏈，同一步裡處理的先後順序仍然可能不同，結果也就可能不同。
- 需要逐位元重現的部分，應該放進 group，或者讓那個框只用 `workers: 1`。`fw check` 在 lockstep 模式下對這種情況給一則 note。

lossless 現有的實作不改；兩者共用新的 step barrier。

### D8. 連線與啟動檢查
- 不要求兩邊在同一台機器上：realtime 與 lockstep 都只用 DDS，可以跨機器（例如 Isaac 跑在 GPU 主機上）。
- 跨網段時，multicast discovery 可能過不去，要改用 Discovery Server。設定方式寫進文件。
- 只有之後的 shm 頻寬優化才需要同一台機器。
- sim target 啟動時檢查：
  - `/fw_sim/world` 有沒有出現。
  - `proto` 版本。
  - 指定的實例存不存在。
  - `/clock` 有沒有開始走。

  任何一項不符就報錯，並說明原因，例如「A 的世界沒開、ROS_DOMAIN_ID 不同、實例 r2 不存在（現有 r1）」。現有的 `check_clock`（`container.cpp:4893`）在 sim target 下改成啟動錯誤。
- ROS 版本固定 Humble：Isaac 必須用內建的 Humble 函式庫，這點寫進 hello 檢查。
- **硬體參數**（D10，使用者同意）：`/fw_sim/world` 的每個 instance 多帶 `hardware`（照 robot.yaml 的 `hardware:` 原樣，不換算；沒有時欄位不存在，與 `{}` 相同）與 `robot_dir`（世界實際讀取 robot.yaml 的資料夾，在 `/robots` 之下）。協定 minor 版本加一，欄位是新增的，舊的一方忽略它。sim target 的硬體值取自這裡；圖的機器人也有 `path` 時兩邊逐項比對，值或單位不同就是啟動錯誤（列出哪一項、兩邊各是什麼）。一個世界不能有同名機器人的兩份不同 checkout（fw_sim 匯入時拒絕）。

### D9. 編輯器（依照 memory：新功能要有編輯器的建立流程）
- **world 節點**：頂層 `sim:` 在畫布上是一個 world 節點，列出世界廣告的感測器與致動器。線上時讀 `/fw_sim/world`，離線時讀機器人的 `path`（`robots:`）指的 robot.yaml（2026-11-28 改：原本是 `sim.robot`，見 D10）。節點上有 **Open robot…**（選 robot.yaml）與 instance 的下拉選單。
- **target 切換**：圖的分頁標題列加 real / sim 切換。切到 sim 時，有 `sim:` 的 block 標上 sim 記號，並畫出從它的埠到 world 節點資源的綁定線；`targets: [sim]` 的 block 只在 sim 顯示（在 real 上淡色）。
- **綁定**：在 sim 下從 block 的埠拖到 world 節點的資源，就寫入 `sim:`；種類、方向或型別不符時不能放下，並說明原因（例如缺 TypeAdapter）。block 詳情面板也有 **Sim binding** 一欄可以挑。
- **group 裡的 device**（2026-11-29）：圖的分頁把 group 收合成一個節點，group 的分頁裡沒有 robot 節點，所以 group 成員的綁定只能經由節點上的 pin。sim 下，成員中 device 可綁定的埠（`simPorts`：每個輸出與寫入輸入，D4 規定都要綁）一律是鎖定的 pin，不能隱藏；綁定從這裡拉，綁定線也畫在這裡。real 下不變。
- **New block** 可以從 world 節點的一個資源直接建立 `targets: [sim]` 的 block（例如 ground truth）。
- **robot 節點**（D10，使用者同意，第 1b 階段，已實作 2026-11-27）：world 節點改為 **robot 節點**，兩個 target 下都在畫布上，有一個 **hardware** 輸出埠與機器人的資源（只在 sim 下可綁定）。從 hardware 埠拖到 block 的 FW_HARDWARE 輸入就寫入那條連線；對不上的欄位列在線的提示裡（對應先在 YAML 寫，表單在第 2 階段）。**Add robot…** 列出 `/robots/*/robot.yaml`；**Set robots root…** 把主機的根目錄寫進 devcontainer.json 並提議 Rebuild；**New block → from the world** 會一併寫入 `robots:`。
- **block 存在於哪個 target**（2026-11-27 使用者同意）：有頂層 `sim:` 的圖裡，block 的型別列上有一個切換鈕，點一下依序換成 Both → Real only → Sim only → Both，並寫入（或拿掉）它的 `targets:`。只存在於世界、沒有種類的 block 不顯示這個鈕。

### D10. 硬體參數由機器人定義，fw 只接收（**使用者 2026-11-27 同意**，第三版；第 1a 階段實作中）
原則：硬體屬於機器人，不屬於 fw 的演算法。值只寫在 robot repo 的 robot.yaml（D2），fw 從那裡接收；fw 這一端寫硬體值的路都要擋掉。

**整包接，不是一項一項接。** 機器人的全部硬體參數是一個整體（robot 節點的 hardware 埠）；block 用一個 FW_HARDWARE 結構的輸入整包接收。結構的每個欄位由 fw 在載入時從機器人的項目填入。

**完整例子**

1. robot repo：`~/robots/rover/robot.yaml`（container 內是 `/robots/rover/robot.yaml`）。名字、單位都是機器人作者的。
```yaml
fw_robot: 1
name: rover
model: urdf/rover.urdf
sensors:   { joints: { kind: joint_state, joints: [fl, fr, rl, rr] } }
actuators: { wheels: { kind: joint_velocity, joints: [fl, fr, rl, rr] } }
hardware:
  wheel_radius: { value: 60,   unit: mm,    doc: "wheel radius, to the tread" }
  track:        { value: 0.34, unit: m,     doc: "between the wheels' contact points" }
  max_wheel:    { value: 30,   unit: rad/s, doc: "the motors' top speed" }
```

2. block 的 `.hpp`（fw 專案，例如 `params/drive_geometry.hpp`），和一般參數一樣宣告，只是巨集換成 `FW_HARDWARE`。名字、單位都是演算法自己的：
```cpp
struct DriveGeometry {
    double wheel_radius = 0;  // m
    double track = 0;         // m
    double max_speed = 0;     // rad/s at a wheel
};
FW_HARDWARE(ekf_nav::DriveGeometry,
            FIELD(wheel_radius, UNIT("m"),     DESC("wheel radius")),
            FIELD(track,        UNIT("m"),     DESC("between the wheels")),
            FIELD(max_speed,    UNIT("rad/s"), DESC("top speed at a wheel")))
```
block 照常把它當 latest 輸入：`INPUTS(("hw", ekf_nav::DriveGeometry, latest), ("gains", ekf_nav::DriveGains, latest), ...)`。

3. 圖：
```yaml
robots:
  rover: { kind: rover, path: /robots/rover }        # 一台機器人 = robot 節點
boxes:
  drive:
    blocks:
      speed:  { algorithm: SpeedPid, hardware: { max_speed: max_wheel } }   # 只寫名字不同的欄位
      motors: { algorithm: WheelMotors }                                      # 名字都相同：不必寫
edges:
  - robot://rover/hardware -> [speed.hw, motors.hw]  # 整包，一條線
  - config://drive.yaml    -> [speed.gains, motors.gains]   # 增益不是硬體，照舊是 config://
```

4. 載入時 fw 怎麼把它變成 C++ 結構（`fw check`、`fw launch`、box 啟動都做同一件事）：
   - manifest 記錄 FW_HARDWARE 結構的欄位、型別與單位（和 FW_PARAMS 記錄欄位的方式相同）。robot.yaml 不會被編譯。
   - 對每個欄位：block 的 `hardware:` 有對應就用那個項目，否則用同名的項目。
   - 換算到欄位的單位：`wheel_radius` 60 mm → 0.06；`track` 0.34 m → 0.34；`max_speed` ← `max_wheel` 30 rad/s → 30。
   - 組成 `{wheel_radius: 0.06, track: 0.34, max_speed: 30}`，交給 config:// 檔案原本用的同一個參數讀取器填進 C++ 結構（型別檢查也是同一套）。這就是「一般參數不能直接接 fw」的答案：fw 的參數本來就是「一份 YAML 依結構的描述填進 C++」，這裡只是 YAML 來自機器人，並先經過名字對應與單位換算。
   - 執行時 block 看到的就是 `hw.wheel_radius == 0.06`、`hw.track == 0.34`、`hw.max_speed == 30`。activate 時送一次，之後不會變（唯讀）。
   - 來源：real 下讀 `path` 的 robot.yaml；sim 下取自世界的 `instances[].hardware`（D8），有 `path` 時兩邊比對。

5. 錯誤（`fw check` 與啟動都報，一律是錯誤），例如：
   - `speed.hw: ekf_nav::DriveGeometry.max_speed: robot 'rover' has no 'max_speed' (closest: max_wheel); map it: speed: { hardware: { max_speed: <entry> } }`
   - `speed.hw: track: robot 'rover' has it in kg; the field is in m`
   - `speed: hardware: max_speed: robot 'rover' has no 'max_whel' (closest: max_wheel)`
   - `speed.hw is hardware (FW_HARDWARE ekf_nav::DriveGeometry): it takes only robot://<robot>/hardware, not config://drive.yaml`

**硬規則**（一律是錯誤；不做名稱比對的警告，使用者 2026-11-27 決定）
1. FW_HARDWARE 的欄位不能有 `DEFAULT`，數字欄位一定要有 `UNIT`（編譯錯誤）。沒有 `RANGE`、`GROUP`、`PERSIST`。
2. FW_HARDWARE 的輸入只能接 `robot://<robot>/hardware`；`config://`、字面值、別的檔案的片段、其他 block 的輸出都是錯誤。
3. 每個欄位都要找得到值；block 的 `hardware:` 對應到的項目也必須存在。
4. 單位必須相同或可換算。單位表：長度 m、cm、mm；角度 rad、deg；時間 s、ms；質量 kg；速度 m/s；角速度 rad/s、rpm；力 N；力矩 N*m；電流 A；電壓 V；頻率 Hz；無單位 1。表外的單位是錯誤。
5. 唯讀：`fw params set`、`commit` 與 proposal 寫到 `robot://` 都拒絕。
6. robot.yaml 的 `hardware:` 依 D2 驗證。

擋不住的（照實寫進文件）：在一般的 FW_PARAMS 裡宣告 `wheel_radius` 再從 `config://` 給值，或在 C++ 裡寫常數。fw 無法判斷一個數字是不是硬體；這靠 review 與文件（`fw new` 寫的 skill 也寫上這條規則）。

**robot block 的身分**

圖的 `robots:` 每一項是一個 robot block（畫布上的 robot 節點）：
```yaml
robots:
  <name>: { kind: <robot.yaml 的 name>, path: /robots/<kind>, instance: <ns> }
```
| | 從世界帶入（New block → from the world） | 從 repo 帶入（Add robot…） |
|---|---|---|
| block 名字（`robots:` 的鍵） | 世界的 instance 名字（例如 `r1`） | robot.yaml 的 `name`（例如 `rover`；重複時加 `_1`） |
| `kind` | instance 的種類 | robot.yaml 的 `name` |
| `path` | `/robots/<kind>`（本機有這個資料夾時） | 選的 `/robots/<kind>` |
| `instance` | 寫入世界的 instance 名字 | 不寫 |
| 資源 | 世界正在提供的（線上） | robot.yaml 宣告的（離線） |
| 硬體參數 | 世界送的，有 `path` 時與檔案比對 | `path` 的 robot.yaml |

- 兩種方式寫出的是同一種 block，欄位相同；從世界帶入只是多填了 `instance`。
- block 名字是圖裡的稱呼（`robot://<name>/hardware`、block 的 `robot:`），不是 ROS namespace。
- `instance` 是世界的實例名稱，也是 sim 下 topic 的 namespace（D3）。沒寫時：sim 下接世界裡**唯一**的那個同種實例（0 個或好幾個都是錯誤，並列出現有的）；real 下照現在，沒有 namespace。之後要接特定實例，再寫上 `instance:` 即可，block 名字不變。
- 名字的規則（2026-11-28，[refactor 計畫](2026-11-28-plan-refactor.md) 1.3）：block 名字、`kind`、robot.yaml 的 `name:`、`instance`，都只能用 `[a-z0-9_]`（`fw::is_robot_name`）。
- **舊寫法 `sim: { robot, instance }` 已移除**（使用者 2026-11-28 決定，refactor 計畫 Q1）：機器人只在 `robots:` 指名，`sim:` 只有 `mode` 與 `step_timeout`。舊的兩個鍵是錯誤，訊息寫出 `robots:` 裡該怎麼寫；編輯器的 Add robot… / Change robot… 會拿掉它們（寫在那裡的 instance 留給機器人）。舊鍵只會得到一則錯誤，不會再加上「sim 需要機器人」。D3、D4、D9 的寫法已跟著改；下面 1a 的「舊的 `sim: { robot }` 照舊」是當時的做法。

**多機器人的介面**（現在定好欄位，之後再實作）
- 一個 robot block = 一個實例。一張圖可以有好幾個 robot block，各自有 `name`、`kind`、`path`、`instance`；各自的 topic 在自己的 instance namespace 下。
- 現在就存在、之後不會改的欄位：`robots:` 是 map（不是單一的 `robot:`）；連線一律寫機器人名字（`robot://<name>/hardware`）；block 可以寫 `robot: <name>` 說明它的 `sim:` 綁定與硬體屬於哪台機器人，沒寫時是唯一那台（2026-11-28 改：寫了的話必須是 `robots:` 裡的名字，否則是錯誤；原本讀進來卻沒有檢查。使用者決定，[refactor 計畫](2026-11-28-plan-refactor.md) Q4）。
- 第一階段只接受一個 robot block；第二個報錯「multi-robot is not supported yet」。之後加上多機器人時，現有的圖不用改。
- 留給那時：同一張圖的多個實例怎麼分框、`/fw/...` topic 與 shm 名稱加 namespace（D3 已延後）。

**robot repo 的掛載**
- 主機上的 robot repo 都放在同一個根目錄，每個是根目錄下的一層資料夾，**資料夾名字等於 robot.yaml 的 `name:`**（`~/robots/franka/robot.yaml` 的 `name: franka`）。所以兩邊的 `/robots/<name>` 都是同一個真的資料夾，不需要 symlink、複製或路徑轉換。名字不符時 fw_sim 匯入拒絕，`fw check` 也報錯，並說明改資料夾名或改 `name:`。dev container 的 `devcontainer.json` 有一行唯讀 bind mount，把它掛在 `/robots`：`"mounts": ["source=<主機根目錄>,target=/robots,type=bind,readonly"]`。`fw new` 寫出這一行的註解範例。
- 設定一次：`fw robots root <主機路徑>`（第 1a 階段）或編輯器的 **Set robots root…**（第 1b 階段）改寫這一行，然後要 Rebuild Container。
- 沒有預設的主機資料夾（使用者決定，2026-11-27）：`fw new` 只寫註解範例（`source=<host folder>`），不寫 `~/robots` 之類的預設。沒有掛 `/robots` 而圖的機器人在它之下時，`fw check` 是錯誤，並說要 `fw robots root` 與 Rebuild Container；編輯器在 robot 節點上顯示 not mounted 與 **Set robots root…**，並跳出一次警告。
- fw_sim 把同一個根目錄掛在 `/robots`，所以兩邊的 `path`、`robot_dir` 相同；世界執行中加入根目錄的 repo 也看得到，不需要 docker cp。
- 根目錄外的 repo：fw_sim 仍可用 docker cp 匯入（複製到只有世界看得到的 `/tmp/fw_sim/robots/<name>`），這時 `instances[].robot_dir` 不存在。fw 這邊不靠 `robot_dir` 找檔案，而是讀自己的 `/robots/<name>`，並與世界送的 `hardware` 逐項比對，所以世界用的是不同的副本時會在比對時報錯。fw 這一端第一階段不支援根目錄外的 repo，請 clone 或移到根目錄下。理由：唯讀的 `/robots` 裡無法再掛子目錄（docker 要在來源資料夾建掛載點），symlink 也指不到 container 外。真的需要時，之後可以加 `/robots.extra/<name>` 的個別掛載，Add robot… 一起列出。

**分階段**
- **1a（CLI，不含編輯器）**：robot.yaml 的 `hardware:` 與驗證；`robots:`（一台，舊的 `sim: { robot }` 照舊）；`robot://<name>/hardware`；FW_HARDWARE、`UNIT`、manifest；欄位對應、單位換算、硬規則 1–6；sim 下取自世界的 `instances[].hardware` 並與檔案比對；`fw robots root`；`fw new` 的 mounts 範例；ekf_nav 的遷移（`DriveParams` 拆成 `DriveGeometry` 與 `DriveGains`；rover 的 robot.yaml（fw 的 fixture 與 fw_sim 的 examples/rover）加 `hardware:`；nav_live 改接）與測試套件 `GoAhead` 改用 FW_HARDWARE、s5–s7 照接；文件（中英）。估計 fw 約 5.5 天（FW_HARDWARE 與 manifest 1、`robots:`、解析、對應與換算 2、協定比對 0.5、`fw robots root` 與 `fw new` 0.25、遷移 1、文件 0.5）；fw_sim 約 1 天（掛載根目錄、`hardware` 與 `robot_dir` 欄位、驗證）。
- **1b（編輯器）**：robot 節點與 hardware 埠、拖曳寫入連線、拒絕的原因、線上提示列出對不上的欄位、Add robot…、Set robots root…、New block from the world 寫入 `robots:`。約 2 天。
- **2**：New block 勾選要用的硬體項目並產生 FW_HARDWARE 結構；欄位對應的表單（下拉選單只列單位相容的項目）。約 1.5 天。欄位對應的表單已做（2026-11-29，[sim-usability 計畫](2026-11-27-plan-sim-usability.md) A2）：選單只列填得進去的項目，由 `fw check --json` 的 `hardware` 給出，編輯器不再判斷單位；`fw scaffold <Name> --kind hardware` 與 New block 產生 FW_HARDWARE 結構（New block 的種類 hardware、robot 節點的 New struct…，可點選機器人的項目）已做（2026-11-30，sim-usability A1）。

---

## 分階段實作
1. **P0 契約**（已完成）：寫 `docs/reference/sim-protocol.md`（控制面 JSON、topic 命名、world、hello、reset、step、done）與 robot.yaml 的 schema。寫一個 **mock A**（`tools/fw_sim_mock.py`，rclpy），用來在沒有 Isaac 的情況下測試。
2. **P1 realtime**：
   - 圖檔的 `sim:`（頂層與 block）與 `targets:`，`apply_target()`，以及 `--target`、`--instance`。
   - `fw_sim` 函式庫：`fw/sim/Device` 與 `fw/sim/Source` 兩個 bridge，descriptor 由原本的 block 產生。
   - `fw check` 的綁定與型別檢查（離線讀 robot.yaml）。
   - namespace、啟動檢查。
   - 時間倒退的 bug 修正（group、watchdog、input_timeout）。
   - 時間 0：`process_ticks` 把 `now_ros <= 0` 當成「還沒有時鐘」（`container.cpp:4820`），而世界從 0 起算、reset 後也回到 0。sim target 下要改用「是否收過 `/clock`」判斷，否則第 0 步的 PERIOD 不會執行。
3. **P2 reset**：`/fw_sim/control`、epoch、ready/start。
4. **P3 lockstep**：step barrier（PERIOD 與 group）、跨框終止偵測、sim 序號、`next_deadline`。
5. **P4 編輯器**：如 D9。
6. **之後**：影像與點雲走 shm、plugin、fleet。

主要會修改的檔案：
- `src/graph_file.cpp`、`include/fw/graph_file.hpp`、`include/fw/container.hpp`（GraphSpec）
- `src/validate.cpp`
- `tools/fw.cpp`、`src/launch_file.cpp`、`tools/fw_container.cpp`
- `src/container.cpp`（group_loop、check_watchdogs、clock_changed、step barrier）、`src/ros/box_node.cpp`
- 新增 `src/sim/*.cpp`，以及 `CMakeLists.txt` 裡的 `fw_sim`
- `editor/src/graph_editor.ts`、`manifest.ts`
- `docs/concepts/sim.md`

每次修改函式之前，依照 CLAUDE.md 先跑 gitnexus impact。

## 驗證
- **單元測試**：
  - `apply_target` 的替換與連線刪除；bridge 照抄的埠與原本相同。
  - 綁定檢查：埠不存在、資源不存在、方向不符、wire 型別不符、in-process 型別。
  - group 與 watchdog 遇到時間倒退。
  - 暫停 10 s，watchdog 不觸發。
- **整合測試**（`tests/` 加上 mock A）：
  - realtime：mock A 以每個 physics step 發 `/clock` 加 IMU 與 joint_state；group 裡的 device bridge 每個週期讀到最新的 joint_state，致動者的命令出現在 `/r1/wheels/cmd`，2 ms 的 group 真的每 2 ms 跑一次（看統計的週期數）。
  - reset：中途 reset，所有框重新 activate，致動者執行 `SAFE_STOP(deactivate)`，之後正常恢復。
  - lockstep：同一場景跑兩次並錄下 mcap，group 的輸出逐位元相同。故意讓某個 algorithm 變慢，結果仍然相同。跨框的連線不遺失任何資料。
  - 啟動檢查：沒有 world、實例錯誤、proto 不符，各給出對應的錯誤訊息。
- **最後**用真的 Isaac 與 A 做一次端到端測試（在 A 的 repo 裡）。
