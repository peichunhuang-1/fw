[fw 教學](../README.md) › 概念

# Effector

effector 是會動到實體的 block：馬達、手臂、雲台。它只有輸入，處理函式和 algorithm 一樣在框的 worker 上執行。與只有輸入的 algorithm 不同的是，框架保證下列幾件事，不必靠每個 block 自己記得：

- 一定有**安全停止**（`SAFE_STOP`），框架在命令停止的每個時點呼叫它
- 命令中斷太久時**自動停止**（`WATCHDOG`）
- 可以有**緊急停止**的輸入（`ON_EMERGENCY`），停止後鎖住
- **重播與 job 時不驅動**，除非圖上明確打開
- 編輯器、manifest 與 `fw check` 看得出哪些 block 會動到實體

## 註冊

effector 一律是 class，檔案放在 `effectors/`：

**`effectors/wheels/wheels.cpp`**

```cpp
#include <chrono>

#include <geometry_msgs/msg/twist.hpp>
#include <std_msgs/msg/bool.hpp>

#include "fw/fw.hpp"
#include "params/wheel_params.hpp"
#include "types/serial_bus.hpp"

namespace {
class Wheels {
  public:
    void on_cmd(const geometry_msgs::msg::Twist& cmd, const WheelParams& p, fw::Write<SerialBus> bus) {
        bus->send_speed(std::min(cmd.linear.x, p.max_speed), cmd.angular.z);
    }
    bool on_estop(const std_msgs::msg::Bool& e, const WheelParams&, fw::Write<SerialBus>) { return e.data; }
    void safe_stop(fw::StopReason why, fw::Optional<const WheelParams&>, fw::Write<SerialBus> bus) {
        bus->send_speed(0, 0);
        if (why == fw::StopReason::emergency) bus->brake();
    }
};
}  // namespace

FW_REGISTER_EFFECTOR_CLASS(Wheels,
    INPUTS(("params", WheelParams, latest)),
    RESOURCES(("bus", SerialBus, write)),
    ON(("cmd", geometry_msgs::msg::Twist, trigger), &Wheels::on_cmd, USES("params", "bus")),
    ON_EMERGENCY(("estop", std_msgs::msg::Bool, trigger), &Wheels::on_estop, USES("params", "bus")),
    SAFE_STOP(&Wheels::safe_stop, USES("params", "bus")),
    WATCHDOG("cmd", std::chrono::milliseconds(200)));
```

- 每個命令輸入用 `ON` 宣告，各自一個處理函式；只有一個命令時也可以用 `INPUTS` 加 `operator()`
- 參數和 algorithm 一樣，是 FW_PARAMS 型別的 latest 輸入，以 `USES` 取用，可以熱更新（[參數](params.md)）
- 回授讀取的 driver 或 sampler 與 effector 共用同一條 serial / CAN 時，把連線做成[共享資源](resources.md)，各自 `USES`
- 不接受：`OUTPUTS`、`PERIOD` / `ON_PERIOD`、`ON_SYNC`、`ON_EOS`、`CALLS`、`SERVES`、`FW_REENTRANT`。這些和沒有 `SAFE_STOP` 一樣，都是編譯錯誤

`fw scaffold wheels --kind effector --input cmd=geometry_msgs/msg/Twist --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms --resource bus=demo/SerialBus:write` 產生上面的骨架；編輯器的 `New block…` 選 effector 也是一樣（[開發工具](../reference/tools.md)）。

## SAFE_STOP

`SAFE_STOP` 的函式是 `void fn([fw::Context&,] fw::StopReason why, <USES 的參數>)`。框架在下列時點呼叫它，每次從「驅動中」轉為「停止」只呼叫一次：

| `why` | 時點 | 之後 |
|---|---|---|
| `deactivate` | 框停止時，處理完已收到的資料之後、`ON_DEACTIVATE` 之前；沒收過命令也會呼叫 | 照常停止 |
| `error` | 命令處理函式拋出例外之後；`on_error: restart` 重建實例之前 | 下一筆命令照常處理 |
| `watchdog` | `WATCHDOG` 的埠超過時間沒有命令 | 健康狀態 degraded；下一筆命令時恢復並照常處理 |
| `emergency` | `ON_EMERGENCY` 的函式回傳 `true` | 健康狀態 error，**鎖住**：之後的命令不交給處理函式，直到下一次 activate |
| `eos` | 輸入都結束時（取代 `ON_EOS`） | block 結束 |

- 它可能在第一筆資料之前就被呼叫，所以 USES 的 latest 輸入要寫成 `fw::Optional`
- 它和命令處理函式不會同時執行，不必加鎖
- 等待中的 `SAFE_STOP` 排在這個 block 所有工作之前；緊急停止埠的資料也排在命令之前。正在執行的處理函式不會被打斷
- `SAFE_STOP` 拋出例外時，健康狀態轉為 error，訊息說明硬體可能沒有停下
- 行程當掉時框架無法呼叫它：硬體那端仍要有自己的逾時（例如馬達驅動器的 watchdog）

## Watchdog

`WATCHDOG("cmd", 200ms)`：從 activate 後收到第一筆命令起算，超過時間沒有新命令就呼叫 `SAFE_STOP(watchdog)`。時間用 ROS 時鐘（和 [input_timeout](health.md#input_timeout) 相同）。圖上可以改時間或加到其他命令埠，`0` 關閉：

```yaml
wheels: { effector: Wheels, watchdog: { cmd: 100ms } }
```

## 重播與 job

圖上有 mcap driver（任何框），或 `mode: job` 時，effector 不驅動：命令與緊急停止都不交給處理函式（命令計入統計的 `suppressed`），`SAFE_STOP` 也不呼叫。`fw check` 會給一則 note。要在重播時讓實體跟著動，在圖上寫 `actuate: true`。

是否驅動不看 `use_sim_time`：在 Gazebo 裡要驅動的是模擬的硬體。

## 統計

詳情面板與統計的 `effectors`：`drives`、`latched`、`safe_stops`（依原因）、`suppressed`、`watchdog_trips`；健康狀態的來源是 `actuator`（[健康狀態與錯誤處置](health.md)）。

要讓回授、控制與 effector 每個週期依序、固定頻率地執行，見[控制迴圈](control-loop.md)。
