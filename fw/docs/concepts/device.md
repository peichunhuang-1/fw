[fw 教學](../README.md) › 概念

# Device 與致動者

**device** 是代表一個實體連線的 block：一條 serial / CAN bus、一個馬達驅動器、一顆 IMU。它是唯一呼叫硬體的程式：開關連線、把收到的命令寫出去、讀回回授。**致動者**則是寫 device 的 block：它是一般的 algorithm，負責命令的邏輯（限速、運動學），另外宣告 `SAFE_STOP`，決定命令停止時要送給 device 的值。

拆成兩個 block，是為了讓「進出硬體的那一刻」成為一個有型別的值：

- 命令的邏輯與停止的邏輯都寫在致動者裡，換掉 device（另一個型號的驅動器、模擬器）時照樣執行
- 送給 device 的值就是一般的輸出，tap 與錄製都看得到；重播時 device 不開啟，這些值仍然記錄得到
- 框架保證下列幾件事，不必靠每個 block 自己記得：
  - 致動者一定有**安全停止**（`SAFE_STOP`），框架在命令停止的每個時點呼叫它，它送出的停止值當場寫進 device
  - 命令中斷太久時**自動停止**（`WATCHDOG`）
  - 可以有**緊急停止**的輸入（`ON_EMERGENCY`），停止後鎖住
  - **重播與 job 時不開啟 device**，除非圖上明確打開
  - 只有致動者能寫 device，`fw check` 與編輯器看得出哪些 block 會動到實體

## Device

device 一律是 class，檔案放在 `devices/`：

**`devices/wheel_bus/wheel_bus.cpp`**

```cpp
#include "fw/fw.hpp"
#include "libs/motor_driver/motor_driver.hpp"
#include "params/bus_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelBus {
  public:
    void open(const BusParams& p) { drv_.open(p.port, p.baud); }  // 失敗時拋出：框啟動失敗
    void close() { drv_.close(); }
    void read(fw::ReadContext& ctx) { ctx.emit("speeds", drv_.read_speeds(), ctx.now()); }
    void write(const MotorCommand& c) {
        if (c.brake) drv_.brake();
        else drv_.set_speeds(c.left, c.right);
    }

  private:
    motor::Driver drv_;
};
}  // namespace

FW_REGISTER_DEVICE(WheelBus,
    INPUTS(("params", BusParams, latest)),
    OUTPUTS(("speeds", WheelSpeeds)),
    ON_READ(&WheelBus::read),
    ON(("cmd", MotorCommand, trigger), &WheelBus::write),
    ON_CONFIGURE(&WheelBus::open, USES("params")),
    ON_CLEANUP(&WheelBus::close),
    PERIOD(std::chrono::milliseconds(10)));
```

- **讀**：`OUTPUTS` 是它讀到的東西，由 `ON_READ` 的函式 `void fn(fw::ReadContext& ctx, <USES 的參數>)` 以 `ctx.emit` 送出，每個輸出每次最多一筆。它在 group 裡每個週期被呼叫一次（[控制迴圈](control-loop.md)），在 group 外由框架給它一條自己的執行緒，每 `period` 呼叫一次（圖上的 `period:`，沒寫時用註冊的 `PERIOD`，兩者都沒有是載入錯誤）。它要很快返回：被呼叫時讀一次，不自己跑迴圈
- **寫**：每個 `ON((port, T, trigger), fn)` 是它寫的一個通道。值送到時，在送出端的執行緒上**當場**呼叫，不經過佇列（[寫入與讀取](#寫入與讀取)）
- **開關**：`ON_CONFIGURE` 開連線，可以 `USES` 它的參數（接到 `config://`）；`ON_CLEANUP` 關連線。`ON_ACTIVATE` / `ON_DEACTIVATE` 也可以用
- `INPUTS` 只能是 latest（參數）。只讀不寫、只寫不讀都可以，至少要有一種
- `ReadContext`：`now()` 是這次讀取排定的 ROS 時間；資料有限（模擬、讀檔）時呼叫 `eos()`，這次送的照送，之後不再讀；`report()` 與 `exceptions()` 見 [health](health.md)
- 它的所有呼叫（讀、寫、生命週期）不會同時執行，不必加鎖
- 不接受：`SAFE_STOP`、`WATCHDOG`、`ON_EMERGENCY`（屬於寫它的致動者）、`RESOURCES`、`ON_PERIOD`、`ON_SYNC`、`ON_EOS`、`CALLS`、`SERVES`、`OPTIONS`；`ON` 不接受 `EMITS`。這些都是編譯錯誤

相機這類事件驅動、讀取會阻塞的來源不適合 device：device 的讀必須很快返回，因為它和寫共用同一個時段。這類來源寫成 [driver](driver.md)。

## 致動者

致動者是有 `SAFE_STOP` 的 algorithm class：

**`algorithms/wheel_motors/wheel_motors.cpp`**

```cpp
#include <algorithm>
#include <chrono>

#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/wheel_params.hpp"
#include "types/wheels.hpp"

namespace {
class WheelMotors {
  public:
    void on_cmd(const WheelSpeeds& cmd, const WheelParams& p, fw::Optional<MotorCommand>& out) {
        out = MotorCommand{std::clamp(cmd.left, -p.max_speed, p.max_speed),
                           std::clamp(cmd.right, -p.max_speed, p.max_speed), false};
    }
    bool on_estop(const std_msgs::msg::Bool& e) { return e.data; }
    void safe_stop(fw::StopReason why, fw::Optional<MotorCommand>& out) {
        out = MotorCommand{0, 0, why == fw::StopReason::emergency};  // 緊急停止時也煞車
    }
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(WheelMotors,
    INPUTS(("params", WheelParams, latest)),
    OUTPUTS(("out", MotorCommand)),
    ON(("cmd", WheelSpeeds, trigger), &WheelMotors::on_cmd, USES("params"), EMITS("out")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &WheelMotors::on_estop),
    SAFE_STOP(&WheelMotors::safe_stop, EMITS("out")),
    WATCHDOG("cmd", std::chrono::milliseconds(200)));
```

```yaml
blocks:
  wheels: { device: WheelBus }
  motors: { algorithm: WheelMotors }
edges:
  - config://bus.yaml    -> wheels.params
  - config://wheels.yaml -> motors.params
  - motors.out           -> wheels.cmd
```

- `SAFE_STOP` 與命令的處理函式一樣以 `EMITS` 宣告它送出的輸出。它送出的值當場寫進 device，在框停止時也一樣（資料已經不再流動，但送給 device 的值例外）
- 只有一個命令時也可以用 `INPUTS` 加 `operator()`；`SAFE_STOP` 與 `WATCHDOG` 不算處理函式
- `ON_EMERGENCY` 與 `WATCHDOG` 需要 `SAFE_STOP`；有 `SAFE_STOP` 時不能有 `ON_EOS`（由 `SAFE_STOP(eos)` 取代）；`ON_EMERGENCY` 不接受 `EMITS`，它回傳 `true` 時由 `SAFE_STOP(emergency)` 送出停止值。這些都是編譯錯誤
- 其他和一般的 algorithm 一樣：可以有其他輸出、資源、`ON_PERIOD`、`CALLS`

是不是寫 device 由圖決定，所以下列規則在載入時與 `fw check` 檢查：

- 直接連到 device 寫通道的 block 必須有 `SAFE_STOP`，而且 `SAFE_STOP` 要 EMITS 那個輸出。中間不能插沒有 `SAFE_STOP` 的 block（例如 `fw/Gate`）
- 寫 device 的 block 必須和 device 在同一個框

`fw scaffold wheel_bus --kind device --input params=demo/BusParams:latest --input cmd=demo/MotorCommand --output speeds=demo/WheelSpeeds --period 10ms` 與 `fw scaffold wheel_motors --kind algorithm --input cmd=demo/WheelSpeeds --output out=demo/MotorCommand:device --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms` 產生上面兩個骨架（[開發工具](../reference/tools.md)）。

## SAFE_STOP

`SAFE_STOP` 的函式是 `void fn([fw::Context&,] fw::StopReason why, <USES 的參數>, <EMITS 的輸出>)`。框架在下列時點呼叫它，每次從「驅動中」轉為「停止」只呼叫一次：

| `why` | 時點 | 之後 |
|---|---|---|
| `deactivate` | 框停止時，處理完已收到的資料之後、`ON_DEACTIVATE` 之前；沒收過命令也會呼叫 | 照常停止 |
| `error` | 命令處理函式拋出例外之後；寫 device 失敗之後；`on_error: restart` 重建實例之前 | 下一筆命令照常處理 |
| `watchdog` | `WATCHDOG` 的埠超過時間沒有命令 | 健康狀態 degraded；下一筆命令時恢復並照常處理 |
| `emergency` | `ON_EMERGENCY` 的函式回傳 `true` | 健康狀態 error，**鎖住**：之後的命令不交給處理函式，直到下一次 activate |
| `eos` | 輸入都結束時（取代 `ON_EOS`） | block 結束 |

- 它可能在第一筆資料之前就被呼叫，所以 USES 的 latest 輸入要寫成 `fw::Optional`
- 停止值的時間戳記是當下的 ROS 時間，但不早於 activate 以來它處理過的最後一筆命令：模擬時 ROS 時鐘可能比資料晚一步，停止值因此不會讓它送出的時間倒退
- 它和命令處理函式不會同時執行，不必加鎖
- 等待中的 `SAFE_STOP` 排在這個 block 所有工作之前；緊急停止埠的資料也排在命令之前。正在執行的處理函式不會被打斷
- `SAFE_STOP` 拋出例外，或它送出的停止值寫不進 device 時，健康狀態轉為 error，訊息說明硬體可能沒有停下
- 行程當掉時框架無法呼叫它：硬體那端仍要有自己的逾時（例如馬達驅動器的 watchdog）

## Watchdog

`WATCHDOG("cmd", 200ms)`：從 activate 後收到第一筆命令起算，超過時間沒有新命令就呼叫 `SAFE_STOP(watchdog)`。時間用 ROS 時鐘（和 [input_timeout](health.md#input_timeout) 相同），模擬時間暫停時不會觸發。超時通常由框架的 timer 發現；timer 來不及檢查時（例如整個程序或 VM 被暫停，恢復後新命令先到），由這筆命令發現：先 `SAFE_STOP(watchdog)`、寫入停止值，再處理這筆命令，結果與 timer 先發現相同。圖上可以改時間或加到其他命令埠，`0` 關閉：

```yaml
motors: { algorithm: WheelMotors, watchdog: { cmd: 100ms } }
```

時間的選擇：watchdog 是為了命令來源停了、斷了的時候讓馬達停下，所以至少要是命令週期的數倍（例如 group 週期的 5 倍以上），而且要大於這台機器上可能的排程停頓。致動者在 group 裡時，比對 group 詳情面板的**最長間隔**：它超過 watchdog 的時間，watchdog 就會觸發。一般排程、CPU 忙碌的機器上（包含 VM），偶爾觸發是預期中的行為，下一筆命令就恢復；要避免它，請給 group 設 `rt_priority`，或把時間放寬（[抖動與超時](control-loop.md#抖動與超時)）。

## 寫入與讀取

- 送到 device 寫通道的值在**送出端的執行緒上當場寫入**：致動者的處理函式返回、輸出送出時，device 的函式就被呼叫，完成後才繼續。在 group 裡，寫入因此發生在同一個週期之內，順序是確定的
- 同一個 device 的讀、寫與生命週期回呼不會同時執行。device 忙碌時（例如另一條執行緒正在送緊急停止的停止值），寫入端等它完成
- 寫入拋出例外：計入 device 的 `write_errors`，寫它的致動者 `SAFE_STOP(error)`。若致動者已經停止（寫不進去的正是停止值），健康狀態轉為 error，訊息說明硬體可能沒有停下
- 讀取拋出例外：依 device 的 `on_error` 處理；在 group 裡，這個週期剩下的成員不跑，group 內的致動者 `SAFE_STOP(error)`

## 重播與 job

圖上有 mcap driver（任何框），或 `mode: job` 時，device **不開啟**：它的生命週期回呼、讀與寫都不呼叫，送給它的值計入統計的 `suppressed`。致動者照常執行，所以它送出的值仍然出現在 tap 與錄製中。會讀的 device 在 activate 時直接結束（沒有東西可讀），job 因此能夠結束。`fw check` 會給一則 note。要在重播時讓實體跟著動，在 device 上寫 `actuate: true`：

```yaml
wheels: { device: WheelBus, actuate: true }
```

是否開啟不看 `use_sim_time`：在模擬器裡要驅動的是模擬的硬體。

## 統計

詳情面板與統計的 `actuators`：`latched`、`safe_stops`（依原因）、`latched_commands`（鎖住期間沒有交給處理函式的命令）、`watchdog_trips`；健康狀態的來源是 `actuator`（[健康狀態與錯誤處置](health.md)）。`devices`：`drives`（是否開啟）、`writes`、`write_errors`、`reads`、`read_errors`、`suppressed`。

要讓讀回授、計算、致動每個週期依序、固定頻率地執行，見[控制迴圈](control-loop.md)。
