# 設計草稿：device 取代 effector 與 sampler

> 狀態：2026-11-26，branch `feat/effector`。設計已確認（寫入像輸出、effector 與 sampler 完全移除、device 是 block、group 自己是時鐘、§3 兩點）。**三期都已實作**。第三期：編輯器（New block 的 device 問答，以及 algorithm 加埠時的「Add an output to a device」：寫 device 的 algorithm 不是另一個種類，`fw scaffold` 也改成 `--output <埠>=<型別>:device`，沒有 `--kind actuator`；group 檢查、詳情面板、kind 色條）、`tools.md` 與 tours 的腳本；畫布圖 `ui-canvas-stage11*` 已重畫。真實 VS Code 的截圖 `ui-wizard-watchdog`、`ui-run-group`、`ui-run-estop` 已用 `s11a`、`s11b` 腳本重拍（2026-11-26），教學裡的 `ui-wizard-effector` 已拿掉。
>
> 第一期與草稿不同之處：device 沿用既有子句，不另立 `WRITES` / `READS`：`OUTPUTS` 加 `ON_READ(&Cls::fn)` 是讀，每個 `ON((port, T, trigger), fn)` 是寫，`ON_CONFIGURE` / `ON_CLEANUP` 開關連線（`fw/device.hpp`）。`ekf_nav` 第 11 步的程式已改（`devices/WheelBus`、`algorithms/WheelMotors`），教學文字尚未改。
> 緣由：模擬器嫁接（[2026-11-26-plan-isaac-sim.md](2026-11-26-plan-isaac-sim.md)，暫緩）要在實機與模擬之間抽換「碰到硬體的那一刻」。現在抽換的單位是整個 effector，寫在 effector 裡的邏輯（限速、運動學）和 `SAFE_STOP` 會一起被換掉，模擬時不會執行。要讓抽換只發生在「進出硬體的那個值」，就要把這一刻從 block 裡拆出來，成為一個獨立的 block：**device**。

## 0. 結論

- **device 是一種 block**，代表一個實體連線，例如一條 serial bus 或一個馬達驅動器。
  - 它的**寫通道是輸入**（命令），**讀通道是輸出**（回授），在圖上和其他 block 一樣牽線。
  - 它是唯一呼叫 SDK 的程式：開關連線、把收到的命令送出去、讀回回授。
- **algorithm 只用一般的埠**接 device，不需要知道後端是什麼。實機與模擬之間只抽換 device，其他 block 一行都不用改。
- **group 就是 ros2_control 的迴圈**：每個週期先讀 group 內所有 device 的讀通道，再依序執行 algorithm，寫給 device 的值在產生的當下送出。
- **effector 與 sampler 兩個種類取消。**
  - effector 的保證改掛在「直接寫 device 的 block」（下稱**致動者**）上：`SAFE_STOP` 必填、`WATCHDOG`、`ON_EMERGENCY` 都照舊。重播時改成不開啟 device。
  - sampler 原本做的換算改由 group 內的 algorithm 負責。
- 剩下的 block 種類：algorithm、driver（事件驅動、阻塞讀取、讀檔）、device，再加上原本就有的 ros、plugin、resource、behavior。

## 1. 現況（探查結果）

### effector、sampler 與資源
- effector 是 `BlockKind::effector`，宣告方式是 `FW_REGISTER_EFFECTOR(_CLASS)`，有 `SAFE_STOP`、`WATCHDOG`、`ON_EMERGENCY` 三個子句，不能有 `OUTPUTS`。
- sampler 是 `BlockKind::sampler`，每個 group 至少要有一個，它是週期的起點。
- 硬體連線目前做成資源：`ekf_nav` 的 `Motors` 由 `wheel_encoder` 與 `WheelMotors` 共用。
- 資源只有預設建構和 `fw_save` / `fw_load`（`descriptor.hpp:162` 的 `ResourcePortDesc`），**沒有開關連線的生命週期，也讀不到設定**（例如 port 的路徑）。device 正好補上這個缺口。資源之後只用於共享資料，例如地圖。

### 程式分布
- effector 的相關程式集中在 `src/container.cpp`（約 106 處：safe stop 的排程、watchdog、鎖住、suppressed）、`include/fw/register.hpp`（約 92 處）、`src/validate.cpp`、`tools/fw.cpp`（scaffold）與 `editor/src/new_block.ts`。
- sampler 與 group 的程式在 `include/fw/sampler.hpp`、`container.cpp` 的 `group_loop`，以及 `editor/src/group_check.ts`。
- 相關測試是 `tests/test_effector.cpp`、`test_group.cpp`、`compile_fail.cpp`。

### impact
| 符號 | 風險 | 說明 |
|---|---|---|
| `post_safe_stop` | LOW | 2 個直接呼叫者 |
| `check_watchdogs` | LOW | 只有 timer 的 `health_due` 呼叫它 |
| `runs_handlers` | **CRITICAL** | manifest、validate、container 的排程都用它決定哪些種類要執行處理函式。移除 effector 與 sampler、加入 device 時要逐一確認 |

## 2. 設計

### 2.1 device 的註冊
```cpp
// devices/wheel_bus/wheel_bus.cpp
class WheelBus {
  public:
    void open(const BusParams& p);                   // configure：開連線；拋出時框啟動失敗
    void close();                                    // cleanup
    void write_cmd(const ekf_nav::MotorCommand& c);  // 寫通道：收到命令就呼叫
    ekf_nav::WheelSpeeds read_speeds();              // 讀通道：每個週期呼叫一次，要很快返回
};
FW_REGISTER_DEVICE(WheelBus, PARAMS(BusParams),
    OPEN(&WheelBus::open), CLOSE(&WheelBus::close),
    WRITES(("cmd", ekf_nav::MotorCommand), &WheelBus::write_cmd),
    READS(("speeds", ekf_nav::WheelSpeeds), &WheelBus::read_speeds),
    PERIOD(std::chrono::milliseconds(10)));   // 不在 group 時多久讀一次；圖上可用 period: 覆寫
```
- 檔案放在 `devices/`，取代 `effectors/` 與 `samplers/`。資料夾少了一個。
- 同一個 device 的所有呼叫（open、close、寫、讀）都不會同時執行。後端不必自己加鎖，回授與命令共用一條線的情況也自然成立。
- `WRITES` 的通道是 trigger 輸入，佇列深度 1，只保留最新的一筆命令。`READS` 的通道是輸出。
- 讀取只做「被呼叫時讀一次」（pull）。相機這類事件驅動、會阻塞的來源仍然寫成 driver。

### 2.2 圖上
```yaml
boxes:
  ctl:
    blocks:
      wheels: { device: WheelBus }
      conv:   { algorithm: wheel_speeds }   # 原本 sampler 裡的換算
      speed:  { algorithm: speed_pid }
      motors: { algorithm: WheelMotors }
edges:
  - config://bus.yaml -> wheels.params
  - wheels.speeds -> conv.raw
  - conv.speeds   -> speed.speeds
  - speed.cmd     -> motors.cmd
  - motors.out    -> wheels.cmd
  - estop.stop    -> motors.estop
groups:
  drive_loop: { period: 10ms, blocks: [wheels, conv, speed, motors] }
```
- **device 在 group 內**：每個週期開始時，group 讀它所有的讀通道並送出，接著依連線的順序執行其他成員。寫通道收到值時，在 group 的執行緒上當場寫入。
- **device 在 group 外**：框架為它開一條執行緒，每 `period` 讀一次讀通道，行為等同週期性的 driver。寫通道收到值時，在 worker 上寫入。
- **重播與 job 時 device 不開啟**：不讀也不寫，處理函式照常執行，寫給它的值計入 `suppressed`。要在重播時也驅動，在 device 上寫 `actuate: true`。

### 2.3 致動者
**直接連到 device 寫通道的 block** 就是致動者。它是一般的 algorithm，只多了以下規則：

```cpp
class WheelMotors {
  public:
    void on_cmd(const ekf_nav::WheelSpeeds& cmd, const DriveParams& p, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{clamp(cmd.left, p), clamp(cmd.right, p), false};
    }
    bool on_estop(const std_msgs::msg::Bool& e) { return e.data; }
    void safe_stop(fw::StopReason why, fw::Optional<ekf_nav::MotorCommand>& out) {
        out = ekf_nav::MotorCommand{0, 0, why == fw::StopReason::emergency};
    }
};
FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("params", DriveParams, latest)),
    OUTPUTS(("out", ekf_nav::MotorCommand)),
    ON(("cmd", ekf_nav::WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("params"), EMITS("out")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &WheelMotors::on_estop),
    SAFE_STOP(&WheelMotors::safe_stop, EMITS("out")),
    WATCHDOG("cmd", std::chrono::milliseconds(50)));
```

- **`SAFE_STOP` 就是送出一個值**：它 EMITS 一般的輸出，值經由連線送到 device。停止的邏輯是使用者寫的，換成模擬的後端時也一樣會執行。
- 寫給 device 的值就是一般的輸出，所以 tap 和錄製都看得到。重播時 device 沒有開啟，這些值仍然會被記錄，可以拿來比對「本來會送出什麼」。
- `SAFE_STOP`、`WATCHDOG`、`ON_EMERGENCY` 這三個子句，任何 algorithm 都可以宣告。
- 是不是致動者要看圖才知道，所以規則由 `fw check` 與載入時檢查：
  - 直接連到 device 寫通道的 block，必須有 `SAFE_STOP`，而且 `SAFE_STOP` 要 EMITS 那個輸出。違反時是載入錯誤，例如「`motors.out` 寫給 device `wheels.cmd`，但 `WheelMotors` 沒有 `SAFE_STOP`」。
  - 中間不能插不帶 `SAFE_STOP` 的 block，所以內建的 `fw/Gate` 這類 block 不能直接接到 device。
- `SAFE_STOP` 的呼叫時點（deactivate、error、watchdog、emergency、eos）、鎖住直到下次 activate、緊急停止的資料不等週期，全部照舊。
- 致動者有 `SAFE_STOP` 時不能有 `ON_EOS`，由 `SAFE_STOP(eos)` 取代。

### 2.4 group 的規則（改寫）
- 成員可以是 device 或 algorithm。driver 自己跑迴圈，所以仍然不能放進 group。
- **group 自己就是時鐘。** 每個週期依序：
  1. 讀 group 內所有 device 的讀通道並送出。
  2. 呼叫成員的 `PERIOD` / `ON_PERIOD` 處理函式。
  3. 收到資料的成員依連線順序執行；寫給 device 的值當場寫入。
- 在 group 內，`PERIOD` / `ON_PERIOD` 的意思是**每個週期呼叫一次**，註冊時寫的週期不使用（原本 group 內禁止 `PERIOD`）。所以沒有回授的開迴路 group 也能成立，例如「軌跡產生器（`ON_PERIOD`）→ 致動者 → device」。
- 至少要有一個每個週期都會執行的成員，也就是帶讀通道的 device 或有 `PERIOD` 的成員；否則沒有任何東西會被執行，`fw check` 報錯。這條取代原本「至少一個 sampler」的規則。
- device 是 group 的成員時，**直接連到它的 block 都必須在同一個 group 裡**。這樣讀寫只會發生在 group 的執行緒上，順序是確定的。唯一的例外是緊急停止：它接在致動者上，不是接在 device 上。
- 抖動量測、`rt_priority`、`cpu`、成員出錯時的處理全部照舊。成員拋出例外時，group 內的致動者執行 `SAFE_STOP(error)`，它送出的停止值在同一個週期內寫入 device。

### 2.5 device 本身的錯誤
- **open 失敗**：框啟動失敗。
- **寫入拋出例外**：寫入它的那個致動者執行 `SAFE_STOP(error)`。如果停止值也寫不進去，健康狀態轉為 error，訊息說明硬體可能沒有停下（沿用現有的訊息）。
- **讀取拋出例外**：依 device 的 `on_error` 處理；在 group 內時，這個週期剩下的成員不執行，致動者執行 `SAFE_STOP(error)`。

### 2.6 移除的東西
- `BlockKind::effector`、`BlockKind::sampler`。
- `FW_REGISTER_EFFECTOR(_CLASS)`、`FW_REGISTER_SAMPLER(_CLASS)`、`fw::SampleContext`。
- 圖上的 `effector:`、`sampler:` 鍵，以及 effector 上的 `actuate`（移到 device 上）。
- `effectors/`、`samplers/` 資料夾。
- 前期開發，不留相容的別名。ABI 升為 12。

## 3. 已確認的規則（2026-11-26 使用者同意）
- **group 的 device 不能被 group 外的 block 直接連到**（§2.4）：這樣讀寫只發生在 group 的執行緒上，順序是確定的。緊急停止接在致動者上，不受這條限制。
- **致動者和 device 之間不能插沒有 `SAFE_STOP` 的 block**（§2.3）：例如 `fw/Gate` 不能直接接 device。
- **group 外的寫入**：device 不在 group 內時，寫入發生在 worker 上，與 device 自己的讀取執行緒互斥。這個行為等同原本的「資源加 effector」，應該沒問題。

## 4. 分期
1. **核心**：
   - `FW_REGISTER_DEVICE`、`BlockKind::device`，以及它的生命週期、互斥、group 內外的讀寫、重播不開啟。
   - 任何 algorithm 都可以宣告 `SAFE_STOP`、`WATCHDOG`、`ON_EMERGENCY`；致動者的載入檢查。
   - 改寫 group 的規則。
   - 移除 effector 與 sampler。
   - 測試：`test_effector.cpp` 改寫為 `test_device.cpp`，並改寫 `test_group.cpp`。
2. **範例與文件**：
   - `ekf_nav` 第 11 步改用 `WheelBus` device，模擬的一階延遲搬進後端。
   - `effector.md` 改寫為 `device.md`；更新 `control-loop.md`、`project.md`、`macros.md`、`graph-file.md`、`builtin-blocks.md`（若有影響）。
   - `fw scaffold --kind device`。
3. **編輯器**：
   - New block 新增 device 的問答；algorithm 的問答加入 `SAFE_STOP` / `WATCHDOG` / `ON_EMERGENCY` 的選項，取代原本 effector 的問答。
   - 畫布上的 device 節點。
   - New group 的檢查改寫。
   - 重做 tours 的截圖。

## 5. 驗證
- 原本 effector 的行為全部改由致動者測試，並且通過：
  - safe stop 的每個時點。
  - watchdog。
  - 鎖住。
  - group 內的 `SAFE_STOP(error)`。
  - 重播的 suppressed。
- 新增的測試：
  - device 的 open 失敗時，框啟動失敗。
  - 寫入失敗時執行 `SAFE_STOP(error)`；停止值也寫不進去時，健康狀態為 error。
  - 重播時 device 不開啟，寫給它的值仍出現在 tap 裡。
  - group 每個週期依序完成「讀、計算、寫」，且讀與寫不會同時進入後端。
  - device 在 group 外時，依 `period` 讀取。
  - 載入錯誤：
    - 致動者沒有 `SAFE_STOP`，或 `SAFE_STOP` 沒有 EMITS 那個輸出。
    - group 的 device 被 group 外的 block 直接連到。
    - group 裡沒有任何每個週期都會執行的成員（既沒有帶讀通道的 device，也沒有 `PERIOD` 的成員）。
  - 開迴路的 group（`ON_PERIOD` → 致動者 → device）每個週期都會執行一次。
- `ekf_nav` 第 11 步的 tour 與 `fw check` 通過。`colcon build` 與完整的測試在 `fw-dev:humble` 容器裡跑過。
