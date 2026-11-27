[fw 教學](../README.md) › 概念

# Driver

driver 是主動產生資料的 block，感測器一律以 driver 實作。框架為每個 driver 建立一條執行緒並呼叫它的函式；函式的簽名只有一種：

```cpp
void name(fw::DriverContext& ctx);
```

## 第一個 driver

`ekf_nav` 的輪速計每秒送出 50 筆里程計訊息：

**`drivers/wheel_fake/wheel_fake.cpp`**

```cpp
#include <chrono>

#include <nav_msgs/msg/odometry.hpp>

#include "fw/fw.hpp"
#include "drivers/truth.hpp"
#include "params/fake_params.hpp"

namespace {
void wheel_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(2);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        nav_msgs::msg::Odometry o;
        o.header.frame_id = "odom";
        o.child_frame_id = "base_link";
        o.twist.twist.linear.x = tr.v * (1 + n(rng));
        o.twist.twist.angular.z = tr.w + n(rng);
        ctx.emit("odom", std::move(o), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(wheel_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200))));
```

`FW_REGISTER_DRIVER` 的第一個參數是函式名稱，同時也是 block 的註冊名稱。driver 只有輸出埠；`PARAMS(T)` 另外為它加上一個名為 `params` 的參數埠（[參數](params.md)）。每個埠以一組括號描述，外層再包一層 `OUTPUTS(...)`，兩層括號皆不可省略。

圖上以 `driver:` 鍵引用它，並把參數檔接到 `params` 埠：

```yaml
boxes:
  sense:
    blocks:
      wheel: { driver: wheel_fake }
edges:
  - config://sensors/wheel.yaml -> wheel.params
```

## DriverContext

driver 透過 `fw::DriverContext` 與框架互動：

| 成員 | 用途 |
|---|---|
| `ctx.ok()` | 是否應繼續執行。回傳 `false` 表示框正在停止，迴圈必須結束 |
| `ctx.sleep_for(d)` | 等待一段時間，被要求停止時提早返回；回傳值同 `ok()` |
| `ctx.sleep_period(period)` | 固定頻率的迴圈用：等到上一次應該醒來的時刻再加一個週期（第一次從現在起算），所以每一輪的工作時間與晚醒不會累加到週期上。落後超過一個週期時從現在重新起算，不補送。停止時的行為與回傳值同 `sleep_for` |
| `ctx.emit("埠", 值, 時間戳記)` | 送出一筆資料。時間戳記為必填 |
| `ctx.emit("埠", Msg<T>)` | 送出一筆現成的訊息 |
| `ctx.eos()` | 宣告資料已全部送完，之後不得再 `emit` |
| `ctx.params<T>()` | 取得目前的參數，回傳 `Msg<T>` |

等待必須使用 `ctx.sleep_period` 或 `ctx.sleep_for`，不可使用 `std::this_thread::sleep_for`，否則框停止時必須等待該次睡眠結束。同樣地，呼叫廠商 SDK 的讀取函式時應設定逾時（約 100 ms）；driver 若無限期阻塞於讀取，將無法察覺 `ctx.ok()` 的變化，整個框因而無法停止。

時間戳記應盡量使用感測器的硬體時間。沒有硬體時間時，以 `fw::SystemClock` 取得系統時間，如上例所示。

## 每筆都不能遺失的資料

輸入埠的佇列預設深度為 1，處理不及時僅保留最新的一筆（[佇列](algorithm-function.md#佇列)）。這適用於影像、點雲等只需要最新值的資料，但不適用於 IMU、輪速等需要逐筆積分的資料。後者在輸出埠宣告 `STREAM(n)`：

```cpp
OUTPUTS(("odom", nav_msgs::msg::Odometry, STREAM(200)))
```

接到這個輸出的輸入埠若沒有另外指定佇列深度，就自動採用深度 `n`。若下游明確指定了較小的深度，`fw check` 會提出警告。跨框時，`STREAM` 的連線使用 reliable 的 QoS。

## 資料的結束

即時的感測器不會結束，它的迴圈一直執行到 `ctx.sleep_period`、`ctx.sleep_for` 或 `ctx.ok()` 回傳 `false` 為止，然後返回。

讀取檔案或資料集的 driver 則會結束。此時必須呼叫 `ctx.eos()` 再返回，下游才會得知資料已經結束，並依序呼叫各自的 `ON_EOS`：

```cpp
void counter(fw::DriverContext& ctx) {
    for (int k = 1; k <= 5; ++k) {
        if (!ctx.sleep_period(std::chrono::milliseconds(50))) return;  // asked to stop
        ctx.emit("n", k, fw::Time{k * 1000000000LL});
    }
    ctx.eos();  // no more data
}
FW_REGISTER_DRIVER(counter, OUTPUTS(("n", int)));
```

driver 結束的方式與結果如下：

| 結束方式 | 結果 |
|---|---|
| 呼叫 `ctx.eos()` 後返回 | 正常結束，下游收到結束訊號 |
| `ctx.sleep_period`、`ctx.sleep_for` 或 `ctx.ok()` 為 `false` 後返回 | 正常（被要求停止） |
| 框仍在執行，卻未呼叫 `ctx.eos()` 就返回 | 錯誤；job 模式下結束碼為 4 |
| 拋出例外 | 錯誤，依 `on_error` 處理 |

圖檔設定 `mode: job` 時，所有 block 的資料都結束後行程自動結束（[離線評估與 job 模式](recording.md#離線評估與-job-模式)）；預設的 `mode: service` 則常駐到被停止為止。
