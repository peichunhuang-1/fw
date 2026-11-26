# 設計草稿：與 Isaac Sim 嫁接

> 狀態：2026-11-26，branch `feat/effector`。設計已定。P0 已完成：協定 [`fw/docs/reference/sim-protocol.md`](../../fw/docs/reference/sim-protocol.md)（英文版在 `en/`）、mock A [`fw/tools/fw_sim_mock.py`](../../fw/tools/fw_sim_mock.py)、範例機器人 `fw/tests/fixtures/sim/rover/robot.yaml`。P1 起尚未實作。

## Context

fw 要能接上 Isaac Sim。這件事的出發點是：
- **世界由另一個套件 A 負責。** A 是 VSCode extension，在 docker 裡跑 Isaac。
- **機器人放在獨立的 repo**，由 A 用 open folder 匯入。
- **fw 專案不新增資料夾**，只「連進」世界：用框架內建的 sim block 當 driver、sampler、effector。
- **兩種運行模式**：realtime（非決定性）與 lockstep（決定性）。
- **同一張圖用 `--target sim` 切換**，不另寫一張模擬用的圖。

本文件是設計與分階段實作計畫，A 本身在另一個 repo，這裡只定義 A 必須遵守的協定，並提供一個 mock A 做測試。

## 現況（探查結果）

### 時鐘
- `use_sim_time` 由 `tools/fw_container.cpp:376` 設為 ROS 參數。
- 時鐘一動，jump callback（`src/ros/box_node.cpp:169`）就呼叫 `Container::clock_changed()`（`src/container.cpp:6887`），它會 `kick_timer()` 並喚醒所有 group。
- **PERIOD**（`process_ticks`，`container.cpp:4817`）：在模擬時間下靠 kick 推進。時間倒退時已有處理：PERIOD 重新起算、sync reset、BT 計時器清除（`:4820-4848`）。
- **group 與 sampler**（`group_loop`，`:5515`）：每 5 ms 輪詢一次時鐘，落後就跳過（`:5566`）。**時間倒退沒有處理**：`next` 還停在舊的時間，group 會卡住，直到模擬時間追回來。
- **WATCHDOG 與 input_timeout**：用 ROS 時鐘量測。暫停時不會觸發（`left` 不會變成負的），這正是我們要的。但時間倒退時也沒有處理，兩者等於失效，直到時間追回。
- driver 的 `sleep_for` / `sleep_period` 用的是 steady 時鐘（`:5182`）。

### lossless 重播
- 現有的 `wait_idle()`（`container.cpp:5204`）只等**自己這個框**的 `outstanding` 與 tap 佇列歸零。跨框的資料沒有背壓，也沒有確認（`set_lossless` 在 `:5216` 只會發出警告）。
- 它還有兩個漏洞：
  1. PERIOD 的 tick 在被 claim 之前，`outstanding` 就已經是 0（race）。
  2. group 的週期完全不計入 `outstanding`。

### 生命週期
- `Container::activate`（`:6283`）會重設 watchdog、effector 的鎖、sync、健康狀態、EOS，並重啟 timer、driver、group。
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

### D3. namespace 與多台機器人
- A 匯入機器人時替每個**實例**取一個 namespace（`r1`、`r2`），同一份 `robot.yaml` 可以有多個實例。A 會持續發布 `/fw_sim/world`（latched JSON），內容是每個實例的 namespace、它用的 robot.yaml、各感測器的 topic，以及 `proto` 版本。
- topic 的命名規則固定為 `/<ns>/<sensor>` 與 `/<ns>/<actuator>/cmd`。
- **一次 `fw launch` 對應一台機器人實例**：
  - 圖檔頂層寫 `sim: { robot: rover, instance: r1 }`，啟動時可以用 `fw launch g.graph.yaml --target sim --instance r2` 覆寫。
  - 如果 `/fw_sim/world` 裡同一種機器人有好幾台而圖上沒指定實例，就報錯並列出可選的實例。編輯器在這時給一個下拉選單。
- **必要的配套**：同一張圖同時啟動兩次時，兩次啟動的框 node 名稱與 `/fw/<框>/...` topic 會撞名。sim target 下，整次啟動的 ROS namespace 一律加上實例名（`/r1/...`）。shm ring 的名稱也要加上實例名。
- 一張圖同時控制多台機器人（fleet）不在這一版的範圍。

### D4. 一張圖用 tag 切換：`--target sim`
**圖檔語法**
```yaml
sim: { robot: rover, instance: r1, mode: realtime }   # 頂層；mode: realtime | lockstep
boxes:
  sense:
    blocks:
      imu:    { driver: my_imu_driver, sim: { driver: fw/sim/Imu, sensor: imu } }
      truth:  { driver: fw/sim/GroundTruth, link: base_link, targets: [sim] }
  ctl:
    blocks:
      wheels: { effector: Wheels, sim: { effector: fw/sim/JointVelocity, actuator: wheels } }
```
- block 上的 `sim:` 寫替代用的種類與型別，再加上綁定（`sensor:`、`actuator:`、`link:`）。
- `targets: [sim]` 表示這個 block 只在 sim 存在。target 不符時，block 和它的連線都不載入。

**實作**
- 照 `--profile` 的路徑加一個 `--target real|sim`：
  1. `tools/fw.cpp`：`check` 與 `launch` 解析參數。
  2. `src/launch_file.cpp`：寫入 launch 參數。
  3. `tools/fw_container.cpp`：傳給每個框。
  4. `GraphSpec::target`。
- 差別在於 profile 只影響連線，target 要在 **`resolve()` 之前**替換 block 的種類與型別。做法是在 `graph_file.cpp` 解析出兩種變體，再由一個 `apply_target()` 在 resolve 之前改寫 `GraphSpec`。
- 預設 target 是 `real`，不寫就和現在完全一樣。

**`fw check` 對兩個 target 各跑一次 resolve**，另外再檢查：
- 有 `sim:` 替代的 block，兩邊的埠（名稱、型別、trigger/latest、STREAM）必須一致。這需要在 `validate.cpp` 新增一個比對兩個 descriptor 的函式。
- `targets: [sim]` 的 block 被拿掉後，若有其他 block 的 trigger 輸入變成沒有連線，給出警告。
- sim target 下仍然使用實體硬體 driver 或 effector（沒有寫 `sim:`）的 block，effector 一律是錯誤，driver 給警告。
- `sensor:` 與 `actuator:` 的名稱要存在於 robot.yaml 裡，種類也要相符。

**sim target 自動帶入的設定**
- `use_sim_time: true`。
- 接收 reset（D6）。
- `/clock` 啟動檢查（D8）。
- namespace（D3）。

### D5. 內建 sim block（新的函式庫 `fw_sim`）
- 註冊在框架裡，以 package `fw` 匯出 manifest，寫法照 `fw_tf`。名稱中有 `/`，所以要手工組 descriptor，或在 `FW_DETAIL_REGISTER` 裡覆寫名稱。
- 內部用 ROS 訂閱與發布，**對外的種類仍是 driver、sampler、effector**，所以 group、watchdog、SAFE_STOP 的規則全部照舊。
- 第一批：
  - driver：`fw/sim/Imu`、`fw/sim/Camera`（Image 加 CameraInfo）、`fw/sim/Depth`、`fw/sim/Lidar`（PointCloud2 / LaserScan）、`fw/sim/Odometry`、`fw/sim/GroundTruth`（PoseStamped / Odometry，`link:`）。
  - sampler：`fw/sim/JointState`，在 group 裡取這一步最新的值。
  - effector：`fw/sim/JointPosition`、`fw/sim/JointVelocity`、`fw/sim/JointEffort`、`fw/sim/BaseTwist`。
- effector 的行為和實機完全一樣：命令照送，`SAFE_STOP` 送零命令，watchdog 照常運作。框架不替模擬另外加任何特別的保護。
- **plugin 的接口先留著**：`fw/sim/Topic`（泛型 driver）與 `fw/sim/Command`（泛型 effector），埠的型別由連線決定（generic），topic 用 robot.yaml 裡 `kind: custom` 的項目指定。Isaac 端怎麼產生資料，是 plugin 自己的事（之後再做）。
- **頻寬**：傳輸被封在 block 內部，使用者的圖只看得到 `sensor_msgs/Image` 這類型別。之後要把影像或點雲改走共享記憶體、零拷貝，只需要改 `fw_sim` 與 A，使用者的圖和程式不用動，所以之後再改的成本不高。前提是第一版就不讓使用者直接用 `ros:` 去接 Isaac 的 topic。

### D6. Reset（時間倒退）
- 只要是 sim target，每個框都會訂閱 `/fw_sim/control`，使用者不需要寫任何東西。
- 流程：
  1. A 暫停物理，發出 `{op: reset, epoch: e+1}`。
  2. 每個框執行 `deactivate()`。這時 effector 的 `SAFE_STOP(deactivate)` 照常送出零命令。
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
3. **sim 的資料也要算進 done。** A 的 step 訊息 `{op: step, epoch, k, t, sent: {topic: seq}}` 要列出這一步發了哪些感測器資料。sim block 收到相同的序號之後，才算收齊。effector 送給 A 的命令，則在 done 裡附上 `{cmd_topic: seq}`，A 收到之後才 step。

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

### D9. 編輯器（依照 memory：新功能要有編輯器的建立流程）
- 圖的分頁標題列加一個 **target 切換**（real / sim）。切到 sim 時，節點顯示 sim 的替代型別，只在 sim 存在的 block 以淡色顯示在 real 上。
- 頂層的 `sim:` 設定：
  - **Open robot…**：選 robot.yaml。
  - instance 下拉選單：在線上時讀 `/fw_sim/world`。
- block 的詳情面板加 **Sim binding**：從 robot.yaml 裡種類相符的感測器或致動器挑一個，自動填入 `sim:`。
- New block 加上 sim block，並可以從 robot.yaml 一鍵產生整組 sim 綁定，包括 ground truth。

---

## 分階段實作
1. **P0 契約**（已完成）：寫 `docs/reference/sim-protocol.md`（控制面 JSON、topic 命名、world、hello、reset、step、done）與 robot.yaml 的 schema。寫一個 **mock A**（`tools/fw_sim_mock.py`，rclpy），用來在沒有 Isaac 的情況下測試。
2. **P1 realtime**：
   - `fw_sim` 函式庫，包含第一批 sim block 與 GroundTruth。
   - 圖檔的 `sim:` 與 `targets:`，以及 `--target`、`--instance`。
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
  - `apply_target` 的替換與連線刪除。
  - 埠的比對（相同的通過；trigger 對 latest、STREAM 不同的會報錯）。
  - group 與 watchdog 遇到時間倒退。
  - 暫停 10 s，watchdog 不觸發。
- **整合測試**（`tests/` 加上 mock A）：
  - realtime：mock A 以每個 physics step 發 `/clock` 加 IMU 資料，2 ms 的 group 真的每 2 ms 跑一次（看統計的週期數）。
  - reset：中途 reset，所有框重新 activate，effector 收到 `SAFE_STOP(deactivate)`，之後正常恢復。
  - lockstep：同一場景跑兩次並錄下 mcap，group 的輸出逐位元相同。故意讓某個 algorithm 變慢，結果仍然相同。跨框的連線不遺失任何資料。
  - 啟動檢查：沒有 world、實例錯誤、proto 不符，各給出對應的錯誤訊息。
- **最後**用真的 Isaac 與 A 做一次端到端測試（在 A 的 repo 裡）。
