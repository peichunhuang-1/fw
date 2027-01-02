[fw 教學](../README.md) › 操作指南

# 測試 block

測試直接呼叫 block 的函式，不需要圖：由測試給輸入，再看 block 送出了什麼。fw 交給 block 的每一種 context，`fw/testing.hpp` 都有對應的替身。

## 第一個測試

`fw new` 建立的專案裡有 driver `example_count`，數到 20 就結束。它的測試放在 `tests/test_example_count.cpp`，並 include 這個 block 的 `.cpp`：

```cpp
#include "drivers/example_count/example_count.cpp"  // the block itself

#include <gtest/gtest.h>

#include "fw/testing.hpp"

TEST(ExampleCount, counts_and_ends) {
    fw::testing::FakeDriverContext ctx("example_count");  // the registered name
    example_count(ctx);
    const auto n = ctx.sent<int>("n");
    ASSERT_EQ(n.size(), 20u);
    EXPECT_EQ(*n.back(), 20);
    EXPECT_TRUE(ctx.ended());
}
```

在 `CMakeLists.txt` 的 `fw_add_blocks()` 之後加上：

```cmake
fw_add_blocks()
fw_add_test(test_example_count tests/test_example_count.cpp)
```

```bash
colcon build
colcon test
colcon test-result --verbose
```

這個 driver 每送一個值就睡 100 ms，但測試不會等兩秒：替身的時間只在 block 睡眠時前進，而且立刻前進。

測試是 [GoogleTest](https://google.github.io/googletest/) 程式，連結的函式庫與專案的 block 相同；只有測試需要的函式庫寫在 `LIBRARIES`。

## context 的替身

| Context | 替身 | 測試給的 | 測試看的 |
|---|---|---|---|
| `fw::DriverContext` | `FakeDriverContext ctx("<driver>")` | `set_params(...)`、`stop_at(<時間>)`、`stop()` | `sent<T>("<埠>")`、`ended()`、`elapsed()` |
| `fw::ReadContext` | `FakeReadContext ctx("<device>", <時間>)` | 之後每次讀取前呼叫 `next_read(<時間>)` | `sent<T>("<埠>")`、`ended()`、`reports()` |
| `fw::Context` | `FakeContext ctx("<block>", "<處理函式>")` | | `called<Request>("<埠>")`、`reports()` |
| `fw::PluginContext` | `FakePluginContext ctx("<plugin>", "<檔案>")` | `set_params(...)`、`set_now(...)`、`set_fragment(...)` | `sent<T>("<埠>")`、`bytes_written()`、`warnings()`、`reports()`；呼叫 `end_output()` 之後看檔案 |
| `fw::Reply<Srv>` | `FakeReply<Srv>(request, response)`，或 `(request, fw::CallStatus::timeout)` | | |
| `fw::Responder<Srv>` | `FakeRequest<Srv> q(request)`，再用 `q.request()` 與 `q.responder()` | | `q.status()`、`q.response()`、`q.error()` |

- `FakeReadContext`、`FakeContext`、`FakePluginContext` 另有 `set_exceptions({<total>, <recent>})`，之後 `ctx.exceptions()` 給的就是這組值。
- `FakePluginContext::end_output()` 做的是 `ON_EOS` 或 `ON_CLEANUP` 返回之後 fw 做的事：寫到 `ctx.output()` 的檔案得到它的檔名。
- 都在 `fw::testing` 裡。`sent` 給出一串 `fw::Msg<T>`：`*m` 是值，`m.stamp()` 是它的時間。
- 替身知道 block 的註冊內容，執行時會被拒絕的，在這裡也以同樣的例外拒絕：沒宣告的埠、型別不符的值、處理函式的 `USES` 沒列的呼叫、`ctx.eos()` 之後再送的值。
- 一直跑到被停止的 driver 要設 `stop_at`：到了那個時間，`ctx.ok()` 與睡眠函式就回傳 `false`。沒設時，driver 在自己的時間過一小時後被停止。
- 等待硬體、而不在 `ctx` 裡睡眠的 driver，自己的時間不會前進，`stop_at` 也就不會到：由測試裡代替硬體的物件，在沒有資料可給時呼叫 `ctx.stop()`。
- 不收 context 的處理函式不需要替身：直接給輸入與輸出呼叫它。`fw::Optional<T>&` 的輸出，就是測試裡的一個 `fw::Optional<T>` 變數。

## 測試 device

替身取代的是 fw，不是硬體。讓 device 透過一個小介面接觸硬體，測試就能換成另一個：

```cpp
struct Bus {  // what the device needs of the hardware
    virtual ~Bus() = default;
    virtual double speed() = 0;
};
std::unique_ptr<Bus> open_bus(const std::string& port);  // the real one

class Wheel {
public:
    explicit Wheel(std::unique_ptr<Bus> bus = nullptr) : bus_(std::move(bus)) {}  // a test gives a fake Bus
    void open(const BusParams& p) { if (!bus_) bus_ = open_bus(p.port); }
    void read(fw::ReadContext& ctx) { ctx.emit("speed", bus_->speed(), ctx.now()); }

private:
    std::unique_ptr<Bus> bus_;
};
```

只有真的硬體才看得出來的事，例如時序，仍要在機器人上或[測試世界](sim-world.md)裡試。

## 一起測試幾個 block

要連同連線一起測試，就執行一張會自行結束的小圖（`mode: job`）：由 driver 或檔案提供資料，以 `out://` 寫出結果，再用腳本比對檔案（[離線評估與 job 模式](../concepts/recording.md#離線評估與-job-模式)）。job 不會開啟 device。

[`fw/examples/demo/`](../../examples/demo/) 是一個兩種測試都有的小專案：`tests/test_*.cpp` 逐一測試它的 block，`tests/check_graphs.py` 執行它的每一張圖並比對寫出的結果。

## 只用在測試

替身到不了機器人上。`fw/testing.hpp` 在 `fw_add_test()` 的測試以外會讓建置停下來，`fw_add_blocks()` 拒絕帶有 `fw::testing` 的函式庫，就算繞過這兩關，帶有它的 block 函式庫也不會被載入。`fw pack` 不會打包測試。
