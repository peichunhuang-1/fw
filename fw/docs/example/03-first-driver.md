[fw 教學](../README.md) › [範例教學](README.md) › 3. 第一個 driver

# 3. 第一個 driver：假 IMU

這一步完成後，專案有第一個自己的 block：假 IMU 的 driver `imu_fake`。其取樣率等設定來自一個參數檔，並在專案自己的圖 `nav` 上執行。

這個範例沒有真的機器人：`imu_fake`、`wheel_fake`、`gps_fake`、`lidar_fake` 是**假感測器**，在程式裡算出一台繞圈的機器人，代替機器人上的硬體。它們屬於 real target（「機器人上」）；`--target sim` 時換成模擬世界（Isaac）裡 rover 的感測器，見[第 11 步](11-sim.md)。

順序是：先定義參數結構，再建立使用它的 driver，最後放上圖。型別清單只列出已經存在的型別，因此**被依賴的部分須先完成**；後續每一步都依此順序。

## 3.1 參數結構 FakeParams

開啟任何一張圖（例如 `graphs/example.graph.yaml`），按左側面板上方的 **New block…**，依下表回答：

| 問題 | 回答 |
|---|---|
| What kind of block | `parameters` |
| The new parameters' C++ name | `FakeParams` |
| FakeParams: its fields → `Add a field` | 名稱 `rate`，型別 `double`，預設值留空 |
| `Add a field` | `radius`，`double`，`10` |
| `Add a field` | `speed`，`double`，`1` |
| `Add a field` | `noise`，`double`，`0.01` |
| `Add a field` | `points`，`int`，`0` |
| `Add a field` | `dropout_every`，`double`，`0` |
| `Add a field` | `site_lat`，`double`，`47.3977` |
| `Add a field` | `site_lon`，`double`，`8.5456` |
| `Done` | |

等效的指令：

```bash
fw scaffold FakeParams --kind params --field rate:double --field radius:double=10 --field speed:double=1 \
    --field noise:double=0.01 --field points:int=0 --field dropout_every:double=0 \
    --field site_lat:double=47.3977 --field site_lon:double=8.5456
```

介面寫出 `params/fake_params.hpp` 並開啟它：

```cpp
#pragma once
// FakeParams: written by fw scaffold. RANGE(lo, hi), DESC("text") and GROUP are added to its FW_PARAMS by hand (fw/params.hpp).

#include "fw/fw.hpp"

namespace ekf_nav {

struct FakeParams {
    double rate = 0;  // no DEFAULT: the file must give it
    double radius = 10.0;
    double speed = 1.0;
    double noise = 0.01;
    int points = 0;
    double dropout_every = 0.0;
    double site_lat = 47.3977;
    double site_lon = 8.5456;
};

}  // namespace ekf_nav

FW_PARAMS(ekf_nav::FakeParams,
          FIELD(rate),
          FIELD(radius, DEFAULT(10.0)),
          FIELD(speed, DEFAULT(1.0)),
          FIELD(noise, DEFAULT(0.01)),
          FIELD(points, DEFAULT(0)),
          FIELD(dropout_every, DEFAULT(0.0)),
          FIELD(site_lat, DEFAULT(47.3977)),
          FIELD(site_lon, DEFAULT(8.5456)))
```

注意以下三點：

- 結構放在以 package 為名的命名空間，所以它的名稱是 `ekf_nav::FakeParams`。參數結構的型別 ID 就是這個 C++ 名稱。
- `rate` 未指定預設值，因此沒有 `DEFAULT`：使用這個結構的 block 必須接上一個提供 `rate` 的參數檔，否則圖不能通過檢查。
- 這是標頭檔，不需要建置。寫入後，型別清單的「ekf_nav (not built)」一組即會列出它。

介面只問名稱、型別與預設值。範圍與說明須在檔案中補上；將 `FW_PARAMS` 改為下列內容（欄位的註解可自行加上）：

```cpp
FW_PARAMS(ekf_nav::FakeParams,
          FIELD(rate, RANGE(0.1, 2000), DESC("samples per second")),
          FIELD(radius, DEFAULT(10.0), RANGE(1, 1000)),
          FIELD(speed, DEFAULT(1.0), RANGE(0, 10)),
          FIELD(noise, DEFAULT(0.01), RANGE(0, 1)),
          FIELD(points, DEFAULT(0), RANGE(0, 200000)),
          FIELD(dropout_every, DEFAULT(0.0), RANGE(0, 100000)),
          FIELD(site_lat, DEFAULT(47.3977), RANGE(-89, 89), DESC("gps: the fake site's latitude, degrees")),
          FIELD(site_lon, DEFAULT(8.5456), RANGE(-180, 180), DESC("gps: the fake site's longitude, degrees")))
```

`site_lat` 與 `site_lon` 只有第 4 步的 `gps_fake` 用到：假機器人的圓心在地球上的位置（WGS84 度數）。四個假感測器共用這個結構，所以現在就一併加上。超出範圍的值會在載入參數檔時被拒絕。`FW_PARAMS` 的完整寫法見[參數](../concepts/params.md)。

> **限制** 介面產生的欄位只有 `double`、`int`、`bool`、`string`；陣列、巢狀結構、`RANGE`、`DESC` 與分組都在檔案裡補。

## 3.2 模擬用的真值

四個假感測器對同一台機器人取樣，因此將「時間 t 時機器人的位置」寫成一個共用的標頭。這個檔案與 fw 無關，介面不會產生；在 `drivers/` 下新增 `truth.hpp`：

**`drivers/truth.hpp`**

```cpp
#pragma once
// Ground truth shared by the fake sensors: the robot drives a circle at constant speed

#include <cmath>
#include <cstdint>
#include <random>

namespace ekf_nav {
struct Truth {
    double x, y, yaw, v, w;
};
inline Truth truth_at(double t, double radius, double speed) {
    const double w = speed / radius, a = w * t;
    return {radius * std::cos(a), radius * std::sin(a), a + M_PI / 2, speed, w};
}
inline double now_s(std::int64_t ns) { return static_cast<double>(ns) * 1e-9; }
}  // namespace ekf_nav
```

`fw_add_blocks()` 只收集 `.cpp`；標頭檔可以放在專案的任何位置，以專案根目錄起算的路徑 `#include`。

## 3.3 以問答建立 imu_fake

再按一次 **New block…**：

| 問題 | 回答 |
|---|---|
| What kind of block | `driver` |
| The new driver's name | `imu_fake` |
| imu_fake: its ports | `Add parameters` |
| The parameters' type (FW_PARAMS) | `ekf_nav::FakeParams`（清單的「ekf_nav (not built)」一組） |
| imu_fake: its ports | `Add an output` |
| The output's name | `imu` |
| The type of imu | `sensor_msgs/msg/Imu` |
| imu_fake: its ports | `Done` |
| How often its loop runs (empty: 100ms) | `10ms` |

加埠的選單與型別清單如下。型別清單依來源分組（fw 原生型別、fw 訊息、專案自己的型別、ROS 訊息），可以用型別 ID 或 C++ 名稱過濾；標示 `in this box only` 的型別不能跨行程框：

![New block… 的加埠選單；Done 的右側列出目前已加入的埠](../img/ui-wizard-ports.png)

![型別清單，以 sensor_msgs/msg/Imu 過濾](../img/ui-wizard-type.png)

等效的指令：

```bash
fw scaffold imu_fake --kind driver --input params=ekf_nav::FakeParams --output imu=sensor_msgs/msg/Imu --period 10ms
```

介面寫出 `drivers/imu_fake/imu_fake.cpp` 並在旁邊開啟：

```cpp
// imu_fake: written by fw scaffold.
#include <chrono>

#include "fw/fw.hpp"
#include "params/fake_params.hpp"
#include <sensor_msgs/msg/imu.hpp>

namespace {
void imu_fake(fw::DriverContext& ctx) {
    // Its parameters: ctx.params<ekf_nav::FakeParams>()
    // ctx.emit("imu", value, stamp);
    while (ctx.sleep_period(std::chrono::milliseconds(10))) {
        // TODO: read the source and send what it gives
    }
}
}  // namespace

FW_REGISTER_DRIVER(imu_fake,
    PARAMS(ekf_nav::FakeParams),
    OUTPUTS(("imu", sensor_msgs::msg::Imu)));
```

埠、型別、標頭與迴圈的週期已經依回答寫好。這個檔案用到 `sensor_msgs`，而新專案的 `CMakeLists.txt` 與 `package.xml` 還沒有它，所以 `fw scaffold` 同時補上了：

```text
fw scaffold: CMakeLists.txt: added find_package(sensor_msgs REQUIRED)
fw scaffold: CMakeLists.txt: added fw::ros to fw_add_blocks(LIBRARIES)
fw scaffold: CMakeLists.txt: added ${sensor_msgs_TARGETS} to fw_add_blocks(LIBRARIES)
fw scaffold: package.xml: added <depend>sensor_msgs</depend>
```

它只加入缺少的項目，不修改既有的內容。右下角的通知列出這些修改，並提供 **Build now**。暫不按下，待下一節完成本體後再建置。

> **注意** `CMakeLists.txt` 裡找不到單一的 `fw_add_blocks(...)`（例如被包進自己的巨集）時，`fw scaffold` 不會修改它，而是在產生的檔案開頭以註解寫出要補的內容（`// CMakeLists.txt needs find_package() of ...`），通知上也多一個 **Open CMakeLists.txt**。

## 3.4 寫入本體

介面的工作到此結束，接下來是程式碼的工作。把 `drivers/imu_fake/imu_fake.cpp` 改成：

```cpp
#include <chrono>
#include <cmath>

#include <sensor_msgs/msg/imu.hpp>

#include "fw/fw.hpp"
#include "params/fake_params.hpp"
#include "drivers/truth.hpp"

namespace {
void imu_fake(fw::DriverContext& ctx) {
    const auto p = ctx.params<ekf_nav::FakeParams>();
    fw::SystemClock clock;
    std::mt19937 rng(1);
    std::normal_distribution<double> n(0, p->noise);
    const auto period = std::chrono::duration_cast<fw::Duration>(std::chrono::duration<double>(1.0 / p->rate));
    const std::int64_t t0 = clock.now().ns;
    while (ctx.sleep_period(period)) {
        const fw::Time stamp = clock.now();
        const auto tr = ekf_nav::truth_at(ekf_nav::now_s(stamp.ns - t0), p->radius, p->speed);
        sensor_msgs::msg::Imu s;
        s.header.frame_id = "imu";
        s.angular_velocity.z = tr.w + n(rng);
        s.linear_acceleration.y = tr.v * tr.w + n(rng);
        s.linear_acceleration.z = 9.81;
        s.orientation.z = std::sin(tr.yaw / 2);  // the heading, as an IMU with a compass gives it (the world's does too)
        s.orientation.w = std::cos(tr.yaw / 2);
        ctx.emit("imu", std::move(s), stamp);
    }
}
}  // namespace

FW_REGISTER_DRIVER(imu_fake, PARAMS(ekf_nav::FakeParams), OUTPUTS(("imu", sensor_msgs::msg::Imu, STREAM(800))));
```

與骨架相比：

- `ctx.params<...>()` 取得參數；迴圈的週期改由參數的 `rate` 決定。
- `ctx.sleep_period()` 等到下一個週期的時刻，在框要停止時回傳 `false`，迴圈因此結束。固定頻率的 driver 都寫成這個形式。它等待的是「上一次應醒來的時刻加一個週期」，因此每一輪的工作時間不會降低頻率。
- 在 Docker Desktop（macOS、Windows）裡，頻率正確，但每一筆的時刻不準：它的 Linux 核心沒有高解析度計時器，每次醒來會晚 0.5–2 ms。實測 200 Hz 時相鄰兩筆的間隔在 3.3–7.3 ms 之間（中位數 5.0 ms），1000 Hz 時在 0.75–1.35 ms 之間。ROS 2 的 timer 與 `rclcpp::WallRate` 在同一個容器裡量到的數字相同，因此這不是框架能改善的問題；在原生的 Linux 上沒有這個限制。
- `orientation` 是機器人此刻的航向（有電子羅盤的 IMU 會給，模擬世界的 IMU 也給）：第 4 步的 EKF 以第一筆 IMU 的 orientation 決定初始航向。
- `ctx.emit(埠, 資料, 時間戳記)` 送出一筆資料。
- 輸出加上 `STREAM(800)`：下游每一筆都不能遺失，緩衝 800 筆。問答不包含此項，直接修改註冊巨集。

driver 的寫法見 [Driver](../concepts/driver.md)，`STREAM` 見[每筆都不能遺失的資料](../concepts/driver.md#每筆都不能遺失的資料)。

存檔後按畫布工具列的 **Build**（或在終端機 `colcon build`）。建置成功後，`imu_fake` 出現在左側面板的專案一組。

## 3.5 自己的圖

**建立圖檔。** 執行命令面板的 `fw: New empty graph`，輸入名稱 `nav`。檔案建立在 `graphs/nav.graph.yaml`，副檔名不必輸入。新的圖有一個名為 `main` 的空框，下方是 **robot** 節點（虛線框，`no robot yet`）：它是圖要跑的機器人，到[第 11 步](11-sim.md)才用到，現在不必理會。以下的操作都直接寫入圖檔，隨時可以用畫布右上角的按鈕切換到文字模式查看。

**框與 block。** 雙擊框的名稱，把 `main` 改成 `sense`。從左側面板把 `imu_fake` 拖進框內，畫布上出現名為 `imu_fake_1` 的 block，名稱已經在編輯狀態：直接輸入 `imu` 後按 Enter。`imu_fake` 是註冊時的**型別**名稱，`imu` 是這個**實例**的名稱；連線一律使用實例名稱。

**參數檔。** `imu` 的 `params` 埠此時標成紅色，游標停在上面顯示原因：

```text
parameter port 'imu.params' is not connected, and ekf_nav::FakeParams has fields without DEFAULT (rate); connect a source (config://...)
```

在埠上按右鍵，選 **Connect a URI...**，輸入 `config://sensors/imu.yaml`。畫布左側出現一個 URI 節點並連到這個埠。`config://` 對應專案的 `config/` 資料夾（各種前綴見[檔案與 URI](../concepts/files.md)）。

參數檔還不存在。雙擊這個 URI 節點，介面詢問是否以參數結構的預設值建立它（`config/sensors/imu.yaml is not there yet. Write it with the defaults of ekf_nav::FakeParams?`）。按 **Create**，得到的檔案每個欄位一行，型別、範圍與說明寫在行尾的註解；`rate` 沒有預設值，留空並標 `required`。把內容改成：

**`config/sensors/imu.yaml`**

```yaml
rate: 200
noise: 0.01
```

沒有寫出的欄位使用 `DEFAULT` 的值。此時畫布寫出的圖檔是：

**`graphs/nav.graph.yaml`**

```yaml
version: 1
ros_distro: "humble"
boxes:
  sense:
    blocks:
      imu: { driver: imu_fake }
edges:
  - config://sensors/imu.yaml -> imu.params
```

不使用畫布時，直接建立這兩個檔案即可。節點的位置另存在 `nav.graph.layout.json`，不影響圖的內容；建議與圖檔一起納入版本控制。

## 確認

按 **Run**。框 `sense` 的標題顯示 `active`；點選 `imu`，詳情面板中輸出 `imu` 的頻率約為 200 Hz。按 **Stop** 結束。

輸出下方的 `record` 與 `publish` 兩個開關是 **tap**：在圖執行時觀察一個輸出，不必修改圖檔。`publish` 把這個輸出另外發布成 ROS topic，隨時可以打開（下一步會用到）。`record` 把它寫進錄製檔，前提是所在的框設定了 `tap_record: true`；現在還沒有設定，所以勾選 `record` 時面板顯示：

```text
output 'imu.imu': recording needs tap_record: true, and box 'sense' does not set it
```

這只表示這個開關目前無效，圖照常執行。框的選項在[第 9 步](09-options.md)補上，之後 `record` 就能使用。

在終端機：

```bash
fw check graphs/nav.graph.yaml       # graphs/nav.graph.yaml: ok (1 box(es), 1 block(s))
fw launch graphs/nav.graph.yaml      # Ctrl-C 停止
```

這個 driver 的輸出尚未連接，因此終端機沒有其他輸出。下一步把它接到 EKF。

## 延伸閱讀

- [block、埠與圖](../concepts/basics.md#block埠與圖)
- [參數](../concepts/params.md)：熱更新、執行中調整、分組
- [Driver](../concepts/driver.md)

---

上一步：[2. 建立專案](02-project.md)　下一步：[4. 定位](04-ekf.md)
